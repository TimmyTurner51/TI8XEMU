#ifndef TI84_H
#define TI84_H

#include <stdint.h>
#include <stddef.h>

#define TI84_FLASH_PAGE_SIZE 16384u
#define TI84_FLASH_PAGES     128u
#define TI84_FLASH_SIZE      (TI84_FLASH_PAGE_SIZE * TI84_FLASH_PAGES)
/* TI-84+ Silver Edition has 8 RAM pages (128 KiB) per Wabbitemu 83psehw.c, but
 * the CE host heap cannot fit 128 KiB alongside our program. We back a
 * power-of-two subset; RAM-mapped banks select a page with reg & (PAGES-1).
 * If the OS's boot-to-display path needs pages beyond this (the derail trail
 * will show it), the upper pages must be backed by the spare VRAM buffer. */
#define TI84_RAM_PAGES       4u
#define TI84_RAM_SIZE        (TI84_FLASH_PAGE_SIZE * TI84_RAM_PAGES)

/* ROM is split into archived AppVars (pack_rom.py). Layout depends on whether
 * chunks are zx7-compressed at build time (see makefile COMPRESSED=YES/NO). */
#if TI84_ROM_COMPRESSED
/* One AppVar per 16 KiB flash page; runtime zx7 decode buffer is 16 KiB BSS. */
#define TI84_ROM_CHUNK_SIZE  TI84_FLASH_PAGE_SIZE
#define TI84_ROM_CHUNK_COUNT TI84_FLASH_PAGES
#else
/* ~65 KiB raw chunks (CE AppVar payload limit); read straight from archive flash. */
#define TI84_ROM_CHUNK_SIZE  65000u
#define TI84_ROM_CHUNK_COUNT 33u
#endif

#ifndef TI84_ROM_COMPRESSED
#define TI84_ROM_COMPRESSED 0
#endif

#define TI84_LCD_W 96
#define TI84_LCD_H 64
#define TI84_LCD_BYTES 768

#define TI84_ROM_VAR "T4R00"

#endif
