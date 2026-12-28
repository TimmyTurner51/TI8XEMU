#ifndef TI8XEMU_JIT_LAYOUT_H
#define TI8XEMU_JIT_LAYOUT_H

/* Shared with the host-side CEmu guard tracer. The longest RAM
 * translation covers 13 source bytes and a three-byte branch.
 * Each group of up to three bytes takes 12 bytes of eZ80 code.
 * The one- and two-byte special cases use at most 20 bytes total. */
enum {
    JIT_SLOTS = 12,
    JIT_RAM_SPAN = 13,
    JIT_CHECK_BYTES = 12 * ((JIT_RAM_SPAN + 3 + 2) / 3),
    /* PUSH/POP HL and JP on success. Leave two bytes of padding. */
    JIT_MISS = JIT_CHECK_BYTES + 8,
    JIT_PARENT_BYTES = JIT_MISS + 28, /* 27-byte invalidation path */
    JIT_CHILD_BYTES = JIT_MISS + 4    /* JP jit_next */
};

#endif
