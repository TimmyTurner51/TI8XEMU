/* Headless CEmu differential test. Only writes to disposable, in-memory
 * calculator state. See tests/run_jit.py for the launch image contract. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cemu.h"
#include "mem.h"

void gui_console_clear(void){}
void gui_console_printf(const char *fmt,...){(void)fmt;}
void gui_console_err_printf(const char *fmt,...){(void)fmt;}
asic_rev_t gui_handle_reset(const boot_ver_t *b,asic_rev_t r,asic_rev_t d,
                            emu_device_t dev,bool *p){return ASIC_REV_AUTO;}

static unsigned checks_pc,pops_pc,chain,frame,mode,rdbase,read_bias,dirty;
static unsigned g,checkpoints,retchecks,retpops,joins;
static FILE *out;
static void host_pointer(unsigned addr,unsigned ptr){
    mem_poke_byte(dirty,1);
    for(unsigned j=0;j<3;j++)mem_poke_byte(addr+j,ptr>>(8*j));
}
static void run_case(void){
    enum { N=112, GROUPS=9 };
    unsigned i=checkpoints/N,k=checkpoints%N;
    static unsigned stack,pops,bank1,bias1;
    bool dyn=mem_peek_byte(mode)==1;
    if(checkpoints){
        unsigned last=(checkpoints-1)%N;
        for(unsigned j=0;j<48;j++)fputc(mem_peek_byte(g+j),out);
        fputc(mem_peek_byte(stack),out);
        fputc(mem_peek_byte(stack+1),out);
        if(dyn && checkpoints<=8*N && last==99 && retpops==pops){
            fprintf(stderr,"no hit case %u checks=%u pops=%u\n",checkpoints,retchecks,retpops);
            exit(99);
        }
        if(last>=100 && pops!=retpops){fprintf(stderr,"false hit %u\n",checkpoints);exit(98);}
        if(last==111){
            host_pointer(rdbase+3,bank1);
            host_pointer(read_bias+3,bias1);
        }
    }else{
        bank1=mem_peek_long(rdbase+3);
        bias1=mem_peek_long(read_bias+3);
    }
    if(i==GROUPS){
        fprintf(stderr,"GUARD %d cases checks=%u pops=%u\n",checkpoints,retchecks,retpops);
        fprintf(stderr,"Multi-jump entries %u\n",joins);
        if(fclose(out) || (dyn && !joins))exit(97);
        exit(0);
    }
    unsigned ram=mem_peek_long(rdbase+9),rom=mem_peek_long(rdbase);
    unsigned pc=0x3200+48*i,caller=(i&1)?0x5100+i*16:0x2100+i*16;
    unsigned char code[9][12]={
        {0x78,0x81,0x57,0xc9},{0x2b,0x2b,0x2b,0xc9},
        {0x3a,0x21,0xc1,0xa7,0xc9},{0x7e,0x80,0xc9},
        {0x01,0x34,0x12,0x11,0xcd,0xab,0xc9},{0x78,0x81,0xcb,0x00,0x89,0xc9},
        {0x2b,0x2b,0x2b,0x2b,0xc9},{0x3a,0x21,0xc1,0xe6,0x1f,0xc9}};
    unsigned char follow[]={0xcd,pc,pc>>8,0x58,0x82,0x47,0x76,0x76};
    if(i==2 || i==7){follow[3]=0x20;follow[4]=1;follow[5]=0x76;}
    if(i==6){follow[3]=0xe6;follow[4]=31;follow[5]=0xed;follow[6]=0x52;}
    if(i==4){follow[3]=0xeb;follow[4]=0x41;follow[5]=0x4b;}
    for(unsigned j=0;j<12;j++)mem_poke_byte(rom+pc+j,code[i][j]);
    unsigned dst=(caller>=0x4000?bank1:rom)+(caller&16383);
    for(unsigned j=0;j<sizeof follow;j++)mem_poke_byte(dst+j,follow[j]);
    if(k==111 && (i&1)){
        host_pointer(rdbase+3,ram);
        host_pointer(read_bias+3,ram-0x4000);
        mem_poke_byte(ram+0x1103+i*16,0x76);
    }
    /* Exercise low and high byte mismatches, two stack boundaries,
     * a same-PC remap and a carry across the low byte of SP. */
    unsigned word=caller+3,sp=k==110?0xfffe:k==109?0xbffe:0xc0ff;
    if(k>=100 && k<=108)word=0x2340+k;
    if(k==111 && !(i&1))word=caller+0x103;
    if(word!=caller+3)mem_poke_byte(rom+word,0x76);
    stack=mem_peek_long(rdbase+3*(sp>>14))+(sp&16383);
    mem_poke_byte(stack,word);mem_poke_byte(stack+1,word>>8);
    mem_poke_byte(ram+0x121,k&1?0:k);
    unsigned budget=k==0?10:k>=99?100:k;
    if(k==0){
        mem_poke_byte(rom+0x3440,0xc3);mem_poke_byte(rom+0x3441,caller);
        mem_poke_byte(rom+0x3442,caller>>8);pc=0x3440;
    }
    if(i==8){
        /* Warm the parent, then sweep the budget across three jumps.
         * LD B,B must become NOP on eZ80. Each arm consumes a result
         * from its predecessor and leaves fresh flags. */
        unsigned entry=0x3790;
        unsigned char jumps[]={
            0x40,0x80,0x18,4,0,0,0,0,
            0x57,0x81,0xc3,0xa0,0x37,0,0,0,
            0x5f,0x82,0x18,4,0,0,0,0,
            0x47,0x83,0x76
        };
        for(unsigned j=0;j<sizeof jumps;j++)mem_poke_byte(rom+entry+j,jumps[j]);
        pc=entry;
        if(k<8){
            mem_poke_byte(rom+0x3440,0xc3);mem_poke_byte(rom+0x3441,entry);
            mem_poke_byte(rom+0x3442,entry>>8);pc=0x3440;budget=10;
        }else budget=k-7;
    }
    unsigned char state[52]={0};
    state[0]=pc;state[1]=pc>>8;state[2]=sp;state[3]=sp>>8;
    for(unsigned j=4;j<12;j++)state[j]=k*(5*j+7)+i*53;
    state[10]=0xc1;state[11]=0x21;
    state[27]=k*41;state[30]=1;state[34]=255;
    state[36]=10000-budget;state[37]=(10000-budget)>>8;
    for(unsigned j=0;j<52;j++)mem_poke_byte(g+j,state[j]);
    checkpoints++;pops=retpops;
}
void observe_jit(unsigned pc){
    if(pc==frame)run_case();
    if(pc==checks_pc)retchecks++;
    if(pc==pops_pc)retpops++;
    if(pc>=chain && pc<chain+12*128 && (pc-chain)%128==0 &&
       checkpoints>8*112){
        /* Require all three successors in a single compiled body. */
        static const unsigned char arm[]={0x57,0x81,0x5f,0x82,0x47,0x83,0xc9};
        for(unsigned j=0;j<sizeof arm;j++)if(mem_peek_byte(pc+j)!=arm[j])return;
        joins++;
    }
}

