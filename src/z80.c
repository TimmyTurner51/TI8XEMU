/*
 * Instruction-stepped Z80 interpreter for the TI-84 Plus emulator.
 * Covers the documented opcode set plus the commonly-used undocumented
 * IXH/IXL/IYH/IYL and DDCB/FDCB behaviour, with accurate flags.
 */
#include "z80.h"
#include "cseboot.h"
#include <stddef.h>
#ifdef TI84EMU_CE
/* Native handlers use fixed displacements into this structure. */
_Static_assert(sizeof(Z80)==48 && offsetof(Z80,pc)==0 && offsetof(Z80,sp)==2 &&
               offsetof(Z80,a)==4 && offsetof(Z80,l)==11 && offsetof(Z80,a_)==12 &&
               offsetof(Z80,ix)==20 && offsetof(Z80,wz)==24 && offsetof(Z80,r)==27 &&
               offsetof(Z80,iff1)==28 && offsetof(Z80,ei_pending)==32 &&
               offsetof(Z80,in_isr)==35 && offsetof(Z80,cycles)==36,
               "Update tools/gen_fast.py after changing the guest register layout");
#endif
#include "mem.h"
#include "lcd84.h"
#include <string.h>

#define CF Z80_FLAG_C
#define NF Z80_FLAG_N
#define PF Z80_FLAG_P
#define XF Z80_FLAG_X
#define HF Z80_FLAG_H
#define YF Z80_FLAG_Y
#define ZF Z80_FLAG_Z
#define SF Z80_FLAG_S

/* ---- memory / fetch helpers ---- */

static __attribute__((noinline)) uint16_t rw(uint16_t a) {
    return (uint16_t)(mem_read(a) | ((uint16_t)mem_read((uint16_t)(a + 1)) << 8));
}
static __attribute__((noinline)) void ww(uint16_t a, uint16_t v) {
    mem_write(a, (uint8_t)v);
    mem_write((uint16_t)(a + 1), (uint8_t)(v >> 8));
}

static __attribute__((noinline)) uint8_t fetch(Z80 *c) { return mem_read(c->pc++); }
static __attribute__((noinline)) uint16_t fetch16(Z80 *c) {
    uint8_t lo = fetch(c);
    uint8_t hi = fetch(c);
    return (uint16_t)(lo | ((uint16_t)hi << 8));
}

/* ---- register pair access ---- */

#ifdef TI84EMU_CE
/* Shared CE helpers use the register layout checked above. */
extern void charge(Z80 *c, unsigned rm, unsigned cyc);
#else
static __attribute__((noinline)) void charge(Z80 *c, unsigned rm, unsigned cyc) {
    c->r = (uint8_t)((c->r & 128u) | ((c->r + rm) & 127u));
    c->cycles += cyc;
}

#endif
static __attribute__((noinline)) uint16_t get_bc(const Z80 *c) { return (uint16_t)((c->b << 8) | c->c); }
static __attribute__((noinline)) uint16_t get_de(const Z80 *c) { return (uint16_t)((c->d << 8) | c->e); }
static __attribute__((noinline)) uint16_t get_hl(const Z80 *c) { return (uint16_t)((c->h << 8) | c->l); }
static __attribute__((noinline)) uint16_t get_af(const Z80 *c) { return (uint16_t)((c->a << 8) | c->f); }

static __attribute__((noinline)) void set_bc(Z80 *c, uint16_t v) { c->b = (uint8_t)(v >> 8); c->c = (uint8_t)v; }
static __attribute__((noinline)) void set_de(Z80 *c, uint16_t v) { c->d = (uint8_t)(v >> 8); c->e = (uint8_t)v; }
static __attribute__((noinline)) void set_hl(Z80 *c, uint16_t v) { c->h = (uint8_t)(v >> 8); c->l = (uint8_t)v; }
static __attribute__((noinline)) void set_af(Z80 *c, uint16_t v) { c->a = (uint8_t)(v >> 8); c->f = (uint8_t)v; }

/* ---- flag helpers ---- */

static __attribute__((noinline)) uint8_t sz53(uint8_t r) {
    return (uint8_t)((r & (SF | XF | YF)) | (r == 0 ? ZF : 0));
}
#ifdef TI84EMU_CE
extern uint8_t sz53p(uint8_t r);
extern void finish_nz(Z80 *c, uint16_t v);
extern void finish_bc(Z80 *c, uint16_t v);
#else
static inline int parity8(uint8_t v) {
    v ^= (uint8_t)(v >> 4);
    v ^= (uint8_t)(v >> 2);
    v ^= (uint8_t)(v >> 1);
    return (~v) & 1; /* 1 = even parity -> PF set */
}

static __attribute__((noinline)) uint8_t sz53p(uint8_t r) {
    return (uint8_t)(sz53(r) | (parity8(r) ? PF : 0));
}
static __attribute__((noinline)) void finish_nz(Z80 *c, uint16_t v) {
    c->a = (uint8_t)((v >> 8) | v);
    c->f = sz53p(c->a);
}
static __attribute__((noinline)) void finish_bc(Z80 *c, uint16_t v) {
    set_bc(c, v);
    finish_nz(c, v);
}
#endif
static __attribute__((noinline)) void exx(Z80 *c) {
    unsigned char *p1=(unsigned char *)c+offsetof(Z80,b);
    unsigned char *p2=(unsigned char *)c+offsetof(Z80,b_);
    for (unsigned i = 0; i < 6; i++) { uint8_t t = p1[i]; p1[i] = p2[i]; p2[i] = t; }
}

/* ---- 8-bit ALU ---- */

static void add8(Z80 *c, uint8_t v, uint8_t carry) {
    uint16_t r = (uint16_t)(c->a + v + carry);
    uint8_t res = (uint8_t)r;
    uint8_t f = sz53(res);
    if (r & 0x100) f |= CF;
    if (((c->a & 0xF) + (v & 0xF) + carry) & 0x10) f |= HF;
    if ((~(c->a ^ v) & (c->a ^ res)) & 0x80) f |= PF;
    c->a = res;
    c->f = f;
}
static inline void adc8(Z80 *c, uint8_t v) { add8(c, v, (uint8_t)(c->f & CF)); }

static void sub8(Z80 *c, uint8_t v, uint8_t carry, int cp) {
    uint16_t r = (uint16_t)(c->a - v - carry);
    uint8_t res = (uint8_t)r;
    uint8_t f = (uint8_t)(NF | (res & SF) | (res == 0 ? ZF : 0) | ((cp ? v : res) & (XF | YF)));
    if (r & 0x100) f |= CF;
    if (((c->a & 0xF) - (v & 0xF) - carry) & 0x10) f |= HF;
    if (((c->a ^ v) & (c->a ^ res)) & 0x80) f |= PF;
    if (!cp) c->a = res;
    c->f = f;
}

