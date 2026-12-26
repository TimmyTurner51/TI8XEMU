/* ILI9335 subset. The panel is the live 320x240 GRAM. In graphx
 * indexed mode approximate RGB565 with a 3:3:2 palette. */
#include <stdbool.h>
#include <graphx.h>
#include <string.h>
#include "color.h"
#ifndef PIX
#define PIX ((uint8_t *)0xd40000)
#endif
static uint16_t reg[256],rd;
uint8_t select_reg,half;
static uint8_t reading;
uint16_t y,x;
uint8_t hi;
uint16_t color_row_y=0xffff,color_x_lim=319;
uint8_t *color_row_ptr;
/* Borrow the mono expansion table while the pause menu owns VRAM.
 * Restore only complete frames. A complex screen may exceed 6 KiB. */
extern uint8_t s_expand[256][24];
static unsigned saved;
void color_suspend(void){
    uint8_t *p=(uint8_t *)s_expand;
    saved=0;
    for(unsigned i=0;i<76800;){
        unsigned k=1;
        while(k<255 && i+k<76800 && PIX[i+k]==PIX[i])++k;
        if(saved>=sizeof s_expand){saved=0;return;}
        p[saved++]=k;p[saved++]=PIX[i];i+=k;
    }
}
void color_reset(void){
    saved=0;
    memset(reg,0,sizeof reg);
    reg[0]=0x9335;reg[3]=0x1038;reg[0x51]=239;reg[0x53]=319;
    x=y=rd=half=reading=select_reg=0;
    color_row_y=0xffff;
    color_x_lim=319;
}
void color_panel(void){
    static const uint8_t p5[8]={0,4,9,13,18,22,27,31},q5[4]={0,10,21,31};
    for(unsigned i=0;i<256;i++)
        gfx_palette[i]=((uint16_t)p5[i>>5]<<10)|((uint16_t)p5[(i>>2)&7]<<5)|q5[i&3];
    if(!saved)memset(PIX,255,320u*240);
    else{
        uint8_t *p=(uint8_t *)s_expand,*d=PIX;
        for(unsigned i=0;i<saved;i+=2){memset(d,p[i+1],p[i]);d+=p[i];}
        saved=0;
    }
}
static bool advance(uint16_t *v,uint16_t lo,uint16_t high,bool up){
    if(up && *v<high){++*v;return false;}
    if(!up && *v>lo){--*v;return false;}
    *v=up?lo:high;return true;
}
static __attribute__((noinline)) void set_row(void){
    if(y && y==color_row_y+1u){color_row_y=y;color_row_ptr+=320u;}
    else{color_row_y=y;color_row_ptr=PIX+(unsigned)y*320u;}
}
static __attribute__((noinline)) void step(void){
    uint8_t m=reg[3];
    if(m&8){
        if(advance(&x,reg[0x52],reg[0x53],m&32))
            advance(&y,reg[0x50],reg[0x51],m&16);
    }else if(advance(&y,reg[0x50],reg[0x51],m&16))
        advance(&x,reg[0x52],reg[0x53],m&32);
}
static uint16_t order(uint16_t v){
    if(reg[3]&4096)return v;
    return (v&0x7e0)|((v>>11)&31)|((v&31)<<11);
}
static uint8_t pack_pixel(uint16_t value){
    uint8_t h=value>>8,l=value;
    return (uint8_t)((h&224u)|((h&7u)<<2)|((l>>3)&3u));
}
static uint8_t quantize(uint16_t value){
    return pack_pixel((reg[3]&4096)?value:order(value));
}
/* Collapse constant-color GRAM writes while the guest cannot observe
 * intermediate pixels. Preserve window wrapping and the next cursor. */
static __attribute__((noinline)) bool valid_window(void){
    if(select_reg!=0x22 || half || (reg[3]&0x8000) ||
       reg[0x51]>=240 || reg[0x53]>=320 ||
       x<reg[0x52] || x>reg[0x53] || y<reg[0x50] || y>reg[0x51])return false;
    return true;
}
static uint8_t *cur_pix(void){if(y!=color_row_y)set_row();return color_row_ptr+x;}
/* Horizontal runs need just one window update per row. All other
 * directions fall back to one step at a time. */
