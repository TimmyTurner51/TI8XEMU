#include "ti84.h"
#include "mem.h"
#include "lcd84.h"
#include "dbglog.h"

#include <fileioc.h>
#include <stddef.h>
extern const char rom_prefix[];
#include "mdport.h"
#include "cseboot.h"
#include "cseverify.h"
/* Native OUTI can write the six little-endian input latches on SE/CSE.
 * Keep the device computation and reads on the shared bus. */
MdUnit md;
_Static_assert(offsetof(MdUnit,w)==0 && sizeof md.w==24,"input latch layout");
static uint32_t md_value;
bool md_pending;
static bool md_present(void){
    return model!=M82 && model!=M83P;
}
#include <ti/vars.h>
#include <string.h>
#ifdef TI84EMU_CE
#include <sys/power.h>
#endif
#if TI84_ROM_COMPRESSED
#include <compression.h>
#endif


MemInitError g_mem_last_error = MEM_OK;

/* Capability selected by the board, independent of ROM identity. */
#ifndef T6A04_FAST_PORTS
#define T6A04_FAST_PORTS 1
#endif
uint8_t fast_t6a04 = T6A04_FAST_PORTS && !EMU_RC_LOG;

/*
 * Emulated RAM is backed by the CE's spare second graphics buffer at 0xD52C00
 * (the gfx back buffer, 76800 bytes), NOT the C heap. The toolchain's BSS+heap
 * window is only ~59 KiB (BSSHEAP_LOW D052C6 .. BSSHEAP_HIGH D13FD8), far too
 * small for the emulated machine's RAM. The back buffer is free as long as we
 * render single-buffered: call gfx_SetDrawScreen() before host gfx draws so UI
 * goes to 0xD40000, not guest RAM at 0xD52C00. Never gfx_SwapDraw.
 */
#define TI84_RAM_BASE ((uint8_t *)0xD52C00)
static uint8_t *g_ram;

/*
 * The 2 MiB ROM lives in archived AppVars (T4R00..). On the CE, archived
 * variables are stored in flash and are directly addressable, so instead of
 * copying 16 KiB pages into RAM we grab a direct flash pointer per chunk with
 * ti_GetDataPtr and read bytes straight from flash. This keeps RAM free for
 * the emulated machine and avoids per-access file reads.
 */
static const uint8_t *g_chunk_ptr[TI84_ROM_CHUNK_COUNT];
static bool g_rom_open;

#if TI84_ROM_COMPRESSED
/* One reusable 16 KiB zx7 decode buffer in BSS — not primary VRAM, so LCD blits
 * cannot paint decompressed ROM bytes onto the screen. */
static uint8_t   g_rom_dec[TI84_ROM_CHUNK_SIZE];
#define ROM_DEC_NONE   ((unsigned)-1)
static unsigned  g_rom_dec_chunk = ROM_DEC_NONE;
static uint8_t   g_chunk_fill[TI84_ROM_CHUNK_COUNT];
static uint8_t   g_pg_cache[TI84_FLASH_PAGE_SIZE];
static uint8_t   g_pg_cache_page = 0xFFu;
static bool      g_rom_decode_hold;

static void compressed_materialize_rdbase(void);

static void rom_decode_chunk(unsigned chunk) {
    if (g_chunk_fill[chunk]) {
        return;
    }
    if (g_rom_dec_chunk != chunk && g_chunk_ptr[chunk]) {
        zx7_Decompress(g_rom_dec, g_chunk_ptr[chunk]);
        g_rom_dec_chunk = chunk;
    }
}
#endif

/* Fast flash access: a direct pointer to the start of each 16 KiB flash page.
 * The AppVar chunks are 65000 bytes (not page-aligned), so a page that straddles
 * a chunk boundary is non-contiguous; those get a NULL entry and fall back to
 * a precomputed two-span read. Every other read becomes a table lookup + index with no
 * 32-bit division (which dominated the per-instruction cost). */
const uint8_t *g_page_ptr[256];
uint8_t model;
const char *const model_name[NMODEL]={"84 Plus SE","82","83 Plus","83 Plus SE","84 Plus","84 Plus CSE"};
static const char tags[NMODEL][5]={"SE01","8201","8301","8S01","8401","CS01"};
static const uint8_t last_bank[NMODEL]={127,7,31,127,63,127};

/* Pages which cross a 65000-byte AppVar boundary have exactly two spans. */
static struct {
    const uint8_t *first, *second;
    uint16_t split;
} spans[TI84_FLASH_PAGES];

/* Per-16KiB-slot direct base pointers, recomputed only when a bank register or
 * the memory-map mode changes. The TI-84 has no memory-mapped I/O (all I/O is
 * via Z80 ports), so a memory read is just g_rdbase[slot][off] - this collapses
 * the whole slot-decode + nested flash/RAM calls that dominated mem_read into a
 * shift, a table load and an indexed load (and inlines cleanly into the CPU).
 * A NULL read base means "flash page that straddles an AppVar chunk boundary":
 * those rare reads fall back to mem_read_slow. A NULL write base means flash or
 * unmapped, so the write is simply ignored. */
const uint8_t *g_rdbase[4];
uint8_t       *g_wrbase[4];
/* Fixed BSS caches do not depend on the OS heap. These pages hold
 * frequently executed routines in the SE system ROM. They stay read-only
 * in the guest map and are refreshed on every AppVar relocation. */
static uint8_t rom_cache[2][TI84_FLASH_PAGE_SIZE];
static void recalc_rdbase(void);

uint8_t g_bank_a_page;   /* port 06 */
uint8_t g_bank_b_sel;    /* port 07 */
uint8_t g_bank_c_sel;    /* port 05 */
uint8_t g_mem_mode;      /* port 04 bit 0: 0 = mode 0, 1 = mode 1 */

/* Debug: instruction PC for optional EMU_RC_LOG LCD traces. */
uint16_t g_dbg_cur_pc;

/* Generic register file for ports we don't model with real side effects
 * (CPU speed 0x20, flash-exec limits 0x22/0x23/0x25-0x28, etc). Most such
 * ports are config registers the OS writes then reads back, so the correct
 * default is "echo the last written value" rather than a constant 0xFF. */
uint8_t g_portreg[256];

uint8_t g_int_mask;
uint8_t g_int_status;
/* Cached interrupt line = (status & mask)!=0. Recomputed only when status or mask
 * change, so the CPU's per-instruction IRQ test is a single global byte read
 * (no function call) yet always current. */
uint8_t g_int_line;
static uint8_t xt_irq;
#if GUESTUSB
#include "seusb.h"
void mem_usb_irq(void);
#endif
static inline void update_int_line(void) {
    g_int_line = (uint8_t)((g_int_status & ((g_int_mask & 0x1f) | xt_irq)) != 0);
#if GUESTUSB
    g_int_line |= se_irq;
#endif
}
#if GUESTUSB
void mem_usb_irq(void){update_int_line();}
#endif
uint8_t g_flash_unlocked;
/* CSE flash is copy-on-write. Both generations belong to one sparse
 * ROM fingerprint and one library slot. No AppVar IO in the CPU loop. */
/* CSE repurposes both 16 KiB ROM caches. Save in small pieces so the
 * host OS never has to allocate 32 KiB while running the emulator. */
/* CE free RAM can be under 4 KiB with a split ROM chunk resident.
 * Restore legacy 4 KiB and current 1 KiB parts. When page zero fits
 * inside one small part the lengths alone are ambiguous, so also use
 * the legacy format for short single-page saves. */
enum { PART=1024, OLD_PART=4096 };
static const char part_names[]="0123456789ABCDEFGHIJKLMNOPQRSTUV";
typedef struct {
    uint8_t id[8],generation,page[2];
    uint16_t end[2];
} FlashSave;
static FlashSave save;
/* Sparse NOR metadata for CSE. Keep immutable ROM bytes in the pack.
 * Only the guest flash bus can program these cells, never the USB host.
 * A null page pointer makes both native and interpreted reads consult
 * the same sparse mapping. The boot page stays read-only. */
enum { META_PAGE=0xfe, META_CELLS=128, OLD_CELLS=24, OLD_META=2+4*OLD_CELLS };
typedef struct {
    uint8_t count,erased;
    uint16_t offset[META_CELLS];
    uint8_t value[META_CELLS],page[META_CELLS];
} FlashMeta;
static FlashMeta meta;
static const uint8_t *meta_base;
static bool blank_archive;
/* CSE also uses the low archive sector as transient flash during
 * app installation. Map it sparsely only after both full pages are
 * occupied elsewhere. Small BASIC-only changes use normal pages. */
