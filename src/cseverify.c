/* Public-key verification only for legacy TI-84+CSE apps.
 * Interoperability reference: RabbitSign 2.1, rs_validate_ti8x_app
 * and rs_validate_rabin. Public integers in guest RAM are little endian.
 * This historic format does not provide modern software provenance. */
#include "cseboot.h"
#include "cseverify.h"
#include <string.h>

enum { WIDTH=64, HASH=0x292, SIGNATURE=0x2b3, RESULT=0x3b3, EXPECTED=0x4ae };
/* Published 010F public modulus n, https://brandonw.net/calculators/keys/
 * Confirmed against the original CSE app using RabbitSign -c. */
static const uint8_t cse_n[WIDTH]={
    0xa5,0x26,0x9c,0xcd,0xfa,0xd4,0xac,0xbe,
    0x81,0x6b,0x6c,0x6e,0xd0,0x0b,0x98,0x4b,
    0x08,0xe3,0x4a,0x31,0x72,0xf5,0x04,0xc5,
    0x8d,0xdb,0x9f,0x1e,0x1f,0x92,0xe9,0xb3,
    0x57,0xfc,0xf0,0x31,0x41,0x48,0xe8,0x08,
    0x81,0xdb,0xd1,0xb8,0xc8,0xd7,0xe4,0xe8,
    0x10,0x25,0xb9,0x15,0x8c,0xb8,0x08,0x70,
    0x6e,0x45,0xab,0xc1,0xe2,0x18,0xe9,0x82,
};
static const uint8_t *modulus,*signature;
static uint8_t selector;
uint8_t cse_status;

/* Check both the actual RAM header and the flash-backed copy. Limit
 * support to the known short 64-byte application signature format. */
bool cse_header(const uint8_t *ram,const uint8_t *first,const uint8_t *last){
    CseHeader h;
    cse_status=VERIFY_MALFORMED;
    modulus=signature=NULL;
    if(!first || !last || !cse_audit.finalized ||
       cse_check_header_key(ram,128,cse_boot.requested,&h)!=CSE_KEY_CSE ||
       strcmp(cse_boot.expected,h.name) || memcmp(first,ram,128))return false;
    unsigned length=6u+((unsigned)ram[4]<<8)+ram[5];
    unsigned start=(h.pages-1u)*16384u;
    if(length!=cse_audit.input || length<=start || length+69u>start+16384u)
        return false;
    const uint8_t *field=last+(length-start);
    if(field[0]!=2 || field[1]!=0x2d || field[2]!=WIDTH ||
       field[67]>1 || (field[67] && field[68]>3))return false;
    signature=field+3;
    selector=field[67]?field[68]:0;
    cse_status=VERIFY_HEADER;
    return true;
}

void cse_setup_key(void){
    if(cse_status!=VERIFY_HEADER){cse_status=VERIFY_MALFORMED;return;}
    modulus=cse_n;
    cse_status=VERIFY_KEY;
}

static bool less(const uint8_t *a,const uint8_t *b){
    for(unsigned i=WIDTH;i--;)if(a[i]!=b[i])return a[i]<b[i];
    return false;
}
static void difference(uint8_t *out,const uint8_t *a,const uint8_t *b){
    unsigned borrow=0;
    for(unsigned i=0;i<WIDTH;i++){
        unsigned t=256u+a[i]-b[i]-borrow;
        out[i]=(uint8_t)t;
        borrow=t<256u;
    }
}
static void add_mod(uint8_t *a,const uint8_t *b){
    unsigned carry=0;
    for(unsigned i=0;i<WIDTH;i++){
        unsigned t=(unsigned)a[i]+b[i]+carry;
        a[i]=(uint8_t)t;
        carry=t>>8;
    }
    if(carry || !less(a,modulus))difference(a,a,modulus);
}

/* Produce the public verification result from the OS signature buffer.
 * BigNumCompare in the guest consumes two length-prefixed values. */
void cse_validate(uint8_t *ram,unsigned src){
    uint8_t *out=ram+RESULT;
    *out++=0;
    if(cse_status!=VERIFY_KEY || src!=0x8000+SIGNATURE ||
       ram[SIGNATURE]!=WIDTH || memcmp(ram+SIGNATURE+1,signature,WIDTH) ||
       !less(signature,modulus)){cse_status=VERIFY_MALFORMED;return;}
    memset(out,0,WIDTH);
    for(unsigned i=WIDTH;i--;){
        uint8_t bits=signature[i];
        for(unsigned j=8;j--;bits<<=1){
            add_mod(out,out);
            if(bits&128)add_mod(out,signature);
        }
    }
    ram[RESULT]=WIDTH;
    cse_status=VERIFY_SIGNATURE;
}

/* Compute the other operand independently from the live guest MD5
 * digest and the TI signature selector. The OS performs its own compare. */
void cse_transform(uint8_t *ram){
    uint8_t *out=ram+EXPECTED;
    *out++=WIDTH;
    memset(out,0,WIDTH);
    if(cse_status!=VERIFY_SIGNATURE){
        ram[RESULT]=0;cse_status=VERIFY_MALFORMED;return;
    }
    out[0]=1;
    memcpy(out+1,ram+HASH,16);
    if(selector==0 || selector==3)add_mod(out,out);
    if(selector<2)difference(out,modulus,out);
    cse_status=memcmp(out,ram+RESULT+1,WIDTH)?VERIFY_MISMATCH:VERIFY_MATCH;
}
