#ifdef USB_BRIDGE
/* Optional device-side DUSB receive experiment. One BASIC inbox, no OS
 * upgrades or flash writes. Do not enter TI-OS while usbdrvce owns USB. */
#include <tice.h>
#include <keypadc.h>
#include <usbdrvce.h>
#include <graphx.h>
#include <string.h>
#include <stdio.h>
#include <time.h>

enum { WAIT_BUF, WAIT_PING, WAIT_RTS, WAIT_DATA, WAIT_END, COMPLETE, FAILED };
volatile uint8_t phase, error_id;
static volatile bool ready, configured, lost;
static bool active, more, live;
bool usb_staged;
static uint8_t io, retry;
static unsigned response, sent;
static clock_t started;
enum { IDLE, READING, SEND_ALLOC, SEND_ACK, SEND_REPLY, READ_ACK, FINAL_ACK };
static volatile size_t bytes;
static uint8_t packet[512];
/* Guest RAM ends at D62C00. Use only the BSS window here so the inbox
 * survives guest execution and never overlaps the screen or ROM caches. */
uint8_t payload[8192];

/* Names and the aggregate length are committed only after EOT.
 * A disconnected sender can lose its own partial file, never an
 * earlier one. Keep a single 8 KiB payload for the whole queue. */
enum { MAX_FILES=8 };
static char names[MAX_FILES][9];
uint8_t usb_count;
char varname[9];
unsigned received;
static unsigned progress;
void usb_discard(void){
    usb_count=0;received=0;usb_staged=false;phase=WAIT_BUF;
}
void usb_install(void){
    usb_staged=false;phase=COMPLETE;
}

static unsigned expected, negotiated;
static uint32_t history;
static void record_cmd(unsigned id){
    history=(history<<4)|(id&15);
}
static usb_endpoint_t rx, tx;

static usb_error_t event(usb_event_t e, void *arg, usb_callback_data_t *data) {
    (void)arg; (void)data;
    if (e == USB_HOST_CONFIGURE_EVENT) configured = true;
    if (e == USB_DEVICE_DISCONNECTED_EVENT && configured) lost=true;
    return USB_SUCCESS;
}
static usb_error_t complete(usb_endpoint_t ep, usb_transfer_status_t status,
                            size_t n, usb_transfer_data_t *data) {
    (void)ep; (void)data;
    if (status != USB_TRANSFER_COMPLETED) error_id = 11;
    bytes = n;
    ready = true;
    return USB_SUCCESS;
}
/* Exactly one transfer owns the static buffers. No busy-wait inside
 * the emulator. Transfer callbacks only publish completion status. */
