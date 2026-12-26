/* Legacy TI link. Two open-collector lines, active-low outputs.
 * Caller owns bank switching, link assist, interrupts and transport.
 * A board can expose both this connector and an independent USB device. */
#ifndef TIPRING_H
#define TIPRING_H
#include <stdint.h>
typedef enum {
    TI82_EARLY,TI82_LATE,TI83,TI83_PLUS,TI83_PLUS_SE,TI84_PLUS,TI84_PLUS_SE,TI85,TI86
} TipBoard;
typedef struct {uint8_t latch,peer;} TipRing;
static inline uint8_t tip_port(TipBoard b){return b==TI85||b==TI86?7:0;}
static inline int has_usb(TipBoard b){return b==TI84_PLUS||b==TI84_PLUS_SE;}
static inline int gpio(TipBoard b){return b==TI82_EARLY||b==TI85||b==TI86;}
static inline uint8_t tip_drive(TipBoard b,uint8_t latch){
    if(!gpio(b))return latch&3;
    uint8_t outputs=latch>>4;
    uint8_t drivers=(outputs>>2)&(latch>>2);
    return (drivers|(outputs&~latch))&3;
}
static inline uint8_t tip_lines(TipBoard b,TipRing l){
    return 3&~(tip_drive(b,l.latch)|l.peer);
}
static inline uint8_t tip_read(TipBoard b,TipRing l){
    uint8_t lines=tip_lines(b,l);
    if(gpio(b)){
        uint8_t outputs=0xf0|(l.latch>>4);
        return (l.latch&outputs)|(lines&~outputs);
    }
    if(b==TI82_LATE)return 0xc0|(lines<<2)|lines;
    /* Classic TI-83 has a separate ROM bank bit on the same port.
     * Use the line pair at bits 2:3. The low bits mirror local release. */
    if(b==TI83)return (l.latch&16)|(lines<<2)|(~l.latch&3);
    return lines|((l.latch&3)<<4);
}
#endif