static const uint8_t *low_base[4];
static bool low_journal(void){
    return save.page[0]>=12 && save.page[1]>=12;
}
static unsigned meta_sector(uint8_t page,unsigned off){
    return page==META_PAGE?off>>13:page>>2;
}
static uint8_t meta_read(uint8_t page,unsigned off){
    uint8_t original=255;
    if(page==META_PAGE || page<12){
        const uint8_t *base=page==META_PAGE?meta_base:low_base[page-8];
        if(!(meta.erased&(1u<<meta_sector(page,off))))original=base[off];
    }
    for(unsigned i=0;i<meta.count;i++)if(meta.page[i]==page && meta.offset[i]==off)
        return original&meta.value[i];
    return original;
}
static uint8_t prog_step,changed,overflow;
uint8_t prog_used;
static const uint8_t *cse_p0;
static char filename[]="T8FPA0";
static void prog_reset(void){
    changed=overflow=prog_step=prog_used=0;
    cse_p0=NULL;
    memset(&save,0,sizeof save);
    memset(&meta,0,sizeof meta);meta_base=NULL;
}
static __attribute__((noinline)) unsigned part_size(const FlashSave *p,unsigned k,unsigned size){
    unsigned end=p->end[k>>4],start=(k&15)*size;
    if(start>=16384 || end<=start)return 0;
    return end-start>size?size:end-start;
}
static __attribute__((noinline)) unsigned part_index(unsigned k,unsigned size){
    return size==OLD_PART?(k>>4)*4+(k&15):k;
}
static __attribute__((noinline)) uint16_t flash_sum(const void *ptr,unsigned n,uint16_t a){
    const uint8_t *b=ptr;
    for(unsigned i=0;i<n;i++)a=(uint16_t)((a<<5)|(a>>11))^b[i];
    return a;
}
static __attribute__((noinline)) uint16_t check_part(const FlashSave *p,unsigned k,const void *b,unsigned n){
    return flash_sum(b,n,flash_sum(p,sizeof *p,0x8d29+k));
}
static __attribute__((noinline)) void load_set(unsigned gen){
    static const void *part[32];
    unsigned size=PART;
    static FlashSave hdr;
    static FlashMeta candidate;
    memset(&candidate,0,sizeof candidate);
    filename[4]='A'+gen;
    for(unsigned k=0;k<32;k++){
        if(k && !part_size(&hdr,k,size))continue;
        unsigned index=part_index(k,size);
        filename[5]=part_names[index];
        uint8_t h=ti_Open(filename,"r");
        if(!h)return;
        unsigned n=ti_GetSize(h);
        const FlashSave *p=ti_GetDataPtr(h);
        ti_Close(h);
        if(!p || n<=sizeof hdr+2)return;
        if(!k){
            if(memcmp(p->id,save.id,8) || (p->generation&1)!=gen ||
               (prog_used && (int8_t)(p->generation-save.generation)<=0))return;
            hdr=*p;
            if(hdr.end[0]<=PART || n==sizeof hdr+2+part_size(&hdr,0,OLD_PART))size=OLD_PART;
            if(!hdr.end[0] || hdr.page[0]==hdr.page[1])return;
            for(unsigned i=0;i<2;i++){
                if(!hdr.end[i]){if(hdr.page[i])return;}
                else if(hdr.end[i]>16384 || hdr.page[i]<8 || hdr.page[i]>0xe3)return;
            }
        }else if(memcmp(p,&hdr,sizeof hdr))return;
        unsigned m=part_size(&hdr,k,size);
        const uint8_t *b=(const uint8_t *)(p+1);
        unsigned extra=0;
        if(!k && (n==sizeof hdr+2+m+sizeof candidate || n==sizeof hdr+2+m+OLD_META)){
            extra=n-sizeof hdr-2-m;
            unsigned cells=(extra-2)/4;
            /* Offsets, values and page IDs are three parallel arrays.
             * Use the stored capacity as their stride for older saves. */
            memcpy(&candidate,b+m,2+cells*2);
            memcpy(candidate.value,b+m+2+2*cells,cells);
            memcpy(candidate.page,b+m+2+3*cells,cells);
            if(candidate.erased>7 || candidate.count>cells)return;
            for(unsigned i=0;i<candidate.count;i++){
                unsigned pg=candidate.page[i];
                if(candidate.offset[i]>=16384 || (pg!=META_PAGE &&
                   (pg<8 || pg>=0xe0 || (pg>=12 && !blank_archive))))return;
            }
        }
        if(n!=sizeof hdr+2+m+extra || check_part(p,index,b,m+extra)!=(uint16_t)(b[m+extra]|(b[m+extra+1]<<8)))return;
        part[k]=b;
    }
    /* Validation precedes any change to the previous generation. */
    save=hdr;
    meta=candidate;
    for(unsigned k=0;k<32;k++){
        unsigned n=part_size(&save,k,size);
        if(n)memcpy(rom_cache[k>>4]+(k&15)*size,part[k],n);
    }
    prog_used=1;
}
void mem_app_reply(const uint8_t *data,unsigned n){
    unsigned count=save.page[1]?2:(save.page[0]?1:0);
    cse_response(data,n,count?rom_cache[0]:NULL,count);
}
static void load_changes(const uint8_t *id,unsigned slot){
    memcpy(save.id,id,8);
    filename[3]=rom_prefix[slot];
    load_set(0);load_set(1);
}
static bool commit_part(unsigned k){
    unsigned size=save.end[0]<=PART?OLD_PART:PART;
    unsigned n=part_size(&save,k,size);
    if(!n)return true;
    unsigned index=part_index(k,size);
    filename[5]=part_names[index];
    uint8_t h=ti_Open(filename,"r");
    if(h){
        const void *p=ti_GetDataPtr(h);
        bool ours=p && ti_GetSize(h)>=sizeof save && !memcmp(p,save.id,8);
        ti_Close(h);
        if(!ours)return false;
    }
    const uint8_t *b=rom_cache[k>>4]+(k&15)*size;
    uint16_t sum=check_part(&save,index,b,n);
    bool extra=!k && (meta.count || meta.erased);
    if(extra)sum=flash_sum(&meta,sizeof meta,sum);
    h=ti_Open(filename,"w");
    if(!h)return false;
    bool ok=ti_Write(&save,1,sizeof save,h)==sizeof save &&
        ti_Write(b,1,n,h)==n &&
        (!extra || ti_Write(&meta,1,sizeof meta,h)==sizeof meta) &&
        ti_Write(&sum,1,2,h)==2 && ti_SetArchiveStatus(true,h);
    return ti_Close(h) && ok;
}
/* Save the inactive generation, writing its first part last. No ROM
 * pointers may be used after the first call to ti_SetArchiveStatus. */
bool mem_rejected_app(void){
    return model==MCSE && !overflow && changed &&
        cse_unused(save.page,rom_cache[0],rom_cache[1]);
}
bool mem_commit(void){
    if(model!=MCSE)return true;
    if(overflow)return false;
    if(!changed)return true;
    /* A disconnected host can leave programmed pages in RAM before the
       ROM sends its final reply. Preserve the previous saved generation. */
    if(cse_boot.receiving)return false;
    if(mem_rejected_app())return true;
    filename[4]='A'+(++save.generation&1);
    for(int k=31;k>=0;k--)if(!commit_part(k))return false;
    return true;
}
/* Port 0x21: SE memory-mode / model bits (Wabbitemu port21_83pse). Only the low
 * 2 bits (model_bits) matter to the OS here: cross_page_jump (ram:2B09) reads
 * (port21 & 3) and, when zero, masks bcall page bytes with &0x3F to a real flash
 * page. Defaults to 0, so a 0xFF page byte (flags|0x3F) maps to flash page 0x3F
 * instead of being written raw (which would select bogus RAM page 7). */
uint8_t g_port21;
uint8_t g_keypad_row;
/* TI-84 keypad matrix: g_kb_matrix[group] bit b = 1 when key (group,bit) is
 * held. Groups 0..6 (group 7 unused). The host fills this each frame via
 * mem_set_keys. g_on_pressed is the ON key level (separate from the matrix). */
uint8_t g_kb_matrix[8];
uint8_t g_on_pressed;
uint8_t g_link_data;
#if GUESTUSB
#include "tipring.h"
static TipRing jack;
/* Test tap, in guest T-states. The host consumes the first 64 changes.
 * The raw line levels are also usable for a virtual peer. */
uint8_t jack_count,jack_state[64],jack_speed[64];
uint32_t jack_time[64],jack_clock;
void jack_set_peer(uint8_t low){
    jack.peer=low&3;
    g_link_data=tip_read(TI84_PLUS_SE,jack);
}
static void jack_reset(void){
    jack.latch=0;jack_count=0;jack_set_peer(0);
}
static void jack_write(uint8_t v){
    uint8_t old=g_link_data;
    jack.latch=v;jack_set_peer(jack.peer);
    if(((old^g_link_data)&3) && jack_count<64){
        jack_time[jack_count]=jack_clock;
        jack_speed[jack_count]=g_portreg[32]&3;
        jack_state[jack_count++]=g_link_data&3;
    }
}
#endif

/* Crystal timers (83+SE/84+): three down-counters clocked off the 32 kHz
 * crystal. On expiry each latches port-04 read bit 5/6/7 and a status bit
 * (bit 1) readable from its control port (0x31/0x34/0x37). */
static struct {
    uint8_t  freq[3], ctrl[3], val[3], reload[3], expired[3], any;
    uint32_t accum[3], div[3];
} xt;

