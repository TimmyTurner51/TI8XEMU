/* Exercise the actual linked native helpers after the last CPU case.
 * Reuse the test image's guest RAM. Return to the frame hook with an
 * isolated stack, without executing another guest instruction. */
static unsigned plan_pc,span_pc,fb,prev,older,probe,cache;
static unsigned native_index,stack_top;
static unsigned fast_pc,model_pc,counters,latches,link_data,key_row;
static unsigned scan_pc,decimal_pc,page_ptr;
enum { PORT_CASES=20, SCANS=64 };
/* Assemble a synthetic eight-byte decimal operation at an arbitrary
 * address. Include an optional counter and conditional loop edge. */
static void decimal_program(unsigned page,unsigned off,bool sub,int edit){
    unsigned char code[58]={0x0c,0x11,0x67,0x81};
    unsigned n=4;
    for(unsigned j=0;j<4;j++){
        unsigned char pair[]={0x2a,0x46-2*j,0x81,0x1a,
            (sub?0x94:0x84)+(j?8:0),0x27,0x12,0x1b,0x1a,
            sub?0x9d:0x8d,0x27,0x12,0x1b};
        memcpy(code+n,pair,sizeof pair);
        n+=sizeof pair;
    }
    code[55]=sub?0xd2:0x76;code[56]=off;code[57]=off>>8;
    if(edit>=0 && edit<58)code[edit]^=edit==2?0x67:1;
    if(edit==58)code[2]=0x44; /* Overlap with the source. */
    for(unsigned j=0;j<sizeof code;j++)mem_poke_byte(page+off+j,code[j]);
}
enum { PLANS=512*8, SPANS=12*2*2*8, PROBES=47 };
static void native_word(unsigned at,unsigned value){
    for(unsigned j=0;j<3;j++)mem_poke_byte(at+j,value>>(8*j));
}
/* Single-instruction checks independent of both the C bus and the
 * native byte writer. Verify all three planes, including unchanged
 * visible sums that still require a history shift. */
enum { LCD_CASES=2048 };
static unsigned lx,ly,lword,lcursor,lwrites,ldirty,lrows,lgray,lenable;
static void lcd_port_case(unsigned n,unsigned sp,unsigned ram,bool verify){
    const unsigned planes[]={fb,prev,older};
    static const unsigned initial[]={0x12345678,255,65535,0xffffff,0xffffffff};
    unsigned x=(unsigned[]){0,1,62,63}[(n>>1)&3];
    unsigned y=(unsigned[]){0,1,5,10,11,12,15,31}[(n>>3)&7];
    unsigned cursor=(n>>6)&3,gray=(n>>8)&1,enabled=(n>>9)&1;
    unsigned index=x*12+y,count=initial[n%5];
    bool outi=n&1,visible=y<12;
    unsigned value=(n&1024)?(gray?0x33:0x11):0x72;
    if(!verify){
        mem_poke_byte(model_pc,0);mem_poke_byte(lenable,enabled);
        mem_poke_byte(lword,1);mem_poke_byte(lgray,gray);
        mem_poke_byte(lx,x);mem_poke_byte(ly,y);mem_poke_byte(lcursor,cursor);
        mem_poke_byte(ldirty,0);
        for(unsigned j=0;j<64;j++)mem_poke_byte(lrows+j,0);
        for(unsigned k=0;k<3;k++)for(unsigned j=0;j<768;j++)
            mem_poke_byte(planes[k]+j,0x11*(k+1));
        native_word(lwrites,count);mem_poke_byte(lwrites+3,count>>24);
        mem_poke_byte(ram+0x1900,outi?0xed:0xd3);
        mem_poke_byte(ram+0x1901,outi?0xa3:0x11);
        mem_poke_byte(ram+0x1aff,value);
        native_word(g,0xd900);
        mem_poke_byte(g+4,outi?0x96:value);mem_poke_byte(g+5,0xa5);
        mem_poke_byte(g+6,2);mem_poke_byte(g+7,17);
        mem_poke_byte(g+10,0xda);mem_poke_byte(g+11,255);
        native_word(sp+3,g);native_word(sp+6,outi?-16:-11);
        return;
    }
    bool changed=visible && !(n&1024);
    unsigned nx=cursor<2?(x+(cursor?1:63))&63:x;
    unsigned ny=cursor<2?y:cursor==2?(y?y-1:11):(y>=11?0:y+1);
    if(mem_peek_byte(lx)!=nx || mem_peek_byte(ly)!=ny ||
       mem_peek_byte(ldirty)!=changed || mem_peek_byte(lcursor)!=cursor ||
       (mem_peek_long(lwrites)|((unsigned)mem_peek_byte(lwrites+3)<<24))!=count+visible ||
       mem_peek_short(g)!=0xd902 || cpu.registers.HL ||
       mem_peek_byte(g+4)!=(outi?0x96:value) || mem_peek_byte(g+5)!=(outi?2:0xa5) ||
       mem_peek_byte(g+6)!=(outi?1:2) || mem_peek_byte(g+7)!=17 ||
       mem_peek_byte(g+10)!=(outi?0xdb:0xda) || mem_peek_byte(g+11)!=(outi?0:255)){
        fprintf(stderr,"LCD register mismatch at case %u\n",n);exit(87);
    }
    for(unsigned j=0;j<64;j++)if(mem_peek_byte(lrows+j)!=(j==x && changed)){
        fprintf(stderr,"LCD dirty row mismatch at case %u row %u\n",n,j);exit(88);
    }
    for(unsigned k=0;k<3;k++)for(unsigned j=0;j<768;j++){
        unsigned want=0x11*(k+1);
        if(visible && j==index && (!k || gray))want=k?0x11*k:value;
        if(mem_peek_byte(planes[k]+j)!=want){
            fprintf(stderr,"LCD mismatch at case %u plane %u offset %u\n",n,k,j);exit(89);
        }
    }
}

