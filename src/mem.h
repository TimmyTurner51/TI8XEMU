#ifndef MEM_H
#define MEM_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "emu.h"

typedef enum {
    MEM_OK = 0,
    MEM_ERR_MALLOC,
    MEM_ERR_OPEN,
    MEM_ERR_READ,
} MemInitError;

extern MemInitError g_mem_last_error;

enum { M84SE,M82,M83P,M83SE,M84P,MCSE,NMODEL };
extern uint8_t model;
extern const char *const model_name[NMODEL];
enum { ROM_EMPTY, ROM_BAD, ROM_READY };
enum { ROM_RAW=6, ROM_SLOTS=7, ROM_NONE=255 };
typedef struct {
    uint8_t state,parts,model;
    unsigned kib;
    char version[9];
} RomInfo;
extern RomInfo roms[ROM_SLOTS];
extern uint8_t rom_current;
extern const char rom_prefix[];
void rom_discover(void);

bool mem_init(void);
void mem_shutdown(void);
bool mem_commit(void);
bool mem_rejected_app(void);
void mem_app_reply(const uint8_t *data,unsigned n);
bool mem_bootfree_ram_copy(const Z80 *c);
void mem_boot_call(Z80 *c);
/* Power-on reset of volatile machine state (RAM, banks, I/O) without re-opening
 * the ROM AppVars. Used for a clean A/B core-comparison boot from the menu. */
void mem_reset(void);
/* Re-acquire ROM AppVar flash pointers after an archive GC (RAM left intact).
 * Returns false if a chunk could not be reopened. */
bool mem_resolve_chunks(void);

/* Compressed ROM: hold defers zx7 decode while the host menu is visible. */
void mem_rom_exec_hold(bool hold);
void mem_refresh_map(void);

#if TI84_ROM_COMPRESSED
void mem_invalidate_rom_dec(void);
#endif

/* Per-16KiB-slot direct base pointers (defined in mem.c, recomputed only when a
 * bank register or the memory-map mode changes). The TI-84 has no memory-mapped
 * I/O, so the interpreter and native core share indexed loads and stores.
 * A NULL read base means a flash page that straddles an AppVar
 * chunk boundary or has a CSE session overlay. A NULL write base routes
 * flash commands to the bus, never to writable CE archive storage. */
extern const uint8_t *g_rdbase[4];
extern uint8_t       *g_wrbase[4];
uint8_t mem_read_slow(uint16_t addr);
void mem_flash_write(uint16_t addr,uint8_t value);

#ifdef TI84EMU_CE
/* Implemented in tools/native.py. Unmapped slots use the C bus. */
uint8_t mem_read(uint16_t addr);
void mem_write(uint16_t addr, uint8_t val);
#else
static inline uint8_t mem_read(uint16_t addr) {
    const uint8_t *b = g_rdbase[addr >> 14];
    return b ? b[addr & 0x3FFFu] : mem_read_slow(addr);
}

static inline void mem_write(uint16_t addr, uint8_t val) {
    uint8_t *b = g_wrbase[addr >> 14];
    if (b) {
        b[addr & 0x3FFFu] = val;
    } else mem_flash_write(addr,val);
}

#endif
uint8_t mem_in(uint16_t port);
bool mem_link_poll(uint8_t expected, unsigned reads);
void mem_out(uint16_t port, uint8_t val);

/* Generation counter incremented on every memory-map change (bank/mode switch).
 * The recompiler flushes its block cache when this changes. */
uint32_t mem_map_gen(void);

void mem_port_hot(uint8_t *port_out, uint32_t *count_out);
void mem_bank_state(uint8_t *a, uint8_t *b, uint8_t *c, uint8_t *mode);
void mem_p6_info(uint16_t *first_pc, uint8_t *first_val,
                 uint16_t *last_pc, uint8_t *last_val, uint32_t *count);
void mem_p6_ctx(uint16_t *de, uint16_t *sp, uint8_t *at_de);
void mem_p6_ring(uint16_t pc_out[6], uint8_t val_out[6]);
void mem_unhandled(uint16_t *in_pc, uint8_t *in_port, uint32_t *in_n,
                   uint16_t *out_pc, uint8_t *out_port, uint8_t *out_val,
                   uint32_t *out_n);

/* Host -> emulated keypad. matrix[group] holds the pressed-key bitmask for
 * TI-84 key groups 0..6 (bit set = pressed). mem_set_on drives the ON key. */
void mem_set_keys(const uint8_t matrix[8]);
void mem_set_on(bool pressed);
extern uint8_t g_int_status, g_int_mask, g_on_pressed;
static inline uint8_t mem_irq_status(void) {
    return g_int_status | (g_on_pressed ? 0 : 8);
}
void mem_count_status_reads(unsigned n);

/* Set by the run loop to the current instruction PC/regs so port traces can
 * blame the right code. */
extern uint16_t g_dbg_cur_pc;
/* Flash page mapped at a logical address (0xFF = RAM), for trace disassembly. */
uint8_t mem_page_for_addr(uint16_t addr);
extern uint16_t g_dbg_de, g_dbg_hl, g_dbg_sp;

/* Raise the periodic hardware timer interrupt source(s) (port 04 read bits). */
void mem_timer_tick(void);
/* Advance the crystal timers (ports 0x30-0x38) by elapsed guest cycles. */
void mem_tick_cycles(uint32_t cycles);
/* True when an enabled (port 03 mask) interrupt source is pending. */
bool mem_int_active(void);
/* Cached interrupt line (1 when an enabled source is pending), maintained by
 * mem.c on every state change. The CPU loop reads this directly each instruction
 * instead of calling mem_int_active(), so the IRQ test costs a single load. */
extern uint8_t g_int_line;

void mem_on_frame(void);

#endif
