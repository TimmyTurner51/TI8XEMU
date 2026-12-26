#ifndef LCD84_H
#define LCD84_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

extern uint8_t lcd_prev[768],lcd_older[768];
extern bool lcd_gray;
void lcd84_persistence(bool active);
void lcd84_reset(void);
void lcd84_cmd(uint8_t cmd);
void lcd84_data(uint8_t data);
bool lcd84_can_stream(void);
void lcd84_stream(uint8_t row,const uint8_t *x,const uint8_t *y,uint8_t mask,uint8_t carry,unsigned n);
void lcd84_begin_line(uint8_t row);
uint8_t lcd84_mix(const uint8_t *,const uint8_t *,unsigned,unsigned);
/* Read the data port (port 0x11). Returns the dummy-read latch and advances the
 * cursor, exactly like the T6A04; required for the OS's read-modify-write draws. */
uint8_t lcd84_data_read(void);
void lcd84_read_run(uint8_t *dst, unsigned n);
void lcd84_write_run(const uint8_t *src, unsigned n);
uint8_t lcd84_pixel(unsigned x, unsigned y);
uint8_t lcd84_status(void);
uint8_t lcd84_z(void);
/* Diagnostics: word length (1=8bit/0=6bit), cursor mode, scroll z, x row, y col. */
void lcd84_modes(uint8_t *word8, uint8_t *cursor, uint8_t *z, uint8_t *x, uint8_t *y);
const uint8_t *lcd84_framebuffer(void);
bool lcd84_word8(void);
bool lcd84_on(void);
uint8_t lcd84_last_cmd(void);
uint32_t lcd84_data_writes(void);
bool lcd84_dirty(void);
void lcd84_clear_dirty(void);
/* Copy the 64 per-row dirty flags into out[] and clear them (and the global
 * dirty flag). The blit repaints only rows whose flag is set. */
void lcd84_take_dirty_rows(uint8_t out[64]);

#endif
