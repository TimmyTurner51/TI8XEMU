/* Native block linker. Only fixed eZ80 fragments and typed constants
 * enter the cache. Guest jump targets always stay guest addresses. */
#include "mem.h"
#include "jit_layout.h"
#include <stdint.h>
#include <string.h>

#if JIT && JIT_V2
/* Alternative backend in jit_v2.c. */
#elif JIT
typedef struct {
    uint16_t offset;
    uint8_t bytes, width:3, cycles:5;
} Part;
_Static_assert(sizeof(Part)==4,"relative eZ80 descriptor layout");
extern const uint8_t fast_dispatch[];
extern const Part jit_parts[261];
extern uint8_t *jit_ops[256];
extern uint8_t jit_next[],jit_done[],jit_lea[];
enum { SLOTS=JIT_SLOTS, BYTES=160, CHILD=128 };
#if CHAIN
/* Continuations and their parents are always invalidated together.
 * No persistent pointer can refer to a slot owned by a different PC. */
uint8_t jit_chain[SLOTS][CHILD];
/* Low word is the guest PC. Bit 16 records the observed direction.
 * Sample only between dispatches. A remap can drop this hint. */
#if RAMJIT
_Static_assert(JIT_MISS<=127, "RAM miss must fit a relative branch");
static uint8_t guards[SLOTS][JIT_PARENT_BYTES], successor[SLOTS][JIT_CHILD_BYTES];
#endif
static unsigned pending;
static unsigned prediction;
uint8_t jit_join[SLOTS],jit_more[SLOTS];
#endif
uint8_t jit_pool[SLOTS][BYTES];
static uint8_t *prior[SLOTS];
static uint8_t first[SLOTS];
static unsigned recent[SLOTS];
/* The directory is indexed by the guest instruction address. Each bucket
 * owns at most one slot. A collision only evicts after successful decode.
 * Emit the occupied PCs for each opcode as a list of native compares so
 * ordinary opcodes never have to pay for a directory lookup. */
enum { BUCKETS=128 };
static const uint8_t *seen[BUCKETS];
static uint8_t score[BUCKETS],owner[BUCKETS],key[SLOTS];
static uint8_t dirty,last_key[128],sample_phase;
static unsigned bucket(uint16_t pc){
    return (pc^(pc>>8))&(BUCKETS-1);
}
uint8_t jit_count, jit_index;
uint8_t jit_length[SLOTS];
uint32_t jit_builds;
/* One target cache for short address-adjustment subroutines in the
 * fixed low page. Any caller may share a published translation. */
extern uint8_t jit_stride[],jit_drop[];
extern uint8_t jit_target[],jit_bit_tag[],jit_bit_hi[],jit_bit_offset[],jit_bit_mask[],jit_bit_index[];
static uint16_t last_bit;
/* A CALL target belongs to all callers of this leaf. The low page is
 * immutable until reset. Its compiled address is always a guest PC. */
static void learn_bit(const uint8_t *page,uint16_t pc){
    if(pc>=0x3ffc || !page)return;
    const uint8_t *s=page+pc;
    if((s[0]&0xdf)!=0xdd || s[1]!=0xcb || (s[3]&0xc7)!=0x46 || s[4]!=0xc9)return;
    if(last_bit!=pc){last_bit=pc;return;}
    jit_bit_index[2]=s[0]==0xdd?20:22;
    jit_bit_offset[1]=s[2];
    jit_bit_mask[1]=1<<((s[3]>>3)&7);
    jit_bit_hi[1]=pc>>8;
    jit_bit_tag[1]=pc;
}
uint8_t jit_leaf_kind,jit_leaf_hi,jit_leaf_r;
unsigned jit_leaf_cost;
int jit_leaf_delta;
static uint16_t last_leaf;
static void scan_leaf(const uint8_t *page,uint16_t pc,bool exact){
    const uint8_t op=page[pc];
    unsigned start=pc,end=pc;
    /* A CALL can target a suffix of a longer INC/DEC ladder. Keep
     * that entry point when it is known rather than rounding it down. */
    if(!exact)while(pc-start<16 && page[start-1]==op)start--;
    while(end-start<16 && page[end]==op)end++;
    if(end-start<3 || page[end]!=0xc9)return;
    if(!exact && last_leaf!=start){last_leaf=start;return;}
    const int count=end-start;
    jit_leaf_hi=start>>8;
    jit_leaf_kind=(op>>4)+1;
    jit_leaf_r=count+2;
    jit_leaf_delta=op&8?-count:count;
    jit_leaf_cost=count*6+27;
    jit_target[1]=start;
}

static __attribute__((noinline)) uint8_t *emit24(uint8_t *p,uint8_t op,uintptr_t x){
    *p++=op;
    memcpy(p,&x,3);
    return p+3;
}
static __attribute__((noinline)) uint8_t *jp(uint8_t *p,const void *t){return emit24(p,0xc3,(uintptr_t)t);}
static __attribute__((noinline)) uint8_t *ecall(uint8_t *p,const void *t){return emit24(p,0xcd,(uintptr_t)t);}
static __attribute__((noinline)) uint8_t *ld_de(uint8_t *p,uintptr_t x){return emit24(p,0x11,x);}
static __attribute__((noinline)) uint8_t *ld_bc(uint8_t *p,uintptr_t x){return emit24(p,0x01,x);}
static inline uint8_t *put24(uint8_t *p,uintptr_t x){
    memcpy(p,&x,3);
    return p+3;
}
static __attribute__((noinline)) uint8_t *copy(uint8_t *p,const void *s,unsigned n){
    memcpy(p,s,n);return p+n;
}
static inline uint8_t *branch(uint8_t *p,uint8_t op,const void *target){
    return emit24(p,op,(uintptr_t)target);
}
/* Share the encoder for refresh and T-state accounting. The emitted
 * bytes stay inline at both normal and guarded-return exits. */