static bool chunk_var_name(unsigned chunk, char *out, size_t out_len) {
    if (chunk >= TI84_ROM_CHUNK_COUNT) {
        return false;
    }
    out[0] = 'T';
    out[1] = '4';
    out[2] = 'R';
#if TI84_ROM_COMPRESSED
    if (out_len < 8) {
        return false;
    }
    out[3] = (char)('0' + (chunk / 100u) % 10u);
    out[4] = (char)('0' + (chunk / 10u) % 10u);
    out[5] = (char)('0' + chunk % 10u);
    out[6] = '\0';
#else
    if (out_len < 7) {
        return false;
    }
    out[3] = (char)('0' + (chunk / 10u) % 10u);
    out[4] = (char)('0' + chunk % 10u);
    out[5] = '\0';
#endif
    return true;
}

/*
 * Open a ROM chunk, grab its data pointer, then close the handle. Works for
 * AppVars in archive (flash) or RAM — ti_Open/ti_OpenVar + ti_GetDataPtr
 * handle both. Archived pointers stay valid (no archive GC during normal runs).
 * RAM-resident chunks (e.g. T4R127 when archive is fragmented) are fine too.
 */
static bool chunk_resolve(unsigned chunk) {
    char name[8];
    uint8_t handle;
    void *ptr;

    if (chunk >= TI84_ROM_CHUNK_COUNT) {
        return false;
    }
    if (g_chunk_ptr[chunk]) {
        return true;
    }
    if (!chunk_var_name(chunk, name, sizeof(name))) {
        return false;
    }

    handle = ti_OpenVar(name, "r", OS_TYPE_APPVAR);
    if (!handle) {
        handle = ti_Open(name, "r");
    }
    if (!handle) {
        g_mem_last_error = MEM_ERR_OPEN;
        return false;
    }

#if TI84_ROM_COMPRESSED
    {
        uint16_t sz = ti_GetSize(handle);
        /* Erased-flash padding (all 0xFF) compresses to a few dozen bytes. */
        g_chunk_fill[chunk] = (uint8_t)(sz <= 256u);
    }
#endif

#if !TI84_ROM_COMPRESSED
    uint32_t remain = TI84_FLASH_SIZE - (uint32_t)chunk * TI84_ROM_CHUNK_SIZE;
    if (ti_GetSize(handle) != (remain < TI84_ROM_CHUNK_SIZE ? remain : TI84_ROM_CHUNK_SIZE)) {
        ti_Close(handle);
        g_mem_last_error = MEM_ERR_READ;
        return false;
    }
#endif
    ptr = ti_GetDataPtr(handle);
    ti_Close(handle);
    if (!ptr) {
        g_mem_last_error = MEM_ERR_READ;
        return false;
    }
    g_chunk_ptr[chunk] = (const uint8_t *)ptr;
    return true;
}

#include "patterns.h"
/* Decode up to two command wrappers in the immutable low ROM. Only the
 * arguments of a fixed native operation survive. No ROM address is a
 * host branch target. A missing entry has an impossible PC high byte. */
uint8_t lcd_leaf[2][9];
static void link_commands(void){
    static const uint8_t wait[]={0xf5,0xdb,2,0xe6,2,0x28,0xfa,0xfd,0xcb,0x41,0x5e};
    static const uint8_t delay[]={0xf5,0x23,0x2b,0xf1,0xc9};
    const uint8_t *rom=g_page_ptr[0];
    memset(lcd_leaf,0xff,sizeof lcd_leaf);
    if(!fast_t6a04 || !rom)return;
    unsigned used=0;
    for(unsigned i=0;i<=0x4000-5 && used<2;i++){
        const uint8_t *start=memchr(rom+i,0xf5,0x4000-4-i);
        if(!start)break;
        i=start-rom;
        if(start[1]!=0x3e || start[2]<4 || start[2]>7)continue;
        bool jr=start[3]==0x18;
        int call=jr?(int)i+5+(int8_t)start[4]:(int)i+3;
        if(call<0 || call>0x4000-7)continue;
        const uint8_t *p=rom+call;
        if(p[0]!=0xcd || p[3]!=0xd3 || p[4]!=16 || p[5]!=0xf1 || p[6]!=0xc9)continue;
        unsigned target=p[1]+256u*p[2];
        if(target>0x4000-22)continue;
        const uint8_t *q=rom+target;
        if(memcmp(q,wait,sizeof wait) || q[11]!=0xc4 || memcmp(q+11,q+14,3) ||
           memcmp(q+11,q+17,3) || q[20]!=0xf1 || q[21]!=0xc9)continue;
        unsigned inner=q[12]+256u*q[13];
        if(inner>0x4000-sizeof delay || memcmp(rom+inner,delay,sizeof delay))continue;
        uint8_t *d=lcd_leaf[used++];
        d[0]=i+1;d[1]=(i+1)>>8;d[2]=start[2];
        d[3]=call+3;d[4]=(call+3)>>8;
        d[5]=target+20;d[6]=(target+20)>>8;
        d[7]=162+12*jr;d[8]=16+jr;
    }
}
extern void jit_reset(void);
#include "trace_rom.h"
RomInfo roms[ROM_SLOTS];
const char rom_prefix[]="PQSTUVR";
uint8_t rom_current=ROM_NONE;

/* The SE OS label is optional display metadata, never a model check.
 * Only render a short printable version, never raw ROM text. */
static __attribute__((noinline)) void version_label(RomInfo *r,const uint8_t *page){
    const uint8_t *v=page+(r->model==MCSE?0x65:0x64);
    strcpy(r->version,"Unknown");
    if(v[0]<'0' || v[0]>'9' || v[1]!='.' || v[2]<'0' || v[2]>'9')return;
    unsigned n=0;
    while(n<8 && ((v[n]>='0' && v[n]<='9') || v[n]=='.' ||
          (v[n]>='A' && v[n]<='Z')))n++;
    memcpy(r->version,v,n);
    r->version[n]=0;
}

/* The manifest and every pool header are checked before publishing
 * pointers. File handles are transient. No decompressor on bank switches. */
static __attribute__((noinline)) const uint8_t *rom_part(char name[],unsigned n,unsigned *size){
    name[3]='0'+n/10;
    name[4]='0'+n%10;
    uint8_t h=ti_Open(name,"r");
    if(!h)return NULL;
    *size=ti_GetSize(h);
    const uint8_t *p=ti_GetDataPtr(h);
    ti_Close(h);
    if(!p || *size<10 || p[8]!=n)return NULL;
    return p;
}
static int sparse_pages(unsigned slot,bool mount) {
    if(slot==ROM_RAW)return 0;
    if(slot>=ROM_RAW)return -1;
    char name[]="T4P00";
    name[2]=rom_prefix[slot];
    unsigned size=0,id;
    static const uint8_t *part[43];
    const uint8_t *first=rom_part(name,0,&size);
    if(!first)return -1;
    for(id=0;id<NMODEL && memcmp(first,tags[id],4);id++);
    if(id==NMODEL)return -1;
    unsigned pages=id==MCSE?256:128;
    const uint8_t *index=first+10,*group=first;
    bool shared=!first[9];
    if(shared){
        if(size!=20+pages)return -1;
        group=index+pages;
        if(memcmp(group,"RP01",4) || group[8])return -1;
        name[1]='8';name[2]='D';
    }
    unsigned count=group[9];
    if(!count || count>128)return -1;
    for(unsigned n=0;n*3<count;n++){
        const uint8_t *data=n||shared?rom_part(name,n,&size):first;
        if(!data || data[9]!=count || memcmp(data,group,8))return -1;
        unsigned left=count-3*n,off=10+(!n && !shared?pages:0);
        if(size!=off+(left<3?left:3)*TI84_FLASH_PAGE_SIZE)return -1;
        part[n]=data+off;
    }
    for (unsigned page=0;page<pages;page++)
        if(index[page]>=count)return -1;
    if(!mount){
        RomInfo *r=roms+slot;
        r->model=id;
        r->parts=(count+2)/3+shared;
        r->kib=count*16;
        version_label(r,part[index[0]/3]+(index[0]%3)*TI84_FLASH_PAGE_SIZE);
        return 1;
    }

    for (unsigned page=0;page<pages;page++) {
        unsigned k=index[page];
        g_page_ptr[page]=part[k/3]+(k%3)*TI84_FLASH_PAGE_SIZE;
    }
    if(id==MCSE){
        /* Only extend scratch writes into an initially blank archive.
         * All pages in a blank sparse pack alias one erased page. */
        const uint8_t *base=g_page_ptr[8];
        blank_archive=base[0]==255 && !memcmp(base,base+1,16383) &&
            !memcmp(index+8,index+9,0xe3-8);
        if(!g_rom_open)load_changes(first,slot);
    }
    return 1;
}

/* Run at startup before the guest is initialized. The library stores
 * small summaries only. Reopen the chosen set when mapping the ROM. */
