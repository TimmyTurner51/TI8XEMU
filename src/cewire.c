/* Device-mode transport. usbdrvce answers physical standard requests,
 * then mirror enumeration on the guest bus. No DUSB or VAT handlers. */
#if CEWIRE
#include <tice.h>
#include <usbdrvce.h>
#include <keypadc.h>
#include <string.h>
#include <time.h>
#include "mem.h"
#include "seusb.h"
#include "cseboot.h"
#include "descriptors.h"
extern volatile uint8_t wire[136];
extern uint8_t g_portreg[256];
static usb_endpoint_t rx,tx;
static volatile uint8_t configured,lost,rstate,tstate;
static volatile unsigned used;
static uint8_t out[64],in[64];
static bool active;
static uint8_t pace;
uint8_t wire_stage,wire_error,wire_last_stage,wire_xfer_status;
unsigned wire_rx,wire_tx;
static clock_t start;
static usb_error_t event(usb_event_t e,void *arg,usb_callback_data_t *data){
    (void)arg;(void)data;
    if(e==USB_HOST_CONFIGURE_EVENT)configured=1;
    if(e==USB_DEVICE_DISCONNECTED_EVENT && configured){lost=1;wire_xfer_status=0xff;}
    return USB_SUCCESS;
}
static usb_error_t done(usb_endpoint_t ep,usb_transfer_status_t status,size_t n,usb_callback_data_t *data){
    (void)data;
    if(status!=USB_TRANSFER_COMPLETED){lost=1;wire_xfer_status=(uint8_t)status;}
    else if(ep==rx){used=n;rstate=2;}
    else if(ep==tx)tstate=2;
    return USB_SUCCESS;
}
void wire_stop(void){
    if(!active)return;
    wire_last_stage=wire_stage;
    usb_Cleanup();active=false;kb_DisableOnLatch();
    wire[0]=6;wire[67]=0;
    wire_stage=configured=rstate=tstate=lost=pace=0;
}
static __attribute__((noinline)) void post(uint8_t op,uint8_t ep,const void *data,unsigned n){
    if(n)memcpy((void *)(wire+3),data,n);
    wire[1]=n;wire[2]=ep;wire[0]=op;
}
static int setup(void){
    static const uint8_t requests[4][8]={
        {128,6,0,1,0,0,18,0},{0,5,9,0,0,0,0,0},
        {128,6,0,2,0,0,64,0},{0,9,1,0,0,0,0,0}
    };
    if(wire_stage && clock()-start>6*CLOCKS_PER_SEC)return 2;
    if(wire[0])return 0;
    switch(wire_stage){
    case 0:
        if(!(g_portreg[0x57]&64))return 0;
        start=clock();post(1,0,NULL,0);break;
    case 1:
        if(!(g_portreg[0x87]&1)||!(g_portreg[0x8b]&4)||!(g_portreg[0x54]&1))return 0;
        post(2,0,NULL,0);break;
    case 2:case 5:case 7:case 10:
        if(g_portreg[0x86]&4)return 0;
        if(wire_stage==7 && !g_portreg[0x80])return 0;
        post(3,0,requests[wire_stage==2?0:wire_stage==5?1:wire_stage==7?2:3],8);break;
    case 3:case 6:case 8:case 11:
        if(!wire[67])return 0;
        if(wire[69])return 3;
        if(wire_stage==3 && (wire[68]!=18 || memcmp((void*)(wire+70),&device,18)))return 4;
        if(wire_stage==8 && (wire[68]!=35 || memcmp((void*)(wire+70),config,35)))return 5;
        post(4,0,NULL,0);break;
    case 4:case 9:
        if(g_portreg[0x82]&1)return 0;
        post(5,0,NULL,0);break;
    }
    wire_stage++;
    return 0;
}
static int pump(void){
    if(usb_HandleEvents()!=USB_SUCCESS||lost)return 1;
    if(!configured)return 0;
    if(!rx){
        usb_device_t h=usb_FindDevice(NULL,NULL,USB_SKIP_HUBS);
        if(!h || !(rx=usb_GetDeviceEndpoint(h,2)) || !(tx=usb_GetDeviceEndpoint(h,0x81)))return 6;
        usb_SetEndpointFlags(rx,USB_MANUAL_TERMINATE);
        usb_SetEndpointFlags(tx,USB_MANUAL_TERMINATE);
    }
    /* The CSE can spend nearly five seconds on flash immediately
     * after its first DATA ACK. TI Connect times each write and read
     * separately (2021 ms). Queue that actual ACK locally, freeing
     * guest EP1 while we hold it for up to 1.65 s. At 3.3 s allow
     * one extra physical RX into out[] even if the mailbox is busy.
     * Never overwrite a queued packet or synthesize an ACK. */
    if(tstate==2){
        wire_tx++;
        if(pace==1)pace=2;
        else se_tx_done(1);
        tstate=0;
    }
    if(wire_stage>=12 && (tstate==3 || (!tstate && wire[67]))){
        unsigned n=7;
        if(tstate==3){
            if(clock()-start<54000)return 0;
        }else{
            if(wire[69]!=1 || wire[68]>64)return 8;
            n=wire[68];
            memcpy(in,(void*)(wire+70),n);
            pace=0;
            /* Explorer asks for the directory 5 ms after EOT. Give
             * the guest time to finish closing the accepted app before
             * returning its EOT ACK. Ordinary directory traffic has
             * neither the DATA nor the accepted-app command pair. */
            if(cse_audit.enabled && n==7 && in[4]==5 &&
               ((cse_boot.receiving && !cse_audit.input) ||
                (se_rx_cmd==0xdd00 && se_tx_cmd==0xaa00 &&
                 cse_boot.header==CSE_KEY_CSE))){
                start=clock();pace=1;tstate=3;
                se_tx_done(1);
                return 0;
            }
        }
        tstate=1;
        if(usb_ScheduleTransfer(tx,in,n,done,NULL)!=USB_SUCCESS)return 9;
    }
    if(wire_stage>=12 && !wire[0] && rstate==2){
        if(used>64)return 10;
        if(used){post(5,2,out,used);wire_rx++;}
        rstate=0;
        if(cse_boot.receiving)return 0;
    }
    if(!rstate){
        if(wire[0] && cse_boot.receiving){
            if(pace!=2 || clock()-start<108000)return 0;
            pace=0;
        }
        rstate=1;
        if(usb_ScheduleTransfer(rx,out,64,done,NULL)!=USB_SUCCESS)return 7;
    }
    if(wire_stage<12)return setup();
    return 0;
}
void wire_poll(void){
    if((*(volatile uint8_t *)0xE20082 & 0x32)!=0x32){wire_stop();wire_error=0;return;}
    if(!active){
        if(wire_error || wire[0])return;
        rx=tx=NULL;active=true;wire_tx=wire_rx=0;wire_xfer_status=wire_last_stage=0;
        select_descriptors(model==MCSE);
        if(usb_Init(event,NULL,&se_usb,USB_DEFAULT_INIT_FLAGS)!=USB_SUCCESS){
            wire_error=11;wire_stop();return;
        }
        *(volatile uint8_t *)0xe20148=255;
    }
    int err=pump();
    if(err){wire_error=err;wire_stop();}
}
#endif
