/* Experimental CE-side native compiler. The fixed dispatcher hands us
 * HL = mapped fetch, BC = PC + 1, IX = guest, IY = negative budget,
 * after the table's EXX. Only allow-listed instructions enter short mode.
 * No host stack references, calls or guest branches occur in short mode. */
#if JIT && JIT_V2
#include "mem.h"
#include "z80.h"
#include <string.h>

extern uint8_t *jit_ops[256];
extern uint8_t jit_next[],jit_done[],jit_stride[],jit_enter[],jit_leave[],jit_short_de[],jit_lea[];
extern uint8_t g_flash_unlocked;
/* The existing CALL stubs have separate immediate operands. */
extern uint8_t jit_target[],jit_bit_tag[],jit_bit_hi[],jit_bit_offset[],jit_bit_index[],jit_bit_mask[];
uint8_t jit_leaf_kind,jit_leaf_hi,jit_leaf_r;
unsigned jit_leaf_cost;
int jit_leaf_delta;

enum { SLOTS=13, SIZE=320 };
enum { ADL, SIS, SHORT };
typedef struct {
    uint8_t *original;
    uint8_t op;
} Slot;
static Slot slots[SLOTS];
/* Keep three IY paths in the existing 5 KiB allocation. */
uint8_t v2_pool[SLOTS+3][SIZE];
static uint8_t *fd_old,fd_valid;
static uint8_t hand,used,phase;
static uint8_t *p,*miss,*original,*limit;
static bool overflow;
static const uint8_t *last[64];
static uint8_t score[64];

/* Shared native kernels match the current byte stream at dispatch.
 * A sampled gate may chain back to one of these. Publish on the first Fast
 * slice and restore the original table on core or mapping changes. */
extern uint8_t v2_input[],v2_test[],v2_ed[],v2_pop[],v2_di[],v2_ldi[],v2_ret[];
extern uint8_t v2_gate[],v2_normal[],v2_carry[],v2_compare[],v2_step[],v2_loop[],v2_finish[];
extern uint8_t v2_cd_source[],v2_call[],v2_scale[],v2_shift[];
static uint8_t *cd_old;
static uint8_t *input_old,*test_old,*ed_old,*pop_old,*di_old;
static void install_kernels(void){
    if(input_old || ed_old)return;
    if(model==MCSE){
        /* map_fetch also refreshes CALL on a bank switch. Change its
         * source operand as well as the currently live entry. */
        memcpy(&cd_old,v2_cd_source+1,3);
        jit_ops[0xcd]=v2_call;
        memcpy(v2_cd_source+1,&jit_ops[0xcd],3);
        pop_old=jit_ops[0xf1];jit_ops[0xf1]=v2_pop;
        di_old=jit_ops[0xf3];jit_ops[0xf3]=v2_di;
        test_old=jit_ops[0x3a];jit_ops[0x3a]=v2_test;
        input_old=jit_ops[0xdb];jit_ops[0xdb]=v2_input;
    }else{
        ed_old=jit_ops[0xed];jit_ops[0xed]=v2_ed;
    }
}

/* Route only ED A0 through the sampled gate. Other ED instructions
 * bypass it entirely. The branch operand is patched between slices. */
static void route(uint8_t op,uint8_t *entry){
    if(op==0xed && ed_old){
        uint8_t *body=entry+1;
        memcpy(v2_gate+1,&body,3);
    }else jit_ops[op]=entry;
}

void jit_reset(void){
    if(fd_old)jit_ops[0xfd]=fd_old;
    fd_old=NULL;fd_valid=0;
    /* A sampled ED entry can sit on top of the shared copy handler.
     * Unwind in reverse installation order. */
    while(used){
        Slot *s=&slots[--used];
        route(s->op,s->original);
    }
    if(cd_old){
        memcpy(v2_cd_source+1,&cd_old,3);
        jit_ops[0xcd]=cd_old;cd_old=NULL;
    }
    if(pop_old)jit_ops[0xf1]=pop_old;
    if(di_old)jit_ops[0xf3]=di_old;
    pop_old=di_old=NULL;
    if(input_old)jit_ops[0xdb]=input_old;
    if(test_old)jit_ops[0x3a]=test_old;
    if(ed_old)jit_ops[0xed]=ed_old;
    test_old=ed_old=input_old=NULL;
    memset(score,0,sizeof score);
    jit_leaf_kind=0;jit_target[1]=0;
    jit_bit_hi[1]=0xff;jit_bit_tag[1]=0;
    hand=phase=0;
}

/* The unpublished tail holds a local rollback stub. Reject oversize
 * translations without ever writing beyond the slot.
 * Dozens of emit sites share the same bounds check. Keeping it out
 * of line saves CE RAM without adding instructions to translated code. */
static __attribute__((noinline)) void byte(unsigned x){
    if(p>=limit){overflow=true;return;}
    *p++=x;
}
static void literal(unsigned x){
    if(limit-p<3){overflow=true;return;}
    memcpy(p,&x,3);p+=3;
}
static void op(unsigned a,unsigned x){byte(a);literal(x);}
static void jump(uint8_t a,const void *target){op(a,(uintptr_t)target);}
static void seq(const uint8_t *s,unsigned n){
    if(n>(unsigned)(limit-p)){overflow=true;return;}
    memcpy(p,s,n);p+=n;
}
#define BYTES(...) do{static const uint8_t b_[]={__VA_ARGS__};seq(b_,sizeof b_);}while(0)
static void guard(unsigned a,unsigned value){
    op(0x2a,a);op(0x11,value);
    BYTES(0xb7,0xed,0x52);jump(0xc2,miss);
}
static void expect(uint8_t offset,uint8_t value){
    BYTES(0xdd,0x7e);byte(offset);byte(0xfe);byte(value);jump(0xc2,miss);
}
static void reserve(unsigned ticks){
    seq(jit_lea,3);op(0x11,ticks-1);byte(0x19);jump(0xda,miss);
}
/* The entry guard pins the source fetch pointer for this block.
 * The destination can be any opcode. Resolve through the live vector
 * each time so that replacing a slot cannot leave dangling edges. */
