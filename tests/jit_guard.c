/* Headless CEmu differential test. Only writes to disposable, in-memory
 * calculator state. See tests/run_jit.py for the launch image contract. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cemu.h"
#include "../src/jit_layout.h"
#include "cpu.h"
#include "mem.h"

void gui_console_clear(void){}
void gui_console_printf(const char *fmt,...){(void)fmt;}
void gui_console_err_printf(const char *fmt,...){(void)fmt;}
asic_rev_t gui_handle_reset(const boot_ver_t *b,asic_rev_t r,asic_rev_t d,
                            emu_device_t dev,bool *p){return ASIC_REV_AUTO;}

static unsigned checks_pc,pops_pc,chain,frame,mode,rdbase,read_bias,write_base,dirty;
static unsigned g,checkpoints,retchecks,retpops,joins;
static FILE *out;
#ifdef TI8XEMU_TRACE
extern void trace_begin(unsigned);
extern void trace_end(const char *);
static const char *trace_file;
#endif
static void host_pointer(unsigned addr,unsigned ptr){
    mem_poke_byte(dirty,1);
    for(unsigned j=0;j<3;j++)mem_poke_byte(addr+j,ptr>>(8*j));
}
#include "repeat_kernels.h"

/* Warm a RAM parent and its predicted successor, then edit one byte.
 * Sweep both 16-byte windows, including the opcode, JP condition and
 * target. Also check short children and writes to the next opcode. */
enum { BASE_CASES=9*112, PHASES=10, EDITS=37 };
static unsigned guards,successor,drop,parents,children,drops,write_bias;
static uint64_t check_start,guard_cycles;
static unsigned timed_checks;
/* A single sample at any of the five instruction boundaries must be
 * enough to publish either loop. Then edit the logic opcode in place. */
static unsigned stride_pc,stride_hits,stride_entry_pc,stride_entries,stride_next_pc,stride_iterations;

/* Change opcodes, addresses and data at the same guest PC. Sample
 * either side of each retirement, including the long-budget word path.
 * Code at FFFD wraps through slot zero. Only the disposable image changes. */