void rom_discover(void){
    memset(roms,0,sizeof roms);
    rom_current=ROM_NONE;
    void *cursor=NULL;
    const char *name;
    while((name=ti_Detect(&cursor,NULL))!=NULL){
        if(name[0]!='T' || name[1]!='4' || !name[2])continue;
        for(unsigned i=0;i<ROM_SLOTS;i++){
            if(name[2]!=rom_prefix[i])continue;
            unsigned len=i==ROM_RAW && TI84_ROM_COMPRESSED?6:5;
            if(strlen(name)!=len)continue;
            unsigned j=3;
            while(j<len && name[j]>='0' && name[j]<='9')++j;
            if(j==len)roms[i].state=ROM_BAD;
        }
    }
    for(unsigned i=0;i<ROM_SLOTS;i++){
        RomInfo *r=roms+i;
        if(!r->state)continue;
        if(i==ROM_RAW){
            unsigned j=0;
            while(j<TI84_ROM_CHUNK_COUNT && chunk_resolve(j))++j;
            if(j!=TI84_ROM_CHUNK_COUNT)continue;
            r->parts=j;r->kib=2048;
#if !TI84_ROM_COMPRESSED
            version_label(r,g_chunk_ptr[0]);
#endif
        }else{
#if TI84_ROM_COMPRESSED
            continue;
#else
            if(sparse_pages(i,false)!=1)continue;
#endif
        }
        r->state=ROM_READY;
        if(rom_current==ROM_NONE)rom_current=i;
#if PREFER_CSE
        if(i==1 && r->model==MCSE)rom_current=i;
#endif
    }
    memset(g_chunk_ptr,0,sizeof g_chunk_ptr);
}
static __attribute__((noinline)) void build_page_table(bool sparse) {
    unsigned page;
#if TI84_ROM_COMPRESSED
    /* Compressed chunks are not directly mapped; flash_byte decodes on demand. */
    for (page = 0; page < TI84_FLASH_PAGES; page++) {
        g_page_ptr[page] = NULL;
    }
#else
    if (!sparse) for (page = 0; page < TI84_FLASH_PAGES; page++) {
        uint32_t start = (uint32_t)page * TI84_FLASH_PAGE_SIZE;
        uint32_t end = start + TI84_FLASH_PAGE_SIZE - 1u;
        unsigned c0 = (unsigned)(start / TI84_ROM_CHUNK_SIZE);
        unsigned c1 = (unsigned)(end / TI84_ROM_CHUNK_SIZE);
        if (c0 == c1 && c0 < TI84_ROM_CHUNK_COUNT && g_chunk_ptr[c0]) {
            uint32_t within = start - (uint32_t)c0 * TI84_ROM_CHUNK_SIZE;
            g_page_ptr[page] = g_chunk_ptr[c0] + within;
        } else {
            unsigned offset = (unsigned)(start % TI84_ROM_CHUNK_SIZE);
            spans[page].first = g_chunk_ptr[c0] + offset;
            spans[page].second = g_chunk_ptr[c1];
            spans[page].split = TI84_ROM_CHUNK_SIZE - offset;
            g_page_ptr[page] = NULL;
        }
    }
    if(model==MCSE){
        meta_base=g_page_ptr[META_PAGE];
        for(unsigned l=0;l<4;l++){
            low_base[l]=g_page_ptr[8+l];
            if(low_journal() && (meta.erased&4))g_page_ptr[8+l]=NULL;
        }
        for(unsigned j=0;j<meta.count;j++)
            if(low_journal())g_page_ptr[meta.page[j]]=NULL;
        if(meta.count || meta.erased)g_page_ptr[META_PAGE]=NULL;
        cse_p0=NULL;
        for(unsigned i=0;i<2;i++){
            unsigned pg=save.page[i],n=save.end[i];
            if(pg){
                memcpy(rom_cache[i]+n,g_page_ptr[pg]+n,16384-n);
                g_page_ptr[pg]=rom_cache[i];
            }
        }
        if(!save.page[1] && g_page_ptr[0]){
            cse_p0=g_page_ptr[0];
            memcpy(rom_cache[1],cse_p0,16384);
            g_page_ptr[0]=rom_cache[1];
        }
        return;
    }
    static const uint8_t hot[] = {0, 0x7C};
    for (unsigned i = 0; i < sizeof hot; i++) {
        page = hot[i];
        if (!g_page_ptr[page]) continue;
        memcpy(rom_cache[i], g_page_ptr[page], TI84_FLASH_PAGE_SIZE);
        g_page_ptr[page] = rom_cache[i];
    }
#endif
}

static uint8_t flash_byte(uint32_t rom_off) {
#if TI84_ROM_COMPRESSED
    unsigned chunk;
    uint32_t within;
    if (rom_off >= TI84_FLASH_SIZE) {
        return 0xFF;
    }
    chunk = (unsigned)(rom_off / TI84_ROM_CHUNK_SIZE);
    within = rom_off % TI84_ROM_CHUNK_SIZE;
    if (chunk >= TI84_ROM_CHUNK_COUNT || !g_chunk_ptr[chunk]) {
        return 0xFF;
    }
    if (g_chunk_fill[chunk]) {
        return 0xFF;
    }
    rom_decode_chunk(chunk);
    return g_rom_dec[within];
#else
    /* Fast path: whole 16 KiB page lives inside one AppVar chunk. */
    const uint8_t *pp = g_page_ptr[(rom_off >> 14) & (TI84_FLASH_PAGES - 1u)];
    if (pp) {
        return pp[rom_off & (TI84_FLASH_PAGE_SIZE - 1u)];
    }

    unsigned page = (unsigned)(rom_off >> 14);
    uint16_t off = (uint16_t)(rom_off & 0x3FFFu);
    if (page >= TI84_FLASH_PAGES) return 0xFF;
    return off < spans[page].split ? spans[page].first[off]
                                   : spans[page].second[off - spans[page].split];
#endif
}

static __attribute__((noinline)) void mem_zero_state(void) {
    g_bank_a_page = last_bank[model];
    g_bank_b_sel = model==M82?0x81:last_bank[model];
    g_bank_c_sel = 0;
    g_mem_mode = 0;
    memset(g_portreg, 0, sizeof g_portreg);
    memset(&md, 0, sizeof md); md_pending = true;
    if (model == MCSE) g_portreg[14] = g_portreg[15] = 1;
    g_dbg_cur_pc = 0;
    g_int_mask = g_int_status = 0;
    update_int_line();
    g_flash_unlocked = g_port21 = g_keypad_row = g_on_pressed = g_link_data = 0;
    memset(g_kb_matrix, 0, sizeof g_kb_matrix);
#if GUESTUSB
    se_reset(); jack_reset();
#endif
    memset(&xt, 0, sizeof xt);
    xt_irq = 0;
    if (g_ram) memset(g_ram, 0, TI84_RAM_SIZE);
}

bool mem_init(void) {
    unsigned i;

    lcd84_reset();
    g_mem_last_error = MEM_OK;
    g_ram = TI84_RAM_BASE;
    prog_reset();
    mem_zero_state();
    g_rom_open = false;
    memset(g_chunk_ptr, 0, sizeof g_chunk_ptr);
    memset(g_page_ptr, 0, sizeof g_page_ptr);

    model=roms[rom_current].model;
    fast_t6a04=T6A04_FAST_PORTS && !EMU_RC_LOG && model!=MCSE;
    int packed=sparse_pages(rom_current,true);
    if (packed<0) {g_mem_last_error=MEM_ERR_READ;return false;}
    if (!packed) for (i = 0; i < TI84_ROM_CHUNK_COUNT; i++) {
        if (!chunk_resolve(i)) {
            if (g_mem_last_error == MEM_OK) {
                g_mem_last_error = MEM_ERR_OPEN;
            }
            mem_shutdown();
            return false;
        }
    }
    build_page_table(packed!=0);
    if(model==MCSE)cse_boot_mount(g_page_ptr);
    else cse_abort();
    check_patterns();
    link_commands();
    jit_reset();
    verify_trace_rom();

#if TI84_ROM_COMPRESSED
    g_rom_dec_chunk = ROM_DEC_NONE;
    g_pg_cache_page = 0xFFu;
#endif

    recalc_rdbase();   /* prime the per-slot direct base pointers */
    g_rom_open = true;
    return true;
}

#if EMU_RC_LOG
bool mem_resolve_chunks(void) {
    unsigned i;
    /* Re-acquire the flash data pointers for every ROM AppVar. Needed after an
     * archive operation (e.g. archiving a debug-log var) which can garbage-
     * collect flash and invalidate the pointers we cached. RAM is left intact so
     * a paused emulation can resume. */
    for (i = 0; i < TI84_ROM_CHUNK_COUNT; i++) {
        g_chunk_ptr[i] = NULL;
    }
    for (i = 0; i < TI84_FLASH_PAGES; i++) {
        g_page_ptr[i] = NULL;
    }
    model=roms[rom_current].model;
    fast_t6a04=T6A04_FAST_PORTS && !EMU_RC_LOG && model!=MCSE;
    int packed=sparse_pages(rom_current,true);
    if (packed<0) {g_mem_last_error=MEM_ERR_READ;return false;}
    if (!packed) for (i = 0; i < TI84_ROM_CHUNK_COUNT; i++) {
        if (!chunk_resolve(i)) {
            return false;
        }
    }
    build_page_table(packed!=0);
    check_patterns();
    link_commands();
    jit_reset();
    verify_trace_rom();
#if TI84_ROM_COMPRESSED
    mem_invalidate_rom_dec();
#endif
    recalc_rdbase();
    return true;
}
#endif

