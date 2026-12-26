#include "cseboot.h"
#include "cseverify.h"
#include <string.h>
CseBoot cse_boot;
CseAudit cse_audit;
uint8_t cse_watch,cse_window;
static uint8_t *buffer;
static uint8_t digest_ram[64],os_ram[64],state_ram[16];
static uint16_t expected_size;

/* The tested BootFree MD5Update uses 83A5..83E4. OS 4.2 keeps transfer
 * counters inside that region. Give the guest routines separate scratch
 * RAM during their BCALLs. On a retry, archive housekeeping between
 * USB fragments also reuses 8292..82A1. Preserve the guest's running
 * state across calls, starting with the first Update after Init.
 * Final leaves the guest result in place for the OS to compare. */
void cse_switch(uint8_t page){
    if(cse_window==1 && page==127)cse_window=2;
    else if(cse_window==2 && page!=127){
        memcpy(state_ram,buffer-(0x3a5-0x292),16);
        memcpy(digest_ram,buffer,64);
        memcpy(buffer,os_ram,64);
        cse_window=0;
    }
}
void cse_abort(void){
    if(cse_window)memcpy(buffer,os_ram,64);
    cse_window=cse_watch=0;
}
void cse_enter(uint8_t id,uint8_t *ram,unsigned src,unsigned n){
    if(!cse_watch || !ram || cse_window)return;
    if(id==0x8d){
        memset(digest_ram,0,sizeof digest_ram);
        cse_audit.input=0;
        cse_audit.finalized=0;
        return;
    }
    if(id==0x90 || id==0x18){
        if(id==0x90){
            if(src<0x8000 || src>=0x8100 || n!=1 || cse_audit.input>=32768){
                cse_watch=0;return;
            }
            cse_audit.input++;
        }else cse_audit.finalized=1;
        if(!cse_audit.enabled)return;
        if(cse_audit.input>1)memcpy(ram+0x292,state_ram,16);
        buffer=ram+0x3a5;
        memcpy(os_ram,buffer,64);
        memcpy(buffer,digest_ram,64);
        cse_window=1;
        return;
    }
    if(id==0x63){
        CseHeader h;
        cse_audit.header=cse_check_header_key(ram,128,cse_boot.requested,&h);
        if(cse_audit.header==CSE_KEY_CSE && strcmp(cse_boot.expected,h.name))
            cse_audit.header=CSE_BAD_HEADER;
        cse_audit.calls|=1;
    }else if(id==0x9f)cse_audit.calls|=2;
    else if(id==0xa2)cse_audit.calls|=4;
    else if(id==0xa5)cse_audit.calls|=8;
}

/* Inspect the mapped service entries, independent of the version text.
 * Bit order matches CheckHeaderKey, SetupAppPubKey, RabinValidate,
 * TransformHash in the BootFree table. No code or CPU state is changed. */
void cse_boot_mount(const uint8_t *const *banks){
    static const uint8_t vector[]={0x63,0x9f,0xa2,0xa5};
    cse_window=cse_watch=0;
    expected_size=0;
    cse_status=VERIFY_IDLE;
    memset(&cse_audit,0,sizeof cse_audit);
    memset(&cse_boot,0,sizeof cse_boot);
    const uint8_t *boot=banks[255];
    if(!boot)return;
#if CSE_WORKSPACE
    /* Require both sides of this exact RAM-layout conflict. */
    cse_audit.enabled=banks[0xfc] && banks[0xf6] &&
        !memcmp(boot+0x13d6,"BootFree ",9) &&
        !memcmp(boot+0x8d,"\xcc\x4f\xff\xfb\x4f\xff",6) &&
        !memcmp(boot+0x18,"\x63\x50\xff",3) &&
        !memcmp(boot+0x1009,"\xc6\xa5\x5f\x7a\x16\x83",6) &&
        !memcmp(banks[0xfc]+0x1603,"\x3a\xb1\x83\x47\x0e\x00",6) &&
        !memcmp(banks[0xfc]+0x1611,"\x01\x01\x00\xef\x90\x80",6) &&
        !memcmp(banks[0xf6]+0x1d45,"\xef\x8d\x80\x3e\x01\x32\xb2\x83",8);
#endif
    for(unsigned i=0;i<4;i++){
        const uint8_t *v=boot+vector[i];
        const uint8_t *bank=banks[v[2]];
        if(bank && (v[1]&0xc0)==0x40 && bank[((v[1]&63)<<8)|v[0]]==0xc9)
            cse_boot.missing|=1u<<i;
    }
}

/* First part of the header-key service. Inspect the CSE master field and
 * its short metadata fields, bounded by both the declared body and the OS
 * header buffer. Reject duplicates and unknown length encodings.
 * https://wikiti.brandonw.net/index.php?title=84PCSE:OS:Applications */
