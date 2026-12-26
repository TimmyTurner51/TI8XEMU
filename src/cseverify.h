#ifndef TI8X_VERIFY_H
#define TI8X_VERIFY_H
#include <stdint.h>
#include <stdbool.h>

/* CSE OS 4.2, DUSB application verification. No private material. */
enum { VERIFY_IDLE, VERIFY_HEADER, VERIFY_KEY, VERIFY_SIGNATURE, VERIFY_MATCH,
       VERIFY_MISMATCH, VERIFY_MALFORMED };
extern uint8_t cse_status;
bool cse_header(const uint8_t *ram,const uint8_t *first,const uint8_t *last);
void cse_setup_key(void);
void cse_validate(uint8_t *ram,unsigned src);
void cse_transform(uint8_t *ram);
#endif
