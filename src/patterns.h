/* Runtime compatibility fingerprints. Each mismatch retains normal dispatch. */
uint8_t decimal_pattern[3];
/* Find packed BCD chains in the immutable low ROM bank, independent
 * of ROM version and workspace location. The PC stored here has
 * already consumed LD DE's opcode. Zero is never a valid entry. */
uint16_t decimal_pc[3];
extern void find_decimal(void);
uint8_t fast_pattern[7];
static void check_patterns(void) {
    find_decimal();
    static const struct {
        uint8_t page, len;
        uint16_t off;
        uint32_t hash;
        uint8_t *dst;
    } tab[] = {
        {0,12,0x1837,0x72588b6dUL,fast_pattern+0},
        {124,18,0x2bd2,0x9b1080f3UL,fast_pattern+1},
        {124,26,0x2be4,0x3400a442UL,fast_pattern+2},
        {0,22,0x0cc3,0x057be4ccUL,fast_pattern+3},
        {0,11,0x0cdb,0xb2f6f1e8UL,fast_pattern+4},
        {124,11,0x28fa,0x47881d7eUL,fast_pattern+5},
        {0,5,0x0ce6,0x98e572d4UL,fast_pattern+6},
        {0,24,0x1beb,0xf5db457dUL,decimal_pattern+0},
        {0,24,0x1c1f,0x701b022dUL,decimal_pattern+1},
        {0,22,0x1a8e,0x40334d60UL,decimal_pattern+2},
    };
    for (unsigned i = 0; i < sizeof tab / sizeof tab[0]; i++) {
        const uint8_t *p = g_page_ptr[tab[i].page];
        uint32_t h = 2166136261UL;
        if (p) {
            p += tab[i].off;
            for (unsigned j = 0; j < tab[i].len; j++) h = (h ^ p[j]) * 16777619UL;
        }
        *tab[i].dst = p && h == tab[i].hash;
    }
}