enum { COMPACT_TAIL=4 };
static unsigned source_page;
extern uint8_t v2_ready[], *v2_fetch[4];
static void link_to(uint16_t pc){
    unsigned page=pc>>14,off=pc&16383;
    /* A different bank can change independently. Link to its live
     * map stub, which also handles split AppVars and absent pages.
     * A straddling fetch still needs the full byte bus. */
    if(page!=source_page || off>16380 || limit-p<18){
        jump(0xc3,off>16380?jit_next:v2_fetch[page]);
        return;
    }
    const uint8_t *target=g_rdbase[page]+off;
    jump(0x21,target);byte(0x03); /* HL = fetch window, BC = PC + 1 */
    if(g_wrbase[page] || (uintptr_t)target>=0xc00000){
        BYTES(0x7e,0xfe);byte(*target);jump(0xc2,v2_ready);
    }else{
        byte(0x3e);byte(*target); /* immutable archive */
    }
    byte(0xd9);jump(0x2a,&jit_ops[*target]);byte(0xe9);
}
static void retire(uint16_t pc,unsigned refresh,unsigned ticks){
    op(1,pc);
    BYTES(0xdd,0x7e,27,0xc6);byte(refresh);BYTES(0xdd,0x77,27);
    op(0x11,ticks);BYTES(0xfd,0x19);
    jump(0xda,jit_done);link_to(pc);
}
static void mapped(unsigned page,const uint8_t *base,bool write){
    guard((uintptr_t)&g_rdbase[page],(uintptr_t)base);
    if(write)guard((uintptr_t)&g_wrbase[page],(uintptr_t)base);
}
static uint16_t word(const uint8_t *s){return s[0]|(uint16_t)s[1]<<8;}

enum Kind { LOOP, STREAM, STRIDE, CLEAR_BIT, SUB_JP, DEC_SWAP, ALU_RUN, BIT_CHAIN, LDI_RUN, COUNTER, SCAN_WORD, READ_CLEAR, SHIFT_STACK, INDEX_PAIR };
typedef struct {
    enum Kind kind;
    unsigned len,step;
    uint8_t width,carry,skip,gap;
} Plan;

/* Recognize an indexed BIT followed by JR, JP or CALL on Z/NZ. A
 * single pair already has a fast handler. Compile runs of 2..4. */
static unsigned bit_pair(const uint8_t *s){
    if((s[0]&0xdf)!=0xdd || s[1]!=0xcb || (s[3]&0xc7)!=0x46)return 0;
    unsigned op=s[4]&0xf7;
    return op==0x20?6:(op==0xc2 || op==0xc4)?7:0;
}

static bool bit_plan(Plan *v,const uint8_t *s,unsigned left,const Z80 *c){
    while(v->width<4 && left>=7 && s[v->len]==*s){
        unsigned n=bit_pair(s+v->len);
        if(!n)break;
        /* Ten mutable triplet guards would exceed a 320-byte slot. */
        if(v->len+n>27)break;
        v->len+=n;left-=n;v->width++;
    }
    v->kind=BIT_CHAIN;
    /* A forward JR can skip an alternate path to a second test.
     * Keep the skipped bytes guarded too. Never follow a back edge. */
    if(v->width==1 && v->len==6 && *s==0xfd && s[5] && s[5]<=12 &&
       left>=s[5]+7 && s[6+s[5]]==*s){
        unsigned n=bit_pair(s+6+s[5]);
        if(n){v->skip=s[5];v->len+=s[5]+n;v->width++;}
    }
    /* Bridge LD A,(nn) / OR A / JR cc to one more indexed test.
     * Reuse the existing mapping guard. Leave room for byte checks
     * when the code itself lives in mutable memory. */
    const uint8_t *q=s+v->len;
    if(v->width>=2 && !v->skip && left>=13 && q[0]==0x3a &&
       q[3]==0xb7 && (q[4]&0xf7)==0x20 && q[6]==*s &&
       (word(q+1)>>14)==((*s==0xfd?c->iy:c->ix)>>14)){
        unsigned n=bit_pair(q+6);
        if(n && (v->len+6+n<=25 || (uintptr_t)s<0xc00000)){
            v->gap=1;v->len+=6+n;v->width++;
        }
    }
    return v->width>=2;
}

static bool test_word(const uint8_t *s){
    return *s==0xeb && s[1]==0x21 && s[4]==0xb7 && s[5]==0xed &&
           s[6]==0x52 && (s[7]==0xda || s[7]==0xd2);
}

