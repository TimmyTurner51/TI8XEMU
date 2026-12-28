/* Included by z80.c after the register helpers. Only complete loops with
 * a verified instruction stream may bypass the port bus. */
/* Match longer loop bodies by fingerprint without bundling guest routines.
 * These checks only select optimizations. Memory bounds are checked separately. */
/* The eZ80 cache probe checks both the ID and the current guest bytes.
 * Only unrecognized loops come through the C matcher. */
typedef struct { uint32_t id; uint8_t size, data[41]; } LoopEntry;
_Static_assert(sizeof(LoopEntry)==46 && offsetof(LoopEntry,data)==5,
               "Update loop probe in native.py");
/* Length plus the low ID byte separates all current patterns in 32
 * slots. Collisions are safe because the probe compares the full ID,
 * size and live data. Keep the slot formula in sync with native.py. */
LoopEntry loop_cache[32];
extern bool loop_diff(const uint8_t *p, unsigned n, uint32_t expected);
bool loop_cold(const uint8_t *p, unsigned n, uint32_t expected){
    unsigned slot = (((uint8_t)expected + n) ^ (uint8_t)expected) & 31;
    if(!n || n>sizeof loop_cache[0].data)return true;
    uint32_t h=2166136261UL;
    for(unsigned i=0;i<n;i++)h=(h^p[i])*16777619UL;
    if(h!=expected)return true;
    memcpy(loop_cache[slot].data,p,n);
    loop_cache[slot].size=n;
    loop_cache[slot].id=expected;
    return false;
}
extern uint32_t g_port_reads[256];
static __attribute__((noinline)) bool match_addr(const uint8_t *q,uint16_t a){
    return q[0]==(uint8_t)a && q[1]==(uint8_t)(a>>8);
}
extern unsigned off14(uint16_t a);
extern const uint8_t *slot_rd(uint16_t a);
extern uint8_t *slot_wr(uint16_t a);
static __attribute__((noinline)) uint8_t *ram_dst(uint16_t a,uint16_t pc){
    uint8_t *d=slot_wr(a);
    return (d && d==slot_rd(a) && d!=slot_wr(pc))?d:NULL;
}
static __attribute__((noinline)) unsigned rd16(const uint8_t *q){
    return q[0]|((unsigned)q[1]<<8);
}
extern uint8_t g_mem_mode,g_bank_b_sel,g_bank_c_sel;
static __attribute__((noinline)) void mask_row(uint8_t *dp,unsigned n,uint8_t m0,uint8_t mode){
    if(mode&1u){
        *dp^=m0;
        for(unsigned i=1;i<n;i++)dp[i]^=255;
    }else{
        *dp=mode?(uint8_t)(*dp&~m0):(uint8_t)(*dp|m0);
        if(n>1)memset(dp+1,mode?0:255,n-1);
    }
}
static const uint8_t *g_mf2d_cp,*g_glyph_cp,*g_flush_cp;
static uint16_t mf2d_cpc,glyph_cpc,flush_cpc;
static uint8_t glyph_ckind;
static const uint8_t mf_cost[4]={105,90,104,90},mf_m1[4]={18,15,19,15};
static __attribute__((noinline)) void mask_finish_row(Z80 *c,uint8_t *fl,uint8_t mr,uint16_t hl_end,uint8_t rows,unsigned rm,unsigned cyc){
    *fl|=0x10u;
    c->a=c->d=mr;set_bc(c,1u);set_hl(c,hl_end);
    c->f=0;c->d_=dec8(c,rows);
    c->wz=(uint16_t)(c->iy+0x2au);
    mem_out(7,0x81);
    charge(c,rm,cyc);
    c->pc+=c->d_?(uint16_t)-31:58u;
}
static __attribute__((noinline)) bool color_mask_2d(Z80 *c,const uint8_t *p,unsigned room,uint8_t *dst,bool m2d){
    uint16_t hl=get_hl(c),left=get_bc(c);
    uint8_t mode=c->e&3u,w=(uint8_t)(left+1u);
    uint8_t *ram1=dst-0x8000u,*fl=ram1+off14(c->iy+0x2au);
    unsigned pos=off14(hl),rc=(unsigned)mf_cost[mode]*w+238u,rm1=(unsigned)mf_m1[mode]*w+27u;
    if(room<rc || pos+w>16384u || (*fl&0x10u) ||
       rd16(ram1+0x0126)!=hl || rd16(ram1+0x0128)!=w ||
       ram1[0x012b]!=c->d || ram1[0x012d]!=c->e)return false;
    if(!m2d){
        if(p[45]!=0xc3 || ((p-31)[0]!=0xfd || (p-31)[1]!=0xcb || (p-31)[30]!=0x07 ||
            loop_diff(p-31,31,0x388504bfUL)) || ((p+25)[0]!=0x3e || (p+25)[1]!=0x81 || (p+25)[17]!=0xca ||
            loop_diff(p+25,18,0x8b0eda01UL)) || ((p+48)[0]!=0x3e || (p+48)[1]!=0x81 || (p+48)[7]!=0xc2 ||
            loop_diff(p+48,8,0xaebe54cfUL)) ||
           !match_addr(p+43,(uint16_t)(c->pc-4u)) || !match_addr(p+46,(uint16_t)(c->pc+52u)) ||
           !match_addr(p+56,(uint16_t)(c->pc-31u)))return false;
        if(!slot_wr(c->pc)){g_mf2d_cp=p;mf2d_cpc=c->pc;}
    }
    uint8_t ml=c->d,mr=ram1[0x012c],rows=c->d_;
    unsigned rem=room,rm=0;
    for(;;){
        uint8_t *dp=dst+pos;
        mask_row(dp,left,ml,mode);
        mask_row(dp+left,1,mr,mode);
        rem-=rc;rm+=rm1;rows--;
        if(!rows || rem<rc+157u || pos+40u+w>16384u)break;
        hl+=40u;pos+=40u;rem-=157u;rm+=15u;
    }
    ram1[0x0126]=(uint8_t)hl;ram1[0x0127]=(uint8_t)(hl>>8);
    mask_finish_row(c,fl,mr,(uint16_t)(hl+w),(uint8_t)(rows+1u),rm,room-rem);
    return true;
}
static __attribute__((noinline)) bool color_mask_fill(Z80 *c,const uint8_t *p,unsigned room){
    uint16_t left=get_bc(c),hl=get_hl(c);
    unsigned off=off14(c->pc),pos=off14(hl);
    uint8_t *dst=ram_dst(hl,c->pc);
    if(!left || off>16384u-25u || !dst)return false;
    bool m2d=(!slot_wr(c->pc) && p==g_mf2d_cp && c->pc==mf2d_cpc);
    if(!m2d && (((p)[0]!=0x7e || (p)[1]!=0xcb || (p)[22]!=0xc2 ||
            loop_diff(p,23,0x36b6740cUL)) || !match_addr(p+23,c->pc)))return false;
    bool can2d=(!g_mem_mode && (g_bank_b_sel&0x83u)==0x83u && (g_bank_c_sel&3u)==2u &&
        g_wrbase[3] && dst==g_wrbase[3]+0x4000u && off>=31u && off<=16384u-58u &&
        left<=40u && hl>=0x8000u && hl<0xc000u && (uint16_t)(c->iy-0x8000u)<0x3fd0u);
    if(can2d && color_mask_2d(c,p,room,dst,m2d))return true;
    uint8_t mode=c->e&3u;
    unsigned cost=mf_cost[mode],n=(left<=40u && room>=4200u)?left:(room/cost);
    if(n>left)n=left;
    if(n>16384u-pos)n=16384u-pos;
    if(!n)return false;
    mask_row(dst+pos,n,c->d,mode);
    left-=n;
    if(!left && m2d && can2d && pos+n<16384u){
        unsigned used=cost*n,r1c=cost+238u;
        uint8_t *ram1=dst-0x8000u,*fl=ram1+off14(c->iy+0x2au);
        if(room>=used+r1c && !(*fl&0x10u)){
            uint8_t mr=ram1[0x012c];
            mask_row(dst+pos+n,1,mr,mode);
            mask_finish_row(c,fl,mr,(uint16_t)(hl+n+1u),c->d_,mf_m1[mode]*(n+1u)+27u,used+r1c);
            return true;
        }
    }
    c->d=255;set_hl(c,(uint16_t)(hl+n));
    finish_bc(c,left);
    charge(c,mf_m1[mode]*n,cost*n);
    if(!left)c->pc+=25u;
    return true;
}
static __attribute__((noinline)) uint8_t match_glyph(const uint8_t *p,unsigned pc){
    static const struct{int16_t po;uint8_t len;uint32_t hash;}ck[]={
        {0,15,0x3db70637UL},
        {17,13,0x173fc66bUL},
        {32,6,0x63b2acc9UL},
        {-49,27,0xe8312875UL},
        {-20,20,0x43c2dec4UL},
        {216,30,0x8f9f72feUL}
    };
    static const struct{int16_t po,d;}ma[]={
        {15,26},{30,35},{-22,-11},{39,216},{246,-32},{250,-32},{255,-49}
    };
    if(p[0]!=0xcb || p[1]!=0x21 || p[14]!=0xc3)return 0;
    for(uint8_t pass=0;pass<2;pass++){
        if(pass){
            unsigned off=off14(pc);
            if(off<49u || off>16384u-257u || p[38]!=0xc3 || p[248]!=0x2f || p[249]!=0xc3 ||
               p[252]!=0xc1 || p[253]!=0x05 || p[254]!=0xc2)return 1;
        }
        for(unsigned i=pass?3u:0u;i<(pass?6u:3u);i++)
            if(loop_diff(p+ck[i].po,ck[i].len,ck[i].hash))return pass;
        for(unsigned i=pass?2u:0u;i<(pass?7u:2u);i++)
            if(!match_addr(p+ma[i].po,(uint16_t)(pc+ma[i].d)))return pass;
    }
    return 2;
}
static __attribute__((noinline)) uint8_t bit_pos(uint8_t m){
    if(!m || (m&(m-1u)))return 8;
    uint8_t s=0;
    while(!(m&0x80u)){m<<=1;s++;}
    return s;
}
#ifdef TI84EMU_CE
extern void fast_shadow_put(uint8_t *dp,uint8_t bits,uint8_t mask,uint8_t s);
#else
static void fast_shadow_put(uint8_t *dp,uint8_t bits,uint8_t mask,uint8_t s){
    uint16_t b=(uint16_t)((unsigned)bits<<8)>>s,m=(uint16_t)((unsigned)mask<<8)>>s;
    dp[0]=(uint8_t)((dp[0]&~(uint8_t)(m>>8))|(uint8_t)(b>>8));
    if((uint8_t)m)dp[1]=(uint8_t)((dp[1]&~(uint8_t)m)|(uint8_t)b);
}
#endif
static __attribute__((noinline)) bool color_glyph_sh(Z80 *c,const uint8_t *p,unsigned room){
    static const uint16_t gcyc[9]={0,102,209,316,423,530,637,744,851};
    static const uint8_t z9[9]={0,9,18,27,36,45,54,63,72};
    static const uint8_t gm1[9]={0,16,32,48,64,80,96,112,128};
    static const uint8_t topm[9]={0,0x80,0xc0,0xe0,0xf0,0xf8,0xfc,0xfe,0xff};
    uint8_t n=c->b;
    unsigned shl=((unsigned)c->h_<<8)|c->l_,pos=off14(shl);
    uint8_t *dst=ram_dst(shl,c->pc);
    if(!n || n>8 || room<130u || off14(c->pc)>16384u-38u || !dst || pos>16382u)return false;
    bool ro=!slot_wr(c->pc);
    uint8_t kind;
    if(ro && p==g_glyph_cp && c->pc==glyph_cpc)kind=glyph_ckind;
    else{
        kind=match_glyph(p,c->pc);
        if(ro && kind){g_glyph_cp=p;glyph_cpc=c->pc;glyph_ckind=kind;}
    }
    uint16_t bg=get_hl(c),fg=get_de(c);
    if(!kind || !color_begin_bits(bg,fg))return false;
    uint8_t *ram0=g_wrbase[3],*stk=NULL,*dp=dst+pos,mask=c->b_,cur_bits=c->c;
    uint8_t inv=0,c1w=0,c2w=0,cur_d=0,rows=0,ran_iy=0,s=0,s0=0;
    const uint8_t *ixp=NULL;
    unsigned ix=c->ix,sde=((unsigned)c->d_<<8)|c->e_,dpos=0,ixpos=0,cyc=0,rm=0,rneed=1380u;
    if(kind==2 && !g_mem_mode && !(g_bank_c_sel&3u) && ram0 && dst==ram0+0xc000u &&
       (s=bit_pos(mask))<8 && (s0=bit_pos(c->c_))<8 &&
       (uint16_t)(c->sp-0xc000u)<=16380u && (uint16_t)(c->iy-0x8000u)<0x3f00u && ix<0xc000u){
        const uint8_t *ram1=ram0+0x4000u,*ixb=(ix>=0x8000u)?ram1:slot_rd(ix);
        stk=ram0+off14(c->sp);
        cur_d=stk[1];c1w=stk[2];rows=stk[3];c2w=cur_d&0x7fu;
        ixpos=off14(ix);dpos=off14(sde);
        if(ixb && ixpos<=16382u && (ram1[off14(c->iy+0x4au)]&0x20u) &&
           (uint8_t)(c1w-1u)<8u && c2w<=8u && bg==rd16(ram1+0x2036) && fg==rd16(ram1+0x2038)){
            rneed=gcyc[c1w]+z9[c1w]+(c2w?(unsigned)gcyc[c2w]+z9[c2w]+650u:380u);
            unsigned need0=(cur_d>=128 && c2w)?rneed:(unsigned)gcyc[n]+z9[n]+380u;
            if(room>=need0){
                inv=(ram1[off14(c->iy+5u)]&8u)?0xffu:0u;
                ixp=ixb+ixpos;
            }
        }
    }
    if(!ixp){
        uint8_t bits=cur_bits,k=0,v=0,srl=0,carry=0;
        do{
            uint8_t one=bits>=128;
            unsigned nc=(one?107u:116u)+(mask==1u?13u:0u);
            if(cyc+nc-(uint8_t)((uint8_t)(k+1u)==n?5u:0u)>room)break;
            bits<<=1;
            v=one?(uint8_t)(*dp|mask):(uint8_t)(*dp&~mask);
            *dp=v;carry=mask&1;srl=mask>>1;
            cyc+=nc;rm+=(one?16u:18u)+(mask==1u?2u:0u);
            if(srl)mask=srl;else{mask=128;dp++;shl++;}
        }while(++k<n);
        color_put_bits(cur_bits,k);
        c->b=(uint8_t)(n-k);c->c=bits;c->a=v;c->f=sz53p(srl)|carry;
        if(k==n){cyc-=5u;c->pc+=38u;}
        goto done;
    }
    for(;;){
        uint8_t zeros=color_put_bits(cur_bits,n);
        cyc+=gcyc[n]+z9[zeros];
        rm+=gm1[n]+zeros+zeros;
        uint8_t m0=topm[n];
        fast_shadow_put(dp,cur_bits&m0,m0,s);
        uint8_t sn=(uint8_t)(s+n);
        if(sn>=8u){s=(uint8_t)(sn-8u);dp++;shl++;cyc+=13u;rm+=2u;}else s=sn;
        cyc+=61u;rm+=8u;
        if(cur_d>=128 && c2w){
            stk[1]=cur_d=n=c2w;
            cur_bits=(*ixp++)^inv;ix++;ixpos++;
            cyc+=207u;rm+=27u;if(inv){cyc+=14u;rm+=2u;}
            ran_iy=1;continue;
        }
        uint8_t last_a=0;
        if(cur_d<128){cyc+=36u;rm+=4u;last_a=0x81;}
        else{cur_d&=0x7fu;cyc+=59u;rm+=9u;}
        uint8_t pr=rows--;
        if(!rows || cyc+rneed>room || ixpos>16381u || dpos>16340u){
            c->sp+=4u;c->ix=ix;
            c->f=0;c->b=dec8(c,pr);c->c=c1w;
            c->d=cur_d;c->e=stk[0];c->a=last_a;
            c->d_=sde>>8;c->e_=sde;
            mask=(uint8_t)(0x80u>>s);
            if(ran_iy)c->wz=c->iy+0x4au;
            mem_out(5,0);mem_out(7,0x81);
            c->pc+=rows?(uint16_t)-49:257u;
            goto done;
        }
        stk[3]=rows;stk[1]=cur_d|=0x80u;
        cur_bits=(*ixp++)^inv;ix++;ixpos++;
        n=c1w;sde+=40u;dpos+=40u;shl=sde;dp=dst+dpos;s=s0;
        cyc+=239u;rm+=31u;if(inv){cyc--;rm++;}
        ran_iy=1;
    }
done:
    c->b_=mask;c->h_=shl>>8;c->l_=shl;
    charge(c,rm,cyc);
    return true;
}
static __attribute__((noinline)) bool color_ed_ui(Z80 *c,const uint8_t *p,unsigned room){
    if(c->c!=17)return false;
    unsigned off=off14(c->pc);
    if(p[4]==0x10 && (p[5]==0xf5 || p[5]==0xec)){
        bool is_one=(p[5]==0xec);
        unsigned back=is_one?14u:5u;
        if(off>=back && off<=16384u-(20u-back)){
            const uint8_t *b=p-back;
            uint16_t bpc=(uint16_t)(c->pc-back);
            uint8_t n=c->b;
            static const uint8_t f0[]={0xed,0x61,0xed,0x69,0x10,0xf5};
            static const uint8_t f1[]={0xed,0x51,0xed,0x59,0x10,0xec};
            if(n && n<=8 && b[0]==0xcb && b[1]==0x27 && b[2]==0xda && match_addr(b+3,bpc+14) &&
               !memcmp(b+5,f0,6) && !memcmp(b+14,f1,6)){
                unsigned cyc=32u,rm=5u;
                uint8_t a=c->a,carry=0;
                for(uint8_t i=1;i<n;i++){cyc+=55u;rm+=8u;carry=a>>7;a<<=1;}
                if(room>=cyc && color_bits2((uint8_t)((is_one?128:0)|(c->a>>1)),n,get_hl(c),get_de(c))){
                    if(n>1){
                        c->a=a;c->f=sz53p(a)|carry;
                        c->pc=(uint16_t)(bpc+(carry?20u:11u));
                    }else c->pc+=6u;
                    c->b=0;charge(c,rm,cyc);
                    return true;
                }
                return false;
            }
        }
    }
    if(p[1]!=0x61 || off>16384u-26u || p[24]!=0x10 || p[25]!=0xe6)return false;
    for(unsigned i=0;i<24;i+=2)if(p[i]!=0xed || p[i+1]!=(i<8?0x61:0x69))return false;
    uint16_t lo=c->l|((uint16_t)c->l<<8),hi=c->h|((uint16_t)c->h<<8);
    unsigned rem=c->b?c->b:256u,n=room/157u;
    if(n>rem)n=rem;
    if(!n || !color_begin_bits(lo,hi))return false;
    for(unsigned i=0;i<n;i++)color_put_bits(0xc0u,6);
    c->b-=n;charge(c,25u*n,157u*n-(c->b?0u:5u));
    if(!c->b)c->pc+=26u;
    return true;
}
static __attribute__((noinline)) bool color_delay_call(Z80 *c,const uint8_t *p,unsigned room){
    unsigned off=off14(c->pc),sp=off14(c->sp);
    if(off>16384u-6u || p[3]!=0x3d || p[4]!=0x20 || p[5]!=0xfa)return false;
    uint16_t tgt=rd16(p+1);
    const uint8_t *tp=slot_rd(tgt);
    uint8_t *stk=slot_wr(c->sp);
    static const uint8_t leaf[]={0xf5,0x23,0x2b,0xf1,0xc9};
    if(!tp || off14(tgt)>16384u-5u || memcmp(tp+off14(tgt),leaf,5) ||
       !stk || sp<4u || stk==slot_wr(c->pc) || stk==slot_wr(tgt))return false;
    unsigned rem=c->a?c->a:256u,n=room/76u;
    if(n>rem)n=rem;
    if(!n)return false;
    uint8_t pa=(uint8_t)(c->a-(n-1u)),pf=c->f;
    if(n>1u){dec8(c,(uint8_t)(pa+1u));pf=c->f;}
    uint16_t ret=(uint16_t)(c->pc+3u);
    stk+=sp;stk[-1]=ret>>8;stk[-2]=ret;stk[-3]=pa;stk[-4]=pf;
    c->a=dec8(c,pa);
    charge(c,n<<3,76u*n-(c->a?0u:5u));
    if(!c->a)c->pc+=6u;
    return true;
}
static const uint8_t color_bit_pat[]={0x7b,0xcb,0x20,0x8a,0xd3,17,0xd3,17};
static __attribute__((noinline)) int match_flush(const uint8_t *p,uint16_t fpc,unsigned off){
    static const uint8_t fill_head[]={0x23,0x7e,0xb7,0xc2};
    static const uint8_t fill_tail[]={0x0b,0x78,0xb1,0xc2};
    if(p[-1]!=0x3d || memcmp(p-7,fill_head,4) ||
       memcmp(p+32,fill_tail,4) || !match_addr(p+36,fpc-7))return 0;
    for(unsigned i=0;i<32;i+=2)if(p[i]!=0xd3 || p[i+1]!=17)return 0;
    if(off<=16384u-140u && match_addr(p-3,(uint16_t)(fpc+65u))){
        const uint8_t *q=p+65;
        if(q[0]==0xd9 && q[1]==0x47 && q[66]==0xd9 &&
           !memcmp(q+67,fill_tail,4) && match_addr(q+71,(uint16_t)(fpc-7u)) &&
           q[73]==0x18 && q[74]==0x9a){
            for(unsigned i=0;i<64;i+=8)if(memcmp(q+2+i,color_bit_pat,8))return 1;
            if(!slot_wr(fpc)){g_flush_cp=p;flush_cpc=fpc;}
            return 2;
        }
    }
    return 1;
}
static __attribute__((noinline)) bool color_flush_sh(Z80 *c,const uint8_t *p,unsigned room,unsigned off,bool from47){
    bool has_nz=from47;
    uint16_t fpc=flush_cpc,left;
    unsigned rem,rm,zrun=0;
    if(!from47){
        if(room<200 || off<7 || off>16384-38)return false;
        fpc=c->pc;
        has_nz=(!slot_wr(fpc) && p==g_flush_cp && fpc==flush_cpc);
        if(!has_nz){
            int m=match_flush(p,fpc,off);
            if(!m)return false;
            has_nz=(m==2);
        }
        uint8_t base=(uint8_t)(c->d_+c->e_);
        if(!color_begin_bits(base*257u,(uint8_t)(base+1u)*257u))return false;
        left=get_bc(c)-1u;rem=room-200u;rm=20;zrun=1;
    }else{
        left=get_bc(c)-1u;rem=room-(left?336u:348u);rm=left?54:55;
    }
    uint16_t hl=(uint16_t)(get_hl(c)+1u);
    const uint8_t *src=slot_rd(hl);
    unsigned pos=off14(hl),k=0;
    bool any_nz=false;
    if(src && left){
        unsigned lim=(left>16384u-pos)?(16384u-pos):left;
        const uint8_t *sp=src+pos;
        while(k<lim){
            uint8_t v=*sp;
            if(!v){
                if(rem<231u)break;
                do{zrun++;k++;sp++;rem-=231u;rm+=25u;}while(k<lim && !*sp && rem>=231u);
            }else if(has_nz){
                bool last=(k+1u==left);
                unsigned need=last?379u:367u;
                if(rem<need)break;
                if(zrun){color_run(0xffffu,zrun<<3);zrun=0;}
                color_put_bits(v,8);
                rem-=need;rm+=last?60u:59u;k++;sp++;any_nz=true;
            }else break;
        }
    }
    if(zrun)color_run(0xffffu,zrun<<3);
    if(any_nz)c->b_=0;
    set_hl(c,(uint16_t)(hl+k-1u));
    left-=k;finish_bc(c,left);
    charge(c,rm,room-rem);
    c->pc=left?(uint16_t)(fpc-7u):(uint16_t)(fpc+38u);
    return true;
}
static __attribute__((noinline)) bool color_fill2d(Z80 *c,const uint8_t *p,unsigned room){
    static const uint8_t fill[]={0xed,0x51,0xed,0x59,0x2b,0x7c,0xb5,0xc2};
    unsigned off=off14(c->pc);
    if(c->c!=17 || off>16384u-10u || memcmp(p,fill,8) || !match_addr(p+8,c->pc))return false;
    uint16_t left=get_hl(c);
    unsigned rem=room,pix=0,xm1=0,rw=0;
    uint8_t b=c->b,dp=0;
    if(left && left<=1024u && off>=1u && off<=16384u-13u &&
       p[-1]==0xe5 && p[10]==0xe1 && p[11]==0x10 && p[12]==0xf2){
        uint8_t *stk=ram_dst(c->sp,c->pc);
        unsigned sp=off14(c->sp);
        if(stk && sp<=16382u)rw=rd16(stk+sp);
        if(rw>1024u)rw=0;
    }
    for(;;){
        unsigned n=rem/48u;
        if(left && n>left)n=left;
        if(!n)break;
        pix+=n;left-=n;rem-=n*48u;
        if(left || !rw)break;
        if(b==1u){
            if(rem>=18u){b=0;c->sp+=2u;left=(uint16_t)rw;rem-=18u;xm1+=2u;dp=13u;}
            break;
        }
        if(rem<82u)break;
        b--;rem-=34u;xm1+=3u;left=(uint16_t)rw;
    }
    if(!pix || !color_run(get_de(c),pix))return false;
    c->b=b;set_hl(c,left);finish_nz(c,dp==13u?0:left);
    charge(c,(pix<<3)+xm1,room-rem);
    c->pc+=dp?dp:(!left?10u:0u);
    return true;
}
static __attribute__((noinline)) bool color_loop(Z80 *c,const uint8_t *p,unsigned room){
    if(*p==0xcd)return color_delay_call(c,p,room);
    if(*p==0x7e)return color_mask_fill(c,p,room);
    if(*p==0xcb)return color_glyph_sh(c,p,room);
    if(*p==0xed && (p[1]==0x61 || p[1]==0x51)){
        if(color_ed_ui(c,p,room))return true;
        if(p[1]==0x51)return color_fill2d(c,p,room);
    }
    uint16_t left=get_bc(c),word=0;
    unsigned off=off14(c->pc), cost,m1,len;
    if(*p==0xd3){
        if(c->a!=255)return false;
        if(off>=2 && off<=16384-13 && p[-2]==0x3e && p[-1]==255 &&
           !((p)[0]!=0xd3 || (p)[1]!=0x11 || (p)[12]!=0xf1 ||
            loop_diff(p,13,0xcbcd551aUL))){
            c->pc-=2;
            if(color_loop(c,p-2,room+7u)){c->cycles-=7u;charge(c,127,0);return true;}
            c->pc+=2;return false;
        }
        return color_flush_sh(c,p,room,off,false);
    }
    if(*p==0x47){
        if(room<308 || off>16384-65)return false;
        bool is_fl=(!slot_wr(c->pc) && g_flush_cp && p==g_flush_cp+66 && c->pc==(uint16_t)(flush_cpc+66u));
        if(!is_fl){
            for(unsigned i=1;i<65;i+=8)if(memcmp(p+i,color_bit_pat,8))return false;
        }
        uint8_t base=(uint8_t)(c->d+c->e);
        if(!color_begin_bits(base*257u,(uint8_t)(base+1u)*257u))return false;
        color_put_bits(c->a,8);
        c->f=c->a&1;c->b=0;c->a=c->e;adc8(c,c->d);
        if(!is_fl || room<348u){
            c->pc+=65;charge(c,49,308);
            return true;
        }
        exx(c);
        return color_flush_sh(c,p,room,off,true);
    }else if(*p==0xed && p[1]==0x61){
        /* The dispatcher stopped at OUT (C),H. HL already contains
         * the first word. Require the entire backward branch target,
         * including both indexed loads, in this bank. */
        if(room<50 || c->c!=17 || off<10 || off>16384-9 ||
           ((p-10)[0]!=0xdd || (p-10)[1]!=0x66 || (p-10)[18]!=0xed ||
            loop_diff(p-10,19,0xa122d0eaUL)))return false;
        unsigned pos=off14(c->ix), n=(room-50)/108;
        const uint8_t *src=slot_rd(c->ix);
        if(!src)return false;
        left=get_de(c);
        if(left && n>=left)n=left-1;
        if(n>(16384u-pos)/2)n=(16384u-pos)/2;
        word=get_hl(c);
        if(!color_restore(src+pos,n,&word))return false;
        left-=n+1;
        c->ix+=2*n;set_hl(c,word);set_de(c,left);
        finish_nz(c,left);
        charge(c,8+16*n,50+108*n-(left?0:5));
        c->pc+=left?-10:9;
        return true;
    }else if(*p==0x3e){
        if(off>16384-15 || ((p+2)[0]!=0xd3 || (p+2)[1]!=0x11 || (p+2)[12]!=0xf1 ||
            loop_diff(p+2,13,0xcbcd551aUL)))return false;
        word=p[1]*257u;cost=77;m1=9;len=15;
    }else if(*p==0x7a){
        if(off>16384-17 || ((p+1)[0]!=0xd3 || (p+1)[1]!=0x11 || (p+1)[15]!=0xef ||
            loop_diff(p+1,16,0xb07f2008UL)))return false;
        word=get_de(c);cost=86;m1=12;len=17;
    }else if(*p==0xdb){
        if(off>16384-41u || ((p)[0]!=0xdb || (p)[1]!=0x11 || (p)[40]!=0xd7 ||
            loop_diff(p,41,0xc7fb3006UL)))return false;
        cost=206;m1=28;len=41u;
    }else{
        if(*p!=0xed || c->c!=17 || off>16384-30u || ((p)[0]!=0xed || (p)[1]!=0x60 || (p)[29]!=0xe2 ||
            loop_diff(p,30,0xca1cd849UL)))
            return false;
        cost=166;m1=25;len=30u;left=get_de(c);
    }
    unsigned n=room/cost;
    if(left && n>left)n=left;
    if(!n)return false;
    if(*p==0x3e || *p==0x7a){
        if(!color_run(word,2*n))return false;
    }else if(*p==0xdb){
        if(!color_modify(NULL,n*2,&word))return false;
        c->e=word>>8;c->d=word;
        g_port_reads[17]+=8*n;
    }else{
        /* Never write through a bus mapping or alias the instruction
         * stream. Stop at a page end so the next store is remapped. */
        unsigned pos=off14(c->ix);
        uint8_t *dst=ram_dst(c->ix,c->pc);
        if(!dst)return false;
        unsigned limit=(16384u-pos)/2;
        if(n>limit)n=limit;
        if(!n || !color_modify(dst+pos,n,&word))return false;
        c->ix+=2*n;set_hl(c,word);
        g_port_reads[17]+=4*n;
    }
    left-=n;
    if(*p==0xed){set_de(c,left);finish_nz(c,left);}else finish_bc(c,left);
    charge(c,m1*n,cost*n-(left?0:5));
    if(!left)c->pc+=len;
    return true;
}
