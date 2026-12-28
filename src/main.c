#include <tice.h>
#include <graphx.h>
#include <keypadc.h>
#include <sys/power.h>
#include <sys/timers.h>
#include <stdio.h>
#include "uiformat.h"
#include <string.h>
#include <time.h>

#include "emu.h"
#if CEWIRE
void wire_poll(void);
static bool usb_enabled=true,usb_stats;
extern uint8_t wire_stage,wire_error,wire_last_stage,wire_xfer_status;
extern unsigned wire_rx,wire_tx;
extern uint16_t se_rx_cmd,se_tx_cmd,se_tx_err;
void wire_stop(void);
#endif
#ifdef USB_BRIDGE
bool usb_receive(void);
#if LIVEUSB
bool usb_boot_poll(void);
void usb_stop(void);
extern bool usb_staged;
extern uint8_t usb_count;
void usb_install(void);
void usb_discard(void);
#endif
int usb_import(Emu *);
extern char varname[];
#endif
#include "ti84.h"
#include "lcd84.h"
#include "color.h"
#include "mem.h"
#include "cseboot.h"
#include "cseverify.h"
#include "dbglog.h"

#define SCALE 3
#define OFF_X ((320 - (TI84_LCD_W * SCALE)) / 2)
#define OFF_Y ((240 - (TI84_LCD_H * SCALE)) / 2)
/* The guest occupies rows 24..215. Keep all live chrome outside it. */

/* Keep bezel, LCD and menu colors distinct from graphx transparent index 255. */
#define COLOR_BORDER    108
#define COLOR_PIXEL_ON   74
#define COLOR_PIXEL_OFF  75
static uint8_t auto_gray=1;
#define COLOR_LABEL     142
#define COLOR_LIGHT     143

uint8_t display_style=1;
static void set_colors(void) {
    static const uint16_t p[3][4]={
        {gfx_RGBTo1555(175,196,183),gfx_RGBTo1555(126,144,159),gfx_RGBTo1555(74,90,129),gfx_RGBTo1555(26,38,89)},
        {gfx_RGBTo1555(178,192,159),gfx_RGBTo1555(124,137,116),gfx_RGBTo1555(71,80,68),gfx_RGBTo1555(19,26,24)},
        {gfx_RGBTo1555(194,207,169),gfx_RGBTo1555(137,150,126),gfx_RGBTo1555(80,92,83),gfx_RGBTo1555(23,35,40)}
    };
    const uint16_t *s=p[model==M82?0:(model==M83P||model==M83SE)?1:2];
    gfx_palette[COLOR_PIXEL_OFF]=s[0];
    gfx_palette[76]=s[1];
    gfx_palette[77]=s[2];
    gfx_palette[COLOR_PIXEL_ON]=s[3];
}

/* Measure guest T states per second of CE time, excluding host menus. */
static unsigned s_khz;
static uint32_t meter_start;
static clock_t meter_clock;

static void reset_meter(uint32_t cycles) {
    meter_start = cycles;
    meter_clock = clock();
    emu_rebase();
    s_khz = 0;
}

static bool update_meter(uint32_t cycles) {
    clock_t now = clock();
    clock_t elapsed = now - meter_clock;
    if (elapsed >= CLOCKS_PER_SEC) {
        uint32_t k = ((cycles - meter_start) / 1000u) * (CLOCKS_PER_SEC / 64u) / (uint32_t)(elapsed / 64u);
        s_khz = k > 99999 ? 99999 : (unsigned)k;
        meter_start = cycles;
        meter_clock = now;
        return true;
    }
    return false;
}


/* CE LCD framebuffer (8bpp, 320x240). In single-buffered mode graphx draws
 * here, so we blit straight into it - far faster than per-pixel FillRectangle. */
#define VRAM_BASE ((uint8_t *)0xD40000)
#define VRAM_STRIDE 320u
#define BYTE_PX (8 * SCALE)   /* output pixels per source byte (24) */

/* Never select the full graphx back buffer while the guest is live.
 * The UI uses the visible surface and a separate bounded scratch band. */
static void host_gfx_to_lcd(void) {
    gfx_SetDrawScreen();
}

/* Expansion LUT: each of the 256 source bytes -> its 24 scaled output pixels
 * (bit 7 leftmost), built once so the blit is a few memcpys per row instead of
 * thousands of per-pixel calls. */
uint8_t s_expand[256][BYTE_PX];


/* 3 KiB of the 11 KiB spare after guest RAM in the back buffer.
 * Each entry expands four pixels addressed by two four-bit planes. */
#define GRAY_LUT ((uint8_t (*)[12])0xD62C00)
static void build_expand_table(void) {
    static const uint8_t palette[]={COLOR_PIXEL_OFF,76,77,COLOR_PIXEL_ON};
    for (unsigned n=0;n<256;n++) {
        for (unsigned i=0;i<4;i++) {
            unsigned shade=((n>>(3-i))&1)+2*((n>>(7-i))&1);
            memset(GRAY_LUT[n]+i*3,palette[shade],3);
        }
    }
}

/* Host chrome uses the free tail of CE video RAM, after the physical
 * guest pages and the 3 KiB gray LUT. Stage one complete band at a time.
 * graphx uses LPBASE for its draw pointer in single-panel mode. UPBASE
 * stays on the visible framebuffer throughout. Always restore LPBASE. */
#include <sys/lcd.h>
#define UI_BAND ((uint8_t *)0xD63800)
#define UI_H 25u
_Static_assert(0xD52C00ul + TI84_RAM_SIZE + 3072 <= 0xD63800ul, "UI overlaps guest RAM");
_Static_assert(0xD63800ul + 320ul * UI_H <= 0xD65800ul, "UI exceeds VRAM");
enum { INK=COLOR_BORDER, WHITE=COLOR_LIGHT, MINT=COLOR_LABEL,
       CARD=144, SOFT, MUTED, TEAL, DARK, GOLD, SKY, RIDGE, SHADOW, SNOW, SUN,
       ROW_COLORS=160, STRIDE=6 };
