/* Intercept at fixed dispatch boundaries. The second invocation of CEmu's
 * instruction switch runs one short-mode instruction, including prefixes.
 * The portable checker never commits writes or runs a peripheral. */
typedef struct {
    uint64_t regions,ins,ticks,cost,branch,read,write,fetch,xy,wz,checks,exits,codeflash;
    uint64_t stops[REASONS];
    unsigned longest;
} Totals;
static Totals t;
static uint64_t host_cycles[65536],previous_stamp;
static unsigned previous_pc;
static void charge_host(void){
    uint64_t now=cpu.baseCycles+cpu.cycles;
    if(previous_stamp && previous_pc>=0xd10000 && previous_pc<0xd40000)
        host_cycles[(previous_pc-0xd10000)/4]+=now-previous_stamp;
    previous_stamp=now;
}
static int debug;
static uint64_t port_hits[2][256];
static void trace_frame(void){
    static unsigned trail[16],i;
    const unsigned pc=cpu.registers.PC;
    if(!debug || !active || pc<AT_fast_dispatch || pc>=AT_fast_dispatch+0x7000)return;
    if(pc==AT_fast_dispatch)i=0;
    if((pc==ATnext_op || pc==ATlinear_next) && cpu.registers.IY<0x800000){
        fprintf(stderr,"Overrun guest=%04X budget=+%u path:",cpu.registers.BC&65535,cpu.registers.IY);
        for(unsigned j=i>16?i-16:0;j<i;j++)fprintf(stderr," %06X",trail[j%16]);
        fprintf(stderr,"\n");
        if(!--debug)return;
    }
    trail[i++%16]=pc;
}
static int bulk;
static unsigned counts[REASONS][65536],example[REASONS][65536];
static int setting(const char *key){return getenv(key)?atoi(getenv(key)):0;}
void begin_scope(void){
    enabled=!setting("LAB_CONTROL_ONLY");
    bulk=setting("LAB_BULK");
    strict=setting("LAB_STRICT");
    mapped=setting("LAB_MAPPED");
    entry_cost=setting("LAB_ENTRY_COST");
    each_cost=setting("LAB_EACH_COST");
    if(sched_get_clock_rate(CLOCK_CPU)!=48000000)abort();
    memset(&t,0,sizeof t);
    memset(counts,0,sizeof counts);
    memset(host_cycles,0,sizeof host_cycles);
    previous_stamp=0;
    debug=setting("LAB_DEBUG");
    memset(port_hits,0,sizeof port_hits);
    active=1;
}
void end_scope(const char *name){
    charge_host();
    active=0;
    char path[96];
    snprintf(path,sizeof path,"%s.host",name);
    FILE *host=fopen(path,"w");
    for(unsigned i=0;i<49152;i++)if(host_cycles[i])
        fprintf(host,"%06X,%"PRIu64"\n",0xd10000+i*4,host_cycles[i]);
    fclose(host);
    FILE *f=fopen("ports.csv","a");
    for(unsigned dir=0;dir<2;dir++)for(unsigned p=0;p<256;p++)
        if(port_hits[dir][p])
            fprintf(f,"%s,%s,%02X,%"PRIu64"\n",name,dir?"out":"in",p,port_hits[dir][p]);
    fclose(f);
    f=fopen("native.csv","a");
    fprintf(f,"%s,%"PRIu64",%"PRIu64",%"PRIu64",%"PRIu64",%"PRIu64",%"PRIu64",%"PRIu64
              ",%"PRIu64",%"PRIu64",%"PRIu64",%"PRIu64",%"PRIu64",%"PRIu64",%u",
              name,t.regions,t.ins,t.ticks,t.cost,t.branch,t.read,t.write,t.fetch,
              t.xy,t.wz,t.checks,t.exits,t.codeflash,t.longest);
    for(unsigned j=0;j<REASONS;j++)fprintf(f,",%"PRIu64,t.stops[j]);
    fprintf(f,"\n");fclose(f);
    f=fopen("events.csv","a");
    for(unsigned j=0;j<REASONS;j++)for(unsigned i=0;i<65536;i++)
        if(counts[j][i])fprintf(f,"%s,%s,%04X,%02X,%u\n",name,why[j],i,example[j][i],counts[j][i]);
    fclose(f);
}
static void record(int reason,unsigned pc,unsigned op){
    if(!active)return;
    t.stops[reason]++;
    if(!counts[reason][pc]++)example[reason][pc]=op;
}
static unsigned pair(uint8_t h,uint8_t l){return (unsigned)h<<8|l;}
static void into_cpu(const Z80 *g,eZ80registers_t *r){
    r->MBASE=0xd4;
    r->PC=0xd40000|g->pc;r->SPS=g->sp;
    r->AF=pair(g->a,g->f);r->BC=pair(g->b,g->c);r->DE=pair(g->d,g->e);r->HL=pair(g->h,g->l);
    r->_AF=pair(g->a_,g->f_);r->_BC=pair(g->b_,g->c_);
    r->_DE=pair(g->d_,g->e_);r->_HL=pair(g->h_,g->l_);
    r->IX=g->ix;r->IY=g->iy;r->I=g->i;
    r->R=(g->r<<1)|(g->r>>7);
}
static void from_cpu(Z80 *g,const eZ80registers_t *r){
    g->pc=r->PC;g->sp=r->SPS;g->a=r->A;g->f=r->F;
    g->b=r->B;g->c=r->C;g->d=r->D;g->e=r->E;g->h=r->H;g->l=r->L;
    g->a_=r->_AF>>8;g->f_=r->_AF;g->b_=r->_BC>>8;g->c_=r->_BC;
    g->d_=r->_DE>>8;g->e_=r->_DE;g->h_=r->_HL>>8;g->l_=r->_HL;
    g->ix=r->IX;g->iy=r->IY;g->r=(r->R>>1)|(r->R<<7);
}
static int boundary(uint8_t a,uint8_t b,uint8_t c) {
    if(a==0x40 || a==0x49 || a==0x52 || a==0x5b)return SUFFIX;
    if(a==0xf3 || a==0xfb || a==0x76)return CONTROL;
    if(a==0xd3 || a==0xdb)return (b==16 || b==17)?LCD:IO;
    if(a==0xed){
        if((b&0xc6)==0x40 || (b&0xe6)==0xa2)return c==16 || c==17?LCD:IO;
        if((b&0xe4)==0xa0)return BLOCK;
        if((b&0xc7)==0x42 || (b&0xc7)==0x43 || b==0x44 || b==0x67 || b==0x6f)return -1;
        return SPECIAL;
    }
    if(a==0xdd || a==0xfd){
        if(b==0xdd || b==0xfd || b==0xed)return SPECIAL;
        if(b!=0xcb)return boundary(b,0,c);
    }
    return -1;
}
static inline uint64_t clock_now(void){return cpu.baseCycles+cpu.cycles;}
static void delay(unsigned n){
    while(n>240){cpu.cycles+=240;n-=240;}
    cpu.cycles+=n;
}
static unsigned short_step(const Z80 *g,Z80 *actual,unsigned op){
    port_dir=-1;
    /* Execute in an isolated short-mode context. Reads and writes
     * resolve through the four current guest slots, never CE ports. */
    eZ80cpu_t outer=cpu;
    cpu=(eZ80cpu_t){0};
    cpu.next=0x7fffffff;
    into_cpu(g,&cpu.registers);
    cpu.prefetch=op;
    trial=1;
    cpu_execute();
    trial=0;
    from_cpu(actual,&cpu.registers);
    unsigned internal=cpu.cycles;
    if(cpu.ADL || cpu.halted || cpu.SUFFIX || cpu.PREFIX || cpu.NMI || cpu.IEF_wait)abort();
    cpu=outer;
    return internal;
}
/* Let the real CEmu decoder compute the port. The callbacks capture it
 * before any peripheral access. Discard the trial, including dummy input,
 * so the original CE handler performs each operation exactly once. */
