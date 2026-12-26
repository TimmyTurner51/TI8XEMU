#ifndef SEUSB_H
#define SEUSB_H
#include <stdint.h>
static inline int se_port(uint8_t p){
    return (p>=0x4c && p<=0x5b) || (p>=0x80 && p<=0xaf);
}
extern uint8_t se_irq;
extern uint16_t se_rx_cmd,se_tx_cmd,se_tx_err;
void mem_usb_irq(void);
void se_reset(void);
void se_tick(uint8_t kcycles);
void se_tx_done(uint8_t ep);
uint8_t se_read(uint8_t p);
void se_write(uint8_t p,uint8_t v);
#endif