#define RGB gfx_RGBTo1555
static void ui_colors(void){
    static const uint16_t pal[]={
        RGB(106,240,210),RGB(238,245,255),RGB(27,42,62),RGB(43,64,85),
        RGB(163,187,211),RGB(22,97,99),RGB(8,33,45),RGB(255,193,109),
        RGB(42,62,94),RGB(65,119,147),RGB(28,62,88),RGB(151,219,221),RGB(255,136,94)
    };
    gfx_palette[INK]=RGB(12,21,37);
    memcpy(gfx_palette+MINT,pal,sizeof pal);
}
static __attribute__((noinline)) void band_start(unsigned h){
    lcd_LpBase=(uintptr_t)UI_BAND;
    memset(UI_BAND,INK,320u*h);
}
static __attribute__((noinline)) void band_end(unsigned y,unsigned h){
    lcd_LpBase=(uintptr_t)VRAM_BASE;
    memcpy(VRAM_BASE+y*320u,UI_BAND,h*320u);
}
static __attribute__((noinline)) void rect(unsigned x,unsigned y,unsigned w,unsigned h,uint8_t color){
    gfx_SetColor(color);
    gfx_FillRectangle_NoClip(x,y,w,h);
}
static __attribute__((noinline)) void pill(unsigned x,unsigned y,unsigned w,unsigned h,uint8_t color){
    rect(x+2,y,w-4,h,color);
    rect(x,y+2,w,h-4,color);
    rect(x+1,y+1,w-2,h-2,color);
}
static __attribute__((noinline)) void text_at(unsigned x,unsigned y,const char *s,uint8_t color){
    gfx_SetTextFGColor(color);
    gfx_SetTextBGColor(255);
    gfx_PrintStringXY(s,x,y);
}
static __attribute__((noinline)) void right_at(unsigned x,unsigned y,const char *s,uint8_t color){
    text_at(x-gfx_GetStringWidth(s),y,s,color);
}
/* While menus are closed the staging strip holds a third scanline
 * table. The top two scanlines share s_expand. No per-pixel loop on
 * the CE during rendering. Use the clock for the voltage transition. */
static clock_t bias_start;
static uint8_t bias_step;
static bool powered;
static __attribute__((noinline)) uint16_t shade(const uint8_t *c,uint8_t d){
    return RGB(c[0]-d,c[1]-d,c[2]-d);
}
static void lcd_bias(void){
    bool active=lcd84_on();
    if(active!=powered){powered=active;bias_step=0;bias_start=clock();}
    if(bias_step>=4)return;
    unsigned t=(clock()-bias_start)>>10;
    if(t>=4)t=4;
    if(t==bias_step && t)return;
    bias_step=t;
    uint8_t d=(uint8_t)((powered?t:4u-t)<<1);
    static const uint8_t base[3][3]={{184,205,193},{188,201,169},{204,216,180}};
    const uint8_t *c=base[model==M82?0:(model==M83P||model==M83SE)?1:2];
    gfx_palette[75]=shade(c,d);
    gfx_palette[81]=shade(c,d<<1);
    gfx_palette[80]=model==M82?RGB(58,72,113):RGB(51,62,56);
}
static __attribute__((noinline)) void draw_bezel(void) {
    host_gfx_to_lcd();
    if(model==MCSE){color_panel();return;}
    set_colors();
    for(unsigned n=0;n<256;n++)for(unsigned b=0,i=0;b<8;b++){
        uint8_t c=(n&(128>>b))?COLOR_PIXEL_ON:COLOR_PIXEL_OFF;
        for(unsigned k=0;k<3;k++,i++){
            s_expand[n][i]=(!display_style && k==2)?c+6:c;
            UI_BAND[n*24+i]=c+6;
        }
    }
    if(!display_style){powered=lcd84_on();bias_step=0;bias_start=clock();lcd_bias();}
    if(display_style!=2){
        rect(0,0,320,240,INK);
        if(!display_style)return;
        static const uint16_t bzp[3][2]={
            {RGB(65,80,103),RGB(105,126,152)},
            {RGB(54,58,63),RGB(83,88,96)},
            {RGB(162,170,181),RGB(212,221,232)}};
        unsigned bi=model==M82?0:model==M83P?1:2;
        gfx_palette[78]=bzp[bi][0];gfx_palette[79]=bzp[bi][1];
        static const uint8_t bz[][5]={{0,0,160,240,78},{0,0,160,2,79},{8,17,152,207,INK},{12,20,148,200,SOFT},{14,22,146,196,INK}};
        for(unsigned i=0;i<5;i++)rect(bz[i][0],bz[i][1],bz[i][2]*2u,bz[i][3],bz[i][4]);
        static char title[26];ui_format(title,"TI-%s",model_name[model]);
        uint8_t tc=bi<2?WHITE:INK;
        text_at(14,5,title,tc);
        right_at(304,228,"TI-8X EMU",tc);
        return;
    }
    rect(0,24,16,192,INK);
    rect(304,24,16,192,INK);
}
/* Repaint the LCD. If rowdirty is non-NULL, only screen rows whose source
 * framebuffer row is flagged are redrawn (cheap incremental update); NULL forces
 * a full repaint. Writing to the live VRAM is the dominant host cost, so keeping
 * this proportional to what changed is the big speed win. */
/* Cache monochrome bytes by visible row. A changed byte expands to
 * 24 CE pixels. Glyphs and isolated graph points seldom span a full row.
 * Invalidate after a menu, LCD off, or a grayscale frame. */
uint8_t last_mono[64][12];
static bool mono_valid;
static __attribute__((noinline)) void blit_mono_lcd(const uint8_t *rowdirty) {
    bool compare = rowdirty && mono_valid;
    mono_valid = !lcd_gray && lcd84_on();
    const uint8_t *fb = lcd84_framebuffer();
    uint8_t z = lcd84_z();
    unsigned y;
    if (!lcd84_on()) {
        gfx_SetColor(COLOR_PIXEL_OFF);
        gfx_FillRectangle(OFF_X, OFF_Y, TI84_LCD_W*SCALE, TI84_LCD_H*SCALE);
        return;
    }
    for (y = 0; y < (unsigned)TI84_LCD_H; y++) {
        unsigned memrow = (y + z) & 63u;        /* vertical scroll */
        const uint8_t *src;
        uint8_t *dst;
        unsigned col;
        if (rowdirty && !rowdirty[memrow]) {
            continue;                            /* unchanged row: skip */
        }
        src = fb + memrow * 12u;                 /* 12 bytes per row */
        dst = VRAM_BASE + (unsigned)(OFF_Y + y * SCALE) * VRAM_STRIDE + OFF_X;
        if (lcd_gray) {
            extern void fast_gray_line(uint8_t *,const uint8_t *,const uint8_t *,const uint8_t *);
            /* Expand directly into the first visible row, then replicate
             * that row. Every source and destination span is disjoint. */
            fast_gray_line(dst,src,lcd_prev+memrow*12,lcd_older+memrow*12);
            memcpy(dst + VRAM_STRIDE, dst, TI84_LCD_W * SCALE);
            memcpy(dst + 2u * VRAM_STRIDE, dst, TI84_LCD_W * SCALE);
        } else {
            extern void fast_mono_line(const uint8_t *,uint8_t *,uint8_t *);
            uint8_t *prior=last_mono[y];
            if(!compare)for(col=0;col<12;col++)prior[col]=~src[col];
            fast_mono_line(src,dst,prior);
        }
    }
}

/* Forward the CE's physical keypad to the emulated TI-84 matrix. The CE key
 * groups are the classic TI-84 groups in reverse order with identical bit
 * positions, so TI group g == CE kb_Data[7 - g]. The physical ON key is read
 * via kb_On and driven straight into the emulated ON line. */