static unsigned rotate_pc,rotations,pair_pc,test_pc,branch_pc,mask_pc,pair_hits,test_hits,branch_hits,mask_hits;
static unsigned stride_body,scale_body,compare_hits,store_hits,inline_pc,inline_hits;
static void successor_case(unsigned n){
    static const unsigned ticks[]={1,10,11,12,13,14,16,17,18,19,20,21,
                                   25,26,27,28,29,35,36,37,47,256,257,500};
    static const unsigned char code[][20]={
        {0x2a,0,0x85,0x11,1,0x80,0x19,0x76},
        {0x2a,0,0x85,0xed,0x5b,2,0x85,0x19,0x76},
        {0x2a,0xff,0xbf,0xed,0x5b,0xff,0xff,0x19,0x76},
        {0x2a,0,0x85,0xed,0x4b,2,0x85,0x19,0x76},
        {0x2a,0,0x85,0x11,1,0x80,0x09,0x76},
        {0x3a,0,0x85,0xbe,0x28,1,0x04,0x76},
        {0x3a,0,0x85,0xbe,0x20,1,0x04,0x76},
        {0x3a,0,0x85,0xb7,0x28,1,0x04,0x76},
        {0x3a,0,0x85,0xa7,0x20,1,0x04,0x76},
        {0xdb,0x45,0xe6,3,0x20,1,0x04,0x76},
        {0xdb,0x45,0xe6,0,0x28,1,0x04,0x76},
        {0xdb,0x45,0xf6,3,0x20,1,0x04,0x76},
        {0x19,0x3a,0,0x85,0xbe,0x28,1,0x04,0x76},
        {0x19,0x3a,0,0x85,0xbe,0x20,1,0x04,0x76},
        {0x19,0x3a,0,0x85,0xb7,0x20,1,0x04,0x76},
        {0x17,0x38,2,0x1c,0x68,0x10,0xf9,0x76},
        {0x17,0x38,2,0x1c,0x68,0x10,0xf9,0x76},
        {0x17,0x38,1,0x1c,0x68,0x10,0xf9,0x76},
        /* Taken, fallthrough, edited suffix and backwards branch.
         * Then distinct, overlapping, edited and split word operands. */
        {0x19,0x3a,0x0,0x85,0xbe,0x28,0x7,0xe,0x3,0xb7,0xed,0x42,0x18,0x0,0x76},
        {0x19,0x3a,0x0,0x85,0xbe,0x28,0x7,0xe,0xfa,0xb7,0xed,0x42,0x18,0x1,0x4,0x76},
        {0x19,0x3a,0x0,0x85,0xbe,0x28,0x7,0xe,0xfa,0xb7,0xed,0x52,0x18,0x0,0x76},
        {0x19,0x3a,0x0,0x85,0xbe,0x28,0x7,0xe,0x5,0xb7,0xed,0x42,0x18,0xf2,0x76},
        {0x29,0x19,0x29,0x22,0x4,0x85,0x29,0xed,0x5b,0x0,0x85,0xb7,0xed,0x52,0x22,0x6,0x85,0x76},
        {0x29,0x19,0x29,0x22,0x4,0x85,0x29,0xed,0x5b,0x4,0x85,0xb7,0xed,0x52,0x22,0x6,0x85,0x76},
        {0x29,0x19,0x29,0x22,0x4,0x85,0x29,0xed,0x5b,0x4,0x85,0xb7,0xed,0x42,0x22,0x6,0x85,0x76},
        {0x29,0x19,0x29,0x22,0x4,0x85,0x29,0xed,0x5b,0xff,0xbf,0xb7,0xed,0x52,0x22,0x6,0x85,0x76},
        {0x19,0x3a,0x0,0x85,0xbe,0x28,0x7,0xe,0x3,0xb7,0xed,0x42,0x18,0xe9,0x76},
        {0x19,0x3a,0x0,0x85,0xbe,0x28,0x7,0xe,0x3,0xb7,0xed,0x42,0x18,0xe9,0x76},
        {0x22,0,0x85,0x21,0,0,0x2a,0,0x85,0x76}
    };
    enum { WINDOWS=sizeof ticks/sizeof *ticks, TOTAL=4*WINDOWS*(sizeof code/sizeof *code) };
    if(n){
        unsigned prev=(n-1)/(4*WINDOWS);
        int store=prev>=22 && prev<26;
        for(unsigned j=0;j<(store?46:48);j++)fputc(mem_peek_byte(g+j),out);
        if(store){
            unsigned ram=mem_peek_long(rdbase+6);
            for(unsigned j=4;j<8;j++)fputc(mem_peek_byte(ram+0x500+j),out);
        }else if(prev==26 || prev==27){
            unsigned top=mem_peek_long(rdbase+9)+0x3fce;
            fputc(mem_peek_byte(top),out);
            fputc(mem_peek_byte(top+1),out);
        }else{
            fputc(mem_peek_byte(counters+4*0x45),out);
            fputc(mem_peek_byte(counters+4*0x45+1),out);
        }
    }
    if(n==TOTAL){
        fprintf(stderr,"Profile paths inline rejects %u store %u inline %u\n",compare_hits,store_hits,inline_hits);
        if(mem_peek_byte(mode) && ((inline_pc && !inline_hits)||(stride_body && !compare_hits)||(scale_body && !store_hits)))exit(89);
        fprintf(stderr,"Successors %u cases, word %u test %u branch %u mask %u rotate %u\n",
                TOTAL,pair_hits,test_hits,branch_hits,mask_hits,rotations);
        if(mem_peek_byte(mode) && (!rotations || !pair_hits || !test_hits || !branch_hits || !mask_hits))exit(91);
#ifdef TI8XEMU_TRACE
        trace_end(trace_file);
#endif
        if(fclose(out))exit(96);
        if(mem_peek_byte(mode)==1){native_case();return;}
        exit(0);
    }
    unsigned kind=n/(4*WINDOWS),variant=n%4,t=ticks[n/4%WINDOWS];
    unsigned pc=(unsigned[]){0xdc80,0x3520,0xfffd,0xde20}[variant];
    for(unsigned j=0;j<sizeof *code;j++){
        unsigned a=(pc+j)&65535;
        mem_poke_byte(mem_peek_long(rdbase+3*(a>>14))+(a&16383),code[kind][j]);
    }
    unsigned ram=mem_peek_long(rdbase+6);
    mem_poke_byte(ram+0x500,variant?0xa8:0);
    mem_poke_byte(ram+0x501,0xff);mem_poke_byte(ram+0x502,0xa8);mem_poke_byte(ram+0x503,0x81);
    mem_poke_byte(latches+0x45,0x2b);
    native_word(counters+4*0x45,0xff);
    unsigned char state[52]={pc,pc>>8,0xd0,0xff,0x77,0xf1,0x5e,0xfe,3,1,0x85,2};
    mem_poke_byte(ram+0x803,0xa8);
    if(kind==28){
        /* Alternate RAM pages, including a read-only window and a
         * null fast bias. A stale cached pointer gives the wrong HL. */
        unsigned other=mem_peek_long(rdbase+9);
        unsigned page=variant&1?other:other+0x4000;
        host_pointer(rdbase+6,page);
        host_pointer(read_bias+6,variant==2?0:page-0x8000);
        host_pointer(write_base+6,variant==1?0:page);
        host_pointer(write_bias+6,variant==1?0:page-0x8000);
        mem_poke_byte(page+0x500,variant+1);
        mem_poke_byte(page+0x501,0x61);
        mem_poke_byte((page==other?other+0x4000:other)+0x500,0xa3);
    }else if(kind>=18){
        if(kind!=18)mem_poke_byte(ram+0x803,0);
        if(kind>=26){
            /* An inlineable decrement leaf and a version changed in place.
             * Observe the abandoned CALL word after the guest RET. */
            unsigned char head[]={0x7e,0xcd,0x20,0x32,0xe6,0x1f,0xed,0x52,0x76};
            for(unsigned j=0;j<sizeof head;j++){
                unsigned a=(pc-9+j)&65535;
                mem_poke_byte(mem_peek_long(rdbase+3*(a>>14))+(a&16383),head[j]);
            }
            for(unsigned j=0;j<7;j++)
                mem_poke_byte(mem_peek_long(rdbase)+0x3220+j,j==6?0xc9:j==3&&kind==27?0x23:0x2b);
            unsigned top=mem_peek_long(rdbase+9)+0x3fce;
            mem_poke_byte(top,0);mem_poke_byte(top+1,0);
        }else if(kind>=22){
            for(unsigned j=4;j<8;j++)mem_poke_byte(ram+0x500+j,0x27+j);
            state[10]=variant==3?0xff:0x81;
        }
    }else if(kind>=15){
        state[4]=variant==3?0xfe:0xff;
        state[5]=kind==16?0xfe:0xc5;
        state[6]=kind==16?1:8;
    }
    state[27]=0xfe;state[30]=1;state[34]=255;
    state[36]=10000-t;state[37]=(10000-t)>>8;
    for(unsigned j=0;j<52;j++)mem_poke_byte(g+j,state[j]);
    checkpoints++;
}

/* Exercise the same synthetic program through the reference CPU,
 * fixed dispatcher and JIT. End the slice before, on and after each
 * possible repeated decimal iteration. Include all eight output bytes
 * as four adjacent pairs across otherwise identical replays. */
static void decimal_case(unsigned n){
    static const unsigned budgets[]={291,292,293,301,302,306,307,597,598,599,903,904,905,1209,1210,1500};
    unsigned ram=mem_peek_long(rdbase+6),rom=mem_peek_long(rdbase);
    if(n && n<=256){
        unsigned q=ram+0x160+2*((n-1)%4);
        for(unsigned j=0;j<48;j++)fputc(mem_peek_byte(g+j),out);
        fputc(mem_peek_byte(q),out);fputc(mem_peek_byte(q+1),out);
    }
    if(n>=256){successor_case(n-256);return;}
    unsigned t=budgets[(n/4)%16],variant=n/64;
    decimal_program(rom,0x3620,variant!=0,-1);
    mem_poke_byte(rom+0x3620+58,0x76);
    native_word(decimal_pc,0x3622);
    for(unsigned j=0;j<8;j++){
        mem_poke_byte(ram+0x140+j,j==7?0x02:0);
        mem_poke_byte(ram+0x160+j,j==7?variant*3:0);
    }
    unsigned char state[52]={0x21,0x36,0xd0,0xff,0x77,0xf1,0x5e,0xfe};
    state[27]=0xf7;state[30]=1;state[34]=255;
    state[36]=10000-t;state[37]=(10000-t)>>8;
    for(unsigned j=0;j<52;j++)mem_poke_byte(g+j,state[j]);
    checkpoints++;
}