static bool decode(Plan *v,const uint8_t *s,unsigned page){
    /* AND n / LD B,A / JR Z / LD A,D / RRA / RR E / DJNZ,
     * then restore two stack words and branch on the outer count. */
    static const uint8_t shift[]={0x47,0x28,6,0x7a,0x1f,0xcb,0x1b,0x10,0xfb,
                                 0x7b,0xd1,0x59,0xc1,0x4b,0x10};
    if(*s==0xe6 && s[1]<=7 && !memcmp(s+2,shift,sizeof shift)){
        v->kind=SHIFT_STACK;v->len=18;return true;
    }
    /* Load a latch and clear a bit in the same critical section.
     * Only immutable low ROM can embed both data operands. */
    if(*s==0x21 && !page && !g_wrbase[0] && model==MCSE &&
       (s[2]&0xc0)==0x80 && s[3]==0xf3 && s[4]==0x7e && s[5]==0x36 &&
       s[7]==0xfd && s[8]==0xcb && (s[10]&0x87)==0x86 &&
       s[11]==0xfb && s[12]==0xc9){
        v->kind=READ_CLEAR;v->len=13;return true;
    }
    /* RET C / ADD HL,DE / LD A,(nn) / CP (HL) / JR Z /
     * LD C,n / OR A / SBC HL,BC / JR. */
    if(*s==0xd8 && s[1]==0x19 && s[2]==0x3a && (s[4]&0xc0)==0x80 &&
       s[5]==0xbe && s[6]==0x28 && s[8]==0x0e && s[10]==0xb7 &&
       s[11]==0xed && s[12]==0x42 && s[13]==0x18){
        v->len=15;v->kind=SCAN_WORD;return true;
    }
    if(*s==0xed && s[1]==0xa0){
        /* The sampler guarantees at least 20 bytes. Longer runs can
         * resume at another LDI without losing the intermediate PV. */
        while(v->width<9 && word(s+v->len)==0xa0ed){
            v->width++;v->len+=2;
        }
        if(v->width<2)return false;
        if(s[v->len]==0xc9)v->len++;
        else if(!page && s[v->len]==0xed && s[v->len+1]==0xa0)return false;
        v->kind=LDI_RUN;return true;
    }
    if(*s==0x2a && (s[3]==0x23 || s[3]==0x2b) && s[4]==0x22 &&
       word(s+1)==word(s+5) && (s[7]==0xc9 || test_word(s+7))){
        v->kind=COUNTER;v->len=s[7]==0xc9?8:17;return true;
    }
    /* Keep flags live for ADC/SBC, but only write architectural F on
     * the last operation. Do not displace a longer counted loop. */
    if(*s>=0x80 && *s<0xb8 && !((*s&8) && *s<0xa0)){
        unsigned n=0;
        while(n<12 && s[n]>=0x80 && s[n]<0xb8 && (s[n]&7)!=6)n++;
        if(n>=3 && s[n]!=0x10){
            v->kind=ALU_RUN;v->len=n;return true;
        }
    }
    if(page==3 && s[0]==0x79 && (s[1]==0xae || s[1]==0xb6) &&
       s[2]==0x77 && s[3]==0x19 && s[4]==0x10 && s[5]==0xfa){
        v->kind=STRIDE;v->len=6;return true;
    }
    if(*s==0x7e && s[1]==0x36 && s[3]==0xfd && s[4]==0xcb &&
       (s[6]&0x87)==0x86 && page<2 && g_wrbase[2] && g_wrbase[2]==g_rdbase[2]){
        v->kind=CLEAR_BIT;v->len=7;return true;
    }
    if(test_word(s)){
        v->kind=SUB_JP;v->len=10;return true;
    }
    if(*s==0x1b && s[1]==0xeb && s[2]==0x35 && s[3]==0xf2 &&
       g_wrbase[2] && g_wrbase[2]==g_rdbase[2] && page<2){
        v->kind=DEC_SWAP;v->len=6;return true;
    }
    static const uint8_t stream[]={0x7e,0xa9,0x12,0x23,0x13,0x10,0xf9};
    if(*s==0x7e && !memcmp(s,stream,sizeof stream)){
        v->kind=STREAM;v->len=7;v->step=43;return true;
    }
    /* Incoming F is dead. The final byte ALU defines all flags including
     * guest X/Y. ADC is admitted only immediately after ADD HL,DE. */
    v->kind=LOOP;v->step=13;v->width=v->carry=0;
    bool flags=false;
    for(unsigned n=0;n<=12;n++){
        uint8_t a=s[n];
        if(a==0x10){
            v->len=n+2;
            return flags && s[n+1]==(uint8_t)(-n-2);
        }
        flags=false;
        switch(a){
        case 0x19: v->step+=11;v->width++;break;
        case 0x13: case 0x23:v->step+=6;v->width++;break;
        case 0x7c:v->step+=4;break;
        case 0x89:
            if(!n || s[n-1]!=0x19)return false;
            v->carry=1;
            /* fall through */
        case 0x81:case 0x82:case 0x83:case 0x85:case 0x91:
        case 0xa9:case 0xaa:case 0xab:case 0xac:case 0xad:
            flags=true;v->step+=4;break;
        default:return false;
        }
    }
    return false;
}

/* Translate the observed trip count or a reusable taken prefix. Keep
 * pointers live across the entire burst. The stored B is authoritative. */
static bool counted(const Plan *v,const uint8_t *s,uint16_t pc,const Z80 *c,unsigned room){
    unsigned n=c->b?c->b:256;
    bool partial=n*v->step-5>room;
    if(partial){
        n=room/v->step;
        if(!n)return false;
        if(n>16)n=16;
    }
    unsigned ticks=n*v->step-(partial?0:5);
    if(partial){
        BYTES(0xdd,0x7e,6,0x3d,0xfe);byte(n);jump(0xda,miss);
    }else expect(6,n);
    reserve(ticks);
    unsigned mode=ADL;
    if(v->kind==LOOP && v->carry){
        /* A short prefix costs four CE cycles in the RAM fixture.
         * Include LD A,I and the interrupt guard in the switch cost. */
        mode=n*v->width>30 ? SHORT : SIS;
        if(mode==SHORT){
            /* LD A,I reports the host interrupt state in P/V. Decline
             * the switch when a host IRQ could enter the short stack. */
            BYTES(0xed,0x57);jump(0xea,miss);
        }
    }
    if(v->kind==STREAM){
        const uint8_t *src=g_rdbase[2],*dst=g_wrbase[3];
        if(!src || !dst || dst==src || dst!=g_rdbase[3] || pc>=0xc000 ||
           c->h<0x80 || c->h>=0xbf || c->d<0xc0 || c->d==0xff)return false;
        expect(10,c->h);expect(8,c->d);
        mapped(2,src,false);mapped(3,dst,true);
        byte(0xe1);
        /* Add the guest low bytes to mapped 24-bit page origins. */
        op(0x11,0);op(0x21,(uintptr_t)dst+((unsigned)(c->d-0xc0)<<8));
        BYTES(0xdd,0x5e,9,0x19,0xe5);
        op(0x21,(uintptr_t)src+((unsigned)(c->h-0x80)<<8));
        BYTES(0xdd,0x5e,11,0x19,0xd1,0xdd,0x4e,7,0xdd,0x7e,4);
    }else{
        byte(0xe1);
        if(mode==SHORT){
            BYTES(0xed,0x6e,0xf5,0x3e);byte((uintptr_t)p>>16);BYTES(0xed,0x6d);
        }
        /* jit_enter is a load template ending at jit_leave, not a
         * subroutine. Copy C,DE,HL,A, omitting the guest B load. */
        seq(jit_enter+3,18);
    }
    unsigned u=n%8==0?8:n%4==0?4:1;
    bool straight=n==u;
    if(!straight){byte(6);byte(n/u);}
    if(mode==SHORT){
        BYTES(0x40,0xc3);
        unsigned target=(uintptr_t)p+2;byte(target);byte(target>>8);
    }
    uint8_t *head=p;
    for(unsigned repeat=0;repeat<u;repeat++)
        for(unsigned i=0;i<v->len-2;i++){
            uint8_t a=s[i];
            if(mode==SIS && (a==0x19 || a==0x13 || a==0x23))byte(0x40);
            byte(a);
        }
    if(!straight){
        if(p-head>126)return false;
        byte(0x10);byte(head-p-1);
    }
    if(mode==SHORT){
        BYTES(0x5b,0xc3);literal((uintptr_t)p+3);
    }
    if(v->kind==STREAM){
        jump(0xcd,jit_leave+18); /* store A and logic flags */
        for(unsigned off=8;off<=10;off+=2){
            op(0x11,n);op(0x21,0);
            BYTES(0xdd,0x66);byte(off);BYTES(0xdd,0x6e);byte(off+1);
            BYTES(0x19,0xdd,0x74);byte(off);BYTES(0xdd,0x75);byte(off+1);
        }
    }else{
        jump(0xcd,jit_leave+3); /* B is committed separately */
        if(mode==SHORT)BYTES(0xf1,0xed,0x6d);
    }
    if(partial){
        BYTES(0xdd,0x7e,6,0xd6);byte(n);BYTES(0xdd,0x77,6);
    }else BYTES(0xdd,0x36,6,0);
    retire(partial?pc:pc+v->len,n*(v->len-1),ticks);
    return true;
}