static uint8_t on_hold;
static void pump_keys(void) {
    /* CE keypad rows are reversed and non-contiguous. No temporary
     * matrix or second copy is needed while scanning continuously. */
    extern uint8_t g_kb_matrix[8];
    for(unsigned i=0;i<7;i++)g_kb_matrix[i]=(uint8_t)kb_Data[7-i];
    g_kb_matrix[7]=0;
    /* Keep a sampled interrupt press valid through guest debounce,
     * including DI during rendering. End on port 03 acknowledgement
     * or after 100 slices (1M guest T) if software ignores the IRQ.
     * A held key stays down. Polling with ON masked uses raw levels. */
    bool down=kb_On != 0;
    if (!(g_int_status&1)) on_hold=0;
    if (down && !g_on_pressed && (g_int_mask&1)) on_hold=100;
    mem_set_on(down || on_hold);
    if (on_hold) --on_hold;
}


static char s_hud_buf[64];

#if EMU_DEBUG && !COMPACT_HUD
/* "(ix+12)" / "(iy-3)" operand text. The displacement is a *signed* 8-bit value;
 * the indexed-address bugs we chased came from treating it unsigned, so the
 * overlay shows the true signed offset. */
static void dis_ii_disp(char *buf, const char *ii, uint8_t d) {
    int dd = (int)(signed char)d;
    if (dd < 0) ui_format(buf, "(%s-%d)", ii, -dd);
    else        ui_format(buf, "(%s+%d)", ii, dd);
}

/* Compact Z80 disassembler for the on-screen debug overlay: turns the guest
 * opcode at `pc` (read via mem_read) into a short mnemonic so a halt/crash shows
 * the *instruction*, not just raw hex we then have to decode by hand in CEmu.
 * Covers the base set plus CB / ED / DD / FD / DDCB / FDCB, with special care
 * for the indexed BIT/RES/SET family (FDCB) where the displacement bugs bit.
 * `out` must hold >= 28 bytes. Uses the classic x/y/z opcode decomposition. */
