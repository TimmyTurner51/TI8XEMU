#include "lcd84.h"

#include <string.h>

/*
 * TI-83+/84+ Toshiba T6A04 LCD controller (monochrome 96x64).
 *
 * Modeled after Wabbitemu's hardware/lcd.c. The controller exposes a command
 * port (0x10) and a data port (0x11). Internal cursor state:
 *
 *   x  = row address      (0..63)        set by 0x80|row   (SXE)
 *   y  = column address   (0..bound)     set by 0x20|col   (SYE)
 *   z  = vertical scroll  (0..63)        set by 0x40|z      (SZE)
 *   word8 = word length   1=8-bit/0=6-bit                  (0x00|n, 86E)
 *   cursor = auto-increment mode (bit1 Y/X, bit0 up/down)  (0x04|m, UDE)
 *   active = display on/off                                (0x02|n, DPE)
 *   contrast                                               (0xC0|c, SCE)
 *
 * Framebuffer is row-major: g_fb[row*12 + col], each byte = 8 horizontal
 * pixels with bit 7 = leftmost. Data writes land at (x,y) then advance the
 * cursor per the current mode. The z register scrolls the displayed image
 * vertically (applied only at scan-out, see lcd84_pixel).
 */

#define FB_ROWS   64u
#define FB_COLS   12u            /* 96 px / 8 */
#define FB_SIZE   (FB_ROWS * FB_COLS)

/* Cursor auto-increment modes (UDE data = cmd & 0x03). */
#define CUR_X_DOWN 0u
#define CUR_X_UP   1u
#define CUR_Y_DOWN 2u
#define CUR_Y_UP   3u

uint8_t g_fb[FB_SIZE];
/* Display history only. CPU reads always use the original monochrome g_fb. */
uint8_t lcd_prev[FB_SIZE],lcd_older[FB_SIZE];
bool lcd_gray;
/* Shared with tools/t6a04.py. The native byte path uses this same
 * buffer, dirty map, read latch, counters and cursor. */
uint8_t g_x;        /* row 0..63 */
uint8_t g_y;        /* column */
uint8_t g_z;        /* vertical scroll 0..63 */
uint8_t g_word8;    /* 1 = 8-bit words, 0 = 6-bit words */
uint8_t g_cursor;   /* auto-increment mode */
static uint8_t g_on;       /* display active */
static uint8_t g_contrast;
bool    g_dirty;
/* Per-framebuffer-row dirty flags. The blit on the CE writes to the live display
 * buffer, which is slow (LCD bus contention), so we only repaint rows that
 * actually changed - a static screen repaints nothing, a blinking cursor ~1 row. */
uint8_t g_row_dirty[FB_ROWS];

uint8_t g_last_cmd;
uint32_t g_data_writes;
/* T6A04 data-read latch. A read of the data port returns the byte latched by the
 * PREVIOUS read (a "dummy"/stale read), then latches the cell under the cursor
 * and advances. The OS relies on this exactly: it primes with one dummy read,
 * then reads real data. Returning 0 here (as before) corrupted every
 * read-modify-write the OS does - inverse-video menu rows, the edit cursor,
 * sprite/!text merges - which made selected items and redrawn text vanish. */
uint8_t  g_last_read;

static void mark_row(unsigned r) {
    g_row_dirty[r & (FB_ROWS - 1u)] = 1u;
    g_dirty = true;
}

static void mark_all_rows(void) {
    memset(g_row_dirty, 1, sizeof(g_row_dirty));
    g_dirty = true;
}

void lcd84_persistence(bool active) {
    if (active==lcd_gray) return;
    lcd_gray=active;
    if (active) {
        memcpy(lcd_prev,g_fb,FB_SIZE);
        memcpy(lcd_older,g_fb,FB_SIZE);
    }
    mark_all_rows();
}
void lcd84_reset(void) {
    lcd_gray=false;
    memset(g_fb, 0, sizeof(g_fb));
    g_x = 0;
    g_y = 0;
    g_z = 0;
    g_word8 = 1;             /* power-on default per T6A04 */
    g_cursor = CUR_Y_UP;     /* default counts up the column */
    g_on = 0;
    g_contrast = 32;
    g_last_cmd = 0;
    g_last_read = 0;
    g_data_writes = 0;
    mark_all_rows();
}