static __attribute__((noinline)) uint8_t *retire(uint8_t *p,unsigned refresh,unsigned ticks){
    static const uint8_t ep[]={0xd9,0x7a,0xc6,0,0x57,0x0e,0,0xfd,0x09,0xd9};
    p=copy(p,ep,10);p[-7]=refresh;p[-4]=ticks;
    return p;
}
static __attribute__((noinline)) uint8_t *emit_bit(uint8_t *p,int ctl){
    static const uint8_t bits[]={6,0,2,7};
    *p++=0xdd;*p++=0xcb;*p++=5;
    *p++=0x46+8*bits[((ctl<4?ctl:ctl-4)>>1)&3];
    return p;
}
static __attribute__((noinline)) uint8_t *emit_cost(uint8_t *p,unsigned ticks){
    *p++=0xdd;*p++=0x34;*p++=27;
    p=ld_de(p,ticks);
    *p++=0xfd;*p++=0x19;
    return branch(p,0xda,jit_done);
}
static __attribute__((noinline)) uint8_t *emit_refund(uint8_t *p,int delta,uint16_t pc){
    p=ld_bc(p,(uintptr_t)delta);
    *p++=0xfd;*p++=0x09;
    p=ld_bc(p,0);
    return emit24(p,0x21,pc);
}
void jit_reset(void){
    while(jit_count){
        unsigned i=--jit_count;
        if(jit_ops[first[i]]==jit_pool[i])jit_ops[first[i]]=prior[i];
    }
    memset(owner,0,sizeof owner);
    memset(last_key,255,sizeof last_key);
    dirty=sample_phase=0;
#if CHAIN
    pending=prediction=0;
#endif
    jit_target[1]=0;
    last_bit=0xffff;jit_bit_tag[1]=0;jit_bit_hi[1]=0xff;
    jit_leaf_kind=0;last_leaf=0;jit_index=0;
    memset(score,0,sizeof score);
    memset(seen,0,sizeof seen);
}
/* The two PC tests in every slot have identical miss successors.
 * A hop enters the next compare AFTER its EXX. The real mapped
 * pointer and consumed PC are still live in HL and BC. */
static void redirect(uint8_t *base,uint8_t *dest){
    put24(base+5,(uintptr_t)dest);
    put24(base+12,(uintptr_t)dest);
}
static void detach(unsigned slot){
    if(key[slot]==255)return;
    uint8_t op=first[slot],*base=jit_pool[slot],*dest;
    memcpy(&dest,base+5,3);
    if(jit_ops[op]==base)jit_ops[op]=dest-1;
    else{
        for(unsigned i=0;i<jit_count;i++){
            if(key[i]==255 || first[i]!=op)continue;
            uint8_t *target;
            memcpy(&target,jit_pool[i]+5,3);
            if(target==base+1){redirect(jit_pool[i],dest);break;}
        }
    }
    owner[key[slot]]=score[key[slot]]=0;
    key[slot]=255;
    jit_length[slot]=0;
    recent[slot]=0;
}
#if CHAIN && RAMJIT
/* Validate RAM directly on entry, including writes through aliases,
 * block copies, the stack and devices. ADL loads and SBC compare all 24
 * bits. An overlapping final load covers a partial group without reading
 * past the block. One- and two-byte children use exact byte comparisons.
 * Parent mapping and child budget checks both enter with carry clear.
 * Equal SBC results leave it clear for the next group. At most six
 * 12-byte comparisons precede the local miss exit. See jit_layout.h. */
static __attribute__((noinline,minsize)) uint8_t *check_code(uint8_t *p,const uint8_t *src,
                                                    unsigned size,uint8_t *miss){
    if(size<3){
        for(unsigned j=0;j<size;j++){
            p=branch(p,0x3a,src+j);
            *p++=0xfe;*p++=src[j];
            p=branch(p,0xc2,miss);
        }
    }else{
        for(unsigned i=0;i<size;i+=3){
            const uint8_t *at=src+(i+3>size?size-3:i);
            p=branch(p,0x2a,at);
            *p++=0x11;p=copy(p,at,3);
            *p++=0xed;*p++=0x52;
            *p++=0x20;*p=(uint8_t)(miss-p-1);p++;
        }
    }
    return p;
}
/* Dispatch already checked the initial opcode and physical fetch pointer.
 * A miss restores HL for the original handler before any guest changes. */
static __attribute__((noinline)) void ram_check(unsigned slot,const uint8_t *src,unsigned size,
                      uint8_t *next,uint8_t *old){
    uint8_t *p=guards[slot],*miss=p+JIT_MISS;
    *p++=0xe5;
    /* For three bytes, including the opcode lets one ADL check
     * replace two individual byte comparisons. */
    unsigned skip=size!=3;
    p=check_code(p,src+skip,size-skip,miss);
    *p++=0xe1;jp(p,next);
    p=miss;
    *p++=0xaf;p=branch(p,0x32,&jit_length[slot]);
    *p++=0x3c;p=branch(p,0x32,&dirty);
    p=branch(p,0x21,&jit_ops[*src]);
    p=ld_de(p,(uintptr_t)jit_pool[slot]);
    p=ecall(p,jit_drop);
    *p++=0xe1;jp(p,old+1);
}
static bool stride_loop(const uint8_t *s){
    return s[0]==0x79 && (s[1]==0xae || s[1]==0xb6) &&
           s[2]==0x77 && s[3]==0x19 && s[4]==0x10 && s[5]==0xfa;
}
/* Include stack stores and read-modify-write operations on (HL). */
static bool writes(uint8_t v){
    return v==2 || v==0x12 || v==0x22 || v==0x32 ||
           v==0x34 || v==0x35 || v==0x36 ||
           (v&0xf8)==0x70 || (v&0xcf)==0xc5;
}
#endif
static const Part *part(const uint8_t *s){
    /* One-based indices follow the five ED templates in descriptors().
     * A zero entry leaves the prefix on the ordinary dispatch path. */
    static const uint8_t ed[256]={
        [0x42]=1,[0x52]=2,[0x4b]=3,[0x5b]=4,[0x7b]=5
    };
    if(*s==0xed && ed[s[1]])return &jit_parts[255+ed[s[1]]];
    return &jit_parts[*s];
}
/* Resident expressions. Only approved ALU / register operations and typed
 * constants execute. The four Z80 self-loads 40/49/52/5B are prefixes
 * on an eZ80, so translate them to NOP. Do not pass SP or memory
 * references through to the CE. A final ALU operation defines X/Y
 * from A. Without one, require the entire span to preserve flags. */
extern uint8_t jit_short_de[],jit_sbc_bc[],jit_sbc_de[],jit_enter[],jit_leave[],jit_mapped[],jit_put[],jit_spcheck[],jit_pushpc[];
extern uint8_t g_flash_unlocked,jit_charge[],jit_rejoin[];
#include "resident.h"
/* Flag liveness is local to one expression. A test or register shift
 * may execute when its flags are overwritten by a later ALU operation.
 * Never accept a carry input before an instruction that defines it. */
