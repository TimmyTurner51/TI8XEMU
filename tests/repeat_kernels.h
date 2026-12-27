/* Exercise the actual linked native helpers after the last CPU case.
 * Reuse the test image's guest RAM. Return to the frame hook with an
 * isolated stack, without executing another guest instruction. */
static unsigned plan_pc,span_pc,fb,prev,older,probe,cache;
static unsigned native_index,stack_top;
static unsigned fast_pc,model_pc,counters,latches,link_data,key_row;
enum { PORT_CASES=20 };
enum { PLANS=512*8, SPANS=12*2*2*8, PROBES=42 };
static void native_word(unsigned at,unsigned value){
    for(unsigned j=0;j<3;j++)mem_poke_byte(at+j,value>>(8*j));
}
static void native_case(void){
    static unsigned row,mask,flags,room,changed;
    static unsigned counter_at,expected,read_value,is_out;
    static unsigned char planes[3][14];
    const unsigned bases[]={fb,prev,older};
    unsigned ram=mem_peek_long(rdbase+9);
    unsigned i=native_index;
    if(!i)stack_top=cpu.registers.SPL-128;
    else{
        if(cpu.registers.SPL!=stack_top+3)exit(80);
        if(i<=PLANS){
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
        }else{
            unsigned count=mem_peek_long(counter_at)|(unsigned)mem_peek_byte(counter_at+3)<<24;
            if(count!=expected || mem_peek_byte(g+4)!=read_value ||
               mem_peek_short(g)!=0xd902 || cpu.registers.HL ||
               mem_peek_byte(g+5)!=0xa5 || (is_out && mem_peek_byte(key_row)!=read_value)){
                fprintf(stderr,"Port dispatch mismatch at %u, count %u vs %u\n",i-1,count,expected);
                exit(85);
            }
        }
    }
    if(i==PLANS+SPANS+PROBES+PORT_CASES){
        fprintf(stderr,"Native checks passed: %u plans, %u LCD spans, %u loop probes, %u port cases\n",
                PLANS,SPANS,PROBES,PORT_CASES);
        exit(0);
    }
    unsigned sp=stack_top,entry;
    native_word(sp,frame);
    if(i<PLANS){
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
        unsigned slot=cache+46*((id^(id>>18))&63);
        native_word(slot,id);mem_poke_byte(slot+3,id>>24);mem_poke_byte(slot+4,41);
        for(unsigned j=0;j<41;j++){
            mem_poke_byte(slot+5+j,j+1);
            mem_poke_byte(ram+j,(j+1)^(j==k));
        }
        changed=k<41;
        native_word(sp+3,ram);native_word(sp+6,41);
        native_word(sp+9,id);native_word(sp+12,id>>24);
    }else{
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
    }
    native_index++;
    cpu.registers.SPL=sp;
    cpu_flush(entry,true);
}
