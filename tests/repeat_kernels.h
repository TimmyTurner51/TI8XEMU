/* Exercise the actual linked native helpers after the last CPU case.
 * Reuse the test image's guest RAM. Return to the frame hook with an
 * isolated stack, without executing another guest instruction. */
static unsigned plan_pc,span_pc,fb,prev,older,probe,cache;
static unsigned native_index,stack_top;
enum { PLANS=512*8, SPANS=12*2*2*8, PROBES=42 };
static void native_word(unsigned at,unsigned value){
    for(unsigned j=0;j<3;j++)mem_poke_byte(at+j,value>>(8*j));
}
static void native_case(void){
    static unsigned row,mask,flags,room,changed;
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
        }else if((cpu.registers.A!=0)!=changed)exit(84);
    }
    if(i==PLANS+SPANS+PROBES){
        fprintf(stderr,"Native checks passed: %u plans, %u LCD spans, %u loop probes\n",
                PLANS,SPANS,PROBES);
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
    }else{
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
    }
    native_index++;
    cpu.registers.SPL=sp;
    cpu_flush(entry,true);
}
