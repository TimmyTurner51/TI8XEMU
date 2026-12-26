#ifndef EMU_H
#define EMU_H
#include <stdint.h>
#include <stdbool.h>
#include "z80.h"

#ifndef EMU_RC_LOG
#define EMU_RC_LOG 0
#endif
#define EMU_DEBUG 1
#define EMU_CORE_INTERP 0u
#define EMU_CORE_FAST 1u
#define EMU_CORE_FIXED 2u

typedef struct Emu {
    Z80 cpu;
    uint32_t frame_cycles;
    bool running, rom_ok;
} Emu;

bool emu_init(Emu *emu);
void emu_shutdown(Emu *emu);
void emu_reset(Emu *emu);
void emu_rebase(void);
extern uint8_t g_sync;
void emu_on_frame(Emu *emu);
extern uint8_t g_emu_core, g_emu_debug_address, g_emu_debug_speed;
extern uint32_t g_fast_cycles;
#endif