static unsigned y_bound(void) {
    /* TI panel is 96 px wide: 12 byte-columns (8-bit) or 16 (6-bit). */
    return g_word8 ? 12u : 16u;
}

void lcd84_cmd(uint8_t cmd) {
    g_last_cmd = cmd;

    /* Opcode ranges are disjoint; decode high-to-low (see CRD table). */
    if (cmd >= 0xC0) {                 /* SCE: contrast */
        g_contrast = (uint8_t)(cmd & 0x3Fu);
    } else if (cmd >= 0x80) {          /* SXE: row address */
        g_x = (uint8_t)(cmd & 0x3Fu);
    } else if (cmd >= 0x40) {          /* SZE: scroll (Z) */
        g_z = (uint8_t)(cmd & 0x3Fu);
        mark_all_rows();               /* scroll shifts the whole image */
    } else if (cmd >= 0x20) {          /* SYE: column address */
        g_y = (uint8_t)(cmd & 0x1Fu);
    } else if (cmd >= 0x18) {          /* CHE: test mode (ignored) */
        /* no-op */
    } else if (cmd >= 0x10) {          /* OPA1: op-amp power (ignored) */
        /* no-op */
    } else if (cmd >= 0x08) {          /* OPA2: op-amp power (ignored) */
        /* no-op */
    } else if (cmd >= 0x04) {          /* UDE: cursor auto-increment mode */
        g_cursor = (uint8_t)(cmd & 0x03u);
    } else if (cmd >= 0x02) {          /* DPE: display on/off */
        g_on = (uint8_t)(cmd & 0x01u);
        mark_all_rows();
    } else {                           /* 86E: word length */
        g_word8 = (uint8_t)(cmd & 0x01u);
        if (!g_word8) lcd84_persistence(false);
    }
}

static void advance_cursor(void) {
    switch (g_cursor) {
    case CUR_X_UP:
        g_x = (uint8_t)((g_x + 1u) & 63u);
        break;
    case CUR_X_DOWN:
        g_x = (uint8_t)((g_x - 1u) & 63u);
        break;
    case CUR_Y_UP:
        if (++g_y >= (uint8_t)y_bound()) {
            g_y = 0;
        }
        break;
    case CUR_Y_DOWN:
        if (g_y == 0) {
            g_y = (uint8_t)(y_bound() - 1u);
        } else {
            g_y--;
        }
        break;
    default:
        break;
    }
}

void lcd84_data(uint8_t data) {
    if (g_word8) {
        if (g_y < FB_COLS) {
            unsigned idx = (unsigned)(g_x & 63u) * FB_COLS + g_y;
            if (lcd_gray) {
                /* A rolling three-write sum changes iff the incoming
                 * byte differs from the byte leaving the window. */
                if (data!=lcd_older[idx]) mark_row(g_x & 63u);
                lcd_older[idx]=lcd_prev[idx];
                lcd_prev[idx]=g_fb[idx];
            } else if (data!=g_fb[idx]) mark_row(g_x & 63u);
            g_fb[idx] = data;
            g_data_writes++;
        }
    } else {
        /* Four six-bit words occupy exactly three bytes. The low two
         * column bits select a fixed shift. A five-bit column above
         * 15 wraps in the same way as the previous modulo operation. */
        uint8_t *cell=g_fb+(unsigned)g_x*12u+((g_y>>2)&3u)*3u;
        data &= 63u;
        switch (g_y&3u) {
        case 0: cell[0]=(cell[0]&3u)|(data<<2); break;
        case 1: cell[0]=(cell[0]&0xfcu)|(data>>4);
                cell[1]=(cell[1]&15u)|(data<<4); break;
        case 2: cell[1]=(cell[1]&0xf0u)|(data>>2);
                cell[2]=(cell[2]&63u)|(data<<6); break;
        default:cell[2]=(cell[2]&0xc0u)|data; break;
        }
        mark_row(g_x);
        g_data_writes++;
    }
    advance_cursor();
}