static unsigned span(unsigned n){
    if((reg[3]&40)!=40)return 1;
    unsigned k=reg[0x53]+1-x;
    return k<n?k:n;
}
static __attribute__((noinline)) void fast_next_row(void){
    x=reg[0x52];
    if(y<reg[0x51]){y++;color_row_y=y;color_row_ptr+=320u;}
    else{y=reg[0x50];set_row();}
}
bool color_run(uint16_t val,unsigned n){
    if(!valid_window() || !n)return false;
    hi=val>>8;
    uint8_t b=quantize(val);
    bool fast=(reg[3]&56u)==56u;
    uint16_t x1=reg[0x53];
    if(fast && y!=color_row_y)set_row();
    while(n){
        unsigned k=fast?(x1+1u-x):span(n);
        if(k>n)k=n;
        uint8_t *p=fast?(color_row_ptr+x):cur_pix();
        if(k>1)memset(p,b,k);else *p=b;
        n-=k;
        if(fast){x+=k;if(x>x1)fast_next_row();}
        else{x+=k-1;step();}
    }
    return true;
}
void color_write(uint8_t port,uint8_t v){
    if(port==16){select_reg=v;half=reading=0;return;}
    if(!half){hi=v;half=1;return;}
    half=0;
    if(select_reg==0x22){
        if(x<320 && y<240)*cur_pix()=quantize(((unsigned)hi<<8)|v);
        step();
    }else if(select_reg){
        uint16_t value=((unsigned)hi<<8)|v;
        reg[select_reg]=value;
        if(select_reg==0x20)y=value;
        else if(select_reg==0x21)x=value;
        else if(select_reg==3 || select_reg==0x53)
            color_x_lim=((reg[3]&0x1028u)==0x1028u && reg[0x53]<320u)?reg[0x53]:0u;
    }
}
/* RGB332 -> RGB565, retaining the original integer rounding. */
static __attribute__((noinline)) uint16_t rgb_of(uint8_t b){
    static const uint8_t r5[8]={0,4,8,13,17,22,26,31},b5[4]={0,10,20,31};
    unsigned g=(b>>2)&7u;
    return (uint16_t)(((unsigned)r5[b>>5]<<11)|(((g<<3)+g)<<5)|b5[b&3u]);
}
static uint16_t expand_pixel(unsigned b){return order(rgb_of((uint8_t)b));}
bool color_restore(const uint8_t *src,unsigned n,uint16_t *word){
    if(!valid_window() || !(reg[3]&4096))return false;
    uint16_t v=*word;
    ++n;
    while(n){
        unsigned k=span(n);
        uint8_t *p=cur_pix();
        x+=k-1;
        do{
            *p++=pack_pixel(v);
            if(--n){v=((unsigned)src[0]<<8)|src[1];src+=2;}
        }while(--k);
        step();
    }
    *word=v;hi=v>>8;
    return true;
}
/* Expand n (1..8) MSB-first bits to two RGB565 colors. */
#ifdef TI84EMU_CE
extern uint8_t fast_bits_draw(uint8_t *dst,uint8_t bits,uint8_t n,uint8_t bg,uint8_t fg);
#else
static uint8_t fast_bits_draw(uint8_t *dst,uint8_t bits,uint8_t n,uint8_t bg,uint8_t fg){
    uint8_t z=0,last=0;
    do{last=bits&128;if(last)*dst++=fg;else{*dst++=bg;z++;}bits<<=1;}while(--n);
    return (uint8_t)(z|last);
}
#endif
static uint8_t b_z,b_o,b_fast;
static uint16_t b_zrgb,b_orgb,b_x1;
bool color_begin_bits(uint16_t zero_rgb,uint16_t one_rgb){
    if(!valid_window())return false;
    b_zrgb=zero_rgb;b_orgb=one_rgb;
    b_z=quantize(zero_rgb);b_o=quantize(one_rgb);
    b_fast=(reg[3]&56u)==56u;
    b_x1=reg[0x53];
    if(y!=color_row_y)set_row();
    return true;
}
uint8_t color_put_bits(uint8_t bits,uint8_t n){
    if(b_fast && x+n<=b_x1+1u){
        if(y!=color_row_y)set_row();
        uint8_t r=fast_bits_draw(color_row_ptr+x,bits,n,b_z,b_o);
        x+=n;
        if(x>b_x1)fast_next_row();
        hi=((r>=128)?b_orgb:b_zrgb)>>8;
        return r&15u;
    }
    uint8_t last=0,z=0;
    while(n){
        unsigned k=span(n);
        uint8_t r=fast_bits_draw(cur_pix(),bits,(uint8_t)k,b_z,b_o);
        z+=(uint8_t)(r&15u);last=r&128u;bits<<=k;
        x+=k-1u;n-=(uint8_t)k;
        step();
    }
    hi=(last?b_orgb:b_zrgb)>>8;
    return z;
}
bool color_bits2(uint8_t bits,unsigned n,uint16_t zero_rgb,uint16_t one_rgb){
    if(!n || !color_begin_bits(zero_rgb,one_rgb))return false;
    color_put_bits(bits,(uint8_t)n);
    return true;
}
/* Each iteration reads a dummy word, reads the same pixel again and
 * then writes one word. In RGB565, expanding, complementing and
 * quantizing is exactly an XOR of the three indexed components.
 * A non-null destination instead saves the pixel and fills white. */
bool color_modify(uint8_t *dest,unsigned n,uint16_t *word){
    if(!n || reading || !valid_window() || !(reg[3]&4096))return false;
    uint8_t b;
    do{
        unsigned k=span(n);
        uint8_t *p=cur_pix();
        x+=k-1;n-=k;
        if(dest){
            do{
                b=*p;uint16_t value=rgb_of(b);
                *dest++=value>>8;*dest++=value;
                *p++=255;
            }while(--k);
        }else{
            do{b=*p;*p++=b^255;}while(--k);
        }
        step();
    }while(n);
    rd=rgb_of(b);
    *word=dest?0xffff:(uint16_t)~rd;
    hi=*word>>8;
    return true;
}
uint8_t color_read(uint8_t port){
    if(port==16)return 0;
    uint16_t v=select_reg==0x22?rd:reg[select_reg];
    reading^=1;
    if(reading)return v>>8;
    if(select_reg==0x22){
        unsigned b=x<320 && y<240?*cur_pix():0;
        rd=expand_pixel(b);
        /* GRAM reads refill the latch. Only pixel writes move the cursor. */
    }
    return v;
}
