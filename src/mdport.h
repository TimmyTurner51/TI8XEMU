/* TI ASIC MD5 step unit, ports 18h..1Fh. One RFC 1321 step only.
 * Register bytes are shifted in least significant first. The guest OS
 * retains the whole message, padding, digest and validation logic.
 * https://wikiti.brandonw.net/index.php?title=83Plus:Ports:18 */
#ifndef TI_MDPORT_H
#define TI_MDPORT_H
#include <stdint.h>
typedef struct {
    uint32_t w[6];
    uint8_t shift,fn;
} MdUnit;
static inline void md_write(MdUnit *m,unsigned i,uint8_t v){
    if(i<6)m->w[i]=(m->w[i]>>8)|((uint32_t)v<<24);
    else if(i==6)m->shift=v&31;
    else m->fn=v&3;
}
static inline uint32_t md_step(const MdUnit *m){
    uint32_t b=m->w[1],c=m->w[2],d=m->w[3],f;
    switch(m->fn){
      case 0:f=d^(b&(c^d));break;
      case 1:f=c^(d&(b^c));break;
      case 2:f=b^c^d;break;
      default:f=c^(b|~d);break;
    }
    uint32_t x=m->w[0]+f+m->w[4]+m->w[5];
    unsigned s=m->shift;
    return b+((x<<s)|(x>>((32-s)&31)));
}
#endif