void mem_reset(void) {
    cse_abort();
    prog_step = 0;
    mem_zero_state();
    recalc_rdbase();
}

void mem_shutdown(void) {
    memset(g_chunk_ptr, 0, sizeof g_chunk_ptr);
    g_rom_open = false;
    g_ram = NULL;   /* points into VRAM; nothing to free */
#if TI84_ROM_COMPRESSED
    g_rom_dec_chunk = ROM_DEC_NONE;
    g_pg_cache_page = 0xFFu;
#endif
}

static uint8_t ram_phys_read(uint32_t phys) {
    if (!g_ram || phys >= TI84_RAM_SIZE) {
        return 0xFF;
    }
    return g_ram[phys];
}

/*
 * Resolve which page register governs a given 0x4000-sized slot, honoring
 * the port-04 memory map mode (WikiTI 83Plus:Ports:04).
 *
 *   slot 1 = 0x4000-0x7FFF, slot 2 = 0x8000-0xBFFF, slot 3 = 0xC000-0xFFFF
 *
 * Mode 0: slot1=port06, slot2=port07, slot3=port05
 * Mode 1: slot1=port06&0xFE, slot2=port06|0x01, slot3=port07
 */
static uint8_t bank_reg_for_slot(unsigned slot) {
    if (g_mem_mode) {
        switch (slot) {
        case 1: return (uint8_t)(g_bank_a_page & 0xFEu);
        case 2: return (uint8_t)(g_bank_a_page | 0x01u);
        default: return g_bank_b_sel;
        }
    }
    switch (slot) {
    case 1: return g_bank_a_page;
    case 2: return g_bank_b_sel;
    default: return g_bank_c_sel;
    }
}

/* For a RAM-mapped bank the page is reg & (ram_pages-1) (Wabbitemu
 * update_bank_1/2), i.e. the low 3 bits on the 8-page SE - NOT reg & 0x7F.
 * Flash uses the full 7-bit page (128 pages). */
/* Some BootFree builds copy a page helper into guest RAM. That helper
 * accepts a RAM source from the CSE OS but treats HL >= 8000h after
 * any LDI as a flash boundary. Use its own count-checked LDIR path
 * when BOTH operands are already in RAM. No flash reads are redirected.
 * Require a known firmware routine and an exact match in live RAM.
 * Neither the original image nor the guest code is ever rewritten. */
void mem_boot_call(Z80 *c){
    if(model!=MCSE || g_mem_mode || c->pc<0x4000 || c->pc>0x7ffe ||
       !g_rdbase[1] || !g_wrbase[2])return;
    const uint8_t *id=g_rdbase[1]+(c->pc&0x3fff);
    if(id[1]!=0x80)return;
    if((id[0]==0x90 || id[0]==0x18) &&
       (g_rdbase[1] != g_page_ptr[id[0]==0x90?0xfc:0xf6] ||
        c->pc!=(id[0]==0x90?0x5615:0x5ddd)))return;
    unsigned src=(c->h<<8)|c->l;
    uint8_t *ram=g_wrbase[2];
    cse_enter(id[0],ram,src,(c->b<<8)|c->c);
    /* Execute only for these four empty vectors on this OS transfer path.
     * The Z80 still executes RST, the vector, RET and BigNumCompare. */
    if(!cse_audit.enabled || cse_boot.missing!=15 || !cse_boot.receiving)return;
    if(id[0]==0x63 && c->pc==0x5dfa && g_rdbase[1]==g_page_ptr[0xf6]){
        unsigned n=cse_boot.requested;
        bool layout=!overflow && save.page[0] && ((n==1 && !save.page[1]) ||
            (n==2 && save.page[1] && save.page[1]+1==save.page[0]));
        bool ok=cse_header(ram,layout?rom_cache[0]:NULL,rom_cache[n==2]);
        c->f=(c->f&~Z80_FLAG_Z)|(ok?Z80_FLAG_Z:0);
    }else if(g_rdbase[1]==g_page_ptr[0xfc]){
        if(id[0]==0x9f && c->pc==0x4404)cse_setup_key();
        if(id[0]==0xa2 && c->pc==0x440a)cse_validate(ram,src);
        if(id[0]==0xa5 && c->pc==0x440d)cse_transform(ram);
    }
}
bool mem_bootfree_ram_copy(const Z80 *c){
#if CSE_RAMCOPY
    const uint8_t *boot=g_page_ptr[255];
    if(model!=MCSE || g_mem_mode || !g_wrbase[2] || !boot ||
       !(c->d & c->h & 128))return false;
    unsigned len=(c->b<<8)|c->c;
    unsigned src=(c->h<<8)|c->l,dst=(c->d<<8)|c->e;
    return len && src+len<=65536 && dst+len<=65536 &&
        !memcmp(boot+0x13d6,"BootFree ",9) &&
        !memcmp(boot+0x138d,"\xed\xa0\xe2\x29\x81\xcb\x7c\x28\xf7",9) &&
        !memcmp(boot+0x13a1,"\x78\xb1\x28\x02\xed\xb0",6) &&
        !memcmp(g_wrbase[2]+0x100,boot+0x137e,54);
#else
    (void)c;
    return false;
#endif
}
static uint8_t color_page(unsigned slot,uint8_t reg){
    return (reg&127)|((g_portreg[slot==1?14:15]&1)<<7);
}
static uint8_t mapped_read(unsigned slot,uint8_t reg, uint16_t slot_off) {
    if (reg & 0x80u) {
        return ram_phys_read((uint32_t)(((reg & (TI84_RAM_PAGES - 1u)) << 14) | slot_off));
    }
    if(model==MCSE){
        uint8_t p=color_page(slot,reg);
        if(!g_page_ptr[p] && (p==META_PAGE || (p>=8 && p<0xe0)))return meta_read(p,slot_off);
        return g_page_ptr[p][slot_off];
    }
    return flash_byte(((uint32_t)(reg & 0x7Fu) << 14) | slot_off);
}

/* Resolve one bank register to its read/write base pointers using the bit-7
 * flash/RAM rule (matches mapped_read/mapped_write). */
static void set_slot_base(unsigned slot, uint8_t reg) {
    if (reg & 0x80u) {
        uint8_t *p = g_ram + ((uint32_t)(reg & (TI84_RAM_PAGES - 1u)) << 14);
        g_rdbase[slot] = p;
        g_wrbase[slot] = p;
    } else {
        unsigned page=reg & 0x7fu;
        if(model==MCSE){
            page=color_page(slot,reg);
        }
        g_rdbase[slot] = g_page_ptr[page];   /* NULL if it spans a chunk */
        g_wrbase[slot] = NULL;                        /* flash writes go through the bus */
    }
}

/* Recompute the 4 slot base pointers from the current banking state. Cheap, and
 * only called when a page register or the memory-map mode actually changes. */
/* Bumped on every memory-map change so the recompiler can invalidate cached
 * blocks (a logical PC maps to different bytes after a bank/mode switch). */
uint32_t g_map_gen;
uint8_t fetch_dirty=1;

uint32_t mem_map_gen(void) { return g_map_gen; }

#if TI84_ROM_COMPRESSED
static const uint8_t *decoded_page_live(unsigned page) {
    if (page >= TI84_FLASH_PAGES || !g_chunk_ptr[page]) {
        return NULL;
    }
    if (g_chunk_fill[page]) {
        return NULL;
    }
    rom_decode_chunk(page);
    return g_rom_dec;
}

static const uint8_t *pin_flash_page(unsigned page) {
    const uint8_t *live;

    if (g_pg_cache_page == page) {
        return g_pg_cache;
    }
    live = decoded_page_live(page);
    if (!live) {
        return NULL;
    }
    memcpy(g_pg_cache, live, TI84_FLASH_PAGE_SIZE);
    g_pg_cache_page = (uint8_t)page;
    return g_pg_cache;
}