static void z80_disasm(uint16_t pc, char *out) {
    static const char *const R8[8]  = {"b","c","d","e","h","l","(hl)","a"};
    static const char *const RP[4]  = {"bc","de","hl","sp"};
    static const char *const RP2[4] = {"bc","de","hl","af"};
    static const char *const CC[8]  = {"nz","z","nc","c","po","pe","p","m"};
    static const char *const ALU[8] = {"add a,","adc a,","sub ","sbc a,",
                                       "and ","xor ","or ","cp "};
    static const char *const ROT[8] = {"rlc ","rrc ","rl ","rr ",
                                       "sla ","sra ","sll ","srl "};
    static const char *const ACC[8] = {"rlca","rrca","rla","rra",
                                       "daa","cpl","scf","ccf"};
    static const char *const BLK[16]= {"ldi","cpi","ini","outi",
                                       "ldd","cpd","ind","outd",
                                       "ldir","cpir","inir","otir",
                                       "lddr","cpdr","indr","otdr"};
    uint8_t op = mem_read(pc);
    uint8_t b1 = mem_read((uint16_t)(pc + 1u));
    uint8_t b2 = mem_read((uint16_t)(pc + 2u));
    uint8_t b3 = mem_read((uint16_t)(pc + 3u));
    uint16_t nn = (uint16_t)(b1 | ((uint16_t)b2 << 8));
    uint8_t x = op >> 6, y = (op >> 3) & 7u, z = op & 7u, p = y >> 1, q = y & 1u;

    if (op == 0xCBu) {              /* CB: rot/shift, BIT/RES/SET on r/(hl) */
        uint8_t xx = b1 >> 6, yy = (b1 >> 3) & 7u, zz = b1 & 7u;
        switch (xx) {
        case 0: ui_format(out, "%s%s", ROT[yy], R8[zz]); return;
        case 1: ui_format(out, "bit %u,%s", (unsigned)yy, R8[zz]); return;
        case 2: ui_format(out, "res %u,%s", (unsigned)yy, R8[zz]); return;
        default:ui_format(out, "set %u,%s", (unsigned)yy, R8[zz]); return;
        }
    }
    if (op == 0xEDu) {              /* ED: 16-bit ALU, block ops, I/O, etc. */
        uint8_t xx = b1 >> 6, yy = (b1 >> 3) & 7u, zz = b1 & 7u;
        uint8_t pp = yy >> 1, qq = yy & 1u;
        uint16_t nn2 = (uint16_t)(b2 | ((uint16_t)b3 << 8));
        if (xx == 1u) {
            switch (zz) {
            case 0: if (yy == 6u) ui_format(out, "in (c)");
                    else ui_format(out, "in %s,(c)", R8[yy]); return;
            case 1: if (yy == 6u) ui_format(out, "out (c),0");
                    else ui_format(out, "out (c),%s", R8[yy]); return;
            case 2: ui_format(out, "%s hl,%s", qq ? "adc" : "sbc", RP[pp]); return;
            case 3: if (qq) ui_format(out, "ld %s,(%04X)", RP[pp], (unsigned)nn2);
                    else    ui_format(out, "ld (%04X),%s", (unsigned)nn2, RP[pp]);
                    return;
            case 4: ui_format(out, "neg"); return;
            case 5: ui_format(out, "%s", yy == 1u ? "reti" : "retn"); return;
            case 6: ui_format(out, "im %u", (unsigned)(yy & 3u)); return;
            default: {
                static const char *const M[8] = {"ld i,a","ld r,a","ld a,i",
                                                  "ld a,r","rrd","rld","nop","nop"};
                ui_format(out, "%s", M[yy]); return;
            }
            }
        }
        if (xx == 2u && zz <= 3u && yy >= 4u) {
            ui_format(out, "%s", BLK[((yy - 4u) << 2) | zz]); return;
        }
        ui_format(out, "ed %02X", (unsigned)b1); return;
    }
    if (op == 0xDDu || op == 0xFDu) {   /* DD/FD: HL->IX/IY, (HL)->(II+d) */
        const char *ii = (op == 0xDDu) ? "ix" : "iy";
        char od[12];
        if (b1 == 0xCBu) {          /* DDCB/FDCB d op: rot/BIT/RES/SET (II+d) */
            uint8_t op4 = b3;       /* d is b2, sub-opcode is b3 */
            uint8_t xx = op4 >> 6, yy = (op4 >> 3) & 7u;
            dis_ii_disp(od, ii, b2);
            switch (xx) {
            case 0: ui_format(out, "%s%s", ROT[yy], od); return;
            case 1: ui_format(out, "bit %u,%s", (unsigned)yy, od); return;
            case 2: ui_format(out, "res %u,%s", (unsigned)yy, od); return;
            default:ui_format(out, "set %u,%s", (unsigned)yy, od); return;
            }
        }
        switch (b1) {
        case 0x21: ui_format(out, "ld %s,%04X", ii,
                           (unsigned)(b2 | ((uint16_t)b3 << 8))); return;
        case 0x22: ui_format(out, "ld (%04X),%s",
                           (unsigned)(b2 | ((uint16_t)b3 << 8)), ii); return;
        case 0x2A: ui_format(out, "ld %s,(%04X)", ii,
                           (unsigned)(b2 | ((uint16_t)b3 << 8))); return;
        case 0x23: ui_format(out, "inc %s", ii); return;
        case 0x2B: ui_format(out, "dec %s", ii); return;
        case 0xE1: ui_format(out, "pop %s", ii); return;
        case 0xE5: ui_format(out, "push %s", ii); return;
        case 0xE9: ui_format(out, "jp (%s)", ii); return;
        case 0xF9: ui_format(out, "ld sp,%s", ii); return;
        case 0x34: dis_ii_disp(od, ii, b2); ui_format(out, "inc %s", od); return;
        case 0x35: dis_ii_disp(od, ii, b2); ui_format(out, "dec %s", od); return;
        case 0x36: dis_ii_disp(od, ii, b2);
                   ui_format(out, "ld %s,%02X", od, (unsigned)b3); return;
        case 0x09: case 0x19: case 0x29: case 0x39: {
            uint8_t pp = (b1 >> 4) & 3u;
            ui_format(out, "add %s,%s", ii, pp == 2u ? ii : RP[pp]); return;
        }
        default: break;
        }
        if ((b1 & 0xC7u) == 0x46u) { /* ld r,(ii+d) */
            dis_ii_disp(od, ii, b2);
            ui_format(out, "ld %s,%s", R8[(b1 >> 3) & 7u], od); return;
        }
        if ((b1 & 0xF8u) == 0x70u && b1 != 0x76u) { /* ld (ii+d),r */
            dis_ii_disp(od, ii, b2);
            ui_format(out, "ld %s,%s", od, R8[b1 & 7u]); return;
        }
        ui_format(out, "%s %02X", ii, (unsigned)b1); return;
    }

    switch (x) {
    case 0:
        switch (z) {
        case 0:
            if (y == 0u) { ui_format(out, "nop"); return; }
            if (y == 1u) { ui_format(out, "ex af,af'"); return; }
            if (y == 2u) { ui_format(out, "djnz %04X",
                (unsigned)(uint16_t)(pc + 2 + (int)(signed char)b1)); return; }
            if (y == 3u) { ui_format(out, "jr %04X",
                (unsigned)(uint16_t)(pc + 2 + (int)(signed char)b1)); return; }
            ui_format(out, "jr %s,%04X", CC[y - 4u],
                (unsigned)(uint16_t)(pc + 2 + (int)(signed char)b1)); return;
        case 1:
            if (q) ui_format(out, "add hl,%s", RP[p]);
            else   ui_format(out, "ld %s,%04X", RP[p], (unsigned)nn);
            return;
        case 2:
            switch (y) {
            case 0: ui_format(out, "ld (bc),a"); return;
            case 1: ui_format(out, "ld a,(bc)"); return;
            case 2: ui_format(out, "ld (de),a"); return;
            case 3: ui_format(out, "ld a,(de)"); return;
            case 4: ui_format(out, "ld (%04X),hl", (unsigned)nn); return;
            case 5: ui_format(out, "ld hl,(%04X)", (unsigned)nn); return;
            case 6: ui_format(out, "ld (%04X),a", (unsigned)nn); return;
            default:ui_format(out, "ld a,(%04X)", (unsigned)nn); return;
            }
        case 3: ui_format(out, "%s %s", q ? "dec" : "inc", RP[p]); return;
        case 4: ui_format(out, "inc %s", R8[y]); return;
        case 5: ui_format(out, "dec %s", R8[y]); return;
        case 6: ui_format(out, "ld %s,%02X", R8[y], (unsigned)b1); return;
        default:ui_format(out, "%s", ACC[y]); return;
        }
    case 1:
        if (op == 0x76u) { ui_format(out, "halt"); return; }
        ui_format(out, "ld %s,%s", R8[y], R8[z]); return;
    case 2:
        ui_format(out, "%s%s", ALU[y], R8[z]); return;
    default: /* x == 3 */
        switch (z) {
        case 0: ui_format(out, "ret %s", CC[y]); return;
        case 1:
            if (!q) { ui_format(out, "pop %s", RP2[p]); return; }
            switch (p) {
            case 0: ui_format(out, "ret"); return;
            case 1: ui_format(out, "exx"); return;
            case 2: ui_format(out, "jp (hl)"); return;
            default:ui_format(out, "ld sp,hl"); return;
            }
        case 2: ui_format(out, "jp %s,%04X", CC[y], (unsigned)nn); return;
        case 3:
            switch (y) {
            case 0: ui_format(out, "jp %04X", (unsigned)nn); return;
            case 2: ui_format(out, "out (%02X),a", (unsigned)b1); return;
            case 3: ui_format(out, "in a,(%02X)", (unsigned)b1); return;
            case 4: ui_format(out, "ex (sp),hl"); return;
            case 5: ui_format(out, "ex de,hl"); return;
            case 6: ui_format(out, "di"); return;
            default:ui_format(out, "ei"); return;
            }
        case 4: ui_format(out, "call %s,%04X", CC[y], (unsigned)nn); return;
        case 5:
            if (!q) { ui_format(out, "push %s", RP2[p]); return; }
            ui_format(out, "call %04X", (unsigned)nn); return;   /* p==0 */
        case 6: ui_format(out, "%s%02X", ALU[y], (unsigned)b1); return;
        default:ui_format(out, "rst %02X", (unsigned)(y << 3)); return;
        }
    }
}

#endif

static __attribute__((noinline)) void hud_at(unsigned x,unsigned y,uint8_t col){
    text_at(x,y,s_hud_buf,col);
}
static __attribute__((noinline)) void draw_hud(const Emu *emu,bool repaint) {
    (void)repaint;
    if(display_style!=2)return;
    const Z80 *c=&emu->cpu;
    const char *mode=
#if JIT
        g_emu_core==EMU_CORE_FAST?"JIT":
#endif
        g_emu_core?"eZ80":"Ref";
    const char *state=!lcd84_data_writes()?"Boot":(c->halted?"Halt":"Run");
    unsigned long kt=c->cycles/1000u;
    band_start(24);
    ui_format(s_hud_buf,"%s %u kHz %lu kT %s",mode,s_khz,kt,state);
    hud_at(4,g_emu_debug_address?3:8,MINT);
    if(g_emu_debug_address){
        ui_format(s_hud_buf,"PC %04X OP %02X SP %04X",
                  (unsigned)c->pc,(unsigned)mem_read(c->pc),(unsigned)c->sp);
        hud_at(4,13,WHITE);
    }
    band_end(0,24);
    band_start(24);
    if(g_emu_debug_address){
        ui_format(s_hud_buf,"AF%02X%02X BC%02X%02X DE%02X%02X HL%02X%02X",
                c->a,c->f,c->b,c->c,c->d,c->e,c->h,c->l);
        hud_at(4,0,WHITE);
        ui_format(s_hud_buf,"IX%04X IY%04X IRQ%lu",
                (unsigned)c->ix,(unsigned)c->iy,(unsigned long)c->irq_count);
        hud_at(4,8,WHITE);
    }
#if CEWIRE
    if(usb_enabled && (usb_stats || wire_stage || wire_error || wire_rx || wire_tx || g_emu_debug_address)){
        ui_format(s_hud_buf,"USB S%u E%u RX %u TX %u",(unsigned)wire_stage,
                (unsigned)wire_error,wire_rx,wire_tx);
        hud_at(4,g_emu_debug_address?16:8,wire_error?GOLD:MINT);
    }else if(!g_emu_debug_address)
        text_at(12,8,usb_enabled?"USB idle    ALPHA+ON Menu":"USB off    ALPHA+ON Menu",MUTED);
#endif
    band_end(216,24);
}