static unsigned resident(const uint8_t *s,unsigned limit,unsigned *span,
                         unsigned *ticks,bool *flags,unsigned *refresh,bool ram,bool *stored){
    unsigned n=0,len=0,t=0,m1=0,extra=0;
    bool modified=false,carry=false;
    *flags=false;
    while(len<limit){
        uint8_t v=s[len],kind=resident_kind[v];
        unsigned bytes=1,cost=4;
        bool result=false;
        /* Keep the existing whole-loop accelerator for LD A,(HL) /
         * LD (HL),A. Splitting it here costs most of the boot time. */
        if(v==0x7e && s[len+1]==0x77)break;
        if(kind==RJ_PREFIX){
            if(len+1>=limit || (s[len+1]&7)==6)break;
            kind=resident_kind[256+(s[len+1]>>3)];
            bytes=2;cost=8;m1++;
        }
        /* A mapped load is CALL plus indexed operation, seven bytes.
         * Limit expansion even in the longest loop (49+8+21+18+61).
         * A plain register-only expression can still use all 20 bytes. */
        bool store=kind==RJ_STORE;
        if(store){
            /* An inlined callee must never overwrite its return word,
             * even through a second mapping of the stack page. */
            if(!stored)break;
            extra+=6;cost=7;kind=RJ_KEEP;
            if(v==0x36){bytes=2;cost=10;}
        }else if(kind>=RJ_READ){
            if(len+extra+7>18)break;
            extra+=6;cost=7;
            kind=kind==RJ_READ?RJ_KEEP:kind==RJ_MEMALU?RJ_ALU:RJ_CARRY;
        }
        if(kind==RJ_STOP || (!carry && (kind==RJ_THROUGH || kind==RJ_CARRY || kind==RJ_ADC)))break;
        if(kind==RJ_INC || kind==RJ_TEST)modified=true;
        if(kind==RJ_ROT || kind==RJ_THROUGH)modified=carry=true;
        if(kind==RJ_IMM || kind==RJ_CONST || kind==RJ_ADC){bytes=2;cost=7;}
        if(kind==RJ_WORD){bytes=3;cost=10;extra++;}
        if(kind==RJ_PAIR)cost=6;
        if(kind>=RJ_ALU && kind<=RJ_ADC)result=modified=carry=true;
        if(len+bytes>limit || (extra>=6 && len+bytes+extra>18))break;
        len+=bytes;t+=cost;n++;m1++;
        /* Stores preserve AF. A RAM write is always the last instruction,
         * including when HL aliases the code through another bank. */
        if((store || kind==RJ_PAIR || kind==RJ_WORD ||
           (v!=0xcb && (kind==RJ_KEEP || kind==RJ_IMM) &&
            (v==0xeb || (v&0x38)!=0x38))) && *span+bytes==len)result=*flags;
        if(result || !modified){
            *span=len;*ticks=t;*flags=result;*refresh=m1;
        }
        if(store && ram){*stored=true;break;}
    }
    return len==*span?n:0;
}
static uint8_t *emit_expr(uint8_t *p,const uint8_t *src,unsigned width){
    /* ADL pair immediates take a third zero byte. Pair increments
     * operate on the low 16 bits modulo 65536, and never escape
     * as addresses. The next PC is always reloaded by the tail. */
    for(unsigned i=0;i<width;){
        uint8_t v=src[i++];
        if(resident_kind[v]==RJ_STORE){
            *p++=0xdd;*p++=v;*p++=4;
            if(v==0x36)*p++=src[i++];
            p=ecall(p,jit_put);
            continue;
        }
        if(resident_kind[v]>=RJ_READ){
            p=ecall(p,jit_mapped);
            *p++=0xdd;*p++=v;*p++=4;
            continue;
        }
        if(v==0xcb){*p++=v;*p++=src[i++];continue;}
        if(v>=0x40 && v<0x60 && (v&7)==((v>>3)&7))v=0;
        *p++=v;
        if(v<0x30 && (v&15)==1){
            *p++=src[i++];*p++=src[i++];*p++=0;
        }else if((v&0xc7)==6 || (v&0xc7)==0xc6)*p++=src[i++];
    }
    return p;
}
extern uint8_t *jit_ctl[25];
extern uint8_t jit_read[];
/* None of the resolved addresses is a host jump destination. */
static int control_index(uint8_t op){
    /* One-based so the zero-filled entries decode to -1. Index 20
     * remains reserved in jit_ctl. These tables pack well in the launcher
     * and avoid re-decoding branch fields on every sampled instruction. */
    static const uint8_t index[256]={
        [0x20]=1,[0x28]=2,[0x30]=3,[0x38]=4, /* JR cc */
        [0xc2]=5,[0xca]=6,[0xd2]=7,[0xda]=8,
        [0xe2]=9,[0xea]=10,[0xf2]=11,[0xfa]=12, /* JP cc */
        [0xc4]=13,[0xcc]=14,[0xd4]=15,[0xdc]=16,
        [0xe4]=17,[0xec]=18,[0xf4]=19,[0xfc]=20, /* CALL cc */
        [0xc3]=22,[0xcd]=23,[0x10]=24
    };
    return (int)index[op]-1;
}
/* Only reserve an opcode for the longer handler when its lookahead
 * actually matches. Other occurrences remain safe block boundaries. */
static bool fused(const uint8_t *s){
    uint8_t v=*s,x=s[1];
    return (v==0x47 && x==0x7b && model==MCSE) ||
           (v==0x7e && x==0x77) || (v==0x11 && s[3]==0x2a) ||
           (v==0x1a && (x==0x8e || x==0x86 || x==0xae)) ||
           ((v==0x23 || v==0x2b) && x==v) ||
           (v==0xf1 && x==0xc9) || v==0xe3 ||
           (v==0x29 && (x==0x87 || x==0x17)) ||
           (v==0xf5 && x==0xdb) || (v==0xc5 && x==0x41);
}
#if CHAIN
/* A return prediction is a guest PC, never a native address. Compile only
 * read-only low-ROM leaves. The CALL has already pushed its real word.
 * With no store, SP access, I/O or interrupt boundary inside the leaf,
 * checking it before entry is equivalent to checking it at RET. */
extern uint8_t jit_retcheck[],jit_retpop[];
typedef struct {
    const uint8_t *caller;
    unsigned prefix, suffix, ticks, refresh;
    bool flags,wide;
} ReturnPlan;

static __attribute__((noinline)) bool plan_return(ReturnPlan *r,const uint8_t *src,uint16_t pc){
    unsigned bank=pc>>14;
    const uint8_t *s=r->caller=g_rdbase[bank]+(pc&16383);
    bool load=*src==0x3a;
    unsigned t=0,m=0;
    r->prefix=0;
    const uint8_t *body=src+(load?3:0);
    resident(body,14,&r->prefix,&t,&r->flags,&m,false,NULL);
    if(body[r->prefix]!=0xc9 || (!m && !load))return false;
    r->ticks=t+10+(load?13:0);
    r->refresh=m+1+load;
    bool af;
    r->suffix=t=m=0;
    resident(s,16,&r->suffix,&t,&af,&m,false,NULL);
    if(r->flags && !af)r->suffix=t=m=0;
    if(af)r->flags=true;
    r->ticks+=t;
    r->refresh+=m;
    s+=r->suffix;
    r->wide=r->flags && s[0]==0xed && (s[1]==0x42 || s[1]==0x52);
    if(r->wide){r->ticks+=15;r->refresh+=2;s+=2;}
    int ctl=control_index(*s);
    return r->ticks<254 && (m || r->wide || (unsigned)ctl<12);
}