uint8_t lcd84_data_read(void) {
    /* Return the previously latched byte (the T6A04 dummy-read), then latch the
     * cell under the cursor and advance - mirrors Wabbitemu LCD_data read path. */
    uint8_t ret = g_last_read;
    if (g_word8) {
        unsigned idx = (unsigned)(g_x & 63u) * FB_COLS + g_y;
        g_last_read = (g_y < FB_COLS) ? g_fb[idx] : 0u;
    } else {
        const uint8_t *cell=g_fb+(unsigned)g_x*12u+((g_y>>2)&3u)*3u;
        switch(g_y&3u){
        case 0: g_last_read=cell[0]>>2;break;
        case 1: g_last_read=((cell[0]&3u)<<4)|(cell[1]>>4);break;
        case 2: g_last_read=((cell[1]&15u)<<2)|(cell[2]>>6);break;
        default:g_last_read=cell[2]&63u;break;
        }
    }
    advance_cursor();
    return ret;
}

/* OS loops issue repeated port accesses without intervening commands.
 * Preserve the dummy read even at the wrap point and across time slices. */
void lcd84_read_run(uint8_t *dst, unsigned n) {
    if (!g_word8 || g_y >= FB_COLS || !(g_cursor & 1)) {
        while (n--) *dst++ = lcd84_data_read();
        return;
    }
    unsigned idx = g_x * FB_COLS + g_y;
    if (g_cursor == CUR_X_UP) {
        g_x = (g_x+n)&63u;
        while (n--) {
            *dst++ = g_last_read;
            g_last_read = g_fb[idx];
            idx += FB_COLS;
            if (idx >= FB_SIZE) idx -= FB_SIZE;
        }
    } else {
        while (n) {
            unsigned part = FB_COLS-g_y;
            if (part > n) part = n;
            *dst = g_last_read;
            if (part > 1) memcpy(dst+1,g_fb+idx,part-1);
            g_last_read = g_fb[idx+part-1];
            dst += part;
            n -= part;
            idx += part;
            g_y += part;
            if (g_y == FB_COLS) { g_y = 0; idx -= FB_COLS; }
        }
    }
}

void lcd84_write_run(const uint8_t *src, unsigned n) {
    if (!g_word8 || lcd_gray || g_y >= FB_COLS || !(g_cursor & 1)) {
        while (n--) lcd84_data(*src++);
        return;
    }
    g_data_writes += n;
    unsigned idx = g_x * FB_COLS + g_y;
    if (g_cursor == CUR_X_UP) {
        while (n--) {
            if (*src != g_fb[idx]) mark_row(g_x);
            g_fb[idx] = *src++;
            g_x = (g_x+1u)&63u;
            idx += FB_COLS;
            if (idx >= FB_SIZE) idx -= FB_SIZE;
        }
    } else {
        while (n) {
            unsigned part = FB_COLS-g_y;
            if (part > n) part = n;
            if (memcmp(g_fb+idx,src,part)) {
                mark_row(g_x);
                memcpy(g_fb+idx,src,part);
            }
            src += part;
            n -= part;
            idx += part;
            g_y += part;
            if (g_y == FB_COLS) { g_y = 0; idx -= FB_COLS; }
        }
    }
}

uint8_t lcd84_pixel(unsigned x, unsigned y) {
    unsigned memrow, col, bit, idx;
    if (x >= 96u || y >= 64u) {
        return 0;
    }
    /* Screen row y shows framebuffer row (y + z) mod 64 (vertical scroll). */
    memrow = (y + (unsigned)g_z) & 63u;
    col = x >> 3;
    bit = 7u - (x & 7u);
    idx = memrow * FB_COLS + col;
    return (uint8_t)((g_fb[idx] >> bit) & 1u);
}

uint8_t lcd84_status(void) {
    /* Command-port read: bit7 busy(=0), bit6 word_len, bit5 active, bits1:0 mode. */
    return (uint8_t)((g_word8 << 6) | (g_on << 5) | (g_cursor & 0x03u));
}

uint8_t lcd84_z(void) {
    return g_z;
}