/* Startup and pause menu. */
static const char *core_name(void) {
#if JIT
    if(g_emu_core==EMU_CORE_FAST)return "eZ80 + JIT";
#endif
    return g_emu_core ? "eZ80 fixed" : "interpreter";
}

#if EMU_RC_LOG
static const char *log_var_name(void) {
    return g_emu_core ? "DYNLG" : "INTLG";
}

static int      s_last_save = -1;
static uint16_t s_last_save_n;
static char     s_last_save_var[8];
#endif

typedef struct {
    const char *label,*help,*value;
    uint8_t icon;
} MenuRow;
static __attribute__((noinline)) void menu_wait_key(void) {
    do { kb_Scan(); } while (kb_AnyKey());
}

static __attribute__((noinline)) int menu_key_select(void) {
    return kb_IsDown(kb_KeyEnter) || kb_IsDown(kb_Key2nd);
}
enum { MAIN_PAGE, OPTIONS_PAGE, QUESTION_PAGE, LIB_PAGE,
       LINK_PAGE, SYSTEM_PAGE, RESET_PAGE, NO_PAGE };
static uint8_t page=NO_PAGE,row_base;
static bool in_pause;
static const char *const titles[]={"","Settings","USB link","ROMs",
                                    "USB/Link","System","Reset?"};
static const char *const slot_name[]={"A","B","C","D","E","F","Raw"};

static __attribute__((noinline)) void band_left(unsigned y,unsigned h){
    lcd_LpBase=(uintptr_t)VRAM_BASE;
    for(unsigned i=0;i<h;i++)memcpy(VRAM_BASE+(i+y)*320u,UI_BAND+i*320u,157);
}
static __attribute__((noinline)) void header(uint8_t kind,const char *sub){
    static char label[38];
    band_start(25);
    gfx_SetTextScale(2,2);
    if(kind==MAIN_PAGE){
        text_at(12,4,"TI-8x",MINT);
        gfx_SetTextScale(1,1);
        text_at(96,10,"Emulator",WHITE);
    }else text_at(14,4,titles[kind],WHITE);
    gfx_SetTextScale(1,1);
    band_left(9,25);
    band_start(22);
    if(in_pause){
        rect(16,3,3,8,GOLD);rect(21,3,3,8,GOLD);
    }else pill(16,3,8,8,rom_current==ROM_NONE?GOLD:MINT);
    if(!sub){
        if(rom_current==ROM_NONE)sub="No usable ROM";
        else{
            ui_format(label,"%s %s  %s",in_pause?"Paused":model_name[model],slot_name[rom_current],roms[rom_current].version);
            sub=label;
        }
    }
    text_at(31,3,sub,MUTED);
    band_left(34,22);
}

enum { PLAY, RESET, CPU, SETTINGS, EXIT, INFO, SPEED, TIMING, GRAY, BACK, LINK,
       LIBRARY, LOCK, CHECK };
/* Locked rows are inspectable, but never return an action to the caller.
 * Their icon and muted highlight are independent of the displayed value. */
static __attribute__((noinline)) void highlight(int i,bool selected,bool help,const MenuRow *rows){
    uint16_t *p=gfx_palette+row_base+STRIDE*i;
    bool locked=rows[i].icon==LOCK,active=selected&&!locked;
    p[0]=gfx_palette[active?MINT:selected?SOFT:CARD];
    p[1]=gfx_palette[active?DARK:locked?MUTED:WHITE];
    p[2]=gfx_palette[active?DARK:locked?GOLD:MUTED];
    p[3]=gfx_palette[active?TEAL:locked?MUTED:MINT];
    p[4]=gfx_palette[selected?(help?GOLD:TEAL):CARD];
    p[5]=gfx_palette[selected?(help?INK:WHITE):CARD];
}
/* Single-character icons use the built-in font to conserve launcher space. */
static const char icons[][2]={">","R","C","*","X","i","S","T","G","<","U","L","-","+"};
static __attribute__((noinline)) void row_draw(int i,unsigned top,const MenuRow *row,bool compact){
    uint8_t b=row_base+STRIDE*i;
    band_start(25);
    pill(12,0,296,compact?23:25,b);
    text_at(25,9,icons[row->icon],b+2);
    text_at(48,9,row->label,b+1);
    if(row->value)right_at(267,9,row->value,b+3);
    pill(280,5,17,15,b+4);
    text_at(285,9,"?",b+5);
    band_end(top,25);
}
static __attribute__((noinline)) void footer(bool help,uint8_t kind){
    band_start(25);
    text_at(15,8,help?"ENTER Close": "ENTER Select    > Help",WHITE);
    text_at(218,8,!help && kind==MAIN_PAGE && !in_pause?"CLEAR Exit":"CLEAR Back",MUTED);
    band_end(211,25);
}
static void menu_show_help(const char *title,const char *body){
    static char line[35];
    int pos=0;
    band_start(25);
    pill(12,0,296,25,SOFT);pill(21,5,17,15,GOLD);
    text_at(26,9,"?",INK);text_at(48,9,title,WHITE);
    band_end(62,25);
    for(unsigned i=0;i<6;i++){
        band_start(18);rect(12,0,296,18,CARD);
        int n=0;
        while(body[pos] && n<34){
            char ch=body[pos++];
            if(ch=='\n')break;
            line[n++]=ch;
        }
        line[n]=0;
        if(n)text_at(24,8,line,WHITE);
        band_end(90+18*i,18);
    }
    rect(0,198,320,13,INK);
    footer(true,page);
    menu_wait_key();
    do { kb_Scan(); } while (!menu_key_select() && !kb_IsDown(kb_KeyClear));
    menu_wait_key();
    page=NO_PAGE;
}
static int menu_run(uint8_t kind,const char *sub,const MenuRow *rows,int n,int sel){
    bool help;
redisplay:
    help=false;
    bool compact=n>5;
    unsigned top=compact?56:62,step=compact?25:29;
    if(page!=kind){
        header(kind,sub);
        row_base=row_base==ROW_COLORS?ROW_COLORS+6*STRIDE:ROW_COLORS;
        unsigned y=top;
        for(int i=0;i<n;i++,y+=step){
            highlight(i,i==sel,false,rows);
            row_draw(i,y,rows+i,compact);
            if(step>25)rect(0,y+25,320,step-25,INK);
        }
        if(top>56)rect(0,56,320,top-56,INK);
        rect(0,y,320,211-y,INK);
        if(kind==LIB_PAGE && n==3){
            band_start(25);
            text_at(16,8,rom_current==ROM_NONE?"ENTER for help":"RIGHT+ENTER for details",MUTED);
            band_end(171,25);
        }
        footer(false,kind);
        page=kind;
    }else{
        /* CPU or option changed in place. The other rows are unchanged. */
        row_draw(sel,top+sel*step,rows+sel,compact);
        highlight(sel,true,false,rows);
    }
    /* Activations wait for release before returning. Keep a new key
     * pressed during a page transition instead of swallowing it. */
    for(;;){
        kb_Scan();
        int prior=sel;
        bool old=help;
        if(kb_IsDown(kb_KeyUp)){ if(!help && sel>0)--sel; help=false; }
        else if(kb_IsDown(kb_KeyDown)){ if(!help && sel+1<n)++sel; help=false; }
        else if(kb_IsDown(kb_KeyRight))help=true;
        else if(kb_IsDown(kb_KeyLeft))help=false;
        else if(menu_key_select()){
            if(!help && rows[sel].icon!=LOCK){menu_wait_key();return sel;}
            menu_show_help(rows[sel].label,rows[sel].help);
            goto redisplay;
        }else if(kb_IsDown(kb_KeyClear)){menu_wait_key();return -1;}
        else continue;
        if(prior!=sel)highlight(prior,false,false,rows);
        if(prior!=sel || help!=old)highlight(sel,true,help,rows);
        menu_wait_key();
    }
}