/* End a slice inside a setup, at its boundary, or during LDIR.
 * Compare four bytes of stack residue and four destination bytes,
 * including a sentinel. Change the tail in place between cases. */
static unsigned chain_add_pc,chain_pop_pc,copy_exit_pc,ldir_pc,chain_pops,chain_copies;
static unsigned mapped_copy_pc,index_back_pc,copy_probe,copy_mask;
static bool live_copy;
static unsigned push_try_pc,io_send_pc,next_op_pc,push_io,out_iter_pc,out_iterations;
static unsigned scale_pc,quotient_pc,scaled,divided,leaf_done_pc,leaf_hits;
static unsigned sub_bc,sub_de,hits_bc,hits_de,hits_imm,sub_case;
static bool stack_testing,after_setup,after_add,after_push;
/* Source, destination, count. Include overlap in both directions,
 * crossings within and between banks, wrap, and rewritten opcodes. */
static const unsigned copy_cases[][3]={
    {0xc3fe,0x82ff,3},{0x83fe,0xc2fe,3},{0x82fe,0x82ff,3},
    {0xc300,0xc2ff,3},{0xbffe,0x8300,3},{0x8320,0xbfff,3},
    {0xfffe,0x8300,3},{0xc330,0x8300,0},{0x8330,0x8300,0x101},
    {0x8320,0xdc00,3},{0x8320,0xdc02,3},{0x8320,0xdbff,3},
    /* Each setup variant must pass the right count, source and
     * destination to LDIR, including when the copy guard declines. */
    {0xc3fe,0x82ff,3},{0x82fe,0x82ff,3},{0xc301,0xc2ff,3},
    {0xbffe,0x82ff,3},{0x8300,0xbfff,3},{0xfffe,0x82ff,3},
    {0x8320,0xdc12,3},{0x8320,0xdc13,3},{0x8320,0xdc1c,3}
};
static unsigned physical(unsigned a){
    return mem_peek_long(rdbase+3*(a>>14))+(a&16383);
}
static void stack_case(unsigned n){
    static const unsigned limits[]={
        16,20,21,22,27,28,31,32,37,38,41,42,43,48,49,58,103,113,193,194,195,214,215,251,252,253,270,330,
        65,66,70,71,72,136,137,141,142,143,212,213,33,34,746,747,748,749,800,999
    };
    static const unsigned char program[][32]={
        {0xe5,0x2a,0,0x85,0xed,0x5b,2,0x85,0x19,0x11,2,0,0x19,1,3,0,0xeb,0xe1,0xed,0xb0,0x76},
        {0xe5,0x2a,0,0x85,0xed,0x5b,2,0x85,0x19,0x11,2,0,0x19,0xed,0x4b,4,0x85,0xeb,0xe1,0xed,0xb0,0x76},
        {0xe5,0x2a,0,0x85,0xed,0x5b,2,0x85,0x19,0xed,0x5b,6,0x85,0x19,
         0xe5,0x2a,8,0x85,0xed,0x5b,10,0x85,0xb7,0xed,0x52,0xd1,0xe3,0xc1,0xed,0xb0,0x76},
        {0xf5,0xed,0x5b,2,0x85,0x19,0xf1,0x76},
        {0xed,0x5b,2,0x85,0x19,0xf1,0x76},
        {0xed,0xa3,0x19,0xf1,0x76},
        {0xf5,0x11,0xff,0x12,0xed,0xa3,0x19,0xf1,0x76},
        {0xf5,0x11,0xff,0x12,0xed,0x5b,2,0x85,0x19,0xf1,0x76},
        {0xf5,0x11,0xff,0x12,0x19,0xf1,0x76},
        /* The push replaces the next operand or the opcode itself. */
        {0xf5,0x11,0x99,0x30,0xed,0xa3,0x19,0xf1,0x76},
        {0xf5,0x11,0x99,0x30,0xed,0xa3,0x19,0xf1,0x76},
        /* AF is saved across stride arithmetic. Exercise the taken and
         * final branch, descending reads, and edited ADD and back edge. */
        {0xf5,0x11,11,0,0xed,0xa3,0x19,0xf1,0x10,0xf6,0x76},
        {0xf5,0x11,0xfe,0xff,0xed,0xa3,0x19,0xf1,0x10,0xf6,0x76},
        {0xf5,0x11,0,0,0xed,0xa3,0x19,0xf1,0x10,0xf6,0x76},
        {0xf5,0x11,11,0,0xed,0xa3,0x09,0xf1,0x10,0xf6,0x76},
        {0xf5,0x11,11,0,0xed,0xa3,0x19,0xf1,0x10,0,0x76},
        {0x29,0x19,0x29,0x76},
        {0x29,0x17,0xb9,0x38,2,0x91,0x2c,0x10,0xf7,0x76},
        {0x29,0x17,0xb9,0x38,2,0x91,0x2c,0x10,0xf7,0x76},
        {0x29,0x17,0xb9,0x38,2,0x91,0x2c,0x10,0,0x76},
        {0xcd,0x72,0x36,0x76},
        /* Odd and zero B wrap. Cross FFFF on the source increment,
         * and require a fallback when PUSH wraps SP onto FFFE. */
        {0xf5,0x11,0,0,0xed,0xa3,0x19,0xf1,0x10,0xf6,0x76},
        {0xf5,0x11,0,0,0xed,0xa3,0x19,0xf1,0x10,0xf6,0x76},
        {0xf5,0x11,0,0,0xed,0xa3,0x19,0xf1,0x10,0xf6,0x76},
        /* Sample an interior instruction on the first visit. Subsequent
         * entries must compute a live subtraction and branch at the
         * correct deadline, including after an operand edit in RAM. */
        {0xeb,0x21,0xff,0x12,0xb7,0xed,0x52,0xda,0x4b,0xdc,0x0c,0x76},
        {0x0e,3,0xb7,0xed,0x42,0x18,1,0x0c,0x76},
        /* Existing immediate ALU path shares the short word exit. */
        {0xe6,31,0xed,0x52,0xd8,0x76}
    };
    enum { WINDOWS=sizeof limits/sizeof limits[0], PROGRAMS=sizeof program/sizeof program[0],
           TOTAL=(PROGRAMS+sizeof copy_cases/sizeof copy_cases[0])*WINDOWS*4 };
    if(n>TOTAL){decimal_case(n-TOTAL);return;}
    unsigned ram=mem_peek_long(rdbase+9),data=ram+16384;
    if(n){
        for(unsigned j=0;j<48;j++)fputc(mem_peek_byte(g+j),out);
        unsigned pair=(n-1)%4;
        unsigned prior=(n-1)/(4*WINDOWS);
        unsigned base=prior==9 || prior==10?0x1c00:prior==23?0x3ffc:0x3fcc;
        unsigned addr=pair<2?ram+base+2*pair:data+0x260+2*(pair-2);
        if(prior>=PROGRAMS){
            unsigned at=copy_cases[prior-PROGRAMS][1]+pair*2;
            fputc(mem_peek_byte(physical(at)),out);
            fputc(mem_peek_byte(physical(at+1)),out);
        }else{
            if(((prior>=11 && prior<16) || (prior>=21 && prior<=23)) && pair>=2)addr=fb+2*(pair-2);
            fputc(mem_peek_byte(addr),out);fputc(mem_peek_byte(addr+1),out);
        }
    }
    stack_testing=n<TOTAL;after_setup=after_add=after_push=false;
    copy_probe=0;live_copy=false;
    if(n==TOTAL){
        fprintf(stderr,"Stack chains POP %u copy %u OUTI %u\n",chain_pops,chain_copies,push_io);
        fprintf(stderr,"Native output iterations %u\n",out_iterations);
        fprintf(stderr,"Scale and divide hits %u %u\n",scaled,divided);
        fprintf(stderr,"Pointer leaf completions %u\n",leaf_hits);
        fprintf(stderr,"Native word blocks BC %u DE %u immediate %u\n",hits_bc,hits_de,hits_imm);
        if(mem_peek_byte(mode)==1 && (!leaf_hits || !hits_bc || !hits_de || !hits_imm))exit(95);
        /* All three setup variants must reach the native transfer,
         * not merely produce correct bytes by falling back. */
        if(mem_peek_byte(mode) && copy_mask!=7)exit(94);
        if(mem_peek_byte(mode) && (!scaled || !divided))exit(96);
        if(mem_peek_byte(mode) && (!chain_pops || !chain_copies || !push_io || !out_iterations))exit(97);
        decimal_case(0);return;
    }
    unsigned kind=n/(4*WINDOWS),budget=limits[(n/4)%WINDOWS];
    sub_case=kind;
    host_pointer(rdbase+6,data);host_pointer(read_bias+6,data-0x8000);
    host_pointer(write_base+6,data);host_pointer(write_bias+6,data-0x8000);
    if(kind<PROGRAMS)for(unsigned j=0;j<sizeof program[0];j++)
        mem_poke_byte(ram+0x1c00+j,program[kind][j]);
    for(unsigned j=0;j<6;j++)mem_poke_byte(ram+0x3fcc+j,0xbd+j);
    for(unsigned j=0;j<4;j++){
        mem_poke_byte(data+0x370+j,0xaa+j);
        mem_poke_byte(data+0x260+j,0x11+j);
    }
    static const unsigned words[]={0x825b,3,3,2,0x102,0xff};
    for(unsigned j=0;j<6;j++)native_word(data+0x500+j*2,words[j]);
    unsigned char state[52]={0,0xdc,0xd0,0xff,0x23,0x95,0x02,0x18,0x12,0xff,0x83,0x70};
    if(kind>=PROGRAMS){
        const unsigned *v=copy_cases[kind-PROGRAMS];
        if(kind-PROGRAMS>=12)copy_probe=1+(kind-PROGRAMS-12);
        for(unsigned j=0;j<8;j++)mem_poke_byte(physical(v[1]+j),0x50+j);
        for(unsigned j=0;j<8 && v[0]+j<=65535;j++)
            mem_poke_byte(physical(v[0]+j),v[1]>=0xdbff?0x76:0xa1+j);
        if(kind-PROGRAMS<12){
            mem_poke_byte(ram+0x1c00,0xed);mem_poke_byte(ram+0x1c01,0xb0);
            mem_poke_byte(ram+0x1c02,0x76);
            state[6]=v[2]>>8;state[7]=v[2];
        }else{
            unsigned shape=(kind-PROGRAMS)%3;
            for(unsigned j=0;j<sizeof program[0];j++)
                mem_poke_byte(ram+0x1c00+j,program[shape][j]);
            mem_poke_byte(data+0x500,v[1]-5);
            mem_poke_byte(data+0x501,(v[1]-5)>>8);
        }
        state[8]=v[1]>>8;state[9]=v[1];
        state[10]=v[0]>>8;state[11]=v[0];
    }else if(kind>=24){
        unsigned visit=n%(WINDOWS*4);
        state[4]=n*17;state[5]=n*11;
        state[8]=n>>3;state[9]=n*13;
        state[10]=n*3;state[11]=n*7;
        if(kind==24){
            state[0]=0x40;
            for(unsigned j=0;j<sizeof program[0];j++)mem_poke_byte(ram+0x1c40+j,program[kind][j]);
            if(!visit)budget=14;
            if(visit>=WINDOWS*2)mem_poke_byte(ram+0x1c42,0x01);
        }else if(kind==25){
            unsigned rom=mem_peek_long(rdbase);
            for(unsigned j=0;j<sizeof program[0];j++)mem_poke_byte(rom+0x3690+j,program[kind][j]);
            if(!visit)budget=7;
            state[0]=0x90;state[1]=0x36;
        }else{
            unsigned rom=mem_peek_long(rdbase);
            mem_poke_byte(rom+0x36cf,0);
            for(unsigned j=0;j<sizeof program[0];j++)mem_poke_byte(rom+0x36d0+j,program[kind][j]);
            state[0]=0xcf;state[1]=0x36;
            if(!visit)budget=4;
            native_word(ram+0x3fd0,0x36d5);
        }
    }else if(kind==20){
        /* The callee begins two instructions into an eight-DEC ladder.
         * Test the actual CALL target, the return word and short slices. */
        unsigned rom=mem_peek_long(rdbase);
        for(unsigned j=0;j<8;j++)mem_poke_byte(rom+0x3670+j,0x2b);
        mem_poke_byte(rom+0x3678,0xc9);
        for(unsigned j=0;j<4;j++)mem_poke_byte(rom+0x36b0+j,program[kind][j]);
        state[0]=0xb0;state[1]=0x36;
        state[10]=0;state[11]=n&7;
    }else if(kind>=16 && kind<=19){
        state[4]=n*17;state[5]=n*7;
        state[6]=kind==17?16:1+n%16;
        state[7]=kind==17?0:n*53;
        state[8]=n>>3;state[9]=n*11;
        state[10]=n*13;state[11]=n*19;
    }else if(kind>=11){
        state[6]=kind==12?4:kind==13?2:8;
        if(kind>=21){
            state[6]=kind==21?0:1;
            if(kind==23)state[2]=state[3]=0;
            state[10]=state[11]=0xff;
            for(unsigned j=0;j<4;j++)mem_poke_byte(ram+0x3ffc+j,0x55+j);
        }
        state[7]=17;
        mem_poke_byte(lword,1);mem_poke_byte(lgray,kind&1);mem_poke_byte(lenable,1);
        mem_poke_byte(lcursor,3);mem_poke_byte(lx,0);mem_poke_byte(ly,0);
        for(unsigned j=0;j<4;j++){
            mem_poke_byte(fb+j,0);
            mem_poke_byte(data+0x370+j*12,0x91+j);
            mem_poke_byte(data+0x36f-j,0x21+j);
        }
    }else if(kind>=9){
        state[2]=3;state[3]=0xdc;
        state[5]=kind==9?0x11:0x76;
    }
    state[27]=0xfc;state[30]=1;state[34]=255;
    state[36]=10000-budget;state[37]=(10000-budget)>>8;
    for(unsigned j=0;j<52;j++)mem_poke_byte(g+j,state[j]);
    checkpoints++;
}

