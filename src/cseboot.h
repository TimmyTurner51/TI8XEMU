#ifndef TI8X_CSEBOOT_H
#define TI8X_CSEBOOT_H
#include <stdint.h>
#include <stdbool.h>

/* Read-only BootFree compatibility services. A well-formed header is
 * metadata only. Only the guest may authorize an installation. */
enum { CSE_NO_HEADER, CSE_BAD_HEADER, CSE_KEY_OTHER, CSE_KEY_CSE };
typedef struct {
    char name[9];
    uint16_t key;
    uint8_t pages;
} CseHeader;
typedef struct {
    CseHeader app;
    uint8_t missing, header, requested, receiving, clean;
    uint16_t error;
    char expected[9];
} CseBoot;
extern CseBoot cse_boot;
/* The native dispatch path tests these single-byte gates. */
extern uint8_t cse_watch,cse_window;
typedef struct {
    uint16_t input;
    uint8_t calls,header,finalized,enabled;
} CseAudit;
extern CseAudit cse_audit;
void cse_enter(uint8_t id,uint8_t *ram,unsigned src,unsigned n);
void cse_switch(uint8_t page);
void cse_abort(void);
uint8_t cse_check_header_key(const uint8_t *p, unsigned n, unsigned pages, CseHeader *out);
void cse_boot_mount(const uint8_t *const *banks);
void cse_request(const uint8_t *data,unsigned n,bool empty);
void cse_response(const uint8_t *data,unsigned n,const uint8_t *first,unsigned pages);
void cse_new_page(const uint8_t *original);
void cse_note_program(unsigned offset,uint8_t value);
bool cse_unused(const uint8_t *ids, const uint8_t *a, const uint8_t *b);
#endif