static bool queue(uint8_t step,usb_endpoint_t ep,void *buf,unsigned n){
    ready=false;io=step;sent=n;started=clock();
    if(usb_ScheduleTransfer(ep,buf,n,complete,NULL)!=USB_SUCCESS){
        error_id=3;return false;
    }
    return true;
}
static bool listen(void){return queue(READING,rx,packet,sizeof packet);}
#include "identity.h"
#include "descriptors.h"
static bool parse_rts(const uint8_t *p, size_t n) {
    if (n<11 || p[0] || !p[1] || p[1]>8 || n<10u+p[1] || p[2+p[1]]) return false;
    for (unsigned i=0; i<p[1]; i++) {
        char c = p[i+2];
        if (!(c>='A' && c<='Z') && !(i && c>='0' && c<='9')) return false;

    }
    const uint8_t *name=p+2;
    unsigned namelen=p[1];
    n-=p[1]+3;
    p+=p[1]+3;
    if (usb_count>=MAX_FILES || be32(p)>sizeof payload-received || be32(p)<3)return false;
    for(unsigned i=0;i<usb_count;i++)
        if(!memcmp(names[i],name,namelen) && !names[i][namelen])return false;
    unsigned size=(unsigned)be32(p);
    unsigned attrs=be16(p+5);
    bool program=false;
    p+=7; n-=7;
    while (attrs--) {
        if (n<4) return false;
        unsigned id=be16(p), len=be16(p+2);
        if (len>n-4) return false;
        if (id==2) {
            if (len!=4 || p[7]!=5 || program) return false;

            program=true;
        }
        n-=len+4; p+=len+4;
    }
    if(!program || n)return false;
    memset(names[usb_count],0,9);
    memcpy(names[usb_count],name,namelen);
    progress=0;
    expected=size;
    return true;
}
static uint8_t ack[]={0,0,0,2,5,0xe0,0};
static uint8_t out[512];
static unsigned cmd, queries, missed;
static void status(void){
    char s[52];
    gfx_SetColor(255);gfx_FillRectangle(0,72,320,148);
    if(phase==COMPLETE){
        sprintf(s,"%s   %u bytes",varname,received);
        gfx_PrintStringXY(s,12,84);
        gfx_PrintStringXY("ENTER  Boot SE",12,124);
        gfx_PrintStringXY("CLEAR  Cancel",12,162);
    } else {
        gfx_PrintStringXY(configured?"USB connected":"Connect USB now",12,78);
        sprintf(s,"Cmd %04X   Q%u",cmd,queries%100);
        gfx_PrintStringXY(s,12,118);
        sprintf(s,"Rx %u / %u",progress,expected);
        gfx_PrintStringXY(s,12,150);
        gfx_SetTextScale(1,1);
        sprintf(s,"Trace %08lX   Max %u   CLEAR cancels",(unsigned long)history,negotiated);
        gfx_PrintStringXY(s,12,192);
        gfx_SetTextScale(2,2);
    }
}
static bool decode(void){
    static uint8_t alloc[]={0,0,0,4,2,0,0,2,0};
    response=0;
    if(bytes<5 || bytes>sizeof packet || be32(packet)!=bytes-5){error_id=5;return false;}
    if(packet[4]==1 && bytes==9 && !more){
        /* TI Connect can renegotiate between RTS and DATA, including
           for short variables. Never advertise more than it requested. */
        uint32_t offer=be32(packet+5);
        if(offer<12){error_id=6;return false;}
        negotiated=offer>sizeof packet ? sizeof packet : (unsigned)offer;
        put16(alloc+7,negotiated);
        record_cmd(0xf);
        if(phase==WAIT_BUF)phase=WAIT_PING;
        return queue(SEND_ALLOC,tx,alloc,sizeof alloc);
    }
    bool final=packet[4]==4;
    if(!final && packet[4]!=3){error_id=7;return false;}
    unsigned n=bytes-5;
    uint8_t *p=packet+5;
    if(!more){
        if(n<6){error_id=8;return false;}
        cmd=be16(p+4);
        record_cmd(cmd==0xdd00?0xe:cmd);
        if(be32(p)!=(cmd==13?expected:n-6)){error_id=9;return false;}
        p+=6;n-=6;
    }
    if(!final && cmd!=13){error_id=14;return false;}

    unsigned len=0;
    if(cmd==1 && n==10 && be16(p)!=2){
        len=wrap(out,0x12,4);put16(out+11,0);put16(out+13,2000);
        if(phase<=WAIT_PING)phase=WAIT_RTS;
    } else if(cmd==7){
        len=parameters(p,n,out,sizeof out,&missed);queries++;
    } else if(cmd==9){
        len=wrap(out,0xdd00,0);
    } else if(cmd==11 && phase==WAIT_RTS && parse_rts(p,n)){
        len=wrap(out,0xaa00,1);out[11]=1;
        phase=WAIT_DATA;
    } else if(cmd==13 && phase==WAIT_DATA && (n || (!more && !final)) && n<=expected-progress){
        uint8_t *file=payload+received;
        memcpy(file+progress,p,n);progress+=n;
        if(final!=(progress==expected)){error_id=15;return false;}
        more=!final;
        if(more)return queue(SEND_ACK,tx,ack,sizeof ack);
        if((unsigned)file[0]+256u*file[1]!=progress-2 ||
           (progress>=4 && file[2]==0xbb && (file[3]==0x6d || file[3]==0x6c))){
            error_id=16;return false;
        }
        phase=WAIT_END;
        len=wrap(out,0xaa00,1);out[11]=1;
    } else if(cmd==0xdd00 && n==0){
        return queue(phase==WAIT_END?FINAL_ACK:SEND_ACK,tx,ack,sizeof ack);
    }
    if(!len){
        len=wrap(out,0xee00,2);
        put16(out+11,0x22);
    }
    response=len;
    return queue(SEND_ACK,tx,ack,sizeof ack);
}
static bool begin(bool background){
    phase=WAIT_BUF;io=IDLE;live=background;more=false;
    negotiated=0;history=0;
    ready=configured=lost=false;
    queries=cmd=missed=progress=expected=error_id=0;
    active=true;
    if(usb_Init(event,NULL,&se_usb,USB_DEFAULT_INIT_FLAGS)!=USB_SUCCESS){
        error_id=10;return false;
    }
    /* Discard pending OUT indications left by the previous owner before
       exposing bulk endpoints. No transfer has been queued yet. */
    *(volatile uint8_t *)0xE20148=0xff;
    return true;
}
void usb_stop(void){
    if(active){
        usb_Cleanup();active=false;kb_DisableOnLatch();
        if(live)phase=WAIT_BUF;
    }
    retry=0;
}
#if LIVEUSB
extern uint8_t g_portreg[256];
static bool os_link_ready(void){
    return (g_portreg[0x54]&2) && (g_portreg[0x57]&0x50);
}
#endif
static bool poll_link(void){
    if(usb_HandleEvents()!=USB_SUCCESS)error_id=2;
    if(lost || error_id)return false;
    if(!configured)return true;
    if(io==IDLE){
        usb_device_t host=usb_FindDevice(NULL,NULL,USB_SKIP_HUBS);
        if(!host){error_id=4;return false;}
        rx=usb_GetDeviceEndpoint(host,2);
        tx=usb_GetDeviceEndpoint(host,0x81);
        if(!rx || !tx){error_id=4;return false;}
        return listen();
    }
    if(!ready){
        if((io!=READING || phase==WAIT_DATA || phase==WAIT_END) &&
           clock()-started>=15UL*CLOCKS_PER_SEC){error_id=12;return false;}
        return true;
    }
#if LIVEUSB
    /* USB enumeration is time-sensitive even with a cable already
       present. Hold the first packet until the guest enables its link. */
    if(live && io==READING && !os_link_ready())return true;
#endif
    if(io==READING)return decode();
    if(io==READ_ACK){
        if(bytes!=sizeof ack || memcmp(packet,ack,sizeof ack)){
            error_id=17;return false;
        }
        return listen();
    }
    if(bytes!=sent){error_id=18;return false;}
    if(io==SEND_ACK && response)return queue(SEND_REPLY,tx,out,response);
    if(io==SEND_REPLY)return queue(READ_ACK,rx,packet,sizeof packet);
    if(io==FINAL_ACK){
        memcpy(varname,names[usb_count++],9);
        received+=progress;
        progress=expected=0;
        usb_staged=live;
        if(!live){phase=COMPLETE;return true;}
        phase=WAIT_RTS;
    }
    return listen();
}
#if LIVEUSB
/* The SE OS writes its controller setup during boot. This is a
 * board-specific signal for the CE proxy, outside the Z80 core.
 * No USB IRQ or invented line state is injected into the guest. */
