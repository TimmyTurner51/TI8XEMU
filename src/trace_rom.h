/* Check guest layout before enabling the bank-switch fast path. */
uint8_t trace_ready;
static __attribute__((noinline)) void verify_trace_rom(void) {
    static const struct { uint8_t page; uint16_t offset, size; } ranges[] = {
        {0,56,22},
        {0,109,10},
        {0,200,42},
        {0,359,14},
        {0,384,43},
        {0,475,5},
        {0,581,5},
        {0,853,28},
        {0,901,22},
        {0,934,36},
        {0,1030,7},
        {0,1152,37},
        {0,1202,13},
        {0,3291,8},
        {0,6199,12},
        {0,10137,103},
        {0,11017,64},
        {0,12633,6},
        {0,15801,6},
        {0,16335,6},
        {6,2344,20},
        {6,2381,75},
        {6,2475,20},
        {6,2508,54},
        {6,2586,2},
        {6,2626,21},
        {6,2657,7},
        {6,3166,34},
        {6,15429,5},
        {124,827,78},
        {124,973,30},
        {124,1013,5},
        {124,1087,26},
        {124,1150,8},
        {124,3890,10},
        {124,3914,10},
        {124,3934,112},
        {124,4082,12},
        {124,4154,3},
        {124,6264,32},
        {124,8880,11},
        {124,10463,27},
        {124,10609,5},
        {124,11218,44},
        {124,11277,35},
        {124,11576,10},
        {124,11595,19},
        {125,7398,48},
    };
    uint32_t hash=2166136261UL;
    trace_ready=0;
    for (unsigned i=0; i<sizeof ranges/sizeof ranges[0]; i++) {
        const uint8_t *p=g_page_ptr[ranges[i].page];
        if (!p) return;
        p+=ranges[i].offset;
        for (unsigned n=0; n<ranges[i].size; n++) hash=(hash ^ p[n])*16777619UL;
    }
    trace_ready=(hash==0xF5F0B00BUL);
}