/* Vary both the physical RAM backing and the word address, including
 * a split at BFFF. Record both bytes after each guest instruction. */
static void word_case(unsigned n){
    static const unsigned at[]={0x8000,0x81ff,0xbeff,0xbf00,0xbffe,0xbfff};
    static unsigned low,high;
    if(n>24){stack_case(n-24);return;}
    if(n){
        for(unsigned j=0;j<48;j++)fputc(mem_peek_byte(g+j),out);
        fputc(mem_peek_byte(low),out);fputc(mem_peek_byte(high),out);
    }
    if(n==24){stack_case(0);return;}
    unsigned ram=mem_peek_long(rdbase+9),data=ram+(n&1)*16384;
    unsigned addr=at[n/4];
    host_pointer(rdbase+6,data);host_pointer(read_bias+6,data-0x8000);
    host_pointer(write_base+6,data);host_pointer(write_bias+6,data-0x8000);
    low=data+addr-0x8000;high=addr==0xbfff?ram:low+1;
    mem_poke_byte(low,n+1);mem_poke_byte(high,n+17);
    unsigned char code[]={n&2?0x22:0x2a,addr,addr>>8,0x76};
    for(unsigned j=0;j<sizeof code;j++)mem_poke_byte(ram+0x1a00+j,code[j]);
    unsigned char state[52]={0};
    state[1]=0xda;state[2]=0xd0;state[3]=0xff;
    state[10]=0x34;state[11]=0x67;state[30]=1;state[34]=255;
    state[36]=(10000-16)&255;state[37]=(10000-16)>>8;
    for(unsigned j=0;j<52;j++)mem_poke_byte(g+j,state[j]);
    checkpoints++;
}