static uint8_t inc8(Z80 *c, uint8_t v) {
    uint8_t res = (uint8_t)(v + 1);
    uint8_t f = (uint8_t)((c->f & CF) | sz53(res));
    if ((res & 0xF) == 0) f |= HF;
    if (res == 0x80) f |= PF;
    c->f = f;
    return res;
}

static uint8_t dec8(Z80 *c, uint8_t v) {
    uint8_t res = (uint8_t)(v - 1);
    uint8_t f = (uint8_t)((c->f & CF) | NF | sz53(res));
    if ((res & 0xF) == 0xF) f |= HF;
    if (res == 0x7F) f |= PF;
    c->f = f;
    return res;
}

/* ---- 16-bit ALU ---- */

static uint16_t add16(Z80 *c, uint16_t a, uint16_t b) {
    uint32_t r = (uint32_t)a + b;
    uint8_t f = (uint8_t)(c->f & (SF | ZF | PF));
    if (((a & 0xFFF) + (b & 0xFFF)) & 0x1000) f |= HF;
    if (r & 0x10000) f |= CF;
    f |= (uint8_t)((r >> 8) & (XF | YF));
    c->f = f;
    return (uint16_t)r;
}

static void addsub16(Z80 *c, uint16_t b, int sub) {
    uint16_t a = get_hl(c);
    uint8_t carry = (uint8_t)(c->f & CF);
    uint32_t r = sub ? ((uint32_t)a - b - carry) : ((uint32_t)a + b + carry);
    uint16_t res = (uint16_t)r;
    uint8_t f = (uint8_t)((sub ? NF : 0) | ((res >> 8) & (SF | XF | YF)));
    if (res == 0) f |= ZF;
    uint16_t h = sub ? ((a & 0xFFF) - (b & 0xFFF) - carry) : ((a & 0xFFF) + (b & 0xFFF) + carry);
    if (h & 0x1000) f |= HF;
    if (r & 0x10000) f |= CF;
    if (((sub ? (a ^ b) : ~(a ^ b)) & (a ^ res)) & 0x8000) f |= PF;
    set_hl(c, res);
    c->f = f;
}

/* ---- rotates / shifts ---- */

static uint8_t cb_rot(Z80 *c, int y, uint8_t v) {
    uint8_t carry, r;
    if (y & 1) {
        carry = (uint8_t)(v & 1);
        r = (uint8_t)(v >> 1);
        if (y == 1)      r |= (uint8_t)(carry << 7);
        else if (y == 3) r |= (uint8_t)((c->f & CF) << 7);
        else if (y == 5) r |= (uint8_t)(v & 0x80);
    } else {
        carry = (uint8_t)(v >> 7);
        r = (uint8_t)(v << 1);
        if (y == 0)      r |= carry;
        else if (y == 2) r |= (uint8_t)(c->f & CF);
        else if (y == 6) r |= 1;
    }
    c->f = (uint8_t)(sz53p(r) | carry);
    return r;
}

static void rot_a(Z80 *c, int kind) {
    uint8_t keep = (uint8_t)(c->f & (SF | ZF | PF));
    c->a = cb_rot(c, kind, c->a);
    c->f = (uint8_t)(keep | (c->f & (CF | XF | YF)));
}

static void cb_bit(Z80 *c, uint8_t bit, uint8_t v, uint8_t xy_src) {
    uint8_t mask = (uint8_t)(1u << bit);
    uint8_t r = (uint8_t)(v & mask);
    uint8_t f = (uint8_t)((c->f & CF) | HF);
    if (r == 0) f |= (ZF | PF);
    if (bit == 7 && (r & 0x80)) f |= SF;
    f |= (uint8_t)(xy_src & (XF | YF));
    c->f = f;
}

/* ---- misc ---- */

static void daa(Z80 *c) {
    uint8_t a = c->a;
    uint8_t adjust = 0;
    uint8_t carry = (uint8_t)(c->f & CF);
    uint8_t new_carry = carry;

    if ((c->f & HF) || (a & 0x0F) > 9) {
        adjust |= 0x06;
    }
    if (carry || a > 0x99) {
        adjust |= 0x60;
        new_carry = 1;
    }

    if (c->f & NF) {
        a = (uint8_t)(a - adjust);
    } else {
        a = (uint8_t)(a + adjust);
    }

    {
        uint8_t f = (uint8_t)((c->f & NF) | sz53p(a) | new_carry);
        /* HF after DAA: set if the low-nibble adjust crossed a boundary. */
        if (c->f & NF) {
            if ((c->f & HF) && (c->a & 0x0F) < 6) f |= HF;
        } else {
            if ((c->a & 0x0F) > 9) f |= HF;
        }
        c->a = a;
        c->f = f;
    }
}

static void neg(Z80 *c) {
    uint8_t v = c->a;
    c->a = 0;
    sub8(c, v, 0, 0);
}

static void rld_rrd(Z80 *c, int is_rrd) {
    uint16_t hl = get_hl(c);
    uint8_t m = mem_read(hl);
    uint8_t new_m = is_rrd ? (uint8_t)((m >> 4) | (c->a << 4)) : (uint8_t)((m << 4) | (c->a & 0x0F));
    c->a = (uint8_t)((c->a & 0xF0) | (is_rrd ? (m & 0x0F) : (m >> 4)));
    mem_write(hl, new_m);
    c->f = (uint8_t)((c->f & CF) | sz53p(c->a));
}

/* ---- stack ---- */

static __attribute__((noinline)) void push16(Z80 *c, uint16_t v) {
    c->sp = (uint16_t)(c->sp - 1);
    mem_write(c->sp, (uint8_t)(v >> 8));
    c->sp = (uint16_t)(c->sp - 1);
    mem_write(c->sp, (uint8_t)v);
}
static __attribute__((noinline)) uint16_t pop16(Z80 *c) {
    uint8_t lo = mem_read(c->sp);
    c->sp = (uint16_t)(c->sp + 1);
    uint8_t hi = mem_read(c->sp);
    c->sp = (uint16_t)(c->sp + 1);
    return (uint16_t)(lo | ((uint16_t)hi << 8));
}

/* ---- block ops ---- */

static uint8_t block_ld(Z80 *c, int inc, int repeat) {
    uint16_t hl = get_hl(c), de = get_de(c), bc = (uint16_t)(get_bc(c) - 1);
    uint8_t v = mem_read(hl);
    mem_write(de, v);
    set_hl(c, (uint16_t)(hl + inc));
    set_de(c, (uint16_t)(de + inc));
    set_bc(c, bc);
    uint8_t n = (uint8_t)(c->a + v);
    uint8_t f = (uint8_t)(c->f & (SF | ZF | CF));
    if (n & 0x02) f |= YF;
    if (n & 0x08) f |= XF;
    if (bc) f |= PF;
    c->f = f;
    if (repeat && bc) { c->pc -= 2; return 21; }
    return 16;
}