static const char *const back_help="Back";
static MenuRow s_rows[6];
static __attribute__((noinline)) void copy_rows(const MenuRow *src){memcpy(s_rows,src,sizeof s_rows);}
static __attribute__((noinline)) void set_row(int n,const char *l,const char *h,const char *v,uint8_t i){
    MenuRow *r=s_rows+n;r->label=l;r->help=h;r->value=v;r->icon=i;
}
static __attribute__((noinline)) void library_menu(Emu *emu){
    int sel=0;
    unsigned offset=0;
    for(;;){
        static char label[4][36],info[4][120];
        uint8_t slots[4];
        int n=0;
        unsigned total=0;
        for(unsigned i=0;i<ROM_SLOTS;i++){
            RomInfo *r=roms+i;
            if(!r->state)continue;
            if(total++<offset || n>=4)continue;
            bool ok=r->state==ROM_READY;
            bool selected=rom_current==i;
            char *lp=label[n],*ip=info[n];
            slots[n]=i;
            if(ok){
                ui_format(lp,"%s  TI-%s",slot_name[i],model_name[r->model]);
                ui_format(ip,"T4%c %u files %uK\n%s",rom_prefix[i],
                        (unsigned)r->parts,r->kib,
                        selected?"Selected.":in_pause?"Relaunch":"ENTER Select");
            }else{
                ui_format(lp,"%s  ROM pack",slot_name[i]);
                ui_format(ip,"Check T4%c00",rom_prefix[i]);
            }
            set_row(n,lp,ip,ok?r->version:"Invalid",
                    !ok || (in_pause&&!selected)?LOCK:selected?CHECK:LIBRARY);
            ++n;
        }
        if(!n)set_row(n++,"No ROM found","Archive ROM","Setup",LOCK);
        if(total>4)set_row(n,offset?"Prev ROMs":"More ROMs","More ROMs",offset?"2/2":"1/2",LIBRARY);
        else set_row(n,"Other models","Models",NULL,CPU);
        set_row(n+1,"Back",back_help,NULL,BACK);
        int pick=menu_run(LIB_PAGE,rom_current==ROM_NONE?"No ROM":"ROM packs",s_rows,n+2,sel);
        if(pick<0 || pick==n+1)return;
        if(pick==n){
            if(total>4){offset=offset?0:4;sel=0;page=NO_PAGE;}
            else {menu_show_help("Models","82 83+/SE 84+/SE CSE");sel=n;}
            continue;
        }
        uint8_t id=slots[pick];
        if(id==rom_current)return;
        if(in_pause || roms[id].state!=ROM_READY)continue;
        uint8_t old=rom_current;
        band_start(25);
        text_at(16,8,"Loading...",MINT);
        band_end(211,25);
        rom_current=id;
        if(emu_init(emu)){dbglog_reset();return;}
        roms[id].state=ROM_BAD;
        rom_current=old;
        if(old==ROM_NONE || !emu_init(emu))rom_current=ROM_NONE;
        menu_show_help("ROM error","Load failed.");
    }
}
#if CEWIRE
static bool usb_supported(void){return model==M84SE || model==MCSE;}
#endif
static __attribute__((noinline)) void link_menu(void){
    int sel=0;
#if CEWIRE
    static char counters[24],detail[72];
    ui_format(counters,"E%u %u/%u",(unsigned)wire_error,wire_rx,wire_tx);
    ui_format(detail,"S%u E%u U%02X %u/%u\nRX %04X TX %04X ER %04X",
              (unsigned)(wire_stage?wire_stage:wire_last_stage),
              (unsigned)wire_error,(unsigned)wire_xfer_status,
              wire_rx,wire_tx,
              (unsigned)se_rx_cmd,(unsigned)se_tx_cmd,(unsigned)se_tx_err);
#endif
    static const MenuRow base[]={
#if CEWIRE
        {"Guest USB","84+ SE / CSE",NULL,LOCK},
        {"USB counters","USB status",NULL,INFO},
#else
        {"Guest USB","No USB driver.","Disabled",LOCK},
        {"USB counters","No USB driver.","Disabled",LOCK},
#endif
        {"2.5 mm link","Planned","Planned",LOCK},
        {"Link audio","Planned","Planned",LOCK},
        {"USB host","Planned","Planned",LOCK},
        {"Back",back_help,NULL,BACK}
    };
    for(;;){
        copy_rows(base);
#if CEWIRE
        s_rows[0].value=usb_supported() && usb_enabled?"Auto":"Off";
        s_rows[0].icon=usb_supported()?LINK:LOCK;
        if(model==MCSE){s_rows[1].label="USB status";s_rows[1].help=detail;s_rows[1].value=counters;}
        else s_rows[1].value=usb_stats?"Always":"On use";
#endif
        sel=menu_run(LINK_PAGE,NULL,s_rows,6,sel);
#if CEWIRE
        if(sel==0 && usb_supported())usb_enabled=!usb_enabled;
        else if(sel==1 && model==MCSE){menu_show_help("USB status",s_rows[1].help);}
        else if(sel==1){usb_stats=!usb_stats;if(usb_stats)display_style=2;}
        else
#endif
        return;
    }
}
static __attribute__((noinline)) bool system_menu(void){
    /* Keep the raw verification and guest error codes available even
     * when a transfer ends before a complete app header arrives. */
    static char report[64];
    const char *help="2 CSE pages";
    if(model==MCSE && cse_boot.requested){
        ui_format(report,"%s %uB\nHeader %u Sig %u ER %04X",
            cse_boot.expected,(unsigned)cse_audit.input,
            (unsigned)cse_boot.header,(unsigned)cse_status,(unsigned)cse_boot.error);
        help=report;
    }
    static const MenuRow base[]={
        {"Page effects","Off.",NULL,SETTINGS},
        {"Reset calculator","Clear RAM and reset",NULL,RESET},
        {"Save state","Planned",NULL,LOCK},
        {"Load state","Planned",NULL,LOCK},
        {"Guest archive",NULL,NULL,INFO},
        {"Back",back_help,NULL,BACK}
    };
    static const MenuRow options[]={
        {"Cancel","Cancel",NULL,BACK},
        {"Clear RAM and reset","Reset calculator",NULL,RESET}
    };
    int sel=0;
    for(;;){
        copy_rows(base);
        s_rows[0].value="Off";
        if(rom_current==ROM_NONE)s_rows[1].icon=LOCK;
        s_rows[4].help=help;s_rows[4].value=model==MCSE?"Auto":"Off";
        sel=menu_run(SYSTEM_PAGE,NULL,s_rows,6,sel);
        if(sel==0)continue;
        if(sel==1){
            if(menu_run(RESET_PAGE,"Lose RAM?",options,2,0)==1)return true;
        }else return false;
    }
}
static __attribute__((noinline)) bool emu_options_menu(void){
    static const MenuRow base[]={
        {"CPU details","PC and registers",NULL,INFO},
        {"Display","LCD / bezel / HUD",NULL,SPEED},
        {"Timers","CE clock sync",NULL,TIMING},
        {"IM2 grayscale","3-frame IM2 blend.",NULL,GRAY},
        {"System","System",NULL,SETTINGS},
        {"Back",back_help,NULL,BACK}
    };
    static const char *const disp[]={"LCD only","Bezel","Meters"};
    int sel=0;
    for(;;){
        copy_rows(base);
        s_rows[0].value=g_emu_debug_address?"On":"Off";
        s_rows[1].value=model==MCSE?"Color":disp[display_style];
        if(model==MCSE)s_rows[1].icon=LOCK;
        s_rows[2].value=g_sync?"CE clock":"Guest cycles";
        s_rows[3].value=auto_gray?"Auto":"Off";
        sel=menu_run(OPTIONS_PAGE,NULL,s_rows,6,sel);
        if(sel==0){g_emu_debug_address^=1;if(g_emu_debug_address)display_style=2;}
        else if(sel==1)display_style=(display_style+1)%3;
        else if(sel==2)g_sync^=1;
        else if(sel==3)auto_gray^=1;
        else if(sel==4){if(system_menu())return true;}
        else return false;
    }
}