static void conditional(uint8_t op,uint16_t taken,uint16_t next,unsigned r,unsigned t,unsigned f){
    byte(op);uint8_t *addr=p;literal(0);
    retire(next,r,f);
    if(!overflow){unsigned x=(uintptr_t)p;memcpy(addr,&x,3);}
    retire(taken,r,t);
}

extern uint8_t v2_bit_exit[],v2_bit_tail[],v2_or_exit[],jit_spcheck[],jit_pushpc[];
/* Publish a second translation at an observed branch destination.
 * A pair of indexed RES/SET operations leaves guest flags unchanged.
 * Only memory-only forms can be copied to native CB operations. */
static uint16_t follow;
static bool edit_pair(const uint8_t *s){
    return word(s)==0xcbfd && word(s+4)==0xcbfd &&
           (s[3]&0x87)==0x86 && (s[7]&0x87)==0x86;
}
static void bit_exit(uint16_t target,unsigned ticks,unsigned refresh,unsigned branch){
    if(source_page==COMPACT_TAIL){
        op(1,target);op(0x21,ticks|(refresh<<8));jump(branch,v2_bit_tail);
        return;
    }
    /* Skip the whole edge when the condition is false. The shared
     * flag helper returns here only if another instruction fits. */
    uint8_t *skip=NULL;
    if(branch!=0xc3){
        byte(branch==0xca?0x20:0x28);skip=p;byte(0);
    }
    op(1,target);op(0x21,ticks|(refresh<<8));jump(0xcd,v2_bit_exit);
    if((target>>14)==source_page && (target&16383)<=16376 &&
       edit_pair(g_rdbase[source_page]+(target&16383)))follow=target;
    link_to(target);
    if(skip && !overflow)*skip=p-skip-1;
}

/* Every BIT preserves carry and kills the other flags. Leave F and
 * WZ unmaterialized through fall-through edges. Re-read guest RAM
 * on every execution, even if two tests use the same address. */
static bool bit_chain(const Plan *v,const uint8_t *s,uint16_t pc,const Z80 *c){
    uint16_t index=*s==0xfd?c->iy:c->ix;
    unsigned off=*s==0xfd?22:20;
    unsigned page=index>>14;
    const uint8_t *base=g_rdbase[page];
    if(!base || g_wrbase[page]!=base)return false;
    expect(off,index);expect(off+1,index>>8);
    mapped(page,base,false);
    /* A second taken JR can land on OR A / JP NZ / CALL / JR cc.
     * Only follow immutable code in complete, read-only banks.
     * The leaf must be a single indexed test returning via RET. */
    const uint8_t *leaf=NULL,*callsite=NULL;
    if(v->skip && page==2 && pc>=0x4000 && pc<0x7fc0 &&
       !g_wrbase[1] && !g_wrbase[0] && g_rdbase[0]){
        const uint8_t *second=s+6+v->skip;
        if(bit_pair(second)==6 && second[5]<=16){
            const uint8_t *q=second+6+second[5];
            if(q[0]==0xb7 && q[1]==0xc2 && q[4]==0xcd &&
               word(q+5)<0x3ffb && (q[7]&0xf7)==0x20){
                const uint8_t *f=g_rdbase[0]+word(q+5);
                uint16_t addr=index+(int8_t)f[2];
                if(f[0]==*s && f[1]==0xcb && (f[3]&0xc7)==0x46 &&
                   f[4]==0xc9 && (addr>>14)==page){
                    callsite=q;leaf=f;
                    mapped(0,g_rdbase[0],false);
                    jump(0xcd,jit_spcheck);jump(0xda,miss);
                }
            }
        }
    }
    /* Long mutable chains spend much of their slot guarding code.
     * Share one compact tail instead of dropping the translation. */
    if((g_wrbase[source_page] || (uintptr_t)s>=0xc00000) &&
       (leaf || v->len>13))source_page=COMPACT_TAIL;
    reserve(leaf?137:32*v->width+(v->gap?24:0));
    byte(0xe1);
    unsigned t=0,r=0;
    for(unsigned i=0;i<v->width;i++){
        if(v->gap && i+1==v->width){
            /* DE still holds WZ. OR clears carry for the next BIT. */
            jump(0x3a,base+(word(s+1)&16383));
            BYTES(0xb7,0xdd,0x77,4);
            op(1,(uint16_t)(pc+6+(int8_t)s[5]));
            op(0x21,(t+29)|((r+3)<<8));
            jump(s[4]==0x28?0xca:0xc2,v2_or_exit);
            BYTES(0xdd,0x36,5,0);
            pc+=6;s+=6;t+=24;r+=3;
        }
        uint16_t addr=index+(int8_t)s[2];
        if((addr>>14)!=page)return false;
        unsigned branch=s[4],cc=branch&8?0xca:0xc2;
        bool rel=branch<0x40,call=(branch&0xf7)==0xc4;
        unsigned n=rel?6:7;
        jump(0x3a,base+(addr&16383));BYTES(0xe6);byte(1<<((s[3]>>3)&7));
        op(0x11,addr);
        /* Leave a taken CALL at its opcode for the normal stack and
         * banking checks. No push or CALL charge on that side exit. */
        if(v->skip && !i){
            /* Branch taken stays in the block. Exit on fall-through. */
            bit_exit(pc+6,27,3,cc^8);
            pc+=6+v->skip;s+=6+v->skip;t=32;r=3;
            continue;
        }
        if(leaf && i==1){
            /* Skipping the CALL via JP NZ leaves OR flags and the
             * previous WZ. The call itself must leave a return word
             * even though the matched leaf consumes it immediately. */
            bit_exit(pc+6,59,6,cc^8);
            BYTES(0xdd,0x7e,4,0xb7);
            op(1,word(callsite+2));op(0x21,78|(8<<8));jump(0xc2,v2_or_exit);
            uint16_t ret=pc+(callsite-s)+7;
            op(0x11,ret);jump(0xcd,jit_pushpc);
            addr=index+(int8_t)leaf[2];
            BYTES(0xdd,0x36,5,0);
            jump(0x3a,base+(addr&16383));byte(0xe6);byte(1<<((leaf[3]>>3)&7));
            op(0x11,addr);
            bit_exit(ret+2+(int8_t)callsite[8],137,13,callsite[7]==0x28?0xca:0xc2);
            bit_exit(ret+2,132,13,0xc3);
            return true;
        }
        if(call)bit_exit(pc+4,t+20,r+2,cc);
        else if(rel)bit_exit(pc+6+(int8_t)s[5],t+32,r+3,cc);
        else bit_exit(word(s+5),t+30,r+3,cc);
        t+=rel?27:30;r+=3;
        pc+=n;s+=n;
    }
    bit_exit(pc,t,r,0xc3);
    return true;
}

