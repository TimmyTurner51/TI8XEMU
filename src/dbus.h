/* One byte on a classic, unassisted TI link. The caller schedules samples,
 * propagates pull-low masks to its peer, and owns the timeout clock. */
#ifndef TI_DBUS_H
#define TI_DBUS_H
#include <stdint.h>
typedef struct {
    uint8_t data, bit, pull;
    enum { DB_IDLE, DB_START, DB_ACK, DB_RELEASE, DB_WAIT, DB_REPLY,
           DB_COMPLETE, DB_ERROR } state;
} DBus;
static inline void db_send(DBus *d,uint8_t v){*d=(DBus){v,0,0,DB_START};}
static inline void db_receive(DBus *d){*d=(DBus){0,0,0,DB_WAIT};}
static inline void db_abort(DBus *d){d->pull=0;d->state=DB_ERROR;}
static inline void db_step(DBus *d,uint8_t lines){
    lines&=3;
    switch(d->state){
    case DB_START:
        if(lines==3){d->pull=1u<<((d->data>>d->bit)&1);d->state=DB_ACK;}
        break;
    case DB_ACK:
        if(!lines){d->pull=0;d->state=DB_RELEASE;}
        break;
    case DB_RELEASE:
        if(lines==3)d->state=(++d->bit==8)?DB_COMPLETE:DB_START;
        break;
    case DB_WAIT:
        if(lines==1||lines==2){
            if(lines==1)d->data|=1u<<d->bit;
            d->pull=lines;d->state=DB_REPLY;
        }else if(!lines)db_abort(d);
        break;
    case DB_REPLY:
        if(lines==(3^d->pull)){
            d->pull=0;d->state=(++d->bit==8)?DB_COMPLETE:DB_WAIT;
        }
        break;
    default:break;
    }
}
#endif