bool usb_boot_poll(void){
    if(phase==COMPLETE)return false;
    /* OTGCSR[21,20,17] = B device, peripheral role, valid session.
     * Do not service residual FIFO events with no PC attached. */
    if((*(volatile uint8_t *)0xE20082 & 0x32)!=0x32){
        if(active)usb_stop();
        return false;
    }
    if(!active){
        if(retry){retry--;return false;}
        if(!begin(true)){usb_stop();retry=128;return false;}
    }
    unsigned prior=usb_count;
    if(!poll_link()){usb_stop();retry=32;}
    return prior!=usb_count;
}
#endif
uint8_t inbox_read(uint8_t port){(void)port;return 0;}
bool usb_receive(void){
    if(usb_staged)return false;
    bool ok=begin(false);
    gfx_SetDrawScreen();
    gfx_FillScreen(255);
    gfx_SetTextFGColor(0);gfx_SetTextBGColor(255);
    gfx_SetTextScale(2,2);
    gfx_PrintStringXY("T4CORE / SE USB",12,12);
    gfx_PrintStringXY("Send one BASIC prgm",12,44);
    status();
    kb_Scan();kb_SetMode(MODE_3_CONTINUOUS);
    clock_t shown=clock();
    while(ok){
        if(phase==COMPLETE)break;
        if(kb_IsDown(kb_KeyClear)){error_id=1;break;}
        ok=poll_link();
        if(clock()-shown>CLOCKS_PER_SEC/8){status();shown=clock();}
    }
    usb_stop();
    kb_SetMode(MODE_0_IDLE);kb_DisableOnLatch();
    if(phase==COMPLETE && error_id!=1 && error_id!=20){
        status();
        do{kb_Scan();}while(!kb_IsDown(kb_KeyEnter)&&!kb_IsDown(kb_KeyClear));
        if(kb_IsDown(kb_KeyClear))error_id=1;
    } else if(phase!=COMPLETE && error_id!=1){
        char line[40];status();sprintf(line,"S%u  E%u  CLEAR",(unsigned)phase,(unsigned)error_id);
        gfx_PrintStringXY(line,12,218);
        do{kb_Scan();}while(!kb_IsDown(kb_KeyClear));
    }
    gfx_SetTextScale(1,1);
    if(phase!=COMPLETE || error_id==1){usb_discard();return false;}
    return true;
}
/* Invoke the guest's own symbol lookup and allocator in a private CPU
 * context. Only available on the fresh 2.55MP boot path, never in an
 * interrupted application. No address from a USB packet is executed. */