static uint8_t block_cp(Z80 *c, int inc, int repeat) {
    uint16_t hl = get_hl(c), bc = (uint16_t)(get_bc(c) - 1);
    uint8_t v = mem_read(hl), res = (uint8_t)(c->a - v);
    set_hl(c, (uint16_t)(hl + inc));
    set_bc(c, bc);
    uint8_t f = (uint8_t)((c->f & CF) | NF | (res & SF) | (res ? 0 : ZF) | (bc ? PF : 0));
    if (((c->a & 0xF) - (v & 0xF)) & 0x10) f |= HF;
    uint8_t n = (uint8_t)(res - ((f & HF) ? 1 : 0));
    if (n & 0x02) f |= YF;
    if (n & 0x08) f |= XF;
    c->f = f;
    if (repeat && bc && res) { c->pc -= 2; return 21; }
    return 16;
}

static uint8_t block_io(Z80 *c, int inc, int repeat, int out) {
    uint16_t hl = get_hl(c);
    if (out) {
        uint8_t v = mem_read(hl);
        c->b--;
        mem_out(get_bc(c), v);
    } else {
        mem_write(hl, mem_in(get_bc(c)));
        c->b--;
    }
    set_hl(c, (uint16_t)(hl + inc));
    c->f = (uint8_t)(sz53(c->b) | NF);
    if (repeat && c->b) { c->pc -= 2; return 21; }
    return 16;
}

/* ---- register file indirection for the main 8-bit op grid ---- */

/* Register codes 0..5 follow the object representation. Use the
 * whole object for indexing so no access runs past a field. */
_Static_assert(offsetof(Z80,c)==offsetof(Z80,b)+1 &&
               offsetof(Z80,d)==offsetof(Z80,b)+2 &&
               offsetof(Z80,e)==offsetof(Z80,b)+3 &&
               offsetof(Z80,h)==offsetof(Z80,b)+4 &&
               offsetof(Z80,l)==offsetof(Z80,b)+5,"Z80 register order");
static inline uint8_t *reg_byte(Z80 *c, unsigned idx) {
    return idx==7 ? &c->a : (unsigned char *)c+offsetof(Z80,b)+idx;
}
static __attribute__((noinline)) uint8_t reg_get(Z80 *c, unsigned idx) {
    return idx==6 ? mem_read(get_hl(c)) : *reg_byte(c,idx);
}
static __attribute__((noinline)) void reg_set(Z80 *c, unsigned idx, uint8_t v) {
    if(idx==6)mem_write(get_hl(c),v);
    else *reg_byte(c,idx)=v;
}

static __attribute__((noinline)) void alu(Z80 *c, int op, uint8_t v) {
    switch (op) {
    case 0: add8(c, v, 0); break;
    case 1: add8(c, v, (uint8_t)(c->f & CF)); break;
    case 2: sub8(c, v, 0, 0); break;
    case 3: sub8(c, v, (uint8_t)(c->f & CF), 0); break;
    case 4: c->a &= v; c->f = (uint8_t)(sz53p(c->a) | HF); break;
    case 5: c->a ^= v; c->f = sz53p(c->a); break;
    case 6: c->a |= v; c->f = sz53p(c->a); break;
    default: sub8(c, v, 0, 1); break;
    }
}

static int cond(Z80 *c, int code) {
    static const uint8_t mask[4] = {ZF, CF, PF, SF};
    return ((c->f & mask[code >> 1]) != 0) == (code & 1);
}

static __attribute__((noinline)) uint16_t rp_get(const Z80 *c, int p) {
    switch (p) {
    case 0: return get_bc(c);
    case 1: return get_de(c);
    case 2: return get_hl(c);
    default: return c->sp;
    }
}
static __attribute__((noinline)) void rp_set(Z80 *c, int p, uint16_t v) {
    switch (p) {
    case 0: set_bc(c, v); break;
    case 1: set_de(c, v); break;
    case 2: set_hl(c, v); break;
    default: c->sp = v; break;
    }
}

/* ---- CB prefix ---- */

static __attribute__((noinline)) uint8_t cb_apply(Z80 *c, uint8_t op, uint8_t v, uint8_t xy) {
    uint8_t y = (op >> 3) & 7u;
    if (op < 0x40) return cb_rot(c, y, v);
    if (op < 0x80) { cb_bit(c, y, v, xy); return v; }
    return (op < 0xC0) ? (uint8_t)(v & ~(1u << y)) : (uint8_t)(v | (1u << y));
}

static uint8_t exec_cb(Z80 *c) {
    uint8_t op = fetch(c);
    int reg = op & 7;
    uint8_t v = reg_get(c, reg);
    uint8_t r = cb_apply(c, op, v, (reg == 6) ? (uint8_t)(c->wz >> 8) : v);
    if ((op & 0xC0) != 0x40) reg_set(c, reg, r);
    return (reg == 6) ? ((op & 0xC0) == 0x40 ? 12 : 15) : 8;
}

/* ---- DD/FD CB prefix: bit ops on (index+d) ---- */

static uint8_t exec_index_cb(Z80 *c, uint16_t *ireg) {
    int8_t d = (int8_t)fetch(c);
    uint8_t op = fetch(c);
    uint16_t addr = (uint16_t)(*ireg + d);
    int reg = op & 7;
    c->wz = addr;
    uint8_t r = cb_apply(c, op, mem_read(addr), (uint8_t)(addr >> 8));
    if ((op & 0xC0) != 0x40) {
        mem_write(addr, r);
        if (reg != 6) reg_set(c, reg, r);
        return 23;
    }
    return 20;
}

/* ---- ED prefix ---- */