uint8_t cse_check_header_key(const uint8_t *p,unsigned n,unsigned pages,CseHeader *out){
    memset(out,0,sizeof *out);
    if(n<6 || !pages || pages>2 || p[0]!=0x80 || p[1]!=0x0f || p[2] || p[3])
        return CSE_BAD_HEADER;
    unsigned size=((unsigned)p[4]<<8)|p[5];
    if(size+6>pages*16384u)return CSE_BAD_HEADER;
    if(n>128)n=128;
    if(n>size+6)n=size+6;
    unsigned found=0;
    for(unsigned i=6;i+2<=n;){
        unsigned group=p[i++],tag=p[i++],len=tag&15;
        if(len>12 || len>n-i)return CSE_BAD_HEADER;
        if(group==0x80){
            unsigned field=tag>>4;
            if(field==7){
                if(len || found!=7 || out->pages!=pages)return CSE_BAD_HEADER;
                return out->key==0x010f?CSE_KEY_CSE:CSE_KEY_OTHER;
            }
            if(field==1){
                if(len!=2 || (found&1))return CSE_BAD_HEADER;
                out->key=((uint16_t)p[i]<<8)|p[i+1];found|=1;
            }else if(field==4){
                if(!len || len>8 || (found&2))return CSE_BAD_HEADER;
                for(unsigned j=0;j<len;j++){
                    uint8_t c=p[i+j];
                    if(c<32 || c>126)return CSE_BAD_HEADER;
                    out->name[j]=c;
                }
                found|=2;
            }else if(field==8){
                if(len!=1 || (found&4))return CSE_BAD_HEADER;
                out->pages=p[i];found|=4;
            }
        }
        i+=len;
    }
    return CSE_BAD_HEADER;
}

/* RTS attributes are unordered. Recognize Z80 flash-app type with legacy
 * (07) or CSE (0B) OwnerPID, plus optional archive, version and benign attrs.
 * Leave traffic and all replies to the guest. */
static bool app_attributes(const uint8_t *p,unsigned n){
    if(n<3 || p[0]>2 || p[1] || p[2]>8)return false;
    unsigned count=p[2],seen=0;
    p+=3;n-=3;
    while(count--){
        if(n<4 || p[0] || p[2] || p[3]>n-4)return false;
        unsigned len=p[3],bit=0;
        switch(p[1]){
            case 2:
                if(len!=4 || p[4]!=0xf0 || (p[5]!=7 && p[5]!=11) || p[6] || p[7]!=0x24)return false;
                bit=1;break;
            case 3:
                if(len!=1 || p[4]>1)return false;
                bit=2;break;
            case 8:
                if(len!=4)return false;
                bit=4;break;
            default:break;
        }
        if(bit && (seen&bit))return false;
        seen|=bit;
        p+=4+len;n-=4+len;
    }
    return !n && (seen&1);
}
void cse_request(const uint8_t *d,unsigned n,bool empty){
    if(n<11 || d[0] || d[1] || d[5] || d[6] || d[9])return;
    unsigned total=5u+(((unsigned)d[2]<<8)|d[3]);
    if(n<64 && total!=n)return;
    if(d[10]==13 && (d[4]==3 || d[4]==4) && cse_boot.requested && !cse_boot.receiving &&
       (((unsigned)d[7]<<8)|d[8])==expected_size){
        cse_boot.receiving=1;
        cse_watch=1;cse_status=VERIFY_IDLE;
        cse_audit.input=cse_audit.calls=cse_audit.header=cse_audit.finalized=0;
        return;
    }
    if(d[4]!=4 || d[10]!=11 || total!=n || d[7] || d[8]!=n-11)return;
    cse_abort();
    cse_boot.requested=cse_boot.receiving=cse_boot.clean=0;
    expected_size=0;
    unsigned length=d[12];
    if(d[11] || length<1 || length>8 || n<18+length)return;
    const uint8_t *q=d+13+length;
    unsigned size=((unsigned)q[3]<<8)|q[4];
    if(q[0]||q[1]||q[2]||!size||size>32768||
       !app_attributes(q+5,n-18-length))return;
    for(unsigned i=0;i<length;i++)if(!d[13+i])return;
    memcpy(cse_boot.expected,d+13,length);
    cse_boot.expected[length]=0;
    cse_boot.requested=(uint8_t)((size+16383u)>>14);
    expected_size=(uint16_t)size;
    cse_boot.clean=empty;
    cse_boot.header=CSE_NO_HEADER;
    cse_boot.error=0;
}
void cse_response(const uint8_t *d,unsigned n,const uint8_t *first,unsigned pages){
    static const uint8_t err[]={0,0,0,8,4,0,0,0,2,0xee,0};
    if(!cse_boot.receiving || n<11)return;
    if(n==13 && !memcmp(d,err,sizeof err)){
        cse_boot.error=((uint16_t)d[11]<<8)|d[12];
    }else if(d[4]!=4 || d[9]!=0xaa || d[10]!=0)return;
    cse_abort();
    cse_boot.receiving=0;
    if(cse_boot.requested==pages && first){
        cse_boot.header=cse_check_header_key(first,128,pages,&cse_boot.app);
        if(cse_boot.header==CSE_KEY_CSE && !strcmp(cse_boot.app.name,cse_boot.expected))
            return;
    }
    cse_boot.clean=0;
}

/* Never discard a previous save. Skip writing a NEW generation only
 * when the OS explicitly rejected the transfer and then invalidated
 * every newly programmed page. Any unrelated write cancels this. */
void cse_new_page(const uint8_t *original){
    if(!cse_boot.clean)return;
    if(!cse_boot.receiving){cse_boot.clean=0;return;}
    for(unsigned i=0;i<16384;i++)if(original[i]!=255){cse_boot.clean=0;break;}
}
void cse_note_program(unsigned offset,uint8_t value){
    if(!cse_boot.receiving && (offset || value))cse_boot.clean=0;
}
bool cse_unused(const uint8_t *ids,const uint8_t *a,const uint8_t *b){
    if(!cse_boot.clean || !cse_boot.error || cse_boot.header!=CSE_KEY_CSE ||
       !ids[0] || a[0])return false;
    if(cse_boot.requested==1)return !ids[1];
    return cse_boot.requested==2 && ids[1] && ids[0]==ids[1]+1 && !b[0];
}