static int startup_menu(Emu *emu,bool paused){
    int sel=rom_current==ROM_NONE?1:0;
    mem_rom_exec_hold(true);
    in_pause=paused;
    page=NO_PAGE;
    host_gfx_to_lcd();
    ui_colors();
    rect(0,0,157,9,INK);
    rect(0,236,320,4,INK);
    rect(144,0,176,56,INK);
    do { kb_Scan(); } while (kb_On || (kb_Data[2] & kb_Alpha));
    menu_wait_key();
    static const MenuRow base[]={
        {NULL,NULL,NULL,PLAY},
        {"ROM library","Select ROM",NULL,LIBRARY},
        {"CPU mode","CPU mode",NULL,CPU},
        {"Settings","Settings",NULL,SETTINGS},
#ifdef USB_BRIDGE
        {"Receive BASIC","Legacy BASIC receiver.",NULL,LINK},
#else
        {"USB / Link","USB / Link",NULL,LINK},
#endif
        {"Exit to TI-OS","Exit to TI-OS",NULL,EXIT}
    };
    for(;;){
        unsigned count=0;
        for(unsigned i=0;i<ROM_SLOTS;i++)if(roms[i].state==ROM_READY)count++;
        static char total[12];
        ui_format(total,"%u ready",count);
        bool ready=rom_current!=ROM_NONE && emu->rom_ok;
        copy_rows(base);
        s_rows[0].label=paused?"Resume emulator":"Start emulator";
        s_rows[0].help=ready?"ALPHA+ON pauses.":"ROM library";
        if(!ready){s_rows[0].value="No ROM";s_rows[0].icon=LOCK;}
        s_rows[1].value=total;
        s_rows[2].value=core_name();
#ifdef USB_BRIDGE
        if(!ready)s_rows[4].icon=LOCK;
#elif CEWIRE
        s_rows[4].value=usb_supported() && usb_enabled?"Auto":"Off";
#endif
        int pick=menu_run(MAIN_PAGE,NULL,s_rows,6,sel);
        if(pick<0){if(!paused)return 1;pick=0;}
        sel=pick;
        if(pick==1){
            library_menu(emu);
            sel=rom_current==ROM_NONE?1:0;
            continue;
        }
        if(pick==3){
            if(!emu_options_menu())continue;
            emu_reset(emu);
            dbglog_reset();
            pick=0;
        }
        if(pick==0){
            if(!emu->rom_ok || rom_current==ROM_NONE)continue;
            mem_rom_exec_hold(false);
            mem_refresh_map();
            return 0;
        }
#ifndef USB_BRIDGE
        if(pick==4){link_menu();continue;}
#endif

        if (pick == 2) {
#if JIT
            /* Quiescent here. Unpublish every native entry before
             * resuming, even when returning to the same ROM bank. */
            extern void jit_reset(void);
            jit_reset();
            g_emu_core = g_emu_core==EMU_CORE_FIXED ? EMU_CORE_FAST :
                         g_emu_core==EMU_CORE_FAST ? EMU_CORE_INTERP : EMU_CORE_FIXED;
#else
            g_emu_core = g_emu_core ? EMU_CORE_INTERP : EMU_CORE_FIXED;
#endif
            dbglog_reset();
            menu_wait_key();
            continue;
        }

#ifdef USB_BRIDGE
        if (pick == 4) {
            menu_wait_key();
#if LIVEUSB
            if(usb_staged){
                MenuRow confirm[]={
                    {"Cancel","Keep current RAM and staged BASIC."},
                    {"Clear SE RAM and install","Reboot and install all staged programs."},
                    {"Discard USB inbox","Keep guest RAM, delete staged files."}
                };
                char line[44];
                ui_format(line,"%u staged, last %s",(unsigned)usb_count,varname);
                int choice=menu_run(QUESTION_PAGE,line,confirm,3,0);
                if(choice==2)usb_discard();
                if(choice!=1)continue;
                menu_wait_key();
                usb_install();
                emu_reset(emu);dbglog_reset();
                mem_rom_exec_hold(false);mem_refresh_map();return 0;
            }
            if(paused){menu_show_help("USB link","Resume for up to 8 BASIC programs, 8 KiB total. Pause after all transfers.");continue;}
#else
            if(paused){menu_show_help("USB link","Launch from the initial menu to keep your live session safe.");continue;}
#endif
            if(usb_receive()){
                menu_wait_key();mem_rom_exec_hold(false);mem_refresh_map();return 0;
            }
            menu_wait_key();
            continue;
        }
#endif
        if (pick == 5) {
            return 1;
        }
    }
}