static uint8_t exec_ed(Z80 *c) {
    uint8_t op = fetch(c);

    if ((op & 0xC0) == 0x40) {
        int y = (op >> 3) & 7;
        int p = y >> 1;
        switch (op & 7) {
        case 0: { /* IN r,(C) */
            uint8_t v = mem_in(get_bc(c));
            c->f = (uint8_t)((c->f & CF) | sz53p(v));
            if (y != 6) reg_set(c, y, v);
            return 12;
        }
        case 1: /* OUT (C),r */
            mem_out(get_bc(c), y == 6 ? 0 : reg_get(c, y));
            return 12;
        case 2: /* SBC/ADC HL,rr */
            addsub16(c, rp_get(c, p), !(y & 1));
            return 15;
        case 3: { /* LD (nn),rr / LD rr,(nn) */
            uint16_t a = fetch16(c);
            if (y & 1) rp_set(c, p, rw(a));
            else       ww(a, rp_get(c, p));
            return 20;
        }
        case 4: /* NEG */
            neg(c);
            return 8;
        case 5: /* RETN / RETI */
            c->iff1 = c->iff2;
            c->pc = pop16(c);
            if (c->in_isr) c->in_isr--;
            return 14;
        case 6: /* IM x */
            c->im = (y & 2) ? ((y & 1) ? 2 : 1) : 0;
            return 8;
        default:
            switch (op) {
            case 0x47: c->i = c->a; return 9;
            case 0x4F: c->r = c->a; return 9;
            case 0x57:
            case 0x5F:
                c->a = (op == 0x57) ? c->i : c->r;
                c->f = (uint8_t)((c->f & CF) | sz53(c->a) | (c->iff2 ? PF : 0));
                return 9;
            case 0x67: case 0x6F: rld_rrd(c, op == 0x67); return 18;
            default: c->unimpl++; return 8;
            }
        }
    }
    if ((op & 0xE4) == 0xA0) {
        int inc = (op & 8) ? -1 : +1;
        int rep = (op & 16) != 0;
        switch (op & 3) {
        case 0: return block_ld(c, inc, rep);
        case 1: return block_cp(c, inc, rep);
        default: return block_io(c, inc, rep, op & 1);
        }
    }
    c->unimpl++;
    return 8;
}

/* ---- DD/FD prefix (index register) ---- */

static uint8_t exec(Z80 *c, uint8_t op);

static uint8_t exec_index(Z80 *c, uint16_t *ireg) {
    uint8_t *ib = (uint8_t *)ireg;
    uint8_t op = fetch(c);
    c->r = (uint8_t)((c->r & 0x80) | ((c->r + 1) & 0x7F));
    if ((op & 0xCF) == 0x09) {
        int p = (op >> 4) & 3;
        *ireg = add16(c, *ireg, p == 2 ? *ireg : rp_get(c, p));
        return 15;
    }
    if (op >= 0x40 && op < 0xC0 && op != 0x76) {
        if ((op & 7) == 6) {
            uint16_t a = (uint16_t)(*ireg + (int8_t)fetch(c));
            if (op < 0x80) reg_set(c, (op >> 3) & 7, mem_read(a));
            else           alu(c, (op >> 3) & 7, mem_read(a));
            return 19;
        }
        if ((op & 0xF8) == 0x70) {
            mem_write((uint16_t)(*ireg + (int8_t)fetch(c)), reg_get(c, op & 7));
            return 19;
        }
        if ((op & 0xC6) == 0x84) {
            alu(c, (op >> 3) & 7, ib[!(op & 1)]);
            return 8;
        }
        if (op < 0x80) {
            unsigned from = op & 7u, to = (op >> 3) & 7u;
            uint8_t v = (from == 4 || from == 5) ? ib[from == 4] : reg_get(c, from);
            if (to == 4 || to == 5) ib[to == 4] = v;
            else reg_set(c, to, v);
            return 8;
        }
    }
    switch (op) {
    case 0xDD: case 0xFD:
        /* Repeated prefixes cost one M1 each. Rewind the next prefix so
         * a page of DD bytes cannot recurse through the host stack. */
        --c->pc;
        c->r = (c->r & 128) | ((c->r - 1) & 127);
        return 4;
    case 0xCB: return exec_index_cb(c, ireg);

    case 0x21: *ireg = fetch16(c); return 14;
    case 0x22: { uint16_t a = fetch16(c); ww(a, *ireg); return 20; }
    case 0x2A: { uint16_t a = fetch16(c); *ireg = rw(a); return 20; }
    case 0x23: *ireg = (uint16_t)(*ireg + 1); return 10;
    case 0x2B: *ireg = (uint16_t)(*ireg - 1); return 10;

    case 0x24: case 0x25: case 0x26:
    case 0x2C: case 0x2D: case 0x2E: {
        uint8_t *slot = ib + !(op & 8);
        *slot = (op & 7) == 6 ? fetch(c) : ((op & 1) ? dec8(c, *slot) : inc8(c, *slot));
        return (op & 7) == 6 ? 11 : 8;
    }

    case 0x34: case 0x35: case 0x36: {
        uint16_t a = (uint16_t)(*ireg + (int8_t)fetch(c));
        mem_write(a, op == 0x36 ? fetch(c) : (op == 0x34 ? inc8(c, mem_read(a)) : dec8(c, mem_read(a))));
        return op == 0x36 ? 19 : 23;
    }

    case 0xE1: *ireg = pop16(c); return 14;
    case 0xE5: push16(c, *ireg); return 15;
    case 0xE3: { uint16_t t = rw(c->sp); ww(c->sp, *ireg); *ireg = t; return 23; }
    case 0xE9: c->pc = *ireg; return 8;
    case 0xF9: c->sp = *ireg; return 10;

    default:
        /* Ignored prefix still consumed four T states. */
        return (uint8_t)(4u + exec(c, op));
    }
}

/* ---- main opcode decode ---- */