/* Execute each pair, replace its second byte in place, and check the
 * instruction boundary with short budgets. A longer slice takes the
 * direct edge and then halts. The output includes a possible DE store. */
static void family_case(unsigned n){
    static const unsigned char pairs[][2]={{0x54,0x5d},{0x7c,0xb5},{0x27,0x12}};
    static const unsigned budget[]={1,4,5,8,11,257};
    unsigned ram=mem_peek_long(rdbase+9),data=mem_peek_long(rdbase+6);
    if(n>576){word_case(n-576);return;}
    if(n){
        for(unsigned j=0;j<48;j++)fputc(mem_peek_byte(g+j),out);
        fputc(mem_peek_byte(data+0x127),out);
        fputc(mem_peek_byte(data+0x128),out);
    }
    if(n==576){word_case(0);return;}
    unsigned idx=n/2,kind=idx%3,v=idx/18,pc=0xd800+8*kind;
    unsigned t=budget[(idx/3)%6];
    unsigned char code[]={pairs[kind][0],n%2?0:pairs[kind][1],0x76,0};
    for(unsigned j=0;j<sizeof code;j++)mem_poke_byte(ram+(pc&16383)+j,code[j]);
    mem_poke_byte(data+0x127,0xa5);mem_poke_byte(data+0x128,0x5a);
    unsigned char state[52]={0};
    state[0]=pc;state[1]=pc>>8;state[2]=0xd0;state[3]=0xff;
    state[4]=v*17;state[5]=v*19;state[8]=0x81;state[9]=0x27;
    state[10]=v*11;state[11]=v*13;state[27]=0xfe;
    state[30]=1;state[34]=255;
    state[36]=10000-t;state[37]=(10000-t)>>8;
    for(unsigned j=0;j<52;j++)mem_poke_byte(g+j,state[j]);
    checkpoints++;
}
static void stride_case(unsigned n){
    /* Vary the last available T-state, the number of complete taken
       branches and the RAM mapping. A zero start targets the loop's
       own logic byte, which must stay on the ordinary write path. */
    static const struct {
        unsigned start,step,count,limit,native;
    } cases[]={
        {0x8127,1,2,100,2}, {0x8ff0,12,8,340,8}, {0x8127,0,4,180,4},
        {0xbd00,255,3,130,3}, {0x8127,1,1,41,1}, {0x8127,1,1,36,0},
        {0x8127,1,1,37,1}, {0x8127,12,4,41,0}, {0x8127,12,4,42,1},
        {0x8127,12,4,43,1}, {0x8127,12,4,83,1}, {0x8127,12,4,84,2},
        {0x8127,12,4,85,2}, {0x8127,12,4,162,3}, {0x8127,12,4,163,4},
        {0xdff8,12,8,126,3}, {0xdff8,12,8,127,3}, {0xdff8,12,8,331,8},
        {0xffeb,12,2,79,0}, {0,0,1,37,0}, {0xbff0,12,2,79,0},
        {0x8127,1,255,9660,230}
    };
    enum { N=sizeof cases/sizeof cases[0], TOTAL=6*N };
    static unsigned before,iter_before,cell,last_cell;
    if(n>TOTAL){family_case(n-TOTAL);return;}
    unsigned i=n/3,k=n%3,variant=i%N;
    if(n){
        for(unsigned j=0;j<48;j++)fputc(mem_peek_byte(g+j),out);
        fputc(mem_peek_byte(cell),out);
        fputc(mem_peek_byte(last_cell),out);
        unsigned expect=k==2?cases[variant].native:0;
        /* A rejected span retries at each taken DJNZ until the slice
           ends. Both crossing cases run exactly two scalar iterations. */
        unsigned probes=k==2;
        if(probes && !expect)probes+=(cases[variant].limit-1)/42;
        if(mem_peek_byte(mode)==1 &&
           (stride_hits-before!=probes || stride_iterations-iter_before!=expect)){
            fprintf(stderr,"Stride record %u got %u probes and %u iterations, expected %u and %u\n",
                    n,stride_hits-before,stride_iterations-iter_before,probes,expect);
            exit(92);
        }
    }
    if(n==TOTAL){
        fprintf(stderr,"Loop entries %u native %u iterations %u\n",stride_hits,stride_entries,stride_iterations);
        family_case(0);return;
    }
    unsigned ram=mem_peek_long(rdbase+9),rom=mem_peek_long(rdbase);
    unsigned pc=0xd100+i*32;
    unsigned logic=((i>=N)^(k==2))?0xb6:0xae;
    unsigned char code[]={0x79,logic,0x77,0x19,0x10,0xfa,0x76};
    unsigned data=ram+16384;
    host_pointer(rdbase+6,data);host_pointer(read_bias+6,data-0x8000);
    host_pointer(write_base+6,data);host_pointer(write_bias+6,data-0x8000);
    unsigned start=cases[variant].start?cases[variant].start:pc+1;
    unsigned step=cases[variant].step,count=cases[variant].count;
    for(unsigned j=0;j<count;j++){
        unsigned addr=start+j*step;
        last_cell=(addr>=0xc000?ram:data)+(addr&16383);
        if(!j)cell=last_cell;
        mem_poke_byte(last_cell,j?0xfe:0x79);
    }
    for(unsigned j=0;j<sizeof code;j++)mem_poke_byte(ram+(pc&16383)+j,code[j]);
    if(!k){
        unsigned at=pc+i%5;
        mem_poke_byte(rom+0x3440,0xc3);mem_poke_byte(rom+0x3441,at);
        mem_poke_byte(rom+0x3442,at>>8);pc=0x3440;
    }
    unsigned budget=k?cases[variant].limit:10;
    unsigned char state[52]={0};
    state[0]=pc;state[1]=pc>>8;state[2]=0xd0;state[3]=0xff;
    state[6]=count;state[7]=0x75;state[9]=step;
    state[10]=start>>8;state[11]=start;
    state[27]=0xfe;state[30]=1;state[34]=255;
    state[36]=10000-budget;state[37]=(10000-budget)>>8;
    for(unsigned j=0;j<52;j++)mem_poke_byte(g+j,state[j]);
    before=stride_hits;iter_before=stride_iterations;
    checkpoints++;
}
static void ram_case(void){
    static unsigned last_child,last_drop,last_parent,last_pc;
    unsigned n=checkpoints-BASE_CASES,group=n/PHASES,k=n%PHASES;
    unsigned ram=mem_peek_long(rdbase+9);
    bool dyn=mem_peek_byte(mode)==1;
    if(n>EDITS*PHASES){stride_case(n-EDITS*PHASES);return;}
    if(n){
        for(unsigned j=0;j<48;j++)fputc(mem_peek_byte(g+j),out);
        fputc(mem_peek_byte(last_pc),out);
        fputc(mem_peek_byte(last_pc+(n>35*PHASES?1:20)),out);
        if(dyn && k==9 && (parents==last_parent || (group<35 && children==last_child))){
            fprintf(stderr,"RAM block did not chain in group %u (parents %u, children %u)\n",group,parents,children);
            exit(94);
        }
        if(dyn && !k && group>=2 && group<=16 && drops==last_drop){
            fprintf(stderr,"Stale RAM parent in group %u\n",group-1);
            exit(95);
        }
    }
    if(group==EDITS){
        fprintf(stderr,"RAM cases=%u parents=%u children=%u drops=%u\n",n,parents,children,drops);
        if(dyn){
            fprintf(stderr,"Unmodified 16-byte checks=%u cycles=%llu\n",
                    timed_checks,(unsigned long long)guard_cycles);
            if(timed_checks!=64)exit(93);
        }
        stride_case(0);return;
    }
    /* Use distinct entry PCs. Both JP outcomes halt in the same page,
     * including the targets of edits to either address byte. */
    unsigned pc=0xc480+group*64;
    last_pc=ram+(pc&16383);
    unsigned width=group<32?13:group==32?1:group==33?2:4;
    for(unsigned part=0;group<35 && part<2;part++){
        unsigned at=pc+part*20, len=part?width:13;
        unsigned target=part?pc+48:pc+20;
        unsigned loc=ram+(at&16383);
        for(unsigned j=0;j<len;j++)mem_poke_byte(loc+j,j?0x80:0x40);
        mem_poke_byte(loc+len,0x76);
        if(!part || group<32){
            mem_poke_byte(loc+len,0xc2);
            mem_poke_byte(loc+len+1,target);
            mem_poke_byte(loc+len+2,target>>8);
            mem_poke_byte(loc+len+3,0x76);
            mem_poke_byte(ram+((target^0x100)&16383),0x76);
            if(part){
                mem_poke_byte(ram+(target&16383),0x76);
                mem_poke_byte(ram+((target^1)&16383),0x76);
            }
        }
        if(k==9 && (group>=16)==part){
            unsigned offset=group<32?group%16:len-1;
            unsigned byte=mem_peek_byte(loc+offset);
            mem_poke_byte(loc+offset,byte^(offset==13?8:1));
        }
    }
    if(group>=35){
        /* Change a mapped source word after compilation. Store the sum
         * over the next instruction, both directly and through the
         * second mapping of the same physical RAM. The next fetch must
         * see the new instruction. */
        unsigned target=pc+13-(group&1?0x4000:0);
        host_pointer(rdbase+6,ram);host_pointer(read_bias+6,ram-0x8000);
        host_pointer(write_base+6,ram);host_pointer(write_bias+6,ram-0x8000);
        unsigned char seq[]={0x40,0x49,0x2a,0x20,0xc1,0xed,0x5b,0x22,0xc1,0x19,
                             0x22,target,target>>8,0x76,0x76};
        for(unsigned j=0;j<sizeof seq;j++)mem_poke_byte(last_pc+j,seq[j]);
        unsigned value=k==8?0x763c:0x763d;
        mem_poke_byte(ram+0x120,value-1);mem_poke_byte(ram+0x121,value>>8);
        mem_poke_byte(ram+0x122,1);mem_poke_byte(ram+0x123,0);
        last_pc+=13;
    }
    unsigned budget=k<7?4:k==7 && group<35?62:180;
    if(k<7){pc--;mem_poke_byte(ram+(pc&16383),0);}
    unsigned char state[52]={0};
    state[0]=pc;state[1]=pc>>8;state[2]=0xd0;state[3]=0xff;
    state[4]=1;state[6]=1;state[7]=3;
    state[27]=k*37;state[30]=1;state[34]=255;
    state[36]=10000-budget;state[37]=(10000-budget)>>8;
    for(unsigned j=0;j<52;j++)mem_poke_byte(g+j,state[j]);
    last_parent=parents;last_child=children;last_drop=drops;
    checkpoints++;
}

