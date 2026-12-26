#pragma once
#include <stdint.h>
#include <stdbool.h>
extern bool color_burst;
bool color_run(uint16_t val,unsigned n);
bool color_begin_bits(uint16_t zero_rgb,uint16_t one_rgb);
uint8_t color_put_bits(uint8_t bits,uint8_t n);
bool color_bits2(uint8_t bits,unsigned n,uint16_t zero_rgb,uint16_t one_rgb);
static inline bool color_bits(uint8_t bits,uint8_t base){
    return color_bits2(bits,8,base*257u,(uint8_t)(base+1)*257u);
}
bool color_restore(const uint8_t *src,unsigned n,uint16_t *word);
bool color_modify(uint8_t *dest,unsigned n,uint16_t *word);
void color_reset(void);
void color_panel(void);
void color_suspend(void);
void color_write(uint8_t port,uint8_t value);
uint8_t color_read(uint8_t port);
