/* Included in a disposable copy of CEmu's cpu.c on the desktop.
 * Measure the interval between complete instruction starts. Prefixes
 * and DMA waits belong to the preceding instruction. Record the first
 * encoding seen at each PC only. Do not decode the JIT pool as static
 * code. No guest registers or data are copied to the report. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define FIRST 0xd00000u
#define SPAN 0x65800u
struct pc_totals { uint64_t cycles, guest_ix; unsigned count, bytes; };
static struct pc_totals hist[SPAN+1];
static unsigned last, guest, active;
static uint64_t stamp;
static int was_ix;
static void account_pc(void){
    uint64_t elapsed=cpu.baseCycles+cpu.cycles-stamp;
    hist[last].cycles+=elapsed;
    if(was_ix)hist[last].guest_ix+=elapsed;
    stamp+=elapsed;
}
void trace_begin(unsigned g){
    memset(hist,0,sizeof hist);
    guest=g;active=1;last=SPAN;was_ix=0;
    stamp=cpu.baseCycles+cpu.cycles;
}
void trace_end(const char *name){
    account_pc();active=0;
    FILE *out=fopen(name,"w");
    if(!out)exit(71);
    for(unsigned i=0;i<=SPAN;i++){
        struct pc_totals *t=hist+i;
        if(t->cycles)fprintf(out,"%06X\t%06X\t%u\t%llu\t%llu\n",i+FIRST,t->bytes,t->count,(unsigned long long)t->cycles,(unsigned long long)t->guest_ix);
    }
    if(fclose(out))exit(72);
}
static inline void trace_instruction(unsigned pc,unsigned ix){
    if(!active || cpu.PREFIX || cpu.SUFFIX)return;
    account_pc();
    last=pc-FIRST<SPAN?pc-FIRST:SPAN;
    if(!hist[last].count++ && last+2<SPAN)hist[last].bytes=mem_peek_long(pc);
    was_ix=(ix==guest);
}
#undef FIRST
#undef SPAN