int main(int argc,char **argv){
    if(argc!=5 || emu_load(EMU_DATA_IMAGE,argv[1]))return 2;
    emu_set_run_rate(1000);
    FILE *map=fopen(argv[2],"r");
    if(!map)return 3;
    char line[512],sym[256];
    unsigned addr,sync=0;
    while(fgets(line,sizeof line,map)){
        if(sscanf(line,"%255s = %x",sym,&addr)!=2)continue;
        if(!strcmp(sym,"_jit_retcheck"))checks_pc=addr;
        if(!strcmp(sym,"_jit_retpop"))pops_pc=addr;
        if(!strcmp(sym,"_jit_chain"))chain=addr;
        if(!strcmp(sym,"_g_rdbase"))rdbase=addr;
        if(!strcmp(sym,"_fast_read_bias"))read_bias=addr;
        if(!strcmp(sym,"_fetch_dirty"))dirty=addr;
        if(!strcmp(sym,"_g_emu_core"))mode=addr;
        if(!strcmp(sym,"_g_sync"))sync=addr;
        if(!strcmp(sym,"_emu_on_frame"))frame=addr;
    }
    fclose(map);
    if(!frame || !mode || !sync || !checks_pc || !pops_pc ||
       !chain || !read_bias || !dirty || !rdbase)return 4;
    /* The CPU record lives on the CE stack before Start Emulator. */
    for(unsigned i=0xd1a000;i<0xd30000;i++){
        if(!mem_peek_short(i) && mem_peek_long(i+2)==0xffffff &&
           mem_peek_byte(i+5)==255 && mem_peek_byte(i+30)==1 &&
           mem_peek_byte(i+34)==255 && !mem_peek_long(i+36) &&
           !mem_peek_byte(i+39) && mem_peek_short(i+52)==257)g=i;
    }
    if(!g || !(out=fopen(argv[4],"wb")))return 5;
    mem_poke_byte(mode,atoi(argv[3]));
    mem_poke_byte(sync,0);
    emu_keypad_event(6,0,true);
    emu_run(50);
    emu_keypad_event(6,0,false);
    emu_run(135000);
    return 6;
}