/* The caller reserves the RET too. Keep normal stack mapping and
 * word-wrap behavior by entering the RET body directly. */
static void tail_ret(unsigned m1,unsigned ticks){
    BYTES(0xdd,0x7e,27,0xc6);byte(m1);BYTES(0xdd,0x77,27);
    op(0x11,ticks);BYTES(0xfd,0x19);jump(0xc3,v2_ret);
}

static bool translate(const Plan *v,const uint8_t *s,uint16_t pc,const Z80 *c,unsigned room){
    switch(v->kind){
    case INDEX_PAIR:{
        unsigned page=c->iy>>14;
        const uint8_t *base=g_wrbase[page];
        /* Exclude code aliases. The first store must never rewrite
         * the second opcode, even with two bank windows on one page. */
        if(!base || base!=g_rdbase[page] || base==g_rdbase[source_page])return false;
        mapped(page,base,true);expect(22,c->iy);expect(23,c->iy>>8);
        reserve(46);byte(0xe1);
        uint16_t addr;
        for(unsigned k=0;k<8;k+=4){
            addr=c->iy+(int8_t)s[k+2];
            if((addr>>14)!=page)return false;
            jump(0x21,base+(addr&16383));byte(0xcb);byte(s[k+3]);
        }
        BYTES(0xdd,0x36,24);byte(addr);BYTES(0xdd,0x36,25);byte(addr>>8);
        retire(pc+8,4,46);return true;
    }
    case BIT_CHAIN:return bit_chain(v,s,pc,c);
    case ALU_RUN:
        /* No memory references or exits until all guest ALU operations
         * have executed. Preserve only the final X/Y from A. */
        reserve(4*v->len);byte(0xe1);
        seq(jit_enter,21);seq(s,v->len);
        jump(0xcd,jit_leave+18);
        retire(pc+v->len,v->len,4*v->len);return true;
    case STRIDE:
        /* Existing mapped kernel handles both full and partial budgets. */
        BYTES(0xe1,0x3e);byte(s[1]);jump(0xc3,jit_stride);return true;
    case CLEAR_BIT:{
        /* LD A,(HL) / LD (HL),n / RES or SET bit,(IY+d).
         * The caller can sample slightly ahead of the code, so specialize
         * IY but compute the current HL and verify its bank on every hit. */
        uint16_t addr=c->iy+(int8_t)s[5];
        if((addr>>14)!=2)return false;
        reserve(40);mapped(2,g_wrbase[2],true);
        expect(22,c->iy);expect(23,c->iy>>8);
        BYTES(0xdd,0x7e,10,0xe6,0xc0,0xfe,0x80);jump(0xc2,miss);
        byte(0xe1);op(0x11,0);BYTES(0xdd,0x56,10,0xdd,0x5e,11);
        op(0x21,(uintptr_t)g_wrbase[2]-0x8000);
        BYTES(0x19,0x7e,0xdd,0x77,4,0x36);byte(s[2]);
        jump(0x21,g_wrbase[2]+(addr&16383));byte(0xcb);byte(s[6]);
        BYTES(0xdd,0x36,24);byte(addr);BYTES(0xdd,0x36,25);byte(addr>>8);
        retire(pc+7,4,40);return true;
    }
    case READ_CLEAR:{
        unsigned latch=word(s+1);
        uint16_t addr=c->iy+(int8_t)s[9];
        const uint8_t *base=g_rdbase[2];
        if((addr>>14)!=2 || !base || g_wrbase[2]!=base)return false;
        mapped(2,base,true);expect(22,c->iy);expect(23,c->iy>>8);
        reserve(68);byte(0xe1);
        jump(0x21,base+(latch&16383));
        BYTES(0x7e,0xdd,0x77,4,0x36);byte(s[6]);
        BYTES(0xdd,0x36,10);byte(latch>>8);BYTES(0xdd,0x36,11);byte(latch);
        jump(0x21,base+(addr&16383));byte(0xcb);byte(s[10]);
        BYTES(0xdd,0x36,24);byte(addr);BYTES(0xdd,0x36,25);byte(addr>>8);
        jump(0x21,s+11);op(1,pc+12);jump(0xc3,v2_finish);return true;
    }
    case SHIFT_STACK:{
        /* Leave IY negative even after the longest path. Both exits
         * skip the dispatcher for the inner loop and the final DJNZ. */
        reserve(s[1]?63+25*s[1]:69);byte(0xe1);
        op(1,pc+18);op(0x21,(uint16_t)(pc+18+(int8_t)s[17]));
        byte(0x3e);byte(s[1]);jump(0xcd,v2_shift);
        /* Z from the outer DJNZ selects the actual continuation. */
        byte(0x20);uint8_t *taken_shift=p;byte(0);
        link_to(pc+18);
        if(overflow)return false;
        *taken_shift=p-taken_shift-1;
        link_to(pc+18+(int8_t)s[17]);return true;
    }
    case SCAN_WORD:{
        if(!g_rdbase[2])return false;
        /* If JR loops through LD A,(HL) and a tiny DEC HL leaf,
         * inline the CALL, preserving its exact stack residue. */
        unsigned n=0;
        if((pc>>14)==1 && !g_wrbase[1] && !g_wrbase[0] && g_rdbase[0] &&
           g_wrbase[3] && g_rdbase[3]==g_wrbase[3] && s[14]==0xe9 &&
           s[-8]==0x7e && s[-7]==0xcd && s[-4]==0xe6 &&
           word(s-2)==0x52ed && word(s-6)<0x3ff0){
            const uint8_t *leaf=g_rdbase[0]+word(s-6);
            while(n<12 && leaf[n]==0x2b)n++;
            if(leaf[n]!=0xc9)n=0;
        }
        if(!n && s[14]==0xe9)return false; /* keep the fixed inline leaf */
        mapped(2,g_rdbase[2],false);
        if(n){
            mapped(0,g_rdbase[0],false);mapped(3,g_wrbase[3],true);
            BYTES(0xdd,0x7e,3,0xfe,0xc1);jump(0xda,miss);
        }
        unsigned ticks=n?137+6*n:81;
        reserve(ticks);byte(0xe1);
        uint8_t *head=p;
        BYTES(0xdd,0xcb,5,0x46);jump(0xc2,v2_carry);
        jump(0x3a,g_rdbase[2]+(word(s+3)&16383));
        jump(0xcd,v2_compare);
        byte(0xca);uint8_t *match=p;literal(0);
        byte(0x3e);byte(s[9]);
        if(n){
            op(1,pc-4);jump(0xcd,v2_loop);
            BYTES(0xe6);byte(s[-3]);BYTES(0xdd,0x77,4);
            op(0x11,-n);BYTES(0x40,0x19,0xdd,0x56,8,0xdd,0x5e,9,0xb7);
            jump(0xcd,jit_short_de);
            /* The only store was to the guarded high stack. The
             * immutable source and mappings remain valid. Re-enter
             * after the guards only if a whole lap still fits. */
            op(1,pc);
            BYTES(0xd9,0x3e);byte(16+n);BYTES(0x82,0x57,0x0e);byte(ticks);
            BYTES(0xfd,0x09,0xd9);
            jump(0xda,jit_done);
            seq(jit_lea,3);op(0x11,ticks-1);byte(0x19);
            jump(0xd2,head);jump(0xc3,jit_next);
        }else{
            jump(0xcd,v2_step);
            retire(pc+15+(int8_t)s[14],10,81);
        }
        if(overflow)return false;
        memcpy(match,&p,3);
        retire(pc+8+(int8_t)s[7],5,48);
        return true;
    }
    case LDI_RUN:{
        unsigned n=v->width;
        if(!g_rdbase[2] || g_wrbase[2]!=g_rdbase[2])return false;
        mapped(2,g_wrbase[2],true);
        reserve(16*n+(v->len&1?10:0));
        /* Both endpoints stay in one direct page. Exclude stores
         * near the instruction stream even for bank aliases. */
        BYTES(0xdd,0x7e,10,0xd6,0x80,0xfe,0x3f);jump(0xd2,miss);
        BYTES(0xdd,0x7e,8,0xd6,0x80,0xfe,0x3f);jump(0xd2,miss);
        if(pc>=0x4000){
            BYTES(0xd6);byte((pc>>8)-1);BYTES(0xe6,0x3f,0xfe,3);jump(0xda,miss);
        }
        byte(0xe1);op(1,n);jump(0xcd,v2_ldi);
        if(v->len&1)tail_ret(2*n,16*n);
        else retire(pc+2*n,2*n,16*n);
        return true;
    }
    case COUNTER:{
        /* LD HL,(nn) / INC or DEC HL / LD (nn),HL. A 24-bit
         * load needs one spare readable byte. Store exactly two. */
        uint16_t addr=word(s+1);
        const uint8_t *base=g_rdbase[2];
        if(!base || base!=g_wrbase[2] || addr<0x8000 || addr>0xbffd ||
           (pc>=0x4000 && ((addr-pc+1)&16383)<=v->len))return false;
        const uint8_t *ptr=base+(addr&16383);
        mapped(2,base,true);
        reserve(v->len==8?48:v->len==23?106:81);byte(0xe1);
        byte(0xed);jump(0x5b,ptr);
        BYTES(0x40);byte(s[3]==0x23?0x13:0x1b);
        jump(0x21,ptr);BYTES(0x73,0x23,0x72);
        if(v->len==8){
            BYTES(0xdd,0x72,10,0xdd,0x73,11);
            tail_ret(3,38);return true;
        }
        BYTES(0xdd,0x7e,4,0xb7);
        op(0x21,word(s+9));jump(0xcd,jit_short_de);
        BYTES(0xdd,0xcb,5,0x46);
        if(v->len==23){
            /* Untaken JP reloads the just-written count, copies it
             * to DE and enters ADD HL,HL. All operands are guarded. */
            byte(s[14]==0xda?0xc2:0xca);uint8_t *taken=p;literal(0);
            op(1,pc+23);jump(0x21,s+22);jump(0xc3,v2_scale);
            if(overflow)return false;
            memcpy(taken,&p,3);
            retire(word(s+15),9,81);return true;
        }
        conditional(s[14]==0xda?0xc2:0xca,word(s+15),pc+17,9,81,81);return true;
    }
    case SUB_JP:
        /* EX DE,HL / LD HL,nn / OR A / SBC HL,DE / JP C or NC,nn.
         * The fixed short subtract helper reconstructs the word flags. */
        reserve(43);byte(0xe1);
        BYTES(0xdd,0x56,10,0xdd,0x5e,11,0xdd,0x7e,4,0xb7);
        op(0x21,word(s+2));jump(0xcd,jit_short_de);
        BYTES(0xdd,0xcb,5,0x46);
        conditional(s[7]==0xda?0xc2:0xca,word(s+8),pc+10,6,43,43);return true;
    case DEC_SWAP:
        /* DEC DE / EX DE,HL / DEC (HL) / JP P,nn. */
        reserve(31);mapped(2,g_rdbase[2],true);
        BYTES(0xdd,0x7e,8,0xd6,0x81,0xfe,0x3f);jump(0xd2,miss);
        byte(0xe1);op(0x11,0);
        BYTES(0xdd,0x56,8,0xdd,0x5e,9,0x1b,
              0xdd,0x66,10,0xdd,0x6e,11,0xdd,0x72,10,0xdd,0x73,11,
              0xdd,0x74,8,0xdd,0x75,9);
        op(0x21,(uintptr_t)g_wrbase[2]-0x8000);
        /* DEC keeps C. Recover the undocumented bits from the result. */
        BYTES(0x19,0xdd,0x7e,5,0x1f,0x35,0x7e,0xf5,0xd1,0xab,0xe6,0x28,0xab,0xdd,0x77,5);
        conditional(0xf2,word(s+4),pc+6,4,31,31);return true;
    default:return counted(v,s,pc,c,room);
    }
}

