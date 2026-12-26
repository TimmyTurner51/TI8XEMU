#ifndef DBGLOG_H
#define DBGLOG_H

#include <stdint.h>
#include "emu.h"   /* EMU_RC_LOG */

/*
 * Deterministic LCD trace logger for core A/B comparison.
 *
 * Both execution cores (the C interpreter and the eZ80 dynarec) funnel every
 * port write through mem_out(). The stream of writes to the LCD controller
 * ports (0x10 command, 0x11 data) is driven purely by the executed instruction
 * stream, so for a functionally correct dynarec it must be byte-identical to the
 * interpreter's, regardless of cycle/timing differences. We capture that stream
 * to a RAM buffer and flush it to an AppVar (INTLG for the interpreter run,
 * DYNLG for the dynarec run). Diffing the two AppVars pinpoints the first LCD
 * write where the dynarec diverges - i.e. exactly what "data passing to the LCD"
 * goes wrong and when.
 *
 * On-disk layout (little-endian):
 *   off 0:  magic "T84L"            (4 bytes)
 *   off 4:  record count            (uint16)
 *   off 6:  mode (1=interp,2=dynarec)(uint8)
 *   off 7:  reserved 0              (uint8)
 *   off 8:  count records, each {port:uint8, val:uint8}
 */

#define DBGLOG_MODE_INTERP 1u
#define DBGLOG_MODE_DYNAREC 2u

#if !EMU_RC_LOG

/* Logging compiled out (speed build): every entry point is a zero-cost no-op so
 * callers need no #if guards and the ~11.5 KiB of capture buffers in dbglog.c
 * (and its file-I/O save path) are never linked in. See EMU_RC_LOG in emu.h. */
#define dbglog_reset()              ((void)0)
#define dbglog_set_enabled(on)      ((void)(on))
#define dbglog_enabled()            (0)
#define dbglog_lcd(port, val, pc, page) \
    ((void)(port), (void)(val), (void)(pc), (void)(page))
#define dbglog_service()            ((void)0)
#define dbglog_count()              ((uint16_t)0)
#define dbglog_save(varname, mode)  ((void)(varname), (void)(mode), -1)

#else

/* Drop the captured trace and arm a fresh capture. */
void dbglog_reset(void);

/* Enable/disable capture (the toggle in the startup menu). */
void dbglog_set_enabled(int on);
int  dbglog_enabled(void);

/* Record one LCD port write. Called from mem_out for ports 0x10/0x11. Cheap and
 * a no-op when capture is disabled or the buffer is full. */
void dbglog_lcd(uint8_t port, uint8_t val, uint16_t pc, uint8_t page);

/* Take any deferred RAM snapshot. Call from the emu loop (plain ADL context),
 * never from inside an I/O handler / native trampoline. */
void dbglog_service(void);

/* Number of records captured so far (for the menu/HUD). */
uint16_t dbglog_count(void);

/* Flush the captured trace to an archived AppVar named varname (e.g. "INTLG").
 * Deletes any stale copy first, then writes and archives a fresh one. Returns
 * the number of LCD records actually written (0..count) - compare to
 * dbglog_count() to detect a short write - or -1 if the var couldn't be opened.
 * Archiving may garbage-collect, so callers must re-resolve any held ROM
 * pointers afterward (see mem_resolve_chunks). */
int dbglog_save(const char *varname, uint8_t mode);

#endif /* EMU_RC_LOG */

#endif /* DBGLOG_H */