static uint8_t exec(Z80 *c, uint8_t op) {
    /* Decode regular 8-bit grids compactly to avoid a 256-entry jump table. */
    if ((op & 0xC0) == 0x40 && op != 0x76) {
        int dst = (op >> 3) & 7, src = op & 7;
        reg_set(c, dst, reg_get(c, src));
        return (src == 6 || dst == 6) ? 7 : 4;
    }
    if ((op & 0xC0) == 0x80) {
        int src = op & 7;
        alu(c, (op >> 3) & 7, reg_get(c, src));
        return (src == 6) ? 7 : 4;
    }
    if ((op & 0xC7) == 0x06) {
        int dst = (op >> 3) & 7;
        reg_set(c, dst, fetch(c));
        return (dst == 6) ? 10 : 7;
    }
    if ((op & 0xC6) == 0x04) {
        int r = (op >> 3) & 7;
        uint8_t v = reg_get(c, r);
        reg_set(c, r, (op & 1) ? dec8(c, v) : inc8(c, v));
        return (r == 6) ? 11 : 4;
    }
    if ((op & 0xC7) == 0xC6) {
        alu(c, (op >> 3) & 7, fetch(c));
        return 7;
    }
    if ((op & 0xC0) == 0x00) {
        int p = (op >> 4) & 3;
        switch (op & 0x0F) {
        case 0x01: rp_set(c, p, fetch16(c)); return 10;
        case 0x03: rp_set(c, p, (uint16_t)(rp_get(c, p) + 1)); return 6;
        case 0x0B: rp_set(c, p, (uint16_t)(rp_get(c, p) - 1)); return 6;
        case 0x09: set_hl(c, add16(c, get_hl(c), rp_get(c, p))); return 11;
        default: break;
        }
    }
    if ((op & 0xC0) == 0xC0) {
        int y = (op >> 3) & 7;
        int p = y >> 1;
        switch (op & 7) {
        case 0: /* RET cc */
            if (cond(c, y)) { c->pc = pop16(c); return 11; }
            return 5;
        case 2: { /* JP cc */
            uint16_t a = fetch16(c);
            if (cond(c, y)) c->pc = a;
            return 10;
        }
        case 4: { /* CALL cc */
            uint16_t a = fetch16(c);
            if (cond(c, y)) { push16(c, c->pc); c->pc = a; return 17; }
            return 10;
        }
        case 7: /* RST */
            if (op == 0xEF && cse_watch) mem_boot_call(c);
            push16(c, c->pc);
            c->pc = (uint16_t)(op & 0x38);
            return 11;
        case 1:
            if (!(y & 1)) {
                uint16_t v = pop16(c);
                if (p == 3) set_af(c, v); else rp_set(c, p, v);
                return 10;
            }
            break;
        case 5:
            if (!(y & 1)) {
                push16(c, p == 3 ? get_af(c) : rp_get(c, p));
                return 11;
            }
            break;
        default: break;
        }
    }
    /* LD (rr),A / A,(rr) and LD (nn),HL/A */
    if ((op & 0xE7) == 0x02) {
        uint16_t a = (op & 0x10) ? get_de(c) : get_bc(c);
        if (op & 8) c->a = mem_read(a); else mem_write(a, c->a);
        return 7;
    }
    if ((op & 0xE7) == 0x22) {
        uint16_t a = fetch16(c);
        if (op & 0x10) { if (op & 8) c->a = mem_read(a); else mem_write(a, c->a); return 13; }
        else           { if (op & 8) set_hl(c, rw(a)); else ww(a, get_hl(c)); return 16; }
    }
    switch (op) {
    case 0x00: return 4;

    /* rotates on A */
    case 0x07: case 0x0F: case 0x17: case 0x1F:
        rot_a(c, op >> 3); return 4;

    case 0x27: daa(c); return 4;
    case 0x2F: c->a = (uint8_t)~c->a; c->f = (uint8_t)((c->f & (SF | ZF | PF | CF)) | NF | HF | (c->a & (XF | YF))); return 4;
    case 0x37: c->f = (uint8_t)((c->f & (SF | ZF | PF)) | CF | (c->a & (XF | YF))); return 4;
    case 0x3F: c->f = (uint8_t)((c->f & (SF | ZF | PF)) | ((c->f & CF) ? HF : CF) | (c->a & (XF | YF))); return 4;

    /* relative jumps */
    case 0x18: case 0x20: case 0x28: case 0x30: case 0x38: case 0x10: {
        int8_t d = (int8_t)fetch(c);
        bool take = op == 0x18 || (op == 0x10 ? --c->b != 0 : cond(c, (op >> 3) & 3));
        if (take) { c->pc = (uint16_t)(c->pc + d); return op == 0x10 ? 13 : 12; }
        return op == 0x10 ? 8 : 7;
    }

    case 0x08: { uint8_t t; t = c->a; c->a = c->a_; c->a_ = t; t = c->f; c->f = c->f_; c->f_ = t; return 4; }
    case 0xEB: { uint8_t t; t = c->d; c->d = c->h; c->h = t; t = c->e; c->e = c->l; c->l = t; return 4; }
    case 0xD9: exx(c); return 4;

    /* HALT */
    case 0x76: c->halted = 1; return 4;

    /* JP / CALL / RET */
    case 0xC3: c->pc = fetch16(c); return 10;
    case 0xE9: c->pc = get_hl(c); return 4;
    case 0xCD: { uint16_t a = fetch16(c); push16(c, c->pc); c->pc = a; return 17; }
    case 0xC9: c->pc = pop16(c); return 10;

    /* IN/OUT (n),A */
    case 0xDB: { uint8_t n = fetch(c); c->a = mem_in((uint16_t)((c->a << 8) | n)); return 11; }
    case 0xD3: {
        uint8_t n = fetch(c);
        mem_out((uint16_t)((c->a << 8) | n), c->a);
#if CSE_RAMCOPY
        if(n==6 && c->pc==0x8108 && mem_bootfree_ram_copy(c))c->pc=0x8123;
#endif
        return 11;
    }

    /* EX (SP),HL */
    case 0xE3: { uint16_t t = rw(c->sp); ww(c->sp, get_hl(c)); set_hl(c, t); return 19; }
    case 0xF9: c->sp = get_hl(c); return 6;

    /* interrupts */
    case 0xF3: c->iff1 = c->iff2 = 0; return 4;
    case 0xFB: c->iff1 = c->iff2 = 1; c->ei_pending = 1; return 4;

    /* prefixes */
    case 0xCB: case 0xED:
        c->r = (c->r & 128) | ((c->r + 1) & 127);
        return (op == 0xCB) ? exec_cb(c) : exec_ed(c);
    case 0xDD: return exec_index(c, &c->ix);
    case 0xFD: return exec_index(c, &c->iy);

    default:
        c->unimpl++;
        return 4;
    }
}

/* ---- public API ---- */

void z80_reset(Z80 *c) {
    memset(c, 0, sizeof(*c));
    c->sp = 0xFFFF;
    c->a = c->f = c->irq_bus = 0xFF;
    c->im = 1;
}

void z80_irq(Z80 *c, uint8_t bus_value) {
    c->irq_pending = 1;
    c->irq_bus = bus_value;
}

static void service_irq(Z80 *c) {
    c->iff1 = c->iff2 = 0;
    c->halted = 0;
    c->irq_count++;
    c->r = (c->r & 128) | ((c->r + 1) & 127);
    if (c->in_isr < 8) c->in_isr++;
    push16(c, c->pc);
    if (c->im == 2) {
        uint16_t vec = (uint16_t)(((uint16_t)c->i << 8) | c->irq_bus);
        c->pc = rw(vec);
        c->cycles += 19;
    } else {
        c->pc = 0x0038;
        c->cycles += 13;
    }
    c->irq_pending = 0;
}

int z80_step(Z80 *c) {
    uint32_t before = c->cycles;
    uint8_t op;
    c->ei_pending = 0;

    if (c->halted) {
        c->cycles += 4;
        if (c->irq_pending && c->iff1) {
            service_irq(c);
        }
        return (int)(c->cycles - before);
    }

#if GUESTUSB
    /* Instruction-start time. The lab native OUT (0),A path falls
     * back at the instruction boundary, before any side effects. */
    extern uint32_t jack_clock;
    jack_clock=c->cycles;
#endif
    g_dbg_cur_pc = c->pc;   /* instruction start PC, for I/O trace + HUD */
    op = fetch(c);
    c->r = (uint8_t)((c->r & 0x80) | ((c->r + 1) & 0x7F));
    c->cycles += exec(c, op);

    /* EI enables interrupts only after the following instruction. */
    if ((g_int_line || c->irq_pending) && c->iff1 && !c->ei_pending) {
        service_irq(c);
    }

    return (int)(c->cycles - before);
}