/* Check the actual linked CE helpers against independent host arithmetic.
 * These run last. The simulated page table can be replaced here. */
static unsigned charge_pc,bc_pc,nz_pc,flags_pc,read_pc,write_pc,stream_pc,cmd_addr;
static unsigned account_pc,fast_count_pc,count_addr;
enum { FLAG_TESTS=3*256, CLOCK_TESTS=3*256, BUS_TESTS=32, STREAM_TESTS=40,
       HELPERS=FLAG_TESTS+CLOCK_TESTS+BUS_TESTS+STREAM_TESTS };
static unsigned helper_case(unsigned i,unsigned sp,unsigned ram,bool check){
    if(i<FLAG_TESTS){
        unsigned value=i&255, kind=i>>8;
        unsigned word=((value&0xaa)<<8)|(value&0x55);
        unsigned f=(value&0xa8)|(!value?64:0)|(!__builtin_parity(value)?4:0);
        if(check){
            if(!kind){
                if(cpu.registers.A!=f)exit(70);
            }else if(mem_peek_byte(g+4)!=value || mem_peek_byte(g+5)!=f ||
                     mem_peek_short(g+6)!=(kind==1?0x5aa5:((word>>8)|((word&255)<<8))))exit(71);
        }else{
            mem_poke_byte(g+6,0xa5);mem_poke_byte(g+7,0x5a);
            native_word(sp+3,kind?g:value);native_word(sp+6,word|0xab0000);
        }
        return !kind?flags_pc:kind==1?nz_pc:bc_pc;
    }
    i-=FLAG_TESTS;
    if(i<CLOCK_TESTS){
        unsigned kind=i>>8;
        i&=255;
        unsigned start=(unsigned[]){0,0x00ffffef,0x7fffffff,0xffffffff}[i%4];
        unsigned cycles=i*65537u,refresh=i*13+57;
        if(check){
            unsigned actual=mem_peek_long(g+36)|((unsigned)mem_peek_byte(g+39)<<24);
            unsigned fast=mem_peek_long(count_addr)|((unsigned)mem_peek_byte(count_addr+3)<<24);
            if(actual!=start+(kind==2?0:cycles) || fast!=~start+(kind?cycles:0) ||
               mem_peek_byte(g+27)!=(kind?i:((i&128)|((i+refresh)&127))))exit(72);
        }else{
            mem_poke_byte(g+27,i);native_word(g+36,start);mem_poke_byte(g+39,start>>24);
            native_word(count_addr,~start);mem_poke_byte(count_addr+3,(~start)>>24);
            native_word(sp+3,kind==2?cycles:g);
            native_word(sp+6,kind==1?cycles:refresh);native_word(sp+9,cycles);
        }
        return kind==2?fast_count_pc:kind==1?account_pc:charge_pc;
    }
    i-=CLOCK_TESTS;
    if(i<BUS_TESTS){
        unsigned slot=i/8,offset=(unsigned[]){0,1,0x3ffe,0x3fff}[(i/2)%4];
        unsigned value=0xd1+i;
        if(check){
            if((i&1?mem_peek_byte(ram+offset):cpu.registers.A)!=value)exit(73);
        }else{
            for(unsigned j=0;j<4;j++){
                native_word(rdbase+3*j,j==slot?ram:ram+16384);
                native_word(write_base+3*j,j==slot?ram:ram+16384);
            }
            mem_poke_byte(ram+offset,i&1?0:value);
            mem_poke_byte(ram+16384+offset,0);
            native_word(sp+3,0xee0000|(slot<<14)|offset);native_word(sp+6,value);
        }
        return i&1?write_pc:read_pc;
    }
    i-=BUS_TESTS;
    unsigned n=i%10+1,first=(i/10&1)?64-n:0;
    unsigned initial=i/10==3?0xffffffff:0x00fffffa;
    unsigned carry=i/10&1,mask=i&2?0x35:0x98;
    if(!check){
        native_word(sp+3,128+first);native_word(sp+6,ram);native_word(sp+9,ram+256);
        native_word(sp+12,mask);native_word(sp+15,carry);native_word(sp+18,n);
        native_word(lwrites,initial);mem_poke_byte(lwrites+3,initial>>24);
        mem_poke_byte(ldirty,0);
    }else if(mem_peek_byte(lx)!=first+n-1 || mem_peek_byte(ly)!=0 ||
             mem_peek_byte(cmd_addr)!=32 || mem_peek_byte(ldirty)!=(n>1) ||
             (mem_peek_long(lwrites)|((unsigned)mem_peek_byte(lwrites+3)<<24))!=initial+12*n)exit(74);
    for(unsigned row=0;row<64;row++){
        bool active=row>=first && row<first+n;
        if(check){
            if(mem_peek_byte(lrows+row)!=(active && row!=first))exit(75);
        }else mem_poke_byte(lrows+row,0);
        for(unsigned j=0;j<12;j++){
            unsigned at=row*12+j,k=at-first*12;
            uint8_t x=at*17,y=at*9+1,new_byte=((x^y)&mask)^y;
            uint8_t a=at,b=at+13,d=new_byte^(row!=first);
            if(!check){
                if(active){mem_poke_byte(ram+k,x);mem_poke_byte(ram+256+k,y);}
                mem_poke_byte(fb+at,a);mem_poke_byte(prev+at,b);mem_poke_byte(older+at,d);
            }else if(mem_peek_byte(fb+at)!=(active?new_byte:a) ||
                     mem_peek_byte(prev+at)!=(active?a:b) ||
                     mem_peek_byte(older+at)!=(active?b:d))exit(76);
        }
        if(active){unsigned next=mask&1;mask=(mask>>1)|(carry<<7);carry=next;}
    }
    return stream_pc;
}
static void native_case(void){
    static unsigned row,mask,flags,room,changed,probe_slot,probe_id;
    static unsigned counter_at,expected,read_value,is_out;
    static unsigned char planes[3][14];
    const unsigned bases[]={fb,prev,older};
    unsigned ram=mem_peek_long(rdbase+9);
    unsigned i=native_index;
    static unsigned saved_ram;
    enum { PREVIOUS=PLANS+SPANS+PROBES+PORT_CASES+SCANS+LCD_CASES };
    if(!i){stack_top=cpu.registers.SPL-128;saved_ram=ram;}
    else{
        if(cpu.registers.SPL!=stack_top+3)exit(80);
        if(i>PREVIOUS)helper_case(i-PREVIOUS-1,stack_top,saved_ram,true);
        else if(i<=PLANS){
            if(mem_peek_byte(ram+4)!=row || mem_peek_byte(ram+7)!=mask ||
               mem_peek_byte(ram+5)!=flags || cpu.registers.HL!=room){
                fprintf(stderr,"Row plan mismatch at %u\n",i-1);
                exit(81);
            }
        }else if(i<=PLANS+SPANS){
            for(unsigned b=0;b<3;b++)for(unsigned j=0;j<14;j++){
                if(mem_peek_byte(bases[b]+j)!=planes[b][j]){
                    fprintf(stderr,"LCD mismatch at %u plane %u byte %u\n",i-1,b,j);
                    exit(82);
                }
            }
            if((cpu.registers.A!=0)!=changed)exit(83);
        }else if(i<=PLANS+SPANS+PROBES){
            if((cpu.registers.A!=0)!=changed)exit(84);
            if(mem_peek_long(probe_slot)!=(probe_id&0xffffff) ||
               mem_peek_byte(probe_slot+3)!=(probe_id>>24))exit(87);
        }else if(i<=PLANS+SPANS+PROBES+PORT_CASES){
            unsigned count=mem_peek_long(counter_at)|(unsigned)mem_peek_byte(counter_at+3)<<24;
            if(count!=expected || mem_peek_byte(g+4)!=read_value ||
               mem_peek_short(g)!=0xd902 || cpu.registers.HL ||
               mem_peek_byte(g+5)!=0xa5 || (is_out && mem_peek_byte(key_row)!=read_value)){
                fprintf(stderr,"Port dispatch mismatch at %u, count %u vs %u\n",i-1,count,expected);
                exit(85);
            }
        }else if(i>PLANS+SPANS+PROBES+PORT_CASES+SCANS){
            lcd_port_case(i-PLANS-SPANS-PROBES-PORT_CASES-SCANS-1,stack_top,ram,true);
        }else if(mem_peek_short(decimal_pc)!=expected ||
                 mem_peek_short(decimal_pc+2) || mem_peek_short(decimal_pc+4)){
            fprintf(stderr,"Decimal discovery mismatch at case %u, got %04x expected %04x\n",
                    i-PLANS-SPANS-PROBES-PORT_CASES-1,mem_peek_short(decimal_pc),expected);
            exit(86);
        }
    }
    if(i==PREVIOUS+HELPERS){
        fprintf(stderr,"%u CPU, bus and row checks passed\n",HELPERS);
        fprintf(stderr,"LCD data cases passed: %u\n",LCD_CASES);
        fprintf(stderr,"Decimal scanner checks passed: %u\n",SCANS);
        fprintf(stderr,"Native checks passed: %u plans, %u LCD spans, %u loop probes, %u port cases\n",
                PLANS,SPANS,PROBES,PORT_CASES);
        exit(0);
    }
    unsigned sp=stack_top,entry;
    native_word(sp,frame);
    if(i>=PREVIOUS)entry=helper_case(i-PREVIOUS,sp,saved_ram,false);
    else if(i<PLANS){
        static const unsigned budgets[]={1990,2984,2985,3981,6965,8955,9950,10000};
        entry=plan_pc;
        mask=i&255;flags=(i>>8)&1;row=(i&8)?190:128;
        room=budgets[i/512];
        mem_poke_byte(ram+4,row);mem_poke_byte(ram+5,flags);
        mem_poke_byte(ram+7,mask);
        native_word(sp+3,ram);native_word(sp+6,room);
        while(room>=995 && row<192){
            unsigned next=(mask>>1)|(flags<<7);
            if(next==255)break;
            flags=mask&1;mask=next;row++;room-=995;
        }
    }else if(i<PLANS+SPANS){
        entry=span_pc;
        unsigned k=i-PLANS,count=1+k%12,gray=(k/12)&1;
        unsigned clean=(k/24)&1,m=(k/48)*37&255;
        changed=!clean;
        for(unsigned b=0;b<3;b++)for(unsigned j=0;j<14;j++)
            planes[b][j]=(unsigned char)(k+b*49+j*11);
        for(unsigned j=0;j<count;j++){
            unsigned x=(j*17+k)&255,y=(j*91+31)&255;
            unsigned pixel=((x^y)&m)^y;
            mem_poke_byte(ram+j,x);mem_poke_byte(ram+32+j,y);
            planes[gray?2:0][1+j]=pixel^(!clean && j==count-1);
        }
        for(unsigned b=0;b<3;b++)for(unsigned j=0;j<14;j++)
            mem_poke_byte(bases[b]+j,planes[b][j]);
        for(unsigned j=1;j<=count;j++){
            unsigned x=mem_peek_byte(ram+j-1),y=mem_peek_byte(ram+31+j);
            if(gray){planes[2][j]=planes[1][j];planes[1][j]=planes[0][j];}
            planes[0][j]=((x^y)&m)^y;
        }
        unsigned args[]={ram,ram+32,m,1,count,gray};
        for(unsigned j=0;j<6;j++)native_word(sp+3+3*j,args[j]);
    }else if(i<PLANS+SPANS+PROBES){
        entry=probe;
        unsigned k=i-PLANS-SPANS,id=0x12345678;
        if(k<42){
            unsigned slot=cache+46*(((id+41)^id)&31);
            native_word(slot,id);mem_poke_byte(slot+3,id>>24);mem_poke_byte(slot+4,41);
            for(unsigned j=0;j<41;j++){
                mem_poke_byte(slot+5+j,j+1);
                mem_poke_byte(ram+j,(j+1)^(j==k));
            }
            changed=k<41;
        }else{
            /* Two synthetic 41-byte patterns share slot 23. Exercise
             * cold insertion, replacement, a hit, a byte edit and reuse. */
            unsigned start=(k==42 || k==46)?0:32;
            id=2166136261u;
            changed=k==45;
            for(unsigned j=0;j<41;j++){
                id=(id^(start+j))*16777619u;
                mem_poke_byte(ram+j,(start+j)^(changed && j==40));
            }
            if((((id+41)^id)&31)!=23)exit(88);
        }
        probe_id=id;probe_slot=cache+46*(((id+41)^id)&31);
        native_word(sp+3,ram);native_word(sp+6,41);
        native_word(sp+9,id);native_word(sp+12,id>>24);
    }else if(i<PLANS+SPANS+PROBES+PORT_CASES){
        /* Run exactly IN or OUT. Cover every carry boundary in the
         * 32-bit port counters and check that OUT never counts a read. */
        static const unsigned initial[]={0x12345678,255,65535,0xffffff,0xffffffff};
        static const unsigned ports[]={0,9,0x45,1};
        unsigned k=i-PLANS-SPANS-PROBES,p=ports[k/5],value=initial[k%5];
        entry=fast_pc;
        is_out=p==1;
        mem_poke_byte(model_pc,is_out?0:5);
        mem_poke_byte(ram+0x1900,is_out?0xd3:0xdb);
        mem_poke_byte(ram+0x1901,p);
        native_word(g,0xd900);
        read_value=0x73+k;
        mem_poke_byte(key_row,0);
        mem_poke_byte(g+4,is_out?read_value:0);
        mem_poke_byte(g+5,0xa5);
        if(!is_out)mem_poke_byte(p?latches+p:link_data,read_value);
        counter_at=counters+4*p;
        native_word(counter_at,value);mem_poke_byte(counter_at+3,value>>24);
        expected=value+!is_out;
        native_word(sp+3,g);native_word(sp+6,-11);
    }else if(i>=PLANS+SPANS+PROBES+PORT_CASES+SCANS){
        lcd_port_case(i-PLANS-SPANS-PROBES-PORT_CASES-SCANS,sp,ram,false);
        entry=fast_pc;
    }else{
        unsigned k=i-PLANS-SPANS-PROBES-PORT_CASES;
        unsigned off=k==63?16384-58:0x157;
        for(unsigned j=0;j<16384;j++)mem_poke_byte(ram+j,0);
        native_word(page_ptr,ram);
        decimal_program(ram,off,k!=60,k);
        if(k==61)mem_poke_byte(ram+off+2,6);
        if(k==62)mem_poke_byte(ram+off+3,0xc1);
        expected=(k==59 || k==60 || k==63)?off+2:0;
        entry=scan_pc;
    }
    native_index++;
    cpu.registers.SPL=sp;
    cpu_flush(entry,true);
}