/* BC and HL are still the dispatch PC and fetch pointer on every miss.
 * A bank change must miss even if the new caller has the same guest PC.
 * Both pieces share a slot, so eviction never leaves a linked target. */
static __attribute__((noinline)) void emit_return(uint8_t *p,uint8_t *edge,uint8_t *miss,
                        const uint8_t *src,uint16_t pc,const ReturnPlan *r){
    if(pc>=0x4000){
        *p++=0xe5;
        p=branch(p,0x2a,g_rdbase+1);
        p=ld_de(p,(uintptr_t)g_rdbase[1]);
        *p++=0xb7;*p++=0xed;*p++=0x52;*p++=0xe1;
        p=branch(p,0xc2,miss);
    }
    const uint8_t *s=r->caller+r->suffix+2*r->wide;
    int ctl=control_index(*s);
    bool direct=(unsigned)ctl<12;
    p=ld_de(p,pc);
    p=ecall(p,jit_retcheck);
    p=branch(p,0xda,miss);
    *p++=0xd9;p=copy(p,jit_lea,3);
    *p++=0x0e;*p++=r->ticks-!direct;
    *p++=0x09;*p++=0xd9;
    p=branch(p,0xda,miss);
    p=ecall(p,jit_retpop);
    /* A single ALU test of an absolute load needs only A and F.
     * The mapped read already returns A. Skip all pair traffic. */
    bool only_a=*src==0x3a && !r->suffix && !r->wide &&
                ((r->prefix==1 && (src[3]&0xc7)==0x87) ||
                 (r->prefix==2 && (src[3]&0xc7)==0xc6));
    if(*src==0x3a){
        p=ld_de(p,src[1]|((unsigned)src[2]<<8));
        p=ecall(p,jit_read);
        if(!only_a){*p++=0xdd;*p++=0x77;*p++=4;}
        src+=3;
    }
    jp(p,edge);
    /* At most 21 + 18 + 21 + 21 + 14 + 8 bytes. No spill or
     * dispatch between the leaf and the caller's continuation. */
    p=only_a?edge:copy(edge,jit_enter,21);
    p=emit_expr(p,src,r->prefix);
    p=emit_expr(p,r->caller,r->suffix);
    if(r->wide)p=ecall(p,s[-1]==0x42?jit_sbc_bc:jit_sbc_de);
    else if(r->flags)p=ecall(p,jit_leave+(only_a?18:0));
    else p=copy(p,jit_leave,21);
    uint16_t next=pc+r->suffix+2*r->wide+(direct?(ctl<4?2:3):0);
    p=ld_bc(p,next);
    p=retire(p,r->refresh,r->ticks);
    if(direct){
        uint16_t dest=ctl<4?next+(int8_t)s[1]:s[1]|((uint16_t)s[2]<<8);
        p=ld_de(p,dest);
        jp(p,jit_ctl[ctl]);
    }else{
        p=branch(p,0xd2,jit_next);
        jp(p,jit_done);
    }
}
#endif
/* The entry is EXX followed by two seven-byte PC checks. redirect()
 * patches the two miss targets when a sibling leaves the cache. */
