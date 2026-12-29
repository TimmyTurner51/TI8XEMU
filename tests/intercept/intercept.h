/* Included only in the disposable CEmu CPU translation unit. */
#include "z80.h"
#include <stddef.h>
#include <inttypes.h>
_Static_assert(offsetof(Z80,cycles)==36,"Z80 ABI");
extern unsigned checked_step(Z80 *);
enum Reason { IO, LCD, CONTROL, SPECIAL, SUFFIX, BLOCK, SYSTEM, PAGE, PROTECT,
              TRAP, WRONG_PC, REGS, FLAGS, WRITES, XY, WZ, REFRESH, INVALID, REASONS };
static const char *why[]={"io","lcd","irq_or_halt","ed_special","suffix","block",
    "service","mapping","write_guard","cpu_trap","wrong_pc","register","flags",
    "write_set","xy_flags","wz","refresh","unsupported"};
static unsigned trial,enabled,active,strict,mapped,entry_cost,each_cost;
static int fault,port_dir;
static unsigned port_id;
static uint32_t rd[4],wr[4],cut,lo,hi;
typedef struct {uint32_t a[4];uint8_t b[4];unsigned n;} Changes;
static Changes ref_w,raw_w;
static uint32_t reads[16];
static unsigned nread,ndata;
static inline uint32_t phys(uint16_t a) {
    unsigned slot=a>>14;
    unsigned base=rd[slot];
    uint32_t p=base?base+(a&16383):
        (slot==1 && cut?((a<cut?lo:hi)+a)&0xffffff:0xffffff);
    if(p<0xc00000 || (p>=0xd00000 && p<0xd65800))return p;
    fault=PAGE;return 0;
}
static inline uint8_t peek(uint16_t a) {
    uint32_t p=phys(a);
    return p>=0xd00000?mem.ram.block[p-0xd00000]:mem_peek_byte(p);
}
static inline uint8_t get(uint16_t a,Changes *w,bool fetch,bool timing) {
    uint32_t p=phys(a);
    if(timing){
        if(nread>=16)abort();
        reads[nread++]=p;
        ndata+=!fetch;
    }
    for(unsigned i=w->n;i;i--)if(w->a[i-1]==p)return w->b[i-1];
    return p>=0xd00000?mem.ram.block[p-0xd00000]:mem_peek_byte(p);
}
static inline void put(uint16_t a,uint8_t b,Changes *w) {
    uint32_t p=wr[a>>14]+(a&16383);
    if(p<0xd00000 || p>=0xd65800 || p!=phys(a)){fault=PROTECT;return;}
    if(w->n>=4)abort();
    w->a[w->n]=p;w->b[w->n++]=b;
}
uint8_t check_read(uint16_t a){return get(a,&ref_w,false,false);}
void check_write(uint16_t a,uint8_t b){put(a,b,&ref_w);}
static inline uint8_t lab_read(uint32_t a,bool fetch){
    if(!trial)return mem_read_cpu(a,fetch);
    if(a>>16!=0xd4)abort();
    return get(a,&raw_w,fetch,true);
}
static inline void lab_write(uint32_t a,uint8_t b){
    if(!trial){mem_write_cpu(a,b);return;}
    if(a>>16!=0xd4)abort();
    put(a,b,&raw_w);
}
#define mem_read_cpu lab_read
#define mem_write_cpu lab_write