/* The native dispatcher returns the signed remaining time (negative
 * while there is work left), leaving PC on an unhandled instruction. */
#ifdef TI84EMU_CE
_Static_assert(sizeof(int) == 3 && offsetof(Z80, pc) == 0 &&
    offsetof(Z80, sp) == 2 && offsetof(Z80, a) == 4 && offsetof(Z80, f) == 5 &&
    offsetof(Z80, b) == 6 && offsetof(Z80, l) == 11 &&
    offsetof(Z80, a_) == 12 && offsetof(Z80, l_) == 19 &&
    offsetof(Z80, r) == 27, "Update gen_fast.py for this CPU layout");
#if JIT_V2
extern void jit_sample(const Z80 *c,int slice);
#else
extern void jit_sample(uint16_t pc,uint16_t sp,int slice);
#endif
extern int fast_dispatch(Z80 *c, int remaining);
extern void fast_account(Z80 *c, unsigned elapsed);
extern void fast_count(unsigned elapsed);
extern uint8_t fast_back(const uint8_t *src, uint8_t *dst, unsigned n);
extern unsigned gray_plan(Z80 *c,unsigned room);
extern uint8_t fast_copy(const uint8_t *src, uint8_t *dst, unsigned n);
extern uint16_t fast_sum(const uint8_t *src, unsigned n, uint16_t sum, uint8_t d);

/* These kernels are entered only at a C fallback boundary, with no
 * acceptable interrupt pending. Retire whole iterations within the budget.
 * Exclude stores that could overwrite the repeating opcode, even via aliases. */
#include "color.h"
#include "colorloops.h"
/* ED B0/B8 and the archive reader share the same bank and alias
 * bounds. Keep the fast path for short transfers with a full budget.
 * BC=0 denotes a 65536-byte transfer, so do not cap it at zero. */
static __attribute__((noinline)) bool repeat_copy(Z80 *c,unsigned room,bool back,bool archive){
    uint16_t from=get_hl(c),to=get_de(c),count=get_bc(c);
    if(archive && from>=0x8000u)return false;
    const uint8_t *src=slot_rd(from);
    uint8_t *dst=slot_wr(to);
    if(!src || !dst)return false;
    unsigned f=off14(from),d=off14(to);
    unsigned n;
    if(archive)n=room/56u;
    else if(count && count<=255 && count*21u<=room)n=count;
    else n=room/21u;
    if(count && n>count)n=count;
    unsigned sf=back?f+1:16384-f, sd=back?d+1:16384-d;
    if(n>sf)n=sf;
    if(n>sd)n=sd;
    if(dst==slot_wr(c->pc)){
        unsigned start=back?d+1-n:d,pos=off14(c->pc);
        if(start<pos+(archive?18u:2u) && start+n>pos)return false;
    }
    uint8_t v=back?fast_back(src+f,dst+d,n):fast_copy(src+f,dst+d,n);
    unsigned step=back?-n:n;
    set_hl(c,from+step);
    set_de(c,to+step);
    count-=n;
    if(archive){
        finish_bc(c,count);
        charge(c,8*n,56u*n-(count?0:5));
        if(!count)c->pc+=18;
    }else{
        set_bc(c,count);
        v+=c->a;
        c->f=(c->f & (SF|ZF|CF)) | ((v & 2) << 4) | (v & XF) | (count ? PF : 0);
        charge(c,2*n,21u*n-(count?0:5));
        if(!count)c->pc+=2;
    }
    return true;
}

