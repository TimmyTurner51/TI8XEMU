#ifndef T4_IDENTITY_H
#define T4_IDENTITY_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>

/* Read-only fixture. IDs, free space and battery are synthetic. No VAT,
   certificate, clock or filesystem access. Strings have no trailing NUL. */
static const struct field { uint8_t id, n; uint8_t value[32]; } fields[] = {
    {1,4,{0,0,0,10}}, {2,25,"TI-84 Plus Silver Edition"},
    {3,5,{10,0,0,0,1}}, {4,2,{0,3}}, {6,1,{9}}, {7,1,{1}},
    {8,2,{0,0x73}}, {9,4,{0,1,3,0}}, {10,1,{1}}, {11,4,{0,2,55,0}},
    {12,8,{0,0,0,0,0,2,0,0}}, {13,8,{0,0,0,0,0,0,0x5e,0xfd}},
    {14,8,{0,0,0,0,0,0,0x5e,0xfd}}, {15,8,{0,0,0,0,0,32,0,0}},
    {16,8,{0,0,0,0,0,23,128,0}}, {17,8,{0,0,0,0,0,23,128,0}},
    {18,8,{0,0,0,0,0,0,0,93}}, {19,8,{0,0,0,0,0,0,0,93}},
    {25,1,{1}}, {26,1,{0}}, {27,1,{0}}, {28,1,{1}}, {29,1,{1}},
    {30,2,{0,96}}, {31,2,{0,64}}, {35,1,{1}}, {36,1,{0}},
    {39,1,{1}}, {40,1,{0}}, {41,1,{0}}, {45,1,{1}},
    {48,32,{0}}, {50,1,{0}}, {54,16,"0A000-00001-0000"},
    {55,1,{1}}, {56,1,{0}}, {57,1,{0}}
};
static unsigned be16(const uint8_t *p) {
    return (unsigned)p[0]*256u+p[1];
}
static uint32_t be32(const uint8_t *p) {
    return ((uint32_t)be16(p)<<16)|be16(p+2);
}
static void put16(uint8_t *p,unsigned x) { p[0]=x>>8; p[1]=x; }
static size_t wrap(uint8_t *out,unsigned type,size_t payload) {
    out[0]=out[1]=out[5]=out[6]=0;
    put16(out+2,payload+6);
    out[4]=4;
    put16(out+7,payload);
    put16(out+9,type);
    return 11+payload;
}
/* Request body -> one complete raw packet. Return zero for invalid or
   oversized requests. Unsupported fields have status 1 and no length. */
static size_t parameters(const uint8_t *q,size_t len,uint8_t *out,size_t cap,unsigned *miss) {
    if(len<2 || cap<13 || len!=2+2*be16(q))return 0;
    size_t used=13;
    put16(out+11,be16(q));
    for(size_t i=2;i<len;i+=2) {
        unsigned id=be16(q+i);
        const struct field *f=fields;
        while(f!=fields+sizeof(fields)/sizeof(*fields) && f->id!=id)++f;
        unsigned n=f==fields+sizeof(fields)/sizeof(*fields)?0:f->n;
        if(cap-used < (n?5+n:3))return 0;
        put16(out+used,id);
        out[used+2]=!n;
        used+=3;
        if(n) {
            put16(out+used,n);
            memcpy(out+used+2,f->value,n);
            used+=2+n;
        } else *miss=id;
    }
    return wrap(out,8,used-11);
}
#endif