/* Save the captured LCD trace to the AppVar that matches the current core, if
 * logging is enabled. Called whenever we leave emulation (menu/exit) so the
 * INTLG/DYNLG file is always up to date with the run just performed. */
static void flush_log_if_enabled(void) {
#if EMU_RC_LOG
    if (dbglog_enabled()) {
        const char *v = log_var_name();
        int wrote = dbglog_save(v,
                        g_emu_core ? DBGLOG_MODE_DYNAREC
                                                         : DBGLOG_MODE_INTERP);
        s_last_save = (wrote >= 0) ? 1 : 0;
        s_last_save_n = (wrote >= 0) ? (uint16_t)wrote : 0;
        strncpy(s_last_save_var, v, sizeof(s_last_save_var) - 1);
        s_last_save_var[sizeof(s_last_save_var) - 1] = '\0';
        /* Archiving the log may have garbage-collected flash; re-acquire the ROM
         * pointers so a resumed emulation reads valid data. */
        mem_resolve_chunks();
    }
#endif /* EMU_RC_LOG */
}

/* Expand the native opcode tables once, before any model or JIT setup. */
extern void fast_init(void);

int main(void) {
    Emu emu;

    /* Force full CPU speed (backup build uses this; harmless at 48 MHz). */
    boot_Set48MHzMode();
    fast_init();

    /* Resolve the archived ROM before initializing graphx. */
    mem_rom_exec_hold(true);

    rom_discover();
    memset(&emu,0,sizeof emu);
    if(rom_current!=ROM_NONE && !emu_init(&emu)){
        roms[rom_current].state=ROM_BAD;
        rom_current=ROM_NONE;
    }
    gfx_Begin();

    /* Emulated RAM lives at graphx's back buffer (0xD52C00). Host UI draws to
     * the visible LCD (gfx_SetDrawScreen); the LCD blit uses VRAM_BASE
     * directly. Never gfx_SwapDraw - that would expose the RAM buffer. */
    host_gfx_to_lcd();
    set_colors();
    ui_colors();
#if TI84_ROM_COMPRESSED
    mem_invalidate_rom_dec();
#endif
    build_expand_table();

    /* Don't let the physical ON key latch/break out; we read it ourselves and
     * feed it to the emulated ON line. */
    kb_DisableOnLatch();

    if ((!AUTORUN || !emu.rom_ok) && startup_menu(&emu, false)) {
        emu_shutdown(&emu);
        gfx_End();
        return 0;
    }
    mem_rom_exec_hold(false);
    draw_bezel();
    reset_meter(emu.cpu.cycles);
    bool repaint = true;
    unsigned hud_div = 0;
    /* Leave the keypad scanning while the CPU runs. Return to the
     * library's single-scan convention before menus or OS calls. */
    kb_Scan();
    kb_SetMode(MODE_3_CONTINUOUS);
    while (emu.running) {
        if ((kb_Data[2] & kb_Alpha) && kb_On) {
#if CEWIRE
    wire_stop();
#endif
#if defined(USB_BRIDGE) && LIVEUSB
            usb_stop();
#endif
            kb_SetMode(MODE_0_IDLE);
            flush_log_if_enabled();
            if(model==MCSE)color_suspend();
            if (startup_menu(&emu, true)) break;
            on_hold=0;
            kb_Scan();
            kb_SetMode(MODE_3_CONTINUOUS);
            draw_bezel();
            reset_meter(emu.cpu.cycles);
            repaint = true;
        }
        pump_keys();
        lcd84_persistence(auto_gray && emu.cpu.im==2 && lcd84_word8());
        emu_on_frame(&emu);
#if CEWIRE
        if(usb_enabled && usb_supported())wire_poll();
#endif
#ifdef USB_BRIDGE
#if LIVEUSB
        if(usb_boot_poll() || (repaint && usb_staged)){
            gfx_SetColor(COLOR_BORDER);gfx_FillRectangle(0,216,320,24);
            gfx_SetTextFGColor(COLOR_LIGHT);gfx_SetTextBGColor(COLOR_BORDER);
            char line[48];
            ui_format(line,"%u staged  %s   ALPHA + ON to install",(unsigned)usb_count,varname);
            gfx_PrintStringXY(line,8,226);
        }
#endif
        int result=usb_import(&emu);
        if(result<0){draw_bezel();repaint=true;}
        if(result>0){
            gfx_SetColor(COLOR_BORDER);gfx_FillRectangle(0,216,320,24);
            gfx_SetTextFGColor(COLOR_LIGHT);gfx_SetTextBGColor(COLOR_BORDER);
            gfx_PrintStringXY("PRGM",16,226);gfx_PrintStringXY(varname,64,226);
            gfx_PrintStringXY("ALPHA + ON   Menu",186,226);
        }
#endif
        if(model==MCSE)continue;
        if(!display_style)lcd_bias();
        /* Check the CE clock every eight slices. The displayed rate
         * uses measured elapsed time, including display and key work. */
        bool changed = !(++hud_div & 7u) && update_meter(emu.cpu.cycles);
        if (repaint || lcd84_dirty()) {
            if(!repaint && lcd_gray && lcd84_on()){
                extern void fast_dirty_gray(void);
                mono_valid=false;
                fast_dirty_gray();
            }else if(!repaint && mono_valid && !lcd_gray && lcd84_on()){
                extern void fast_dirty_mono(void);
                _Static_assert(OFF_X==16 && OFF_Y==24 && SCALE==3 && VRAM_STRIDE==320,
                               "Update native row addressing for the new panel geometry");
                fast_dirty_mono();
            }else{
                static uint8_t rows[64];
                lcd84_take_dirty_rows(rows);
                blit_mono_lcd(repaint ? NULL : rows);
            }
        }
        /* The speed estimate changes only once per second. Keep the
         * register view responsive when explicitly requested. */
        if (repaint || changed ||
            (g_emu_debug_address && !(hud_div & 7u))) draw_hud(&emu,repaint);

        repaint = false;
    }

    kb_SetMode(MODE_0_IDLE);
#if CEWIRE
    wire_stop();
#endif
#if defined(USB_BRIDGE) && LIVEUSB
    usb_stop();
#endif
    /* Final save of the trace from the last run before leaving. */
    flush_log_if_enabled();

    if(!mem_commit())menu_show_help("Save failed",cse_boot.receiving?
        "Incomplete app":"Archive error");
    emu_shutdown(&emu);
    gfx_End();
    return 0;
}