static __attribute__((noinline)) bool run_repeat(Z80 *c, unsigned room) {
    uint16_t pc = c->pc;
    const uint8_t *code = slot_rd(pc);
    unsigned pcoff = off14(pc);
    if (!code || pcoff > 0x3FF5u) return false;
    code += pcoff;
    /* LD A,(HL) / LD (HL),A / DEC BC / LD A,C / OR B / JP NZ,self.
     * Only elide the idempotent access on ordinary, identical R/W RAM.
     * The scheduler and interrupt checks bound each group of iterations. */
    if(*code==0x7e && code[1]==0x77){
        static const uint8_t delay[]={0x0b,0x79,0xb0,0xc2};
        if(ram_dst(get_hl(c),pc) && !memcmp(code+2,delay,sizeof delay) && match_addr(code+6,pc)){
            uint16_t count=get_bc(c);
            unsigned n=room/38u;
            if(count && n>count)n=count;
            if(n>0xffffu)n=0xffffu;
            count-=n;
            finish_bc(c,count);
            charge(c,6*n,38u*n);
            if(!count)c->pc+=8;
            return true;
        }
        return false;
    }
    if(*code==0xed && (code[1]&0xf7)==0xb0)
        return repeat_copy(c,room,code[1]==0xb8,false);
    if(model==MCSE && color_loop(c,code,room)){
        color_burst=true;
        return true;
    }
    /* Two OUTIs send one RGB565 word from the guest palette. Ordinary
     * RAM or flash only. Both bytes must be contiguous for a direct load. */
    if(*code==0xed && code[1]==0xa3 && model==MCSE && c->c==17 &&
       code[2]==0xed && code[3]==0xa3){
        unsigned hl=get_hl(c),off=off14(hl);
        const uint8_t *src=slot_rd(hl);
        if(src && off<16383u){
            color_write(17,src[off]);color_write(17,src[off+1]);
            c->b-=2;set_hl(c,hl+2);c->f=sz53(c->b)|NF;
            charge(c,4,32);
            c->pc+=4;
            return true;
        }
    }
    /* IN A,(4) / BIT 7,A / JR Z back to INC HL. At this boundary
     * the first INC HL already executed. Charge only taken iterations. */
    if(code[0]==0xdb && code[1]==4 && code[2]==0xcb && code[3]==0x7f &&
       code[4]==0x28 && code[5]==0xf9 && (pc&16383) && code[-1]==0x23 &&
       model==MCSE && !(mem_irq_status()&128)){
        unsigned n=room/37u;
        set_hl(c,get_hl(c)+n);
        c->a=mem_irq_status();
        cb_bit(c,7,c->a,c->a);
        charge(c,5*n,37u*n);
        mem_count_status_reads(n);
        return true;
    }
    /* IN A,(04) / AND n / CP B / LD B,A / JR NZ,reload /
     * DEC HL / LD A,L / OR H / JR NZ,loop. The input is constant
     * until the next device tick. Leave changes and the last
     * iteration to the normal path. Never read across a bank. */
    if (*code==0xdb && (pc&16383u)<=16384u-13u &&
        code[1]==4 && code[2]==0xe6) {
        static const uint8_t body[]={0xb8,0x47,0x20,0xf5,0x2b,0x7d,0xb4,0x20,0xf3};
        unsigned left=get_hl(c);
        if (left>1 && !memcmp(code+4,body,sizeof body) &&
            (mem_irq_status()&code[3])==c->b) {
            unsigned n=room/59u;
            if (n>=left)n=left-1;
            set_hl(c,left-n);
            finish_nz(c,(uint16_t)(left-n));
            charge(c,9u*n,59u*n);
            mem_count_status_reads(n);
            return true;
        }
    }
    /* TI-OS copies one byte at a time around its LCD ready routine.
     * Match the CALL and both wait routines. The guest stack stays in
     * high RAM, away from the flag byte, ROM and transfer window. */
    if (pc<0x8000 && (*code==0xcd || *code==0x7e) && model!=MCSE &&
        !g_wrbase[pc>>14] && code[7]==16 && code[8]==0xf7) {
        extern uint8_t fast_pattern[];
        static const uint8_t input[]={0xcd,0xc3,12,0xdb,17,0x77,0x23,16,0xf7};
        static const uint8_t output[]={0x7e,0x23,0xcd,0xc3,12,0xd3,17,16,0xf7};
        static const uint8_t preinc[]={0xcd,0xc3,12,0xdb,17,0x23,0x77,16,0xf7};
        bool read=*code==0xcd,pre=read && code[5]==0x23;
        unsigned sp=off14(c->sp),hl=get_hl(c),off=off14(hl);
        if(pre)off++;
        uint16_t wz=c->iy+65;
        uint8_t *stack=g_wrbase[3], *dst=slot_wr(hl);
        const uint8_t *src=slot_rd(hl);
        if (room<310 || c->sp<0xf008 || off14(wz)>=0x3000 || off>=0x3000 ||
            !stack || !src || (read && !dst) || !fast_pattern[3] || !fast_pattern[6] ||
            memcmp(code,pre?preinc:read?input:output,9)) return false;
        bool delayed=(mem_read(wz)&8)!=0;
        unsigned n=1u+(delayed ? (room-310u)/310u : (room-310u)/160u);
        unsigned remaining=c->b ? c->b : 256u;
        if(n>remaining)n=remaining;
        if(n>0x3000u-off)n=0x3000u-off;
        /* Stop after a write to the timing flag, including bank aliases.
         * Re-evaluate its value on the next invocation. */
        unsigned flag=off14(wz);
        if(read && dst==slot_rd(wz) && flag>=off && flag<off+n)
            n=flag-off+1;
        uint16_t ret=pc+(read?3:5);
        stack[sp-1]=ret>>8;stack[sp-2]=ret;
        stack[sp-4]=c->f;
        c->wz=wz;
        if(delayed){
            stack[sp-5]=12;stack[sp-6]=0xd7;
            stack[sp-7]=2;stack[sp-8]=HF|((wz>>8)&(XF|YF));
        }
        if(read){
            lcd84_read_run(dst+off,n);
            g_port_reads[17]+=n;
            stack[sp-3]=n==1 ? c->a : dst[off+n-2];
            c->a=dst[off+n-1];
        }else{
            lcd84_write_run(src+off,n);
            stack[sp-3]=c->a=src[off+n-1];
        }
        charge(c,n*(delayed?31:16),n*(delayed?310u:160u)-(c->b==n?5u:0u));
        c->b-=n;
        if(!c->b)c->pc+=9;
        set_hl(c,hl+n);
        return true;
    }
    extern void lcd84_row(uint8_t,const uint8_t *,const uint8_t *,uint8_t);
    /* One complete GrayLib scanline costs 995 T states. Do not cross
     * a scheduler boundary, page end or code-overwriting stack write. */
    if (code[0]==6 && room>=118 && c->a>=128 && c->a<192 &&
        pcoff<=16384-33u && code[1]==0x0c && code[32]==0xdf &&
        !loop_diff(code,33,0xd1dbe6b1UL)) {
        unsigned sp=off14(c->sp), pos=pcoff;
        uint8_t *stack=slot_wr(c->sp);
        if (!stack || sp<4 || (stack==slot_wr(pc) && sp>pos && sp-4<pos+33u))return false;
        unsigned de=get_de(c),hl=get_hl(c),x=off14(de),y=off14(hl);
        const uint8_t *src=slot_rd(de),*other=slot_rd(hl);
        if (!src || !other)return false;
        unsigned done=0;
        /* Intermediate PUSH AF writes matter only when the stack aliases
         * a source, or when control returns to the dispatcher. */
        bool alias=stack==src || stack==other;
        uint8_t carry=c->f&1;
        /* Up to ten rows fit in a 10k slice. A shared RAM bank is
         * safe only if all possible reads miss the four stack bytes.
         * The native loop retains the blend and history pointers. */
        if(room>=1990 && room<=10000 && x<=16264 && y<=16264 &&
           (stack!=src || sp<=x || sp>=x+124) &&
           (stack!=other || sp<=y || sp>=y+124) && lcd84_can_stream()){
            uint8_t first=(c->c>>1)|(carry<<7),next=c->c&1;
            alias=false;
            uint8_t row=c->a;
            room=gray_plan(c,room);
            done=c->a-row;
            if(done){
                carry=c->f;
                lcd84_stream(row,src+x,other+y,first,next,done);
                x+=12*done;y+=12*done;
                if(c->a==192){c->pc+=33u;c->cycles-=5;room=0;}
            }
        }
        while(room>=118 && x<=16372 && y<=16372) {
            uint8_t mask=(c->c>>1)|(carry<<7);
            if(mask==255)break; /* INC BC would keep DJNZ running */
            carry=c->c&1;
            c->c=mask;
            ++c->a;
            if (alias || room<995){
                stack[sp-4]=stack[sp-2]=sz53p(mask)|carry;
                stack[sp-3]=stack[sp-1]=c->a;
            }
            if (room<995) {
                lcd84_begin_line(c->a-1);
                /* Finish only complete bytes after the two pushes and
                 * POP AF. Leave the final saved AF on the guest stack.
                 * For this bounded range ceil(65536/71) is exact. */
                unsigned n=((room-118u)*924u)>>16;
                c->b=12-n;
                c->f=stack[sp-2];c->sp-=2;
                if(n){
                    c->a=lcd84_mix(src+x,other+y,mask,n);
                    c->f=0;
                    c->c=dec8(c,mask+1);
                }
                c->pc+=n==12?28:16;
                charge(c,8*done+12+10*n,995u*done+118+71*n-(n==12?5:0));
                set_de(c,de+12*done+n);set_hl(c,hl+12*done+n);
                return true;
            }
            lcd84_row(c->a-1,src+x,other+y,mask);
            x+=12;y+=12;
            done++;room-=995;
            if(c->a&64) {c->pc+=33u;c->cycles-=5;break;}
        }
        if (!done)return false;
        if(!alias){
            stack[sp-4]=stack[sp-2]=sz53p(c->c)|carry;
            stack[sp-3]=stack[sp-1]=c->a;
        }
        c->f=HF|(c->a&(XF|YF))|carry;
        if(!(c->a&64))c->f|=ZF|PF;
        c->b=0;
        set_de(c,de+12*done);set_hl(c,hl+12*done);
        charge(c,8*done,995u*done);
        return true;
    }
    /* Additional RAM kernels used by Axe. Match all instruction bytes on each
     * entry. Neither loop writes guest memory. Guard against page crossings. */
    if (code[0]==0x1a && pcoff<=16384-12u && code[1]==0xae && code[11]==0xf4 &&
        !loop_diff(code,12,0xd8f29124UL)) {
        uint16_t de=get_de(c),hl=get_hl(c);
        const uint8_t *x=slot_rd(de),*y=slot_rd(hl);
        unsigned dx=off14(de), dy=off14(hl);
        if (!x || !y) return false;
        unsigned n=room/71;
        if (n>16384-dx) n=16384-dx;
        if (n>16384-dy) n=16384-dy;
        /* INC BC then DEC C leaves C unchanged. When C=FF the
         * carry also cancels the DJNZ decrement. */
        if (c->c!=255 && n>(c->b?c->b:256u)) n=c->b?c->b:256u;
        if (c->c==255 && !c->b) n=1;
        c->a=lcd84_mix(x+dx,y+dy,c->c,n);
        c->f=0;
        c->c=dec8(c,c->c+1);
        if (c->c!=255) c->b-=n;
        set_de(c,de+n);set_hl(c,hl+n);
        charge(c,10*n,n*71u-(c->b?0u:5u));
        if (!c->b) c->pc+=12u;
        return true;
    }
    /* Archive read. Only batch until HL reaches 8000h. The real
     * branches, bank change and pointer reset execute at the boundary. */
    if (code[0]==0xcb && pcoff<=16384-18u && code[1]==0x7c && code[17]==0xee &&
        !loop_diff(code,18,0xc6e88dd7UL)) {
        return repeat_copy(c,room,false,true);
    }
    uint16_t count=get_bc(c);
    if (code[0]==0xed && code[1]==0xb1) {
        unsigned from=get_hl(c),offset=off14(from),n=room/21u;
        const uint8_t *p=slot_rd(from);
        if (!p)return false;
        if (count && n>count)n=count;
        if (n>16384-offset)n=16384-offset;
        unsigned used=1;
        while(used<n && p[offset+used-1]!=c->a) used++;
        set_hl(c,from+used-1);set_bc(c,count-used+1);
        c->pc+=2;
        charge(c,2*used,21u*used-21u+block_cp(c,1,1));
        return true;
    }
    /* IN A,(0) / AND 3 / CP (HL) / RET NZ / DEC BC / LD A,C / OR B /
     * JR NZ,start. No device changes during a batch. A mismatch executes
     * the original code so the early return, stack and flags stay exact. */
    static const uint8_t poll[] = {0xDB,0,0xE6,3,0xBE,0xC0,0x0B,0x79,0xB0,0x20,0xF5};
    if (code[0] == 0xDB && !memcmp(code, poll, sizeof poll)) {
        unsigned n = room / 56u;
        if (count && n > count) n = count;
        if (!mem_link_poll(mem_read(get_hl(c)), n)) return false;
        count -= n;
        finish_bc(c, count);
        charge(c,8*n,56u*n - (count ? 0 : 5));
        if (!count) c->pc += sizeof poll;
        return true;
    }
    /* LD E,(IX+0) / INC IX / ADD HL,DE / DEC BC / LD A,C / OR B / JR NZ,start */
    static const uint8_t sum_loop[] = {0xDD,0x5E,0,0xDD,0x23,0x19,0x0B,0x79,0xB0,0x20,0xF5};
    if (code[0] == 0xDD && !memcmp(code, sum_loop, sizeof sum_loop)) {
        unsigned n = room / 66u;
        const uint8_t *src = slot_rd(c->ix);
        if (!src) return false;
        if (count && n > count) n = count;
        if (n > 255) n = 255;
        if (n > 0x4000u - off14(c->ix)) n = 0x4000u - off14(c->ix);
        src += off14(c->ix);
        set_hl(c, fast_sum(src, n, get_hl(c), c->d));
        c->ix += n;
        c->e = src[n-1];
        count -= n;
        finish_bc(c, count);
        charge(c,9*n,66u*n - (count ? 0 : 5));
        if (!count) c->pc += sizeof sum_loop;
        return true;
    }
    return false;
}
#endif