enum { ENTRY_BYTES=15 };
static __attribute__((noinline)) unsigned claim_block(uint16_t start,const uint8_t *src,unsigned length){
    unsigned hash=bucket(start),slot=jit_index,op=*src;
    /* Select by address first. CLOCK resolves pool pressure only.
     * If the directory collided, recycle exactly the displaced slot. */
    if(owner[hash]){
        slot=owner[hash]-1;
        /* Do not immediately evict a fresh directory replacement
         * when it occupied the current CLOCK hand. */
        if(jit_count==SLOTS && jit_index==slot)
            jit_index=(slot+1==SLOTS)?0:slot+1;
    }
    else{
        if(jit_count==SLOTS){
            while(recent[slot]){
                recent[slot]=0;
                slot=(slot+1==SLOTS)?0:slot+1;
            }
        }
        jit_index=(slot+1==SLOTS)?0:slot+1;
    }
    if(slot<jit_count)detach(slot);
    else jit_count++;
    uint8_t *miss=jit_ops[op],*old=miss;
    if((uintptr_t)miss>=(uintptr_t)jit_pool &&
       (uintptr_t)miss<(uintptr_t)jit_pool+sizeof jit_pool){
        for(unsigned j=0;j<jit_count;j++)
            if(jit_pool[j]==miss){old=prior[j];break;}
    }
    recent[slot]=0;
    uint8_t *p=jit_pool[slot];
#if CHAIN
    jit_join[slot]=255;
    jit_more[slot]=0;
#endif
    prior[slot]=old;
    first[slot]=op;
    jit_length[slot]=length;
    key[slot]=hash;
    owner[hash]=slot+1;
    seen[hash]=src;
    score[hash]=255;
    jit_builds++;
    /* EXX returns from the dispatch table. Compare the consumed PC
     * and the actual code pointer. Only a PC miss may try a sibling.
     * Every guard failure preserves the mapped fetch pointer. */
    *p++=0xd9;
    *p++=0x79; *p++=0xfe; *p++=(uint8_t)(start+1);
    p=branch(p,0xc2,miss+1);
    *p++=0x78; *p++=0xfe; *p++=(uint8_t)((start+1)>>8);
    p=branch(p,0xc2,miss+1);
    return slot;
}
static void link_block(uint16_t start,const uint8_t *src){
    unsigned op=*src;
#if CHAIN && RAMJIT
    const bool ram=g_wrbase[start>>14]!=NULL;
#else
    const bool ram=false;
#endif
    bool stored=false;
    /* ED fragments can be interior only. Direct tail pointers must
     * always refer to permanent handlers, even after eviction. */
    if(!jit_parts[op].width)return;
    unsigned slot;
    uint8_t *base,*p=NULL;
    bool child=false;
#if CHAIN
    uint8_t *repeat=NULL;
decode:;
#endif
    /* Decode before eviction. Hard limit on bytes and slice length. */
    const uint8_t *s=src;
    /* Attempt register allocation first, then the general linker. */
    unsigned width=0,cost=0,refresh=0;
    bool flags=false;
    unsigned expr=resident(src,ram?JIT_RAM_SPAN:(child?16:20),&width,&cost,&flags,&refresh,ram,&stored);
    uint8_t br=src[width];
    bool loop=!child && expr && !stored && width<=JIT_RAM_SPAN-2 && flags &&
              (br==0x10 || br==0x18 || (br&0xe7)==0x20) &&
              (int8_t)src[width+1]==-2-(int)width;
    /* An accumulator operation supplies carry directly to the next
     * 16-bit block. Stop at its exit to derive X/Y from the new H. */
    bool wide=!child && expr && flags && (!ram || (!stored && width<=JIT_RAM_SPAN-2)) && br==0xed &&
              (src[width+1]==0x42 || src[width+1]==0x52) && cost<=228;
    if(child){
        if(!flags || expr<3)expr=0;
    }else if(!loop && !wide && expr<4 && !(expr>=2 && flags &&
       (control_index(br)>=0 || (!ram && br==0x18))))expr=0;
    if(!expr)stored=false;
    int span=0;
    unsigned n=0,t=0,bytes=0;
    if(expr){
        /* A CB instruction costs two M1 fetches. The resident emitter
           walks bytes separately, so n now tracks R, including in loops. */
        s+=width;span=width;n=refresh;t=cost;
        if(wide){
            s+=2;span+=2;t+=15;n+=2;
            /* Resolve the following local jump without dispatching.
             * Keep the usual same-page bound for the four-byte tail. */
            if(!ram && *s==0x18){
                int offset=span+2+(int8_t)s[1];
                if(offset>=-32 && offset<=44){
                    s=src+offset;span=offset;t+=12;n++;
                }
            }
        }
        if(loop){t+=br==0x10?13:12;n++;}
    }
    while(!expr && n<12){
        uint8_t v=*s;
        /* A compiled prefix must never split a hand-fused chain. */
        if(fused(s))break;
        if(v==0x18){
            if(ram || t>243)break;
            int off=(int)span+2+(int8_t)s[1];
            if(off< -32 || off>44)break;
            s=src+off;
            span=off;
            n++;
            t+=12;
            break;
        }
        const Part *q=part(s);
        if(!q->width || t+q->cycles>255)break;
        unsigned k=q->bytes+(q->width==3 || q->width==5?4:q->width==2?2:0);
        /* At most 27 bytes of edge code, 12 for the budget guard,
         * 4 for a RAM validation jump, 26 for the tail. The parent has a larger dispatch guard. */
        if(k+bytes>(child?CHILD-69:ram?BYTES-77:BYTES-73))break;
        bytes+=k;
        unsigned size=q->width==4?2:q->width==5?4:q->width;
        if(ram && span+(int)size>JIT_RAM_SPAN)break;
        span+=size;
        s+=size;
        t+=q->cycles;
        n++;
#if CHAIN && RAMJIT
        if(ram && writes(v)){stored=true;break;}
#endif
    }
    /* Jump straight to the next fixed handler with a predecoded fetch.
     * These control opcodes can never be cache owners. */
    unsigned exit_op=*s;
    uint8_t *tail=NULL;

    if(exit_op==0xc9 || exit_op==0xcd || exit_op==0xc3 ||
       (exit_op&0xe7)==0x20 || (exit_op&0xc7)==0xc0 ||
       (exit_op&0xc7)==0xc2 || exit_op==0xcb || exit_op==0xed ||
       exit_op==0xdd || exit_op==0xfd || exit_op==0xdb || exit_op==0xd3)
        tail=jit_ops[exit_op]+1;
    int ctl=control_index(exit_op);
    /* A translated DEC BC / LD A,B / OR C tail would bypass the
     * dispatcher on the fill loop's taken JR. Keep the ordinary JR
     * handler for these displacements. It checks the full loop again. */
    if(exit_op==0x20 && model==MCSE && (s[1]==0xf1 || s[1]==0xef))ctl=-1;
    if(ram){tail=NULL;if(stored)ctl=-1;}
    if(ctl>=0)tail=jit_ctl[ctl];
#if CHAIN
    /* A block that ends at a fixed opcode can also feed that opcode
     * directly. Never capture a recyclable entry from the dispatch
     * table. Preserve ordinary fallthrough for a possible child. */
    if(!ram && !tail && (child || !jit_parts[exit_op].width || fused(s))){
        uint8_t *fixed=jit_ops[exit_op];
        if((uintptr_t)fixed<(uintptr_t)jit_pool ||
           (uintptr_t)fixed>=(uintptr_t)jit_pool+sizeof jit_pool)
            tail=fixed+1;
    }
    if(child){
        if(!n){
            /* A trace may end at an indexed operation, CALL, I/O
             * or other fixed handler. Supply its real fetch pointer.
             * BC is still the unconsumed PC at the event boundary. */
            if(!ram && !jit_parts[exit_op].width){
                *p++=3;
                p=branch(p,0x21,src);
                jp(p,jit_ops[exit_op]+1);
            }else jp(p,jit_next);
            return;
        }
        p=copy(p,jit_lea,3);
        p=ld_de(p,tail?t:t-1);
        *p++=0x19;
        p=branch(p,0xda,jit_next);
        jit_join[slot]=p-jit_chain[slot];
        jit_more[slot]=n;
#if RAMJIT
        if(ram){
            unsigned count=span+(ctl<0?0:ctl<4 || ctl==23?2:3);
            uint8_t *q=successor[slot];
            p=jp(p,q);
            jp(q+JIT_MISS,jit_next);
            q=check_code(q,src,count,q+JIT_MISS);
            jp(q,p);
        }
#endif
        goto body;
    }
#endif
    /* An ALU immediate feeding an ED arithmetic operation and a
     * conditional return is useful even without a direct target. */
    if(!loop && n<3 && !(n==2 && (ctl>=0 || (expr && !ram && br==0x18) ||
       (!ram && (op&0xc7)==0xc6 && src[2]==0xed && (exit_op&0xc7)==0xc0))))return;
    if(ram && !expr && !loop && ctl<0 && n<6 && op!=0x79)return;
    slot=claim_block(start,src,n);
    base=jit_pool[slot];
    p=base+ENTRY_BYTES;
    uint8_t *old=prior[slot];
    if(start>=0x4000){
        *p++=0xeb;
        p=branch(p,0x21,src);
        static const uint8_t sbc_de[]={0xb7,0xed,0x52,0xeb};
        p=copy(p,sbc_de,4);
        p=branch(p,0xc2,old+1);
    }
#if CHAIN && RAMJIT
    if(ram){
        if(start>=0xc000 && stride_loop(src)){
            p=jp(p,guards[slot]);
            ram_check(slot,src,6,p,old);
            *p++=0x3e;*p++=src[1];
            jp(p,jit_stride);
            jit_ops[op]=base;
            return;
        }
        unsigned len=span+(ctl<0?0:ctl<4 || ctl==23?2:3);
        p=jp(p,guards[slot]);
        ram_check(slot,src,loop?width+2:len,p,old);
    }
#endif
    /* All fragments cost at most 20 T, with at most 12 per prefix.
     * Shadow BC is zero extended. Preserve HL even on budget misses. */
    unsigned reserve=tail||loop?t:t-1;
#if CHAIN
    /* A short forward conditional can skip an expression. A local leaf
     * with no stack operations can also return to this very next PC.
     * Use the private chain slot for the optional arm. Its RET cc is a
     * host return to the emitter, never a jump to an untrusted address.
     * Both paths end with AF defined by an ALU result, so X/Y are valid.
     * Reserve the longer time up front, then charge the actual path. */
    uint8_t *arm=NULL;
    bool repeat_arm=false;
    unsigned return_word=0;
    if(!ram && expr && !loop && !wide && (ctl==21 || br==0x18)){
        /* Follow up to three same-page jumps in one private arm.
         * Each successor emits at most 24 bytes (18 single bytes plus
         * six ADL immediate extensions). No external slot pointers.
         * Stop at a loop header or when flag provenance is uncertain. */
        uint8_t *q=jit_chain[slot];
        for(unsigned hop=0;hop<3;hop++){
            const uint8_t *jump=src+span;
            bool absolute=*jump==0xc3;
            if(!absolute && *jump!=0x18)break;
            uint16_t to=absolute?jump[1]|((uint16_t)jump[2]<<8):
                                 start+span+2+(int8_t)jump[1];
            if(((to^start)&0xc000) || (to&16383)>16384-24)break;
            const uint8_t *in=src+((int)to-start);
            unsigned len=0,cycles=0,r=0;
            bool af=false;
            unsigned limit=to<start && start-to<18?start-to:18;
            if(!resident(in,limit,&len,&cycles,&af,&r,false,&stored) ||
               (!af && flags) || t+cycles+12>=255)break;
            arm=jit_chain[slot];
            q=emit_expr(q,in,len);
            *q=0xc9;
            t+=cycles+(absolute?10:12);n+=r+1;
            flags=af;span=(int)to-start+len;
            reserve=t-1;ctl=-1;tail=NULL;
            if(!span){
                if(af && t<=128)repeat_arm=true;
                break;
            }
        }
    }
    if(!ram && expr && !wide && !loop && flags && ((unsigned)ctl<20 || ctl==22)){
        bool call=ctl>=12,jr=ctl<4;
        uint16_t fall=start+width+(jr?2:3);
        uint16_t target=jr?fall+(int8_t)s[1]:s[1]|((uint16_t)s[2]<<8);
        unsigned extent=call?10:target-fall;
        if(extent && extent<=10 && !((target^start)&0xc000) &&
           (target&16383)<=16384-12){
            unsigned len=0,cycles=0,r=0;
            bool af=false;
            const uint8_t *in=call?src+((int)target-start):s+(jr?2:3);
            if(resident(in,extent,&len,&cycles,&af,&r,false,NULL) && af &&
               (call?in[len]==0xc9:len==extent) && (!jr || cycles>=5) &&
               t+cycles+27<255){
                uint8_t *q=arm=jit_chain[slot];
                if(ctl!=22)*q++=0xc0+8*(jr?ctl:call?(ctl-12)^1:ctl-4);
                if(call){
                    p=ecall(p,jit_spcheck);
                    p=branch(p,0xda,old+1);
                    if(ctl==22){
                        return_word=fall;
                        for(unsigned j=0;j<width;j++)
                            if(resident_kind[src[j]]>=RJ_READ)return_word=0;
                    }
                    if(!return_word){
                        *q++=0xd5;q=ld_de(q,fall);
                        q=ecall(q,jit_pushpc);*q++=0xd1;
                    }
                    cycles+=17;r++;
                }else if(jr)cycles-=5;
                q=emit_expr(q,in,len);
                if(ctl==22){
                    *q=0xc9;n+=r;t+=cycles;cycles=0;
                }else{
                    copy(q,jit_charge,13);q[4]=r;q[7]=cycles;
                }
                span=(call?fall:target)-start;
                n++;t+=jr?12:10;reserve=t+cycles-1;
                ctl=-1;tail=NULL;
                if(src[span]==0x18 && (int8_t)src[span+1]==-2-span &&
                   t+reserve+24<=255){
                    repeat_arm=true;span=0;n++;t+=12;reserve+=12;
                }
            }
        }
    }
#endif
    *p++=0xd9;
    p=copy(p,jit_lea,3);
    *p++=0x0e; *p++=reserve;
    *p++=0x09; *p++=0xd9;
    p=branch(p,0xda,old+1);
    *p++=0xed; p=branch(p,0x43,recent+slot);
#if CHAIN
    if(return_word){
        p=ld_de(p,return_word);
        p=ecall(p,jit_pushpc);
    }
    repeat=p;
body:
#endif
    s=src;
    if(expr){
        unsigned prefix=(uintptr_t)jit_leave-(uintptr_t)jit_enter;

        if(loop){
            static const uint8_t lp[]={0xd9,0x0e,0,0xfd,0x09,0x7a,0xd9,8};
            p=copy(p,lp,8);p[-6]=t;
        }
        /* The prologue loads B,C,D,E,H,L,A with three bytes each.
         * Both forms preserve BC. EX DE,HL followed by LD HL,nn also
         * discards the old DE, but the exit must save DE = old HL. */
        bool narrow=wide && src[width+1]==0x52 &&
            ((width==2 && (op&0xc7)==0xc6) ||
             (width==5 && op==0xeb && src[1]==0x21 && src[4]==0xb7));
        unsigned skip=narrow?(op==0xeb?12:6):0;
        p=copy(p,jit_enter+skip,prefix-skip);
        uint8_t *head=p;
        p=emit_expr(p,src,width);
#if CHAIN
        if(arm)p=ecall(p,arm);
        if(repeat_arm){
            copy(p,jit_rejoin,24);
            p[6]=t+reserve;p[11]=t;p[16]=n;p[21]=(uint8_t)(head-p-22);
            p+=24;
        }
#endif
        if(loop){
            uint8_t *skip=NULL;
            if(br!=0x18){
                *p++=br; *p++=20;
                *p++=8; *p++=0xd9; *p++=0xc6; *p++=n;
                p=emit_refund(p,-5,start+width+2);
                *p++=0x18; skip=p++;
            }
            static const uint8_t l2[]={8,0xd9,0xc6,0,0xfd,0x09,0x38,4,0xd9,8,0x18};
            p=copy(p,l2,11);p[-8]=n;
            *p=(uint8_t)(head-p-1);p++;
            p=emit_refund(p,-(int)t,start);
            if(skip)*skip=(uint8_t)(p-skip-1);
            static const uint8_t l3[]={0x57,0xe5,0xd9,8};
            p=copy(p,l3,4);
            p=ecall(p,jit_leave);
            *p++=0xc1;
            jp(p,jit_next);
            jit_ops[op]=base;
            return;
        }
        if(wide)p=ecall(p,narrow?jit_short_de:
                          src[width+1]==0x42?jit_sbc_bc:jit_sbc_de);
        else if(flags)p=ecall(p,jit_leave);
        else p=copy(p,jit_leave,21);
    }
    for(unsigned i=0;!expr && i<n;i++){
        if(*s==0x18)break;
        const Part *q=part(s);
        const uint8_t *body=fast_dispatch+q->offset;
        if(q->width==2){*p++=0x3e; *p++=s[1];}
        /* Word templates already call the bank-aware read16/write16
         * helpers. Use them for every mapping, including split words. */
        if(q->width==5 || q->width==3){
            const uint8_t *addr=s+(q->width==5?2:1);
            p=ld_de(p,addr[0]|((uint16_t)addr[1]<<8));
        }
        p=copy(p,body,q->bytes);
        if(q->width==5){s+=4;continue;}
        s+=q->width==4?2:q->width;
    }
    uint16_t next=start+span+(tail!=NULL);
    uint16_t dest=0;
    if(ctl>=0){
        const uint8_t *addr=src+span;
        if(ctl<4 || ctl==23){
            next++;
            dest=next+(int8_t)addr[1];
        }else{
            next+=2;
            dest=addr[1]|((uint16_t)addr[2]<<8);
        }
    }
    p=ld_bc(p,next);
    p=retire(p,n,t);
#if CHAIN
    if(!stored && !child && dest==start && ((ctl>=0 && ctl<12) || ctl==23)){
        uint8_t *edge=jit_chain[slot];
        jp(p,edge);
        p=edge;
        if(ctl==23){
            *p++=0xdd;*p++=0x35;*p++=6;
            p=branch(p,0xca,jit_ctl[24]);
        }else{
            p=emit_bit(p,ctl);
            p=branch(p,ctl&1?0xca:0xc2,tail);
        }
        p=ld_bc(p,start);
        p=emit_cost(p,ctl==23?13:ctl<4?12:10);
        p=copy(p,jit_lea,3);
        p=ld_de(p,t);*p++=0x19;
        p=branch(p,0xda,jit_next);
        jit_join[slot]=p-edge;jit_more[slot]=n;
        *p++=0x03;
        jp(p,repeat);
        jit_ops[op]=base;
        return;
    }
    if(!child && !arm && (ram?(unsigned)ctl<12:(!tail || (ctl>=0 && (ctl<20 || ctl==21))))){
        bool conditional=(unsigned)ctl<12;
        bool taken=conditional && (prediction&0x10000);
        if(conditional && !prediction){
            uint8_t *edge=jit_chain[slot];
            jp(p,edge);
            p=edge;
            p=emit24(p,0x21,start);
            p=emit_bit(p,ctl);
            *p++=ctl&1?0x28:0x20;*p++=4;
            p=emit24(p,0x21,0x10000u+start);
            p=branch(p,0x22,&pending);
            p=ld_de(p,dest);
            jp(p,tail);
            jit_ops[op]=base;
            return;
        }
        uint16_t at=ctl==21 || taken?dest:next;
        unsigned off=at&16383;
        if(!((at^start)&0xc000) && off>=32 && off<=16384-48){
            const uint8_t *entry=g_rdbase[start>>14]+off;
            if((conditional && !ram) || (jit_parts[*entry].width && !fused(entry))){
                uint8_t *edge=jit_chain[slot];
                if(!tail){
                    p=branch(p,0xd2,edge);
                    jp(p,jit_done);
                }else{
                    jp(p,edge);
                }
                jit_ops[op]=base;
                p=edge;
                if(ctl>=0){
                    if(ctl==21){
                        p=ld_bc(p,dest);
                    }else{
                        p=emit_bit(p,ctl);
                        if(taken){
                            p=branch(p,ctl&1?0xca:0xc2,tail);
                            p=ld_bc(p,dest);
                        }else{
                            *p++=ctl&1?0x28:0x20;*p++=8;
                            p=ld_de(p,dest);
                            p=jp(p,tail);
                        }
                    }
                    p=emit_cost(p,ctl<4?(taken?12:7):10);
                }
                start=at;src=entry;child=true;
                goto decode;
            }
        }
    }
#endif
    if(tail){
        if(ctl>=0)p=ld_de(p,dest);
        else p=branch(p,0x21,src+span);
        p=jp(p,tail);
    }else{
        p=branch(p,0xd2,jit_next);
        p=jp(p,jit_done);
    }
    jit_ops[op]=base;
}
#if CHAIN && !TI84_ROM_COMPRESSED
/* Learn a CALL site directly or recover it from a sampled RET. Only
 * stable ROM page pointers can identify a bank across remaps. */
