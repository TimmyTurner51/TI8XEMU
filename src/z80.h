#ifndef Z80_H
#define Z80_H

#include <stdint.h>

/* Z80 flag bits. */
#define Z80_FLAG_C 0x01
#define Z80_FLAG_N 0x02
#define Z80_FLAG_P 0x04
#define Z80_FLAG_X 0x08
#define Z80_FLAG_H 0x10
#define Z80_FLAG_Y 0x20
#define Z80_FLAG_Z 0x40
#define Z80_FLAG_S 0x80

typedef struct Z80 {
    uint16_t pc;
    uint16_t sp;

    uint8_t a, f;
    uint8_t b, c;
    uint8_t d, e;
    uint8_t h, l;

    uint8_t a_, f_;
    uint8_t b_, c_;
    uint8_t d_, e_;
    uint8_t h_, l_;

    uint16_t ix, iy;
    uint16_t wz;

    uint8_t i, r;
    uint8_t iff1, iff2;
    uint8_t im;
    uint8_t halted;
    uint8_t ei_pending;

    uint8_t irq_pending;
    uint8_t irq_bus;
    uint8_t in_isr;        /* depth of nested ISR servicing (0 = foreground) */

    uint32_t cycles;
    uint32_t unimpl;
    uint32_t irq_count;
} Z80;

void z80_reset(Z80 *c);
void z80_irq(Z80 *c, uint8_t bus_value);
int z80_step(Z80 *c);
/* Batch interpreter: run until c->cycles >= target. Hot path used by the
 * emulator main loop; keeps per-instruction work in z80.c and reads the IRQ
 * line from g_int_line directly. */
void z80_run(Z80 *c, uint32_t target);

#endif
