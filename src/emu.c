#include "emu.h"
#if GUESTUSB
#include "seusb.h"
#endif
#include "mem.h"
#include "lcd84.h"
#include "color.h"
#include "dbglog.h"
#include <string.h>

#include <time.h>
extern uint8_t g_portreg[];
/* CE clock() ticks at 32768 Hz. The deterministic mode instead derives
 * quartz ticks from guest work in units of 1/750 tick per 10k slice. */
uint8_t g_sync=1;
static clock_t last_clock, deadline;
static unsigned fraction, timer_phase;
void emu_rebase(void) {
    deadline=last_clock=clock();
    fraction=0;
}
/* Fixed native handlers currently lead the mixed-workload replay.
 * Keep the runtime linker selectable from both CPU menus. */
uint8_t g_emu_core = EMU_CORE_FIXED;
uint8_t g_emu_debug_address;
uint8_t g_emu_debug_speed = 1;
uint32_t g_fast_cycles;
bool color_burst;

bool emu_init(Emu *emu) {
    memset(emu, 0, sizeof(*emu));
    emu->rom_ok = mem_init();
    if (emu->rom_ok) emu_reset(emu);
    return emu->rom_ok;
}

void emu_shutdown(Emu *emu) {
    emu->running = false;
    mem_shutdown();
}

void emu_reset(Emu *emu) {
    mem_reset();
    lcd84_reset();
    if(model==MCSE)color_reset();
    z80_reset(&emu->cpu);
    color_burst=false;
    timer_phase=0;
    emu_rebase();
    g_fast_cycles = emu->frame_cycles = 0;
    emu->running = emu->rom_ok;
}

/* Sample port changes once per slice. At most one interrupt can be
 * latched. Drop backlog when the host was paused or missed a deadline. */
static void tick(bool batch) {
    /* Sample the speed port after execution as before. A long slice
     * takes the low-speed time increment even at the fast clock. */
    bool high=!batch && (g_portreg[0x20]&3)!=0;
    unsigned period=64u+80u*((g_portreg[4]>>1)&3);
    unsigned step=high?21:54;
    fraction+=high?634:460;
    if (fraction>=750) {fraction-=750;step++;}
    if (g_sync) {
        clock_t now=clock();
        deadline+=step;
        if ((int32_t)(now-deadline)>64) deadline=now;
        while ((int32_t)(now-deadline)<0) now=clock();
        unsigned delta=now-last_clock;
        last_clock=now;
        timer_phase+=delta>period*2?period:delta;
    } else {
        timer_phase+=step;
    }
    if (timer_phase>=period) {
        timer_phase-=period;
        if (timer_phase>=period) timer_phase=0;
        mem_timer_tick();
    }
}

void emu_on_frame(Emu *emu) {
    if (!emu->running) return;
    mem_on_frame();
    Z80 *c=&emu->cpu;
    /* A masked-interrupt LCD burst at 15 MHz can retire 25k T-states
     * in the same emulated time as 10k at 6 MHz. This stays within
     * the minimum timer period and the signed native cycle budget.
     * Return to short slices as soon as the LCD kernels go idle. */
    bool high=(g_portreg[0x20]&3)!=0;
    bool batch=color_burst && !c->iff1 && high;
    color_burst=false;
#if GUESTUSB
    se_tick(batch?25:10);
#endif
    emu->frame_cycles+=batch?25000u:10000u;
    uint32_t before=c->cycles;
    dbglog_service();
    c->irq_bus=0xff;
    z80_run(c,emu->frame_cycles);
    mem_tick_cycles(c->cycles-before);
    tick(batch);
}