static __attribute__((noinline)) void learn_return(uint16_t pc){
    unsigned bank=pc>>14,off=pc&16383;
    if(bank>1 || off<3 || off>16384-24 || !g_rdbase[bank] ||
       g_wrbase[bank] || !g_rdbase[0] || g_wrbase[0])return;
    const uint8_t *call=g_rdbase[bank]+off-3;
    if(*call!=0xcd)return;
    uint16_t start=call[1]|((uint16_t)call[2]<<8);
    if(start<32 || start>16384-48)return;
    const uint8_t *src=g_rdbase[0]+start;
    if((*src&0xc7)==3 && *src<0x30 && src[1]==*src)
        scan_leaf(g_rdbase[0],start,true);
    unsigned h=bucket(start);
    if((owner[h] && seen[h]==src) || !jit_parts[*src].width ||
       (*src!=0x3a && resident_kind[*src]==RJ_STOP))return;
    /* Keep the return plan off the ordinary block builder's stack.
     * Claim a slot only after both code spans have been validated. */
    ReturnPlan ret;
    if(!plan_return(&ret,src,pc))return;
    unsigned slot=claim_block(start,src,ret.refresh);
    uint8_t *base=jit_pool[slot];
    emit_return(base+ENTRY_BYTES,jit_chain[slot],prior[slot]+1,src,pc,&ret);
    jit_ops[*src]=base;
}
#endif
void jit_sample(uint16_t pc,uint16_t sp,int slice){
    if(dirty){
        dirty=0;
        for(unsigned j=0;j<jit_count;j++)if(!jit_length[j])detach(j);
    }
    if(model==MCSE && g_flash_unlocked)return;
#if CHAIN
    if(pending){
        unsigned edge=pending;
        pending=0;
        uint16_t head=edge;
        unsigned h=bucket(head);
        const uint8_t *map=g_rdbase[head>>14];
        if(map && (head<0x8000?!g_wrbase[head>>14]:map==g_wrbase[head>>14]) &&
           owner[h] && score[h]==255 &&
           seen[h]==map+(head&16383)){
            prediction=edge;
            link_block(head,seen[h]);
            prediction=0;
        }
    }
#endif
    /* Keep bursts of adjacent samples for admission, but avoid paying
     * for a new decode on every long native run. Dirty slots and pending
     * edges above still receive service at every dispatch boundary. */
    if(!slice || (slice>=2048 && (sample_phase++&12)))return;
    unsigned page=pc>>14,off=pc&16383;
    if(off<32 || off>16384-48 || !g_rdbase[page])return;
#if CHAIN && RAMJIT
    if(g_wrbase[page]){
        if(page<2 || g_rdbase[page]!=g_wrbase[page])return;
    }else if(page>1)return;
#else
    if(page>1 || g_wrbase[page])return;
#endif
    const uint8_t *src=g_rdbase[page]+off;
    unsigned i=*src;
#if CHAIN && !TI84_ROM_COMPRESSED
    if(i==0xcd && page<2)learn_return(pc+3);
    if(i==0xc9 && !page && sp>=0xc000 && sp<0xfffe && g_rdbase[3]){
        const uint8_t *word=g_rdbase[3]+(sp&16383);
        learn_return(word[0]|((uint16_t)word[1]<<8));
        return;
    }
#endif
    /* A sampled back edge identifies its block head even if slice
     * alignment always lands on the branch. Stay inside one mapping. */
    if(i==0x10 || i==0x18 || (i&0xe7)==0x20){
        int back=-2-(int8_t)src[1];
        if(back<=0 || back>11 || off<32u+back)return;
        src-=back;pc-=back;i=*src;
    }
#if CHAIN && RAMJIT
    /* A bounded read-modify-write loop has its own alias and deadline
     * checks. Recognize any sampled instruction inside the loop.
     * The common back-edge logic above already handles DJNZ. */
    if(page==3 && (i==0x79 || i==0xae || i==0xb6 || i==0x77 || i==0x19)){
        unsigned back=i==0x79?0:i==0x77?2:i==0x19?3:1;
        const uint8_t *head=src-back;
        if(stride_loop(head)){
            unsigned h=bucket(pc-back);
            if(!owner[h] || seen[h]!=head)link_block(pc-back,head);
            return;
        }
    }
#endif
    if(!page && (i&0xc7)==3 && i<0x30 && src[1]==i){
        scan_leaf(g_rdbase[0],pc,false);return;
    }
    if(i==0xcd){learn_bit(g_rdbase[0],src[1]|((uint16_t)src[2]<<8));return;}
    if(!page && (i&0xdf)==0xdd && src[1]==0xcb){learn_bit(g_rdbase[0],pc);return;}
    /* Recover a candidate block head when the sample lands on OR A
     * or the ED prefix of SBC HL,rr. The bytes before the sample might
     * be operands. Entry still requires a fetch at that exact PC and
     * the usual mapping and RAM byte guards. */
    unsigned back=i==0xed?1:0;
    const uint8_t *sub=src-back;
    if(sub[0]==0xb7 && sub[1]==0xed && (sub[2]&0xef)==0x42){
        if(resident_kind[sub[-2]]==RJ_IMM)back+=2;
        else if(sub[-3]==0x21 && sub[-4]==0xeb)back+=4;
        else return;
        if(off<32+back)return;
        pc-=back;src-=back;goto hot;
    }
    if(!jit_parts[i].width)return;
    /* Pair increments and indirect accumulator reads are common
     * interior operations. Competing for their entry gates churns
     * the cache while they still compile inside longer chains. */
    enum { ROM_INNER=1, RAM_INNER=2, BOTH=3, FOUR=4 };
    static const uint8_t policy[256]={
        [0x23]=ROM_INNER,[0x2b]=ROM_INNER,[0x1a]=BOTH,
        [0x19]=RAM_INNER,[0xf1]=RAM_INNER,[0x78]=RAM_INNER,[0x13]=RAM_INNER,
        [0xe5]=RAM_INNER,[0xc5]=RAM_INNER,[0xf5]=RAM_INNER,[0xd5]=RAM_INNER,
        [0x2a]=BOTH,[0x3a]=BOTH,[0xb7]=BOTH,[0x1b]=BOTH,
        [0xb8]=BOTH,[0xb9]=BOTH,[0xba]=BOTH,[0xbb]=BOTH,
        [0xbc]=BOTH,[0xbd]=BOTH,[0xbe]=BOTH,[0xbf]=BOTH,
        [0xe6]=FOUR,[0x21]=FOUR,[0xfe]=FOUR,
        [0x3e]=FOUR,[0x11]=FOUR,[0x27]=FOUR,[0x22]=FOUR,[0x32]=FOUR,[0x36]=FOUR
    };
    uint8_t rule=policy[i];
    if(rule & (page<2?ROM_INNER:RAM_INNER))return;
    unsigned hash;
    /* Banked ROM often enters through a short immediate ALU test.
     * A recurring two-byte arithmetic successor helps distinguish
     * it from the many single-instruction uses of the same opcode. */
    if(page<2 && (i&0xc7)==0xc6 && src[2]==0xed &&
       (src[3]==0x42 || src[3]==0x52) && (src[4]&0xc7)==0xc0){
hot:
        hash=bucket(pc);
        if(score[hash]<5 || seen[hash]!=src){
            seen[hash]=src;score[hash]=5;link_block(pc,src);
        }
        return;
    }
    hash=bucket(pc);
    if(seen[hash]==src && score[hash]>=5)return;
    /* Only admission is filtered by opcode. Sustained samples of a
     * new address never discard an already translated sibling. */
    if(seen[hash]!=src || last_key[i&127]!=hash){
        last_key[i&127]=hash;
        seen[hash]=src;score[hash]=1;return;
    }
    unsigned threshold=(rule&FOUR)?4:2;
    if(++score[hash]<threshold)return;
    score[hash]=5;
    link_block(pc,src);
}
#else
uint8_t jit_leaf_kind,jit_leaf_hi,jit_leaf_r;
unsigned jit_leaf_cost;
int jit_leaf_delta;
void jit_reset(void){}
#endif