/* Share the prefix across straight, branching and modifying blocks.
 * Both PC comparisons must reach the next live gate on a miss, even
 * when two entry addresses share their low byte. */
static void link_fd(void){
    uint8_t *head=fd_old;
    for(int i=2;i>=0;--i)if(fd_valid&(1u<<i)){
        uint8_t *next=head+1;
        head=v2_pool[SLOTS+i];
        memcpy(head+5,&next,3);
        memcpy(head+12,&next,3);
    }
    jit_ops[0xfd]=head;
}

static void publish(const Plan *v,const uint8_t *s,uint16_t pc,const Z80 *c,unsigned room){
    unsigned i=0;
    unsigned way=v->kind==INDEX_PAIR?2:v->skip?1:0;
    if(*s==0xfd){
        if(!fd_old)fd_old=jit_ops[0xfd];
        i=SLOTS+way;
        fd_valid&=~(1u<<way);link_fd();
        original=fd_old+1;
    }else{
        for(;i<used;i++)if(slots[i].op==*s)break;
        if(i==SLOTS)i=hand;
        if(i<used)route(slots[i].op,slots[i].original);
        original=(*s==0xed && ed_old?v2_normal:jit_ops[*s])+1;
    }
    uint8_t *base=v2_pool[i];
    p=base;limit=miss=base+SIZE-5;overflow=false;
    if(((uintptr_t)base>>16)!=((uintptr_t)(base+SIZE-1)>>16))return;
    miss[0]=0xe1;miss[1]=0xc3;memcpy(miss+2,&original,3);
    BYTES(0xd9,0x79,0xfe);byte(pc+1);jump(0xc2,original);
    BYTES(0x78,0xfe);byte((pc+1)>>8);jump(0xc2,original);
    byte(0xe5);
    if(pc>=0x4000 || v->kind==READ_CLEAR || v->kind==BIT_CHAIN || v->kind==LDI_RUN || v->kind==COUNTER){
        jump(0x11,s);BYTES(0xb7,0xed,0x52);jump(0xc2,miss);
    }
    /* The mapped fetch guard above identifies a read-only CE archive
     * address. CSE programming redirects to RAM and resets the JIT
     * on unlock. RAM overlays and writable code still need all bytes. */
    if(g_wrbase[pc>>14] || (v->kind==BIT_CHAIN?(uintptr_t)s>=0xc00000:model==MCSE)){
        /* Check every mutable byte on entry, including branch operands.
         * Overlap the last compare to stay within the guest block. */
        for(unsigned j=0;j<v->len;j+=3){
            unsigned k=j+3>v->len?v->len-3:j;
            unsigned value;memcpy(&value,s+k,3);
            guard((uintptr_t)(s+k),value);
        }
    }
    source_page=pc>>14;
    if(!translate(v,s,pc,c,room) || overflow)return;
    if(*s==0xfd){fd_valid|=1u<<way;link_fd();return;}
    Slot *slot=&slots[i];
    slot->op=*s;slot->original=original-1;
    if(i==used)used++;
    hand=(i+1)%SLOTS;
    route(*s,base);
}