static void compressed_materialize_rdbase(void) {
    struct FlashMap { unsigned slot; unsigned page; } flash[4];
    unsigned nf = 0;
    unsigned chunks[4];
    unsigned nc = 0;
    unsigned i, j;

    flash[nf].slot = 0u;
    flash[nf].page = 0u;
    nf++;

    {
        uint8_t reg = bank_reg_for_slot(1);
        if (!(reg & 0x80u)) {
            flash[nf].slot = 1u;
            flash[nf].page = (unsigned)(reg & 0x7Fu);
            nf++;
        }
    }
    {
        uint8_t reg = bank_reg_for_slot(2);
        if (!(reg & 0x80u)) {
            flash[nf].slot = 2u;
            flash[nf].page = (unsigned)(reg & 0x7Fu);
            nf++;
        }
    }
    if (g_mem_mode) {
        uint8_t reg = bank_reg_for_slot(3);
        if (!(reg & 0x80u)) {
            flash[nf].slot = 3u;
            flash[nf].page = (unsigned)(reg & 0x7Fu);
            nf++;
        }
    }

    for (i = 0; i < nf; i++) {
        unsigned c = flash[i].page;
        for (j = 0; j < nc; j++) {
            if (chunks[j] == c) {
                break;
            }
        }
        if (j == nc) {
            chunks[nc++] = c;
        }
    }

    if (nc <= 1u) {
        for (i = 0; i < nf; i++) {
            g_rdbase[flash[i].slot] = decoded_page_live(flash[i].page);
            g_wrbase[flash[i].slot] = NULL;
        }
    } else if (nf == 2u) {
        g_rdbase[flash[0].slot] = pin_flash_page(flash[0].page);
        g_wrbase[flash[0].slot] = NULL;
        g_rdbase[flash[1].slot] = decoded_page_live(flash[1].page);
        g_wrbase[flash[1].slot] = NULL;
    } else {
        for (i = 0; i + 1u < nf; i++) {
            g_rdbase[flash[i].slot] = pin_flash_page(flash[i].page);
            g_wrbase[flash[i].slot] = NULL;
        }
        g_rdbase[flash[nf - 1u].slot] = decoded_page_live(flash[nf - 1u].page);
        g_wrbase[flash[nf - 1u].slot] = NULL;
    }

    g_wrbase[0] = NULL;
    if (!g_mem_mode) {
        uint8_t *p = g_ram + ((uint32_t)(g_bank_c_sel & (TI84_RAM_PAGES - 1u)) << 14);
        g_rdbase[3] = p;
        g_wrbase[3] = p;
    }
}

static void recalc_rdbase_compressed(void) {
    fetch_dirty=1;g_map_gen++;
    g_pg_cache_page = 0xFFu;

    if (g_rom_decode_hold) {
        /* Menu/idle: skip zx7 decode; flash reads use mem_read_slow. */
        g_rdbase[0] = NULL;
        g_wrbase[0] = NULL;
        {
            uint8_t reg = bank_reg_for_slot(1);
            if (reg & 0x80u) {
                uint8_t *p = g_ram + ((uint32_t)(reg & (TI84_RAM_PAGES - 1u)) << 14);
                g_rdbase[1] = p;
                g_wrbase[1] = p;
            } else {
                g_rdbase[1] = NULL;
                g_wrbase[1] = NULL;
            }
        }
        {
            uint8_t reg = bank_reg_for_slot(2);
            if (reg & 0x80u) {
                uint8_t *p = g_ram + ((uint32_t)(reg & (TI84_RAM_PAGES - 1u)) << 14);
                g_rdbase[2] = p;
                g_wrbase[2] = p;
            } else {
                g_rdbase[2] = NULL;
                g_wrbase[2] = NULL;
            }
        }
        if (!g_mem_mode) {
            uint8_t *p = g_ram + ((uint32_t)(g_bank_c_sel & (TI84_RAM_PAGES - 1u)) << 14);
            g_rdbase[3] = p;
            g_wrbase[3] = p;
        } else {
            uint8_t reg = bank_reg_for_slot(3);
            if (reg & 0x80u) {
                uint8_t *p = g_ram + ((uint32_t)(reg & (TI84_RAM_PAGES - 1u)) << 14);
                g_rdbase[3] = p;
                g_wrbase[3] = p;
            } else {
                g_rdbase[3] = NULL;
                g_wrbase[3] = NULL;
            }
        }
        return;
    }

    compressed_materialize_rdbase();
}
#endif

#if TI84_ROM_COMPRESSED
void mem_invalidate_rom_dec(void) {
    g_rom_dec_chunk = ROM_DEC_NONE;
    g_pg_cache_page = 0xFFu;
}
#endif

/* Integer deltas are computed once per mapping change. A zero entry
 * always requires a checked read or a discarded write. All backing RAM
 * pages have low 16 bits ending in 2C00 modulo 4000. */
uintptr_t fast_read_bias[4], fast_write_bias[4];
/* A bank straddling AppVars is still contiguous on either side
 * of the split. Precompute both code bases when the bank changes. */
uintptr_t fast_first, fast_second, fast_limit;
static void update_split(void) {
    fast_limit = 0;
#if !TI84_ROM_COMPRESSED
    if (model!=MCSE && !g_rdbase[1]) {
        uint8_t page = bank_reg_for_slot(1) & 127;
        fast_limit = 0x4000u + spans[page].split;
        fast_first = (uintptr_t)spans[page].first - 0x4000u;
        fast_second = (uintptr_t)spans[page].second - fast_limit;
    }
#endif
}
uint8_t fast_slow(uint16_t addr) { return mem_read(addr); }

static void recalc_rdbase(void) {
#if TI84_ROM_COMPRESSED
    recalc_rdbase_compressed();
#else
    fetch_dirty=1;g_map_gen++;
    g_rdbase[0] = g_page_ptr[0];   /* slot 0: always flash page 0 */
    g_wrbase[0] = NULL;
    set_slot_base(1, bank_reg_for_slot(1));
    set_slot_base(2, bank_reg_for_slot(2));
    if (!g_mem_mode) {
        /* slot 3 is ALWAYS RAM (bank C / port 5) in mode 0; bit-7 rule N/A. */
        uint8_t *p = g_ram + ((uint32_t)(g_bank_c_sel & (TI84_RAM_PAGES - 1u)) << 14);
        g_rdbase[3] = p;
        g_wrbase[3] = p;
    } else {
        set_slot_base(3, bank_reg_for_slot(3));
    }
#endif
    update_split();
    for (unsigned i = 0; i < 4; ++i) {
        uintptr_t base = (uintptr_t)i << 14;
        fast_read_bias[i] = g_rdbase[i] ? (uintptr_t)g_rdbase[i] - base : 0;
        fast_write_bias[i] = g_wrbase[i] ? (uintptr_t)g_wrbase[i] - base : 0;
    }
}

void mem_rom_exec_hold(bool hold) {
#if TI84_ROM_COMPRESSED
    g_rom_decode_hold = hold;
#else
    (void)hold;
#endif
}

void mem_refresh_map(void) {
    recalc_rdbase();
}

/* Slow read fallback: only reached when a slot's read base is NULL, i.e. a flash
 * page that straddles an AppVar chunk boundary. */
/* CSE NOR byte programming and the two small journal sectors.
 * The only erase command supported is guest-initiated sector erase
 * in the journal areas or the blank top app sector. No chip erase. */
void mem_flash_write(uint16_t addr,uint8_t value){
    if(model!=MCSE || !g_flash_unlocked)return;
    unsigned slot=addr>>14;
    unsigned off=addr&16383;
    uint8_t bank=slot?bank_reg_for_slot(slot):0;
    if((bank&128) || (slot==3 && !g_mem_mode)){prog_step=0;return;}
    uint8_t page=slot?color_page(slot,bank):0;
    bool small=page==META_PAGE || (page>=8 && low_journal() &&
        (page<12 || (blank_archive && page<0xe0 &&
         save.page[0]>=0xe0 && save.page[1]>=0xe0)));
    if(prog_step==6){
        prog_step=0;
        if(value!=0x30 || !prog_used || !meta_base)return;
        if(!small){
            /* The CSE OS issues sector erase to E3 after a canceled
             * upload. E0/E1 remain blank in the original ROM pack. */
            if((page&0xfc)!=0xe0 || !blank_archive ||
               save.page[0]!=0xe3 || save.page[1]!=0xe2)return;
            memset(rom_cache,255,sizeof rom_cache);
            save.end[0]=save.end[1]=1;
            changed=1;cse_boot.clean=0;
            g_map_gen++;
            return;
        }
        unsigned sector=meta_sector(page,off),keep=0;
        for(unsigned i=0;i<meta.count;i++){
            if(meta_sector(meta.page[i],meta.offset[i])==sector)continue;
            meta.page[keep]=meta.page[i];
            meta.offset[keep]=meta.offset[i];
            meta.value[keep++]=meta.value[i];
        }
        for(unsigned i=keep;i<meta.count;i++){
            meta.offset[i]=0;meta.value[i]=0;meta.page[i]=0;
        }
        meta.count=keep;
        if(sector<=2)meta.erased|=1u<<sector;
        if(sector==2)for(unsigned l=8;l<12;l++)g_page_ptr[l]=NULL;
        g_page_ptr[page]=NULL;
        changed=1;cse_boot.clean=0;
        recalc_rdbase();
        return;
    }
    if(prog_step!=3){
        static const uint8_t seq[]={0xaa,0x55,0xa0,0,0xaa,0x55};
        bool second=prog_step==1 || prog_step==5;
        if((page&3)!=(second?1:2) || off!=(second?0x1555:0x2aaa))prog_step=0;
        else if(prog_step==2 && value==0x80)prog_step=4;
        else if(value==seq[prog_step])prog_step++;
        else prog_step=0;
        return;
    }
    prog_step=0;
    if(small && meta_base && prog_used){
        uint8_t old=meta_read(page,off);
        value&=old;
        if(value==old)return;
        unsigned j=0;
        while(j<meta.count && (meta.page[j]!=page || meta.offset[j]!=off))j++;
        if(j==META_CELLS){overflow=1;return;}
        if(j==meta.count)meta.count++;
        meta.page[j]=page;
        meta.offset[j]=off;
        meta.value[j]=value;
        g_page_ptr[page]=NULL;
        changed=1;
        cse_boot.clean=0;
        recalc_rdbase();
        return;
    }
    if(page<8 || page>0xe3)return;
    uint8_t old=g_page_ptr[page][off];
    value&=old;
    if(value==old)return;
    unsigned i=0;
    while(i<2 && save.page[i] && save.page[i]!=page)i++;
    if(i==2){overflow=1;return;}
    if(cse_boot.clean)cse_note_program(off,value);
    if(!save.page[i]){
        if(i && cse_p0){g_page_ptr[0]=cse_p0;cse_p0=NULL;}
        cse_new_page(g_page_ptr[page]);
        save.page[i]=page;
        memcpy(rom_cache[i],g_page_ptr[page],16384);
        g_page_ptr[page]=rom_cache[i];
        prog_used=1;
        recalc_rdbase();
    }
    rom_cache[i][off]=value;
    if(save.end[i]<=off)save.end[i]=off+1;
    changed=1;
    g_map_gen++;
}
uint8_t mem_read_slow(uint16_t addr) {
    if (addr < 0x4000) {
        return flash_byte(addr);
    }
    if (addr < 0x8000) {
        return mapped_read(1,bank_reg_for_slot(1), (uint16_t)(addr - 0x4000));
    }
    if (addr < 0xC000) {
        return mapped_read(2,bank_reg_for_slot(2), (uint16_t)(addr - 0x8000));
    }
    if (!g_mem_mode) {
        return ram_phys_read(((uint32_t)(g_bank_c_sel & (TI84_RAM_PAGES - 1u)) << 14)
                             | (uint16_t)(addr - 0xC000));
    }
    return mapped_read(3,bank_reg_for_slot(3), (uint16_t)(addr - 0xC000));
}