static void run_case(void){
    if(checkpoints>BASE_CASES){ram_case();return;}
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
        if(dyn && !joins)exit(97);
        ram_case();return;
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
    if(native_index){if(pc==frame)native_case();return;}
#ifdef TI8XEMU_TRACE
    if(pc==frame && !checkpoints)trace_begin(g);
#endif
    if(pc==frame)run_case();
    if(pc==rotate_pc)rotations++;
    if(inline_pc && pc==inline_pc)inline_hits++;
    if(stride_body && pc==stride_body)compare_hits++;
    if(scale_body && pc==scale_body)store_hits++;
    if(pc==pair_pc)pair_hits++;
    if(pc==test_pc)test_hits++;
    if(pc==branch_pc)branch_hits++;
    if(pc==mask_pc)mask_hits++;
    if(checkpoints>BASE_CASES){
        /* Time just the successful checks on identical 16-byte blocks.
         * Skip preflight, edited operands and all shorter children. */
        unsigned n=checkpoints-BASE_CASES-1;
        if(n/PHASES<32 && n%PHASES==8){
            bool inside=(pc>=guards && pc<guards+JIT_SLOTS*JIT_PARENT_BYTES) ||
                        (pc>=successor && pc<successor+JIT_SLOTS*JIT_CHILD_BYTES);
            if(inside && !check_start)check_start=cpu.baseCycles+cpu.cycles;
            if(!inside && check_start){
                guard_cycles+=cpu.baseCycles+cpu.cycles-check_start;
                check_start=0;
                timed_checks++;
            }
        }
        if(stack_testing){
            if(pc==next_op_pc)after_setup=after_add=after_push=false;
            if(pc==leaf_done_pc)leaf_hits++;
            if(pc==sub_bc && sub_case==25)hits_bc++;
            if(pc==sub_de && sub_case==24)hits_de++;
            if(pc==sub_de && sub_case==26)hits_imm++;
            if(pc==scale_pc)scaled++;
            if(pc==quotient_pc)divided++;
            if(pc==out_iter_pc)out_iterations++;
            if(pc==push_try_pc)after_push=true;
            if(pc==io_send_pc && after_push)push_io++;
            if(pc==chain_add_pc)after_add=true;
            if(pc==chain_pop_pc && after_add)chain_pops++;
            /* A scalar retry may do the remainder natively after
             * crossing a bank. Check only the original fused attempt. */
            if(pc==mapped_copy_pc && live_copy && copy_probe){
                if(copy_probe>3)exit(93);
                copy_mask|=1u<<(copy_probe-1);
            }
            if(pc==index_back_pc || pc==next_op_pc)live_copy=false;
            if(pc==copy_exit_pc)after_setup=true;
            if(pc==ldir_pc && after_setup){chain_copies++;after_setup=false;live_copy=true;}
        }
        if(pc==stride_pc)stride_hits++;
        if(pc==stride_entry_pc)stride_entries++;
        if(pc==stride_next_pc)stride_iterations++;
        if(pc==drop)drops++;
        if(pc>=guards && pc<guards+JIT_SLOTS*JIT_PARENT_BYTES && (pc-guards)%JIT_PARENT_BYTES==0)parents++;
        if(pc>=successor && pc<successor+JIT_SLOTS*JIT_CHILD_BYTES && (pc-successor)%JIT_CHILD_BYTES==0)children++;
        return;
    }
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
#ifdef TI8XEMU_TRACE
    if(argc!=6)return 2;
    trace_file=argv[--argc];
#endif
    if(argc!=5 || emu_load(EMU_DATA_IMAGE,argv[1]))return 2;
    emu_set_run_rate(1000);
    FILE *map=fopen(argv[2],"r");
    if(!map)return 3;
    char line[512],sym[256];
    unsigned addr,sync=0;
    while(fgets(line,sizeof line,map)){
        if(sscanf(line,"%255s = %x",sym,&addr)!=2)continue;
        if(!strcmp(sym,"rotate_loop"))rotate_pc=addr;
        if(!strcmp(sym,"stride_leaf"))inline_pc=addr;
        if(!strcmp(sym,"stride_body"))stride_body=addr;
        if(!strcmp(sym,"scale_body"))scale_body=addr;
        if(!strcmp(sym,"word_pair"))pair_pc=addr;
        if(!strcmp(sym,"add_direct"))test_pc=addr;
        if(!strcmp(sym,"test_direct"))branch_pc=addr;
        if(!strcmp(sym,"masked_input"))mask_pc=addr;
        if(!strcmp(sym,"_charge"))charge_pc=addr;
        if(!strcmp(sym,"_fast_account"))account_pc=addr;
        if(!strcmp(sym,"_fast_count"))fast_count_pc=addr;
        if(!strcmp(sym,"_g_fast_cycles"))count_addr=addr;
        if(!strcmp(sym,"_finish_bc"))bc_pc=addr;
        if(!strcmp(sym,"_finish_nz"))nz_pc=addr;
        if(!strcmp(sym,"_sz53p"))flags_pc=addr;
        if(!strcmp(sym,"_mem_read"))read_pc=addr;
        if(!strcmp(sym,"_mem_write"))write_pc=addr;
        if(!strcmp(sym,"_lcd84_stream"))stream_pc=addr;
        if(!strcmp(sym,"_g_last_cmd"))cmd_addr=addr;
        if(!strcmp(sym,"_jit_sbc_bc"))sub_bc=addr;
        if(!strcmp(sym,"_jit_short_de"))sub_de=addr;
        if(!strcmp(sym,"leaf_done"))leaf_done_pc=addr;
        if(!strcmp(sym,"scale_add"))scale_pc=addr;
        if(!strcmp(sym,"quotient_loop"))quotient_pc=addr;
        if(!strcmp(sym,"out_iter"))out_iter_pc=addr;
        if(!strcmp(sym,"_g_x"))lx=addr;
        if(!strcmp(sym,"_g_y"))ly=addr;
        if(!strcmp(sym,"_g_dirty"))ldirty=addr;
        if(!strcmp(sym,"_g_row_dirty"))lrows=addr;
        if(!strcmp(sym,"_g_cursor"))lcursor=addr;
        if(!strcmp(sym,"_g_data_writes"))lwrites=addr;
        if(!strcmp(sym,"_g_word8"))lword=addr;
        if(!strcmp(sym,"_lcd_gray"))lgray=addr;
        if(!strcmp(sym,"_fast_t6a04"))lenable=addr;
        if(!strcmp(sym,"_find_decimal"))scan_pc=addr;
        if(!strcmp(sym,"_decimal_pc"))decimal_pc=addr;
        if(!strcmp(sym,"_g_page_ptr"))page_ptr=addr;
        if(!strcmp(sym,"_fast_dispatch"))fast_pc=addr;
        if(!strcmp(sym,"_model"))model_pc=addr;
        if(!strcmp(sym,"_g_port_reads"))counters=addr;
        if(!strcmp(sym,"_g_portreg"))latches=addr;
        if(!strcmp(sym,"_g_link_data"))link_data=addr;
        if(!strcmp(sym,"_g_keypad_row"))key_row=addr;
        if(!strcmp(sym,"_fast_span"))span_pc=addr;
        if(!strcmp(sym,"_gray_plan"))plan_pc=addr;
        if(!strcmp(sym,"_g_fb"))fb=addr;
        if(!strcmp(sym,"_lcd_prev"))prev=addr;
        if(!strcmp(sym,"_lcd_older"))older=addr;
        if(!strcmp(sym,"_loop_diff"))probe=addr;
        if(!strcmp(sym,"_loop_cache"))cache=addr;
        if(!strcmp(sym,"_g_wrbase"))write_base=addr;
        if(!strcmp(sym,"_fast_write_bias"))write_bias=addr;
        if(!strcmp(sym,"next_op"))next_op_pc=addr;
        if(!strcmp(sym,"push_de_try"))push_try_pc=addr;
        if(!strcmp(sym,"io_send"))io_send_pc=addr;
        if(!strcmp(sym,"chain_add"))chain_add_pc=addr;
        if(!strcmp(sym,"restore_plain"))chain_pop_pc=addr;
        if(!strcmp(sym,"copy_exit"))copy_exit_pc=addr;
        if(!strcmp(sym,"ldir_live"))ldir_pc=addr;
        if(!strcmp(sym,"ldir_src"))mapped_copy_pc=addr;
        if(!strcmp(sym,"index_back"))index_back_pc=addr;
        if(!strcmp(sym,"_jit_stride"))stride_pc=addr;
        if(!strcmp(sym,"stride_enter"))stride_entry_pc=addr;
        if(!strcmp(sym,"stride_next"))stride_next_pc=addr;
        if(!strcmp(sym,"_guards"))guards=addr;
        if(!strcmp(sym,"_successor"))successor=addr;
        if(!strcmp(sym,"_jit_drop"))drop=addr;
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
    if(!next_op_pc || !push_try_pc || !io_send_pc || !chain_add_pc || !chain_pop_pc || !copy_exit_pc || !ldir_pc)return 4;
    if(!account_pc || !fast_count_pc || !count_addr)return 4;
    if(!charge_pc || !bc_pc || !nz_pc || !flags_pc || !read_pc || !write_pc || !stream_pc || !cmd_addr)return 4;
    if(!lx || !ly || !ldirty || !lrows || !lcursor || !lwrites || !lword || !lgray || !lenable)return 4;
    if(!scan_pc || !decimal_pc || !page_ptr)return 4;
    if(!fast_pc || !model_pc || !counters || !latches || !link_data || !key_row)return 4;
    if(!span_pc || !plan_pc || !fb || !prev || !older || !probe || !cache)return 4;
    if(!stride_next_pc || !stride_entry_pc || !stride_pc || !write_base || !write_bias || !guards || !successor || !drop || !frame || !mode || !sync || !checks_pc || !pops_pc ||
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