/* A sampled CALL can share a low-page leaf across all its callers.
 * The fixed assembly checks SP, write mapping and the remaining time
 * before entering. Flash unlock and model changes flush these gates. */
static void learn_low(uint16_t address){
    if(address<16 || address>0x3fe0 || !g_rdbase[0] || g_wrbase[0])return;
    const uint8_t *t=g_rdbase[0]+address;
    if((*t&0xdf)==0xdd && t[1]==0xcb && (t[3]&0xc7)==0x46 && t[4]==0xc9){
        jit_bit_index[2]=*t==0xdd?20:22;
        jit_bit_offset[1]=t[2];jit_bit_mask[1]=1<<((t[3]>>3)&7);
        jit_bit_hi[1]=address>>8;jit_bit_tag[1]=address;
    }else if((*t&0xc7)==3 && *t<0x30){
        unsigned n=1;
        while(n<16 && t[n]==*t)n++;
        if(n<3 || t[n]!=0xc9)return;
        jit_leaf_hi=address>>8;jit_leaf_kind=(*t>>4)+1;
        jit_leaf_cost=27+6*n;jit_leaf_r=n+2;
        jit_leaf_delta=(*t&8)?-(int)n:(int)n;
        jit_target[1]=address;
    }
}

void jit_sample(const Z80 *c,int slice){
    if(slice<=0 || (model==MCSE && g_flash_unlocked))return;
    install_kernels();
    if(phase++&3)return;
    uint16_t pc=c->pc;
    unsigned page=pc>>14,off=pc&16383;
    const uint8_t *base=g_rdbase[page];
    if(!base || off<16 || off>16384-20 || (page>=2 && g_wrbase[page]!=base))return;
    const uint8_t *s=base+off;
    if(*s==0xcd){learn_low(word(s+1));return;}
    if(page==0 && *s==0xfd && s[1]==0xcb && s[4]==0xc9){learn_low(pc);return;}
    if(page==0 && (*s==0x2b || *s==0x23)){
        while(off>16 && c->pc-pc<15 && s[-1]==*s){s--;pc--;off--;}
        learn_low(pc);return;
    }
    unsigned back=0;
    if(page>=2 && (*s==0x1f || *s==0xd1 || *s==0x7b || *s==0x47 ||
                   *s==0x28 || *s==0x59 || *s==0xc1 || *s==0x4b)){
        unsigned k=*s==0x1f?6:*s==0xd1?12:*s==0x7b?11:*s==0x47?2:
                   *s==0x28?3:*s==0x59?13:*s==0xc1?14:15;
        if(s[-(int)k]==0xe6 && s[2-(int)k]==0x47)back=k;
    }else if((*s&0xdf)==0xdd && s[1]==0xcb){
        /* A sample may land in any pair. Recover the earliest adjacent
         * pair without reading before this physical page. */
        const uint8_t *start=s;
        for(unsigned i=1;i<4 && start-base>=7;i++){
            if(start[-6]==*s && bit_pair(start-6)==6)start-=6;
            else if(start[-7]==*s && bit_pair(start-7)==7)start-=7;
            else break;
        }
        if(start!=s || bit_pair(s))back=s-start;
        else if(*s==0xfd && s[-3]==0x7e)back=3;
        else return;
    }else if(*s==0x87){
        while(back<10 && s[-(int)back-1]==0x87)back++;
    }else if(*s==0x10){
        int n=-2-(int8_t)s[1];
        if(n<1 || n>12)return;
        back=n;
    }else if(page==3 && (*s==0xae || *s==0xb6 || *s==0x77 || *s==0x19)){
        unsigned delta=*s==0x19?3:*s==0x77?2:1;
        if(s[-(int)delta]==0x79)back=delta;
    }else if(*s==0x36 && s[-1]==0x7e)back=1;
    else if(*s==0xfd && s[-3]==0x7e)back=3;
    else if(*s==0xfb && s[-7]==0x7e)back=7;
    else if(*s==0x21 && s[4]==0x7e && s[3]==0xf3 && (page || model!=MCSE)){pc+=4;s+=4;}
    else if(*s==0x21 && s[-1]==0xeb)back=1;
    else if(*s==0xb7 && s[-4]==0xeb)back=4;
    else if(*s==0xed && s[-5]==0xeb)back=5;
    else if((*s==0xda || *s==0xd2) && s[-7]==0xeb)back=7;
    else if(*s==0xeb && s[-1]==0x1b && s[1]==0x35)back=1;
    else if(*s==0x35 && s[-2]==0x1b)back=2;
    else if(*s==0xf2 && s[-3]==0x1b)back=3;
    if(*s==0xed && s[1]==0xa0 && page==0){
        /* Multiple entry points share a trailing RET. Favor the
         * longest suffix that fits a single bounded translation. */
        unsigned n=0;
        while(n<16 && off+2*n+1<16384 && word(s+2*n)==0xa0ed)n++;
        if(n<16 && off+2*n<16384 && s[2*n]==0xc9){
            while(n<9 && off>=2 && word(s-2)==0xa0ed){off-=2;s-=2;pc-=2;n++;}
            if(n>9){s+=2*(n-9);pc+=2*(n-9);}
        }
        back=0;
    }else if(!page && model==MCSE && (*s==0xf3 || *s==0x21 || *s==0x7e || *s==0xfb)){
        unsigned delta=*s==0xf3?3:*s==0x21?0:*s==0x7e?4:11;
        const uint8_t *head=s-delta;
        if(head[0]==0x21 && head[3]==0xf3 && head[4]==0x7e && head[5]==0x36 &&
           head[7]==0xfd && head[11]==0xfb && head[12]==0xc9)back=delta;
    }else if(*s==0x19 && s[-1]==0xd8)back=1;
    else if(*s==0x3a && s[-2]==0xd8 && s[-1]==0x19)back=2;
    else if((*s==0x23 || *s==0x2b) && s[-3]==0x2a && s[1]==0x22)back=3;
    else if(*s==0x22 && s[-4]==0x2a && (s[-1]==0x23 || s[-1]==0x2b))back=4;
    else if(back<=7 && s[-(int)back]==0xeb && s[-(int)back-7]==0x2a &&
            s[-(int)back-3]==0x22 && (s[-(int)back-4]==0x23 || s[-(int)back-4]==0x2b))back+=7;
    pc-=back;s-=back;
    unsigned h=(pc^(pc>>8))&63;
    if(score[h] && last[h]==s && ++score[h])return;
    Plan v={0};
    if((*s&0xdf)==0xdd){
        if(!bit_plan(&v,s,16384-(pc&16383),c))return;
    }else if(!decode(&v,s,page))return;
    if(v.kind==COUNTER && v.len==17 && (pc&16383)<=16384-26 &&
       s[17]==0x2a && word(s+18)==word(s+1) && s[20]==0x54 &&
       s[21]==0x5d && s[22]==0x29)v.len=23;
    last[h]=s;score[h]=1;
    follow=0;
    publish(&v,s,pc,c,slice);
    if(follow){
        Plan successor={.kind=INDEX_PAIR,.len=8};
        publish(&successor,g_rdbase[page]+(follow&16383),follow,c,slice);
    }
}
#endif