uint32_t g_port_reads[256]; /* Port 11h is also counted by the native LCD path. */
void mem_count_status_reads(unsigned n) { g_port_reads[4]+=n; }

#if EMU_RC_LOG
void mem_bank_state(uint8_t *a, uint8_t *b, uint8_t *c, uint8_t *mode) {
    if (a) *a = g_bank_a_page;
    if (b) *b = g_bank_b_sel;
    if (c) *c = g_bank_c_sel;
    if (mode) *mode = g_mem_mode;
}

/* Flash page (0..0x7F) currently mapped at logical addr, for offline disassembly
 * of a trace PC. 0xFF means the address resolves to RAM (no flash offset). */
uint8_t mem_page_for_addr(uint16_t addr) {
    unsigned slot = (unsigned)(addr >> 14);
    uint8_t reg;
    if (slot == 0) return 0;                      /* slot 0: always flash page 0 */
    if (slot == 3 && !g_mem_mode) return 0xFF;    /* slot 3 mode 0: always RAM */
    reg = bank_reg_for_slot(slot);
    if (reg & 0x80u) return 0xFF;                 /* RAM-mapped page */
    return (uint8_t)(reg & 0x7Fu);
}
#endif

/* Port 0 caches the current line state in the guest link build. There is no external link
 * input between scheduler events. If this changes, disable loop folding. */
bool mem_link_poll(uint8_t expected, unsigned reads) {
    if ((g_link_data & 3u) != expected) return false;
    g_port_reads[0] += reads;
    return true;
}

#ifdef USB_BRIDGE
uint8_t inbox_read(uint8_t port);
#endif
#include "color.h"
uint8_t mem_in(uint16_t port) {
    uint8_t p = (uint8_t)(port & 0xFF);
    g_port_reads[p]++;
    if((p&0xfc)==0x1c && md_present()){
        if(md_pending){md_value=md_step(&md);md_pending=false;}
        return ((const uint8_t *)&md_value)[p&3];
    }
    if(model==MCSE && (p==16 || p==17))return color_read(p);
    if(model==M82){
        if(p==2)return g_portreg[2];
        if(p==3)return mem_irq_status();
        if(p==0)return 3;
    }
    if(model==M83P){
        if(p==6 || p==7){
            uint8_t v=p==6?g_bank_a_page:g_bank_b_sel;
            return v&128?64|(v&1):v&31;
        }
        if(p==2)return 3|((g_portreg[5]&7)<<3)|(g_flash_unlocked?4:0);
    }
    if(model==M83SE && p==2)return 0xc3|(g_flash_unlocked?4:0);
    if(model==MCSE && (p==14 || p==15))return g_portreg[p];
#if GUESTUSB
    if(se_port(p))return se_read(p);
#endif
#ifdef USB_BRIDGE
    if (p>=0xE0 && p<=0xE3) return inbox_read(p);
#endif
    if (p >= 0x30 && p <= 0x38) {
        unsigned t = 0, m = (unsigned)(p - 0x30);
        while (m >= 3) { m -= 3; t++; }
        return !m ? xt.freq[t] : m == 2 ? xt.val[t] : (xt.ctrl[t] | (xt.expired[t] > 1 ? 4 : 0));
    }
    if (p == 0x3A) {
        if(model==MCSE && !(g_portreg[0x39]&0x10u)){
            uint8_t v=(uint8_t)(g_portreg[0x3A]&~0x10u);
#ifdef TI84EMU_CE
            if(boot_BatteryCharging())v|=0x10u;
#endif
            return v;
        }
        return g_portreg[0x3A];
    }
    switch (p) {
    case 0x00:
        return g_link_data;
    case 0x01: {
        /* Keypad read (Wabbitemu keypad): the group register selects one or
         * more rows (active-low write, stored raw in g_keypad_row). For each
         * selected group OR in its pressed-key bits, then return active-low. */
        uint8_t sel = (uint8_t)~g_keypad_row;   /* active-high group mask */
        uint8_t result = 0;
        int g;
        for (g = 0; g < 7; g++) {
            if (sel & (uint8_t)(1u << g)) {
                result |= g_kb_matrix[g];
            }
        }
        return (uint8_t)~result;
    }
    case 0x02:
        /* Hardware status (Wabbitemu port2_83pse, TI-84+ family base 0xE1):
         *   bit 0 battery-good, bit 5 USB present, bit 6 link-assist, bit 7 SE,
         *   bit 2 = flash unlocked, bit 1 = LCD ready (never busy in our model). */
        return (uint8_t)(0xE1u | 0x02u | (g_flash_unlocked ? 0x04u : 0x00u));
    case 0x03:
        return g_int_mask;
    case 0x05:
        /* Bank C / port 05 page register (read-back of last write). */
        return g_bank_c_sel;
    case 0x06:
        /* Bank A / port 06 page register. cross_page_jump saves and
         * restores this via IN A,(06); returning 0xFF here corrupts the
         * restore and derails the boot, so echo the real value. */
        return g_bank_a_page;
    case 0x07:
        /* Bank B / port 07 page register. */
        return g_bank_b_sel;
    case 0x14:
        /* Flash control: 1 if unlocked, 0 if locked. */
        return (uint8_t)(g_flash_unlocked ? 0x01u : 0x00u);
    case 0x21:
        return g_port21;
    case 0x04:
        /* Bit 0 latches the edge. Bit 3 is the independent active-low level. */
        return mem_irq_status();
    case 0x10:
        /* LCD command/status read: bit7 busy (we are never busy). */
        return lcd84_status();
    case 0x11:
        return lcd84_data_read();   /* dummy-read latch + cursor advance */
#if !GUESTUSB
    /* USB ASIC idle values (match TilEm "no USB attached"): the OS keys its
     * IM1 dispatch off these, so wrong values send it down USB event paths. */
    case 0x4C: return 0x22;   /* USB handshake: no peer */
    case 0x4D: return 0xA5;   /* USB line state: disconnected */
    case 0x55: return 0xFF;   /* USB interrupt status: active-low, no source */
    case 0x56: return 0x00;   /* USB line events: none pending */
#endif
    default:
        return g_portreg[p];
    }
}

static void refresh_a(void){
    set_slot_base(1, g_bank_a_page);
    update_split();
    fast_read_bias[1] = g_rdbase[1] ? (uintptr_t)g_rdbase[1] - 0x4000u : 0;
    fast_write_bias[1] = g_wrbase[1] ? (uintptr_t)g_wrbase[1] - 0x4000u : 0;
    fetch_dirty=1;g_map_gen++;
}

