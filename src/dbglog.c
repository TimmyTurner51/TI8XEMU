#include "dbglog.h"
#include "emu.h"
#include "mem.h"

#if EMU_RC_LOG

#include <fileioc.h>
#include <string.h>

/* Logical RAM window captured for cross-core diffing. To make the two runs
 * comparable the snapshot is taken at a FIXED guest milestone - the moment the
 * Nth LCD write happens - not at the (run-dependent) menu-open time. Both cores
 * execute identical code up to the first divergence, so at a small N they share
 * the same bank mapping and the diff reflects the defect, not capture skew. The
 * captured bank registers are stored alongside so alignment can be verified. */
#define DBGLOG_RAM_START 0x8000u
#define DBGLOG_RAM_LEN   0x1000u   /* 4 KiB of slot-2 OS system RAM (covers $84xx) */
#define DBGLOG_RAM_AT    24u       /* capture just after the early init divergence */

/* Max LCD writes captured per run. Each record is 5 bytes: port, val, the 16-bit
 * guest PC (little-endian) of the instruction that issued the write, and the
 * flash page mapped at that PC (0xFF = RAM). PC+page let the diff tool point at
 * the exact ROM bytes where the cores diverge (a bankable-slot PC is ambiguous
 * without the page). Kept modest so the staging buffer + archived var stay within
 * free RAM; the divergence shows up well inside the first couple thousand writes. */
/* Sized conservatively: a too-large static footprint (this buffer + the RAM
 * snapshot below) starves the heap that page0_cache malloc()s and freezes the
 * program at init. The first divergence appears within the first ~20 writes, so
 * a small cap is plenty. */
#define DBGLOG_CAP   1500u
#define DBGLOG_RECSZ 5u

static uint8_t  g_buf[DBGLOG_CAP * DBGLOG_RECSZ];
static uint16_t g_count;
static uint8_t  g_enabled;

/* Aligned RAM snapshot, taken when g_count first reaches DBGLOG_RAM_AT. The
 * capture is *deferred* out of dbglog_lcd (which runs inside mem_out, i.e. inside
 * the dynarec's native OUT trampoline) to dbglog_service(), called from the emu
 * loop in a plain ADL context - capturing 4 KiB via mem_read from inside the I/O
 * handler is both heavy and risky there. */
static uint8_t  g_ram_snap[DBGLOG_RAM_LEN];
static uint8_t  g_ram_taken;
static uint8_t  g_ram_pending;
static uint8_t  g_ram_banks[4];   /* port06(A), port07(B), port05(C), port04 mode */

void dbglog_reset(void) {
    g_count = 0;
    g_ram_taken = 0;
    g_ram_pending = 0;
}

static void capture_ram_snapshot(void) {
    uint16_t i;
    g_ram_taken = 1;
    g_ram_pending = 0;
    mem_bank_state(&g_ram_banks[0], &g_ram_banks[1], &g_ram_banks[2],
                   &g_ram_banks[3]);
    for (i = 0; i < DBGLOG_RAM_LEN; i++) {
        g_ram_snap[i] = mem_read((uint16_t)(DBGLOG_RAM_START + i));
    }
}

/* Called from the emu loop (safe ADL context): take the deferred snapshot. */
void dbglog_service(void) {
    if (g_ram_pending && !g_ram_taken) {
        capture_ram_snapshot();
    }
}

void dbglog_set_enabled(int on) {
    g_enabled = on ? 1u : 0u;
}

int dbglog_enabled(void) {
    return g_enabled;
}

void dbglog_lcd(uint8_t port, uint8_t val, uint16_t pc, uint8_t page) {
    unsigned o;
    if (!g_enabled || g_count >= DBGLOG_CAP) {
        return;
    }
    o = (unsigned)g_count * DBGLOG_RECSZ;
    g_buf[o]      = port;
    g_buf[o + 1u] = val;
    g_buf[o + 2u] = (uint8_t)(pc & 0xFFu);
    g_buf[o + 3u] = (uint8_t)((pc >> 8) & 0xFFu);
    g_buf[o + 4u] = page;
    g_count++;
    if (!g_ram_taken && g_count >= DBGLOG_RAM_AT) {
        g_ram_pending = 1;   /* deferred; taken by dbglog_service() */
    }
}

uint16_t dbglog_count(void) {
    return g_count;
}

int dbglog_save(const char *varname, uint8_t mode) {
    uint8_t handle;
    uint8_t hdr[8];
    unsigned wrote = 0;

    /* Drop any stale copy (RAM or archive) so each run overwrites cleanly. */
    ti_Delete(varname);

    handle = ti_Open(varname, "w");
    if (!handle) {
        return -1;
    }

    hdr[0] = 'T'; hdr[1] = '8'; hdr[2] = '4'; hdr[3] = 'L';
    hdr[4] = (uint8_t)(g_count & 0xFFu);
    hdr[5] = (uint8_t)((g_count >> 8) & 0xFFu);
    hdr[6] = mode;
    hdr[7] = DBGLOG_RECSZ;   /* bytes per record so the diff tool self-describes */

    ti_Write(hdr, 1, sizeof(hdr), handle);
    if (g_count) {
        /* ti_Write returns the element count actually written; under tight RAM
         * it can be short, which is the real reason a "saved" var ended up
         * empty/absent before. The caller compares this to dbglog_count(). */
        wrote = ti_Write(g_buf, DBGLOG_RECSZ, g_count, handle);
    }

    /* Append the aligned RAM snapshot: marker "RAMD2", start(2 LE), len(2 LE),
     * banks(4: port06/07/05/04mode), then the bytes captured at the fixed
     * milestone. If the milestone was never reached this run, fall back to a live
     * capture so the section is still present. */
    if (!g_ram_taken) {
        capture_ram_snapshot();
    }
    {
        static const uint8_t mark[5] = { 'R', 'A', 'M', 'D', '2' };
        uint8_t rh[4];
        ti_Write(mark, 1, 5, handle);
        rh[0] = (uint8_t)(DBGLOG_RAM_START & 0xFFu);
        rh[1] = (uint8_t)((DBGLOG_RAM_START >> 8) & 0xFFu);
        rh[2] = (uint8_t)(DBGLOG_RAM_LEN & 0xFFu);
        rh[3] = (uint8_t)((DBGLOG_RAM_LEN >> 8) & 0xFFu);
        ti_Write(rh, 1, 4, handle);
        ti_Write(g_ram_banks, 1, 4, handle);
        ti_Write(g_ram_snap, 1, DBGLOG_RAM_LEN, handle);
    }

    /* Move it to flash: archive has plenty of room (unlike RAM), so the var
     * reliably persists and shows up in the variable list. May trigger an
     * archive garbage-collect, so the caller re-resolves the ROM pointers. */
    ti_SetArchiveStatus(true, handle);
    ti_Close(handle);
    return (int)wrote;
}

#endif /* EMU_RC_LOG */
