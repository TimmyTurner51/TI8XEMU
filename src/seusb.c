#if GUESTUSB
#include "seusb.h"
#include "mem.h"
#include "cseboot.h"
extern uint8_t prog_used;
#include <string.h>
extern uint8_t g_portreg[];
#define reg g_portreg
uint8_t se_irq;
uint16_t se_rx_cmd,se_tx_cmd,se_tx_err;
volatile uint8_t wire[136];
static uint16_t frame,phase,rx_rem;
static uint8_t cable,rx_cont, csr[4][16],buf[4][64],count[4],pos[4];
#if USB_TRACE
uint8_t usblog[1536][3];
unsigned usbn;
static void logio(uint8_t op,uint8_t p,uint8_t v){
    if(usbn>=1536)return;
    if(!op && ((p==0x55 && v==31) || p==0x8c || (p>=0x82 && p<=0x86 && !v)))return;
    if(usbn && usblog[usbn-1][0]==op && usblog[usbn-1][1]==p && usblog[usbn-1][2]==v && p<0xa0)return;
    if(usbn<1536){usblog[usbn][0]=op;usblog[usbn][1]=p;usblog[usbn][2]=v;usbn++;}
}
#else
#define logio(op,p,v) ((void)0)
#endif
static uint8_t status(void){
    uint8_t s=31;
    if(reg[0x56])s&=~4;
    if((reg[0x82]&reg[0x87]) || (reg[0x84]&reg[0x89]) || (reg[0x86]&reg[0x8b]))s&=~16;
    return s;
}
static void irq(void){se_irq=reg[0x56] || ((reg[0x5b]&1) && status()!=31);mem_usb_irq();}
static void reset_bus(void){
    memset(csr,0,sizeof csr);memset(count,0,sizeof count);memset(pos,0,sizeof pos);
    reg[0x80]=reg[0x82]=reg[0x84]=reg[0x8e]=0;reg[0x86]=4;
    wire[67]=0;rx_rem=0;rx_cont=0;
}
void se_reset(void){
#if USB_TRACE
    usbn=0;
#endif
    frame=phase=0;cable=0;wire[0]=wire[67]=0;
    se_rx_cmd=se_tx_cmd=se_tx_err=0;
    reset_bus();reg[0x86]=0;irq();
}
void se_tx_done(uint8_t ep){
    uint8_t i=ep&3;
    csr[i][1]=0;reg[0x82]|=1u<<i;wire[67]=0;
    irq();
}
void se_tick(uint8_t kcycles){
    if(cable){
        phase+=kcycles;
        unsigned t=reg[32]?15:6;
        while(phase>=t){phase-=t;frame=(frame+1)&2047;}
        reg[0x8c]=frame;reg[0x8d]=frame>>8;
    }
    uint8_t cmd=wire[0];
    if(!cmd)return;
    uint8_t n=wire[1],i=wire[2]&3;
    if(cmd==5 && i && (csr[i][4]&1))return;
    logio(2,cmd,n);
    switch(cmd){
    case 1:if(!cable)reg[0x56]|=reg[0x57]&64;cable=1;break;
    case 2:reset_bus();break;
    case 3:case 5:
        if(n>64)break;
        if(cmd==3)i=0;
        for(uint8_t j=0;j<n;j++)buf[i][j]=wire[3+j];
        if(i==2 && cmd==5){
            const uint8_t *d=buf[2];
            if(rx_rem){rx_rem=(n<64||n>=rx_rem)?0:(uint16_t)(rx_rem-64);}
            else if(n>=5 && !d[0] && !d[1]){
                unsigned total=5u+(((unsigned)d[2]<<8)|d[3]);
                if(n==64 && total>64)rx_rem=(uint16_t)(total-64);
                else if(total!=n)total=0;
                if(total){
                    uint8_t t=d[4];
                    if(t==1){rx_cont=0;se_rx_cmd=1;}
                    else if(t==3 || t==4){
                        bool first=!rx_cont;rx_cont=(t==3);
                        if(first && n>=11){
                            se_rx_cmd=((uint16_t)d[9]<<8)|d[10];
                            if(model==MCSE)cse_request(d,n,!prog_used);
                        }
                    }
                }
            }
        }
        pos[i]=0;count[i]=n;
        if(!i){csr[0][1]=1;reg[0x82]|=1;}
        else{csr[i][4]=1;reg[0x84]|=1u<<i;}
        break;
    case 4:
        se_tx_done(i);wire[0]=0;return;
    case 7:{extern void jack_set_peer(uint8_t);jack_set_peer(i);break;}
    case 6:if(cable)reg[0x56]|=reg[0x57]&128;cable=0;break;
    }
    irq();wire[0]=0;
}
uint8_t se_read(uint8_t p){
    uint8_t v=reg[p],i=reg[0x8e]&3,ct=reg[0x54];
    switch(p){
    case 0x4c:v=2|(v&8)|((ct&4)<<2)|((~ct&64)>>1)|((ct&128)>>1);break;
    case 0x4d:v=!cable?0xa5:((ct&0x44)==0x44 && (reg[0x4c]&8))?0x66:0x65;break;
    case 0x55:v=status();break;
    case 0x82:case 0x84:case 0x86:reg[p]=0;irq();break;
    case 0x96:v=count[i]-pos[i];break;
    default:
        if(p>=0x90 && p<0xa0)v=csr[i][p&15];
        if(p>=0xa0 && p<=0xa3){
            i=p&3;v=pos[i]<count[i]?buf[i][pos[i]++]:0;
        }
    }
    logio(0,p,v);return v;
}
void se_write(uint8_t p,uint8_t v){
    uint8_t i=reg[0x8e]&3;
    logio(1,p,v);
    if(p>=0xa0 && p<=0xa3){
        i=p&3;
        if(pos[i]==count[i])pos[i]=count[i]=0;
        if(count[i]<64)buf[i][count[i]++]=v;
    }else if(p>=0x90 && p<0xa0){
        if(p==0x91 && ((!i && (v&0x0a)) || (i && (v&1)))){
            uint8_t n=count[i]-pos[i];
            for(uint8_t j=0;j<n;j++)wire[70+j]=buf[i][pos[i]+j];
            if(i==1){
                const uint8_t *d=buf[1]+pos[1];
                if(n>=11 && !d[0] && !d[1] && (d[4]==3 || d[4]==4)){
                    se_tx_cmd=((uint16_t)d[9]<<8)|d[10];
                    if(se_tx_cmd==0xee00 && n>=13)se_tx_err=((uint16_t)d[11]<<8)|d[12];
                }
                if(model==MCSE && cse_boot.receiving)mem_app_reply(d,n);
            }
            wire[68]=n;wire[69]=i;wire[67]=v;
            pos[i]=count[i]=0;csr[i][1]=v&(i?1:2);
        }else if(p==0x91 && !i && (v&64))csr[i][1]=0;
        else csr[i][p&15]=v;
    }else{
        if(p==0x57)reg[0x56]&=v;
        if(p!=0x56 && p!=0x55)reg[p]=v;
    }
    irq();
}
#endif