void z80_run(Z80 *c, uint32_t target) {
#if defined(TI84EMU_CE) && JIT
    /* A partial repeat often leaves only the tail of its inner loop.
     * Such samples duplicate the native kernel and crowd out real blocks.
     * Preserve short slices that were scheduled that way from the start. */
    bool batched=false;
#endif
    while ((int32_t)(target - c->cycles) > 0) {
        if (g_int_line && c->iff1 && !c->ei_pending) {
            service_irq(c);
            continue;
        }
        if (c->halted) {
            unsigned waits = (unsigned)(target - c->cycles + 3) / 4;
            charge(c, waits, waits * 4u);
            return;
        }
#ifdef TI84EMU_CE
        /* Port writes and changes to IFF end native execution. The
         * scheduler bounds it by the next external event. */
        if (g_emu_core != EMU_CORE_INTERP && !c->ei_pending) {
            int n = (int)(target - c->cycles);
            uint8_t top = c->r & 0x80;
            int left = fast_dispatch(c, -n);
            c->r = top | (c->r & 127);
            fast_account(c, (unsigned)(n + left));
            if (left >= 0) {
#if JIT
                if(g_emu_core==EMU_CORE_FAST)
#if JIT_V2
                    jit_sample(c,batched && n<84?0:n);
#else
                    jit_sample(c->pc,c->sp,batched && n<84?0:n);
#endif
#endif
                return;
            }
            if (g_int_line && c->iff1) continue; /* EI followed by RET */
            /* A repeat fits one signed 24-bit dispatch budget. Unsigned
             * subtraction recovers its cost even across counter wraps. */
            unsigned before = (unsigned)c->cycles;
            if (left<=-84 && run_repeat(c, (unsigned)-left)) {
#if JIT
                batched=true;
#endif
                fast_count((unsigned)c->cycles - before);
                continue;
            }
        }
#endif
        c->irq_pending = 0;
        z80_step(c);
    }
}