void lcd84_modes(uint8_t *word8, uint8_t *cursor, uint8_t *z, uint8_t *x, uint8_t *y) {
    if (word8)  *word8  = g_word8;
    if (cursor) *cursor = g_cursor;
    if (z)      *z      = g_z;
    if (x)      *x      = g_x;
    if (y)      *y      = g_y;
}

const uint8_t *lcd84_framebuffer(void) {
    return g_fb;
}

bool lcd84_on(void) {
    return g_on != 0;
}

uint8_t lcd84_last_cmd(void) {
    return g_last_cmd;
}

uint32_t lcd84_data_writes(void) {
    return g_data_writes;
}

bool lcd84_dirty(void) {
    return g_dirty;
}

void lcd84_clear_dirty(void) {
    g_dirty = false;
    memset(g_row_dirty, 0, sizeof(g_row_dirty));
}

void lcd84_take_dirty_rows(uint8_t out[64]) {
    memcpy(out, g_row_dirty, FB_ROWS);
    memset(g_row_dirty, 0, sizeof(g_row_dirty));
    g_dirty = false;
}

bool lcd84_word8(void) { return g_word8!=0; }

/* Equivalent to a row address followed by a column-zero command. */
void lcd84_begin_line(uint8_t row) {
    g_x=row&63;
    g_y=0;
    g_last_cmd=32;
}
extern uint8_t fast_history(const uint8_t *,const uint8_t *,unsigned,unsigned);
extern uint8_t fast_mix(const uint8_t *,const uint8_t *,uint8_t *,unsigned);
/* Keep the data latch and dirty bits identical to consecutive port 11h
 * writes. A partial row or a nonstandard cursor uses normal device I/O. */
#ifdef TI84EMU_CE
extern void fast_rows(const uint8_t *,const uint8_t *,unsigned,unsigned,uint8_t *,unsigned,unsigned);
bool lcd84_can_stream(void){return lcd_gray && g_word8 && g_cursor==CUR_Y_UP;}
/* The caller has checked every data byte, mask and scanline. */
void lcd84_stream(uint8_t row,const uint8_t *x,const uint8_t *y,uint8_t mask,uint8_t carry,unsigned n){
    unsigned first=row&63;
    fast_rows(x,y,mask,first*12,g_row_dirty+first,n,carry);
    g_data_writes+=12*n;
    lcd84_begin_line(row+n-1);
}
#endif
/* The two cursor commands and one complete 12-byte row. */
void lcd84_row(uint8_t row,const uint8_t *x,const uint8_t *y,uint8_t mask){
    lcd84_begin_line(row);
    if(lcd_gray && g_word8 && g_cursor==CUR_Y_UP){
        if(fast_history(x,y,mask,(unsigned)g_x*12))mark_row(g_x);
        g_data_writes+=12;
    }else lcd84_mix(x,y,mask,12);
}
uint8_t lcd84_mix(const uint8_t *x,const uint8_t *y,unsigned mask,unsigned n){
    if (n<=12 && n && g_word8 && g_cursor==CUR_Y_UP && g_y+n<=12) {
        unsigned start=(unsigned)g_x*12+g_y;
        if(n==12 && lcd_gray){
            if(fast_history(x,y,mask,start))mark_row(g_x);
            g_data_writes+=12;
            return g_fb[start+11];
        }
        uint8_t line[12];
        if (n==12) fast_mix(x,y,line,mask);
        else for(unsigned i=0;i<n;i++) line[i]=((x[i]^y[i])&mask)^y[i];
        if (lcd_gray) {
            if (memcmp(line,lcd_older+start,n)) mark_row(g_x);
            memcpy(lcd_older+start,lcd_prev+start,n);
            memcpy(lcd_prev+start,g_fb+start,n);
        } else if (memcmp(line,g_fb+start,n)) mark_row(g_x);
        memcpy(g_fb+start,line,n);
        g_y+=n;
        if(g_y==12)g_y=0;
        g_data_writes+=n;
        return line[n-1];
    }
    uint8_t a=0;
    while(n--){
        uint8_t b=*y++;
        a=((*x++^b)&mask)^b;
        lcd84_data(a);
    }
    return a;
}