#include "emu.h"
#include "mem.h"
#include "ti84.h"
static unsigned word_at(uint16_t p){return mem_read(p)+256u*mem_read(p+1);}
static bool os_call(Z80 *t,unsigned addr) {
    /* Four bytes in plotSScreen scratch. Stop before the sentinel. */
    const uint16_t pc=0x9872;
    uint8_t saved[4];
    for(unsigned i=0;i<4;i++)saved[i]=mem_read(pc+i);
    mem_write(pc,0xef);mem_write(pc+1,addr);mem_write(pc+2,addr>>8);mem_write(pc+3,0x76);
    t->pc=pc;t->halted=t->iff1=t->iff2=t->irq_pending=t->ei_pending=0;
    uint16_t sp=t->sp;
    unsigned timeout=60000;
    do {t->iff1=0;z80_step(t);} while(t->pc!=pc+3 && !t->halted && --timeout);
    for(unsigned i=0;i<4;i++)mem_write(pc+i,saved[i]);
    return t->pc==pc+3 && t->sp==sp;
}
static void name_op(void){
    mem_write(0x8478,5);
    for(unsigned i=0;i<8;i++)mem_write(0x8479+i,varname[i]);
}
unsigned import_step;
static bool import_basic(Emu *e,const uint8_t *file,unsigned size) {
    Z80 t=e->cpu;
    uint8_t saved[66];
    import_step=1;
    if(!g_wrbase[2] || !g_wrbase[3] || mem_read(0x859a)!=0 ||
       word_at(0x982e)<0xf000 || word_at(0x982e)>0xfe66 || t.sp<0x8100)return false;
    for(unsigned i=0;i<sizeof saved;i++)saved[i]=mem_read(0x8478+i);
    name_op();
    import_step=2;
    if(!os_call(&t,0x42f1))return false;
    import_step=3;
    if(!(t.f&1))return false;
    name_op();
    unsigned len=size-2;
    t.h=len>>8;t.l=len;
    import_step=4;
    if(!os_call(&t,0x4339))return false;
    unsigned start=256u*t.d+t.e;
    import_step=5;
    if(start<0x9d95 || start+size>word_at(0x982e) || word_at(start)!=len)return false;
    for(unsigned i=2;i<size;i++)mem_write(start+i,file[i]);
    name_op();
    import_step=6;
    if(!os_call(&t,0x42f1) || (t.f&1) || t.b || 256u*t.d+t.e!=start)return false;
    for(unsigned i=0;i<size;i++)if(mem_read(start+i)!=file[i])return false;
    for(unsigned i=0;i<sizeof saved;i++)mem_write(0x8478+i,saved[i]);
    import_step=7;
    return true;
}

int usb_import(Emu *e){
    if(usb_staged || phase!=COMPLETE)return 0;
    if(e->cpu.cycles<5100000UL)return 0;
    /* After system defaults exist but before the home editor reserves
       the rest of RAM, on this clean SE OS 2.55MP pack only. */
    bool window=word_at(0x9820)==0x9df1 && word_at(0x982e)==0xfd01 &&
        word_at(0x9828)==0xfd01 && e->cpu.iy==0x89f0 && mem_read(0x859a)==0;
    if(!window && e->cpu.cycles<7000000UL)return 0;
    unsigned pos=0;
    bool ok=window;
    for(unsigned i=0;ok && i<usb_count;i++){
        const uint8_t *file=payload+pos;
        unsigned size=2u+file[0]+256u*file[1];
        memcpy(varname,names[i],9);
        ok=import_basic(e,file,size);
        pos+=size;
    }
    usb_discard();
    if(!ok){
        char s[42];sprintf(s,"Import failed %u PC %04X",import_step,(unsigned)e->cpu.pc);
        gfx_SetTextFGColor(0);gfx_SetTextBGColor(255);gfx_FillScreen(255);
        gfx_PrintStringXY(s,8,70);gfx_PrintStringXY("CLEAR to restart",8,100);
        while(!kb_IsDown(kb_KeyClear)){}
        emu_reset(e);
        return -1;
    }
    return 1;
}

#endif