static void probe_io(const Z80 *g,unsigned op,unsigned next){
    bool immediate=op==0xd3 || op==0xdb;
    if(!immediate && (op!=0xed || (next&0xc6)!=0x40 || (next&0x38)==0x30))return;
    unsigned port=immediate?next:g->c;
    int out=immediate?op==0xd3:(next&1);
    nread=ndata=raw_w.n=0;
    Z80 discard=*g;
    short_step(g,&discard,op);
    if(fault>=0 || raw_w.n || port_dir!=out || port_id!=port)abort();
    if(active)port_hits[out][port]++;
}
static void region(void){
    const eZ80registers_t host=cpu.registers;
    const unsigned idx=host.IX;
    if(idx<0xd00000 || idx>0xd657d0 || cpu.IEF1 || cpu.IEF_wait || cpu.NMI)return;
    Z80 g={0};
    memcpy(&g,mem.ram.block+(idx-0xd00000),36);
    g.pc=host.BC;
    int remaining=(int)((host.IY&0xffffff)^0x800000)-0x800000;
    if(remaining>=0 || g.halted || g.ei_pending)return;
    for(unsigned j=0;j<4;j++){
        rd[j]=mem_peek_long(AT_g_rdbase+3*j);
        wr[j]=mem_peek_long(AT_g_wrbase+3*j);
    }
    cut=mem_peek_long(AT_fast_limit);
    lo=mem_peek_long(AT_fast_first);hi=mem_peek_long(AT_fast_second);
    const int color=mem_peek_byte(AT_model)==5;
    if(color && mem_peek_byte(AT_g_flash_unlocked))return;
    const uint64_t begin=clock_now();
    unsigned moved=0,refresh=0;
    g.r=(g.r&128)|((g.r+(host._DE>>8))&127);
    while(remaining<0 && cpu.cycles<cpu.next){
        unsigned ip=g.pc;
        fault=-1;
        unsigned op=peek(ip);
        unsigned next=peek(ip+1);
        int reason=boundary(op,next,g.c);
        /* Preserve the dispatcher's existing batched device entry points.
         * The CE code makes the final decision and validates the full loop. */
        if((bulk || color) && ((op==6 && next==12 && peek(ip+2)==0xd3) ||
             (op==0x1a && next==0xae) || (op==0x10 && next==0xfe) ||
             (op==0x7e && (next==0x77 || (color && next==0xcb) ||
                         (!color && next==0x23 && peek(ip+2)==0xcd))) ||
             (op==0xcd && (color?peek(ip+3)==0x3d:next==0xc3 && peek(ip+2)==12)) ||
             (op==0x47 && color && next==0x7b)))reason=BLOCK;
        if(color && op==0xef)reason=SYSTEM;
        if(fault>=0)reason=fault;
        if(reason==IO || reason==LCD)probe_io(&g,op,next);
        if(reason>=0){record(reason,ip,op);break;}
        nread=ndata=raw_w.n=ref_w.n=0;
        Z80 check=g,actual=g;
        unsigned ticks=checked_step(&check);
        if(fault>=0 || check.unimpl){record(fault>=0?fault:INVALID,ip,op);break;}
        unsigned internal=short_step(&g,&actual,op);
        if(port_dir!=-1)abort();
        if(active)t.checks++;
        if(fault>=0)reason=fault;
        else if(actual.pc!=check.pc)reason=WRONG_PC;
        else if(actual.r!=check.r)reason=REFRESH;
        else if(raw_w.n!=ref_w.n || memcmp(raw_w.a,ref_w.a,4*raw_w.n)
                || memcmp(raw_w.b,ref_w.b,raw_w.n))reason=WRITES;
        else if((actual.f^check.f)&~0x28)reason=FLAGS;
        else {
            bool xy=actual.f!=check.f,wz=actual.wz!=check.wz;
            actual.f=check.f;actual.wz=check.wz;
            if(memcmp(&actual,&check,36))reason=REGS;
            else if(strict && (xy || wz))reason=xy?XY:WZ;
            else if(active){
                if(xy){t.xy++;record(XY,ip,op);}
                if(wz){t.wz++;record(WZ,ip,op);}
            }
        }
        if(reason>=0){record(reason,ip,op);break;}
        /* Simulate continuous instruction prefetch. Entry and checking are
         * free in the ideal run. Charge each access once to the CE bus. */
        if(!moved)delay(entry_cost);
        delay(internal+each_cost);
        for(unsigned i=0;i<nread;i++){
            if(reads[i]<0xc00000 && active)t.codeflash++;
            if(mapped)(void)mem_read_cpu(reads[i],false);
            else sched_process_pending_dma(4);
        }
        for(unsigned i=0;i<raw_w.n;i++){
            sched_process_pending_dma(2);
            mem.ram.block[raw_w.a[i]-0xd00000]=raw_w.b[i];
        }
        refresh+=(actual.r-g.r)&127;
        remaining+=ticks;
        g=actual;
        moved++;
        if(active){
            t.ticks+=ticks;t.ins++;t.read+=ndata;t.write+=raw_w.n;t.fetch+=nread-ndata;
            t.branch+= (op>=0xc0 && ((op&7)!=6) && op!=0xdd && op!=0xfd && op!=0xed && op!=0xcb)
                || op==0x10 || op==0x18 || (op&0xe7)==0x20;
        }
    }
    if(!moved)return;
    if(active){
        t.regions++;t.cost+=clock_now()-begin;
        if(moved>t.longest)t.longest=moved;
        if(remaining<0)t.exits++;
    }
    /* Return guest state to the fixed dispatcher. It maintains the M1
     * delta in shadow D and commits PC and R at finished. */
    memcpy(mem.ram.block+(idx-0xd00000)+2,(uint8_t*)&g+2,24);
    cpu.registers.BC=g.pc;
    cpu.registers.IY=remaining&0xffffff;
    cpu.registers._DE=(host._DE&0xff00ff)|((((host._DE>>8)+refresh)&255)<<8);
    cpu_flush(remaining>=0?ATfinished:ATnext_op,true);
}
