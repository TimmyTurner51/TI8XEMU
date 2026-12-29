/* Disposable CEmu runner. The compiler generates fixture code locally.
 * Load only its in-process test vectors, never a ROM as executable code. */
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cemu.h"
#include "cpu.h"
#include "mem.h"
#include "schedule.h"

void gui_console_clear(void){}
void gui_console_printf(const char *fmt,...){(void)fmt;}
void gui_console_err_printf(const char *fmt,...){(void)fmt;}
asic_rev_t gui_handle_reset(const boot_ver_t *b,asic_rev_t r,asic_rev_t d,
                            emu_device_t dev,bool *p){return ASIC_REV_AUTO;}

enum { G=0xd40c00, SP=0xd40f00, STOP=0xd40f80, ENTRY=0xd41000, SRC=0xd42000 };
static unsigned frame,fast,rdb,wrb,rb,wb,dirty,core;
static unsigned mode,begin,end,dst,active,id,short_count,short_prefix,long_prefix;
static unsigned heads,starts;
/* In --device mode invoke the compiled CE functions using the CEdev ABI.
 * No desktop-generated machine code is injected on this path. */
static unsigned device,reset_pc,sample,pool,done_pc,stage,room,change;
static unsigned compare,model,latches,link_byte,reads;
static unsigned linked,scale,leaf_push,shift;
static unsigned bulk,tail,subword,push_af,pop_af,int_line,carry,scan,finish;
static unsigned probe[4],hits,port,bit_exit,or_exit,resample;
static uint64_t start,first,last;
static uint64_t now(void){return cpu.baseCycles+cpu.cycles;}
static void fail(const char *why){
    fprintf(stderr,"case %u: %s at %06X ADL=%d MB=%02X\n",id,why,
            cpu.registers.PC,cpu.ADL,cpu.registers.MBASE);
    exit(7);
}
static void word(unsigned a,unsigned n){
    for(unsigned i=0;i<3;i++)mem_poke_byte(a+i,n>>(i*8));
}
static void put(unsigned a,unsigned size){
    for(unsigned i=0;i<size;i++){
        unsigned v;
        if(scanf("%2x",&v)!=1)fail("short input");
        mem_poke_byte(a+i,v);
    }
}
static void dump(unsigned a,unsigned size){
    for(unsigned i=0;i<size;i++)printf("%02x",mem_peek_byte(a+i));
}
static void page(unsigned i,unsigned base){
    word(rdb+3*i,base);word(wrb+3*i,base);
    word(rb+3*i,base-0x4000*i);word(wb+3*i,base-0x4000*i);
}
static void next_case(void){
    unsigned n,bytes,budget,mutation;
    int got=scanf("%u%u%u%u%u%u%u%u%u",&id,&mode,&begin,&end,&dst,&budget,&n,&bytes,&mutation);
    if(got==EOF)exit(0);
    if(got!=9 || n>32 || bytes>4096 || (dst!=0xd46000 && dst!=0xd56000))
        fail("invalid case");
    static unsigned mapped;
    page(2,SRC);page(3,dst);
    if(mapped!=dst){
        mem_poke_byte(dirty,1);
        mapped=dst;
    }
    static unsigned top;
    if(device && (bytes || mutation>1))fail("unexpected native input");
    if(mutation==5){
        /* Resume without reloading guest registers, code or data. */
        mem_poke_byte(G+27,top|(mem_peek_byte(G+27)&127));
        put(ENTRY,bytes);
    }else{
        put(G,52);
        top=mem_peek_byte(G+27)&128;
        put((device?SRC:dst)+0x1900,n);
        put(ENTRY,bytes);
        put(SRC+0x200,512);
        for(unsigned i=0;i<514;i++){
            mem_poke_byte(0xd461ff+i,0xa5);
            mem_poke_byte(0xd561ff+i,0xa5);
        }
    }
    if(compare){
        /* Private fixtures use a directly mapped bank and deterministic
         * latches. Start the 32-bit read counter just before rollover. */
        page(1,0xd4a000);
        mem_poke_byte(dirty,1);
        mem_poke_byte(model,mode);
        if(begin==32){
            mem_poke_byte(int_line,end==2);
            if(mem_peek_byte(G+1)==0x19 || mem_peek_byte(G+1)==0x59){
                /* Synthetic low ROM with SP in the mapped high page. */
                page(0,0xd4a000);
                for(unsigned j=0;j<n;j++)
                    mem_poke_byte(0xd4b900+j,mem_peek_byte(SRC+0x1900+j));
                word(wrb,0);word(wb,0);
                word(dst+0x2d0,0x191e);
                for(unsigned j=0;j<32;j++)mem_poke_byte(dst+0x3fd0+j,0xa5);
                if(mem_peek_byte(G+1)==0x59){
                    word(wrb+3,0);word(wb+3,0);
                    unsigned length=mem_peek_byte(G+26);
                    for(unsigned j=0;j<length;j++)mem_poke_byte(0xd4b800+j,0x2b);
                    mem_poke_byte(0xd4b800+length,0xc9);
                }
            }
        }
        port=mem_peek_byte(SRC+0x1901);
        if(begin==32 && mode==5 && mem_peek_byte(G+1)==0x59)port=9;
        unsigned latch=mem_peek_byte(G+4);
        mem_poke_byte(latches+port,latch);
        mem_poke_byte(link_byte,latch);
        word(reads+4*port,0xfffffd);
        mem_poke_byte(reads+4*port+3,0xff);
        hits=0;
    }
    if(!device && mutation==1)mem_poke_byte(dst+0x1900+n-1,0);
    if(mutation==2)word(wrb+9,0);
    if(mutation==3)word(rdb+9,0);
    if(mutation==4)word(rdb+6,0);
    word(SP,STOP);word(SP+3,G);word(SP+6,-budget);
    cpu.registers.SPL=SP;
    cpu.registers.IX=0x345678;
    cpu.registers.IY=0x654321;
    cpu.registers.MBASE=0xd2;
    cpu.IEF1=cpu.IEF2=cpu.IEF_wait=false;
    stage=0;room=budget;change=mutation;
    resample=compare==2 && begin && (end==5 || end==6)?4:0;
    cpu_flush(device?reset_pc:mode?ENTRY:fast,true);  /* Only enter from ADL. The block switches itself. */
    first=last=heads=starts=short_count=short_prefix=long_prefix=0;
    start=now();
}
static void result(void){
    if(!cpu.ADL || cpu.registers.MBASE!=0xd2 || cpu.registers.SPL!=SP+3 ||
       cpu.registers.IX!=0x345678 || cpu.registers.IY!=0x654321)fail("ABI mismatch");
    if(compare){
        printf("%u %u %u %llu ",id,hits,cpu.registers.HL&0xffffff,
               (unsigned long long)(now()-start));
        dump(G,52);dump(SRC+0x200,512);dump(dst+0x1ff,514);
        if(begin==32){
            dump(SRC+0x1900,32);
            if(mode==5 && mem_peek_byte(G+1)==0x59)dump(dst+0x3fd0,32);
        }
        dump(reads+4*port,4);putchar('\n');return;
    }
    printf("%u %llu %llu %u %u %u %u %u %u ",id,(unsigned long long)(now()-start),
           (unsigned long long)(last-first),heads,starts,short_count,short_prefix,
           long_prefix,cpu.registers.HL&0xffffff);
    dump(G,52);putchar(' ');dump(SRC+0x200,512);
    putchar(' ');dump(dst+0x1ff,514);
    putchar(' ');dump((dst^0x10000)+0x1ff,514);putchar('\n');
}
void v2_observe(void){
    unsigned pc=cpu.registers.PC;
    if(!active){
        if(pc!=frame || cpu.PREFIX || cpu.SUFFIX)return;
        if(sched_get_clock_rate(CLOCK_CPU)!=48000000)fail("unexpected CPU clock");
        mem_poke_byte(core,2);
        active=1;
        next_case();
        return;
    }
    if(now()-start>2000000 || cpu.NMI)fail("timeout or NMI");
    if(pc==STOP && !cpu.SUFFIX && !cpu.PREFIX){
        if(device && stage<2){
            word(SP,STOP);word(SP+3,G);
            cpu.registers.SPL=SP;
            if(compare==1)stage=1;
            if(stage==0 || resample){
                if(stage==1){
                    /* Sample a second path after the first was published.
                     * Compiler sampling is decimated by four. */
                    mem_poke_byte(G,13);
                    resample--;
                }
                stage=1;
                word(SP+6,room);
                cpu_flush(sample,true);
            }else{
                stage=2;
                if(change)mem_poke_byte(SRC+0x1901,0xab);
                if(compare && begin){
                    /* Change one assumption between sampling and dispatch.
                     * The control runner receives the same edit. */
                    if(end==1)mem_poke_byte(SRC+0x1900+(begin==32?2:begin-1),0x76);
                    if(end==2 && begin!=32)mem_poke_byte(G+22,4);
                    if(end==3)mem_poke_byte(SRC+0x2ff,0x80);
                    if(end==4){page(3,0xd56000);mem_poke_byte(dirty,1);}
                    if(end==5 || end==6)mem_poke_byte(G,end==5?0:13);
                    if(end==8)mem_poke_byte(SRC+0x1918,0x3d);
                    if(end==11)mem_poke_byte(SRC+0x1913,0xee);
                    if(end==9){
                        /* Replace the other banks after compilation.
                         * LD BC,1234h can straddle any page boundary. */
                        const unsigned bases[]={0xd4e000,0xd52000,SRC,0xd56000};
                        const unsigned code[]={1,0x34,0x12,0x76};
                        unsigned at=mem_peek_byte(SRC+0x1905) |
                                    (mem_peek_byte(SRC+0x1906)<<8);
                        for(unsigned i=0;i<4;i++)page(i,bases[i]);
                        mem_poke_byte(dirty,1);
                        for(unsigned i=0;i<4;i++,at=(at+1)&65535)
                            mem_poke_byte(bases[at>>14]+(at&16383),code[i]);
                    }
                }
                word(SP+6,-room);
                cpu.registers.IX=0x345678;
                cpu.registers.IY=0x654321;
                cpu_flush(fast,true);start=now();
            }
            return;
        }
        result();next_case();return;
    }
    if(device){
        if(stage!=2)return;
        if(compare && begin){
            if(begin==32){
                if(pc==linked || pc==scale || pc==leaf_push || pc==shift ||
                   pc==bulk || pc==tail || pc==subword ||
                   pc==push_af || pc==pop_af || pc==carry || pc==scan || pc==finish)hits++;
            }else if(pc==bit_exit || pc==or_exit)hits++;
            /* Count both native memory bit edits, excluding the fixed
             * handler and the branch block leading to this slot. */
            if(begin==16 && pc>=pool+15*320 && pc<pool+16*320 &&
               !cpu.PREFIX && !cpu.SUFFIX && mem_peek_byte(pc)==0xcb)hits++;
        }else if(compare && (pc==pool || pc==probe[0] || pc==probe[1] ||
                             pc==probe[2] || pc==probe[3]))hits++;
        if(pc==pool)heads++;
        if(pc==done_pc)starts++;
        if(!cpu.ADL)short_count++;
        if(pc>=pool && pc<pool+320 && cpu.SUFFIX && !cpu.L)short_prefix++;
        return;
    }
    if(!mode)return;
    if(pc<ENTRY || pc>=SRC)fail("escaped native block");
    if(pc>=begin && pc<end){
        if(cpu.ADL!=(mode!=3))fail("wrong body mode");
        if(cpu.SUFFIX){
            if(cpu.L)long_prefix++;else short_prefix++;
        }else if(!cpu.PREFIX){
            if(pc==begin && !heads++)first=now();
            starts++;
            if(!cpu.ADL)short_count++;
        }
    }
    if(pc==end && !cpu.PREFIX && !cpu.SUFFIX)last=now();
}
int main(int argc,char **argv){
    if(argc==4 && !strcmp(argv[3],"--plain"))compare=1;
    if(argc==4 && !strcmp(argv[3],"--kernels"))compare=2;
    device=compare || (argc==4 && !strcmp(argv[3],"--device"));
    if(argc!=3+(int)device || emu_load(EMU_DATA_IMAGE,argv[1])!=EMU_STATE_VALID)return 2;
    FILE *f=fopen(argv[2],"r");
    if(!f)return 3;
    char line[512],key[256];
    unsigned v;
    while(fgets(line,sizeof line,f)){
        if(sscanf(line,"%255s = %x",key,&v)!=2)continue;
        if(!strcmp(key,"_emu_on_frame"))frame=v;
        if(!strcmp(key,"_fast_dispatch"))fast=v;
        if(!strcmp(key,"_g_rdbase"))rdb=v;
        if(!strcmp(key,"_g_wrbase"))wrb=v;
        if(!strcmp(key,"_fast_read_bias"))rb=v;
        if(!strcmp(key,"_fast_write_bias"))wb=v;
        if(!strcmp(key,"_fetch_dirty"))dirty=v;
        if(!strcmp(key,"_g_emu_core"))core=v;
        if(!strcmp(key,"_jit_reset"))reset_pc=v;
        if(!strcmp(key,"_jit_sample"))sample=v;
        if(!strcmp(key,"_v2_pool"))pool=v;
        if(!strcmp(key,"_v2_bit_exit"))bit_exit=v;
        if(!strcmp(key,"_v2_or_exit"))or_exit=v;
        if(!strcmp(key,"_v2_finish"))finish=v;
        if(!strcmp(key,"_v2_carry"))carry=v;
        if(!strcmp(key,"_v2_compare"))scan=v;
        if(!strcmp(key,"v2_called"))linked=v;
        if(!strcmp(key,"_jit_pushpc"))leaf_push=v;
        if(!strcmp(key,"_v2_shift"))shift=v;
        if(!strcmp(key,"_v2_scale"))scale=v;
        if(!strcmp(key,"_v2_ldi"))bulk=v;
        if(!strcmp(key,"_v2_ret"))tail=v;
        if(!strcmp(key,"_jit_short_de"))subword=v;
        if(!strcmp(key,"_v2_save"))push_af=v;
        if(!strcmp(key,"_v2_restore"))pop_af=v;
        if(!strcmp(key,"_g_int_line"))int_line=v;
        if(!strcmp(key,"_jit_done"))done_pc=v;
        if(!strcmp(key,"_model"))model=v;
        if(!strcmp(key,"_g_portreg"))latches=v;
        if(!strcmp(key,"_g_link_data"))link_byte=v;
        if(!strcmp(key,"_g_port_reads"))reads=v;
        if(!strcmp(key,"v2_sample"))probe[0]=v;
        if(!strcmp(key,"v2_test_read"))probe[1]=v;
        if(!strcmp(key,"v2_move"))probe[2]=v;
        if(!strcmp(key,"v2_mask"))probe[3]=v;
    }
    fclose(f);
    if(!frame || !fast || !rdb || !wrb || !rb || !wb || !dirty || !core)return 4;
    if(device && (!reset_pc || !sample || !pool || !done_pc))return 6;
    if(compare && (!model || !latches || !link_byte || !reads ||
                   !probe[0] || !probe[1] || !probe[2] || !probe[3]))return 8;
    emu_set_run_rate(1000);
    emu_keypad_event(6,0,true);
    emu_run(50);
    emu_keypad_event(6,0,false);
    emu_run(30000);
    return 5;
}