void mem_out(uint16_t port, uint8_t val) {
    uint8_t low=port;
    if((low&0xf8)==0x18 && md_present()){
        md_write(&md,low-0x18,val);md_pending=true;
        return;
    }
    if(model==MCSE && (low==16 || low==17)){color_write(low,val);return;}
    if(model==M82){
        if(low==2){
            g_portreg[2]=val;
            g_bank_a_page=val&7;
            recalc_rdbase();return;
        }
        if(low==4){g_portreg[4]=val;return;}
    }
    if(model==M83P){
        if(low==5){g_portreg[5]=val;return;}
        if(low==6 || low==7)val=(val&64)?128|(val&1):val&31;
    }
    if(model==MCSE && (low==14 || low==15)){
        bool moved=(g_portreg[low]^val)&1;
        g_portreg[low]=val&3;
        if(moved){
            if(low==14 && !g_mem_mode)refresh_a();
            else recalc_rdbase();
        }
        return;
    }
#if GUESTUSB
    if(se_port((uint8_t)port)){se_write((uint8_t)port,val);return;}
#endif
#if EMU_RC_LOG
    /* Capture the LCD command/data write stream for core A/B comparison. Both
     * the interpreter and the dynarec reach this function, so the trace is a
     * directly comparable record of what each core sends to the display. */
    if ((port & 0xFFu) == 0x10u || (port & 0xFFu) == 0x11u) {
        dbglog_lcd((uint8_t)(port & 0xFFu), val, g_dbg_cur_pc,
                   mem_page_for_addr(g_dbg_cur_pc));
    }
#endif
    if (low >= 0x30 && low <= 0x38) {
        unsigned m = (unsigned)(low - 0x30), t = 0;
        while (m >= 3) { m -= 3; t++; }
        uint8_t bit = 0x20u << t;
        if (!m) {
            xt.freq[t] = val;
            xt.div[t] = 0;
            xt.any &= ~bit;
        } else if (m == 1) {
            xt.ctrl[t] = val & 3;
            xt_irq = (xt_irq & ~bit) | ((val & 2) ? bit : 0);
        } else {
            xt.val[t] = xt.reload[t] = val;
            xt.accum[t] = 0;
            if (xt.freq[t] & 0xc0) xt.any |= bit;
        }
        xt.expired[t] = 0;
        g_int_status &= ~bit;
        update_int_line();
        return;
    }
    switch (low) {
    case 0x00:
#if GUESTUSB
        jack_write(val);
#else
        g_link_data = val;
#endif
        break;
    case 0x01:
        g_keypad_row = val;
        break;
    case 0x03:
        /* Port 03 is the interrupt enable mask. Sources whose bit is cleared
         * in the written value are acknowledged (WikiTI 83Plus:Ports:03/04). */
        g_int_status &= (val | 0xe0);
        g_int_mask = val;
        update_int_line();
        break;
    case 0x04:
        /* bit 0 selects the memory map mode; upper bits are timer/battery.
         * Writing port 04 (the OS does OUT (04),6) re-arms the legacy hardware
         * timer line, which acknowledges/clears its latched interrupt sources
         * so the ISR does not immediately re-enter. */
        g_portreg[4] = val;
        if(g_mem_mode!=(val&1)){
            g_mem_mode=val&1;
            recalc_rdbase();
        }
        g_int_status &= (uint8_t)~0x16u;
        update_int_line();
        break;
    case 0x05:
        if(g_bank_c_sel!=val){
            uint8_t old=g_bank_c_sel;
            g_bank_c_sel=val;
            if(g_mem_mode || ((old^val)&(TI84_RAM_PAGES-1u)))recalc_rdbase();
        }
        break;
    case 0x14:
        /* Flash lock: unlocked when bit 0 set (Wabbitemu port14_83pse). */
        prog_step=0;
        /* A translated store may only span immutable flash. A port write
         * ends the current native block before any subsequent fetch. */
        if(model==MCSE && (val&1) && !g_flash_unlocked)jit_reset();
        g_flash_unlocked = (uint8_t)(val & 0x01u);
        break;
    case 0x20:
        if (((val & 3u) != 0) != (g_portreg[0x20] != 0))
            memset(xt.div, 0, sizeof xt.div);
        g_portreg[0x20] = val & 3u;
        break;
    case 0x21:
        /* SE model/protection bits; only bits 0-1 (model) and 4-5 (prot). */
        g_port21 = (uint8_t)(val & 0x33u);
        break;
    case 0x06: {
        if(cse_window)cse_switch(val);
        if (g_bank_a_page != val) {
            g_bank_a_page = val;
            if (g_mem_mode) recalc_rdbase();
            else refresh_a();
        }
        break;
    }
    case 0x07:
        if(g_bank_b_sel!=val){
            uint8_t old=g_bank_b_sel;
            g_bank_b_sel=val;
            if(!g_mem_mode && (old&0x80u) && (val&0x80u)){
                if((old^val)&(TI84_RAM_PAGES-1u)){
                    uint8_t *p=g_ram+((uint32_t)(val&(TI84_RAM_PAGES-1u))<<14);
                    g_rdbase[2]=g_wrbase[2]=p;
                    fast_read_bias[2]=fast_write_bias[2]=(uintptr_t)p-0x8000u;
                    fetch_dirty=1;g_map_gen++;
                }
            }else recalc_rdbase();
        }
        break;
    case 0x10:
        lcd84_cmd(val);
        break;
    case 0x11:
        lcd84_data(val);
        break;
    default:
        g_portreg[low] = val;
        break;
    }
}

void mem_set_on(bool pressed) {
    uint8_t p = pressed ? 1u : 0u;
    /* Rising edge latches the ON interrupt (port 04 bit 0). */
    if (p && !g_on_pressed) {
        g_int_status |= 0x01u;
        update_int_line();
    }
    g_on_pressed = p;
}

void mem_timer_tick(void) {
    /* Assert the hardware-timer interrupt sources. This 84+ OS boots with the
     * int-mask (port 03) set to 0x11 (ON-key + the 84+ legacy timer line, bit 4)
     * and HALTs waiting on it, then runs its steady-state main loop with mask
     * 0x0B/0x0F (ON-key + first/second timer, bits 1,2). Asserting bits 1,2,4
     * (0x16) lights a source under every mask the OS uses without touching the
     * ON-key (bit 0) or link (bit 3) lines. The ISR clears these by re-arming
     * port 04 / rewriting the mask on port 03. */
    /* The flash-page-0 ISR (0x0038 -> 0x003A) dispatches on the RAW port-04
     * status bits in fixed priority: crystal timers (bit 7,5,6) > timer2 (bit 2)
     * > legacy line (bit 4) > ON (bit 0) > timer1 (bit 1). The cursor blink, APD
     * countdown, run indicator AND keypad auto-repeat all live in the bit-1
     * handler at 0x0167 - the LOWEST priority. The bit-2 handler at 0x01F1 ends
     * with OUT (04),6, which clears every legacy bit (1,2,4) at once, so if we
     * ever assert bit 2 (or bit 4) together with bit 1, the ISR services that
     * higher-priority handler and wipes the line before the bit-1 cursor handler
     * is ever reached. That is exactly why curTime (0x844A) stayed frozen.
     *
     * The OS boots HALTed under int-mask 0x11 (ON + bit-4 legacy line) and later
     * runs its main loop under mask 0x0B/0x0F (ON + bit-1 timer). So assert
     * exactly the timer bit that is currently unmasked: bit 4 during boot, bit 1
     * (which runs the cursor/APD/keypad handler) once the OS is up. */
    {
        uint8_t bits = (uint8_t)(g_int_mask & 0x12u);
        if (bits == 0u) {
            bits = 0x02u;   /* default: first timer (cursor handler) */
        }
        g_int_status |= bits;
    }
    update_int_line();
}

/* Programmable timers follow nominal guest time. Crystal divisors use
 * exact rational counts (CPU Hz / 64 and 32768 / 64). Quantized to
 * scheduler boundaries. The mode 3 prescaler remains unmodeled. */
void mem_tick_cycles(uint32_t cycles) {
    static const uint16_t quartz[]={3,33,328,3277,1,16,256,4096};
    if (!xt.any) return;
    for (unsigned t=0;t<3;t++) {
        uint8_t bit=0x20u<<t;
        if (!(xt.any&bit)) continue;
        unsigned f=xt.freq[t];
        bool cpu=(f&128)!=0;
        uint32_t divisor=xt.div[t];
        if (!divisor) {
            unsigned select=f&63;
            divisor=cpu?(select?select*2u:1u):
                (g_portreg[32]?234375UL:93750UL)*quartz[f&7];
            xt.div[t]=divisor;
        }
        uint32_t accum=xt.accum[t]+(cpu?cycles:(cycles<<9));
        if (accum<divisor) { xt.accum[t]=accum; continue; }
        unsigned ticks;
        uint32_t rem=accum-divisor;
        if (rem<divisor) {
            ticks=1;
            xt.accum[t]=rem;
        } else if (accum<=0xFFFFFFUL) {
            unsigned a24=(unsigned)accum, d24=(unsigned)divisor;
            if (d24==1u) { ticks=a24; xt.accum[t]=0; }
            else { ticks=a24/d24; xt.accum[t]=a24%d24; }
        } else {
            ticks=rem/divisor+1;
            xt.accum[t]=rem%divisor;
        }
        unsigned left=xt.val[t]?xt.val[t]:256;
        unsigned reload=xt.reload[t];
        if (!reload || ticks<left) {
            xt.val[t]-=ticks;
            continue;
        }
        ticks-=left;
        xt.expired[t]=(xt.expired[t] || ((xt.ctrl[t]&1)&&ticks>=reload))?2:1;
        g_int_status|=bit;
        if (xt.ctrl[t]&1) xt.val[t]=reload-(ticks%reload);
        else {xt.val[t]=0; xt.any&=~bit;}
        update_int_line();
    }
}

bool mem_int_active(void) {
    return g_int_line!=0;
}

void mem_on_frame(void) {
    /* ON-key (bit 0) is only asserted on a real press; nothing per-frame. */
}
