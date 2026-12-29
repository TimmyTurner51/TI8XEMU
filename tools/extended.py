"""Hot interrupt, bit and extended opcodes for gen_fast.py."""

def extras(emit, end, load, save, flags):
    emit('extern _mem_out','extern _g_int_line')
    for name in ('bank_a_page','flash_unlocked','portreg','port21','link_data','mem_mode',
                 'page_ptr','rdbase','wrbase','map_gen'):
        emit('extern _g_'+name)
    # IRQ sources are only asserted at scheduler boundaries. When none
    # is pending, handle EI's one-instruction delay only if the slice ends.
    emit('do_di:', 'xor a','ld (ix+28),a','ld (ix+29),a')
    end(4)
    emit('do_ei:', 'ld a,(_g_int_line)','or a','jp z,ei_clear',
         'inc hl','ld a,(hl)','cp $C9','jp nz,fallback',
         # With a pending IM1 interrupt and room for EI and RET, the
         # interrupt pushes the just-popped return PC to the same stack
         # bytes. No other device or instruction can observe the pop.
         'ld a,(ix+30)','cp 1','jr nz,ei_slow','lea hl,iy','ld de,14','add hl,de','jr c,ei_slow',
         'xor a','ld (ix+28),a','ld (ix+29),a','ld (ix+33),a',
         'ld a,(ix+35)','cp 8','jr nc,irq_depth','inc (ix+35)','irq_depth:',
         'inc (ix+44)','jr nz,irq_inc','inc (ix+45)','jr nz,irq_inc','inc (ix+46)',
         'jr nz,irq_inc','inc (ix+47)','irq_inc:', 'inc (ix+27)','inc (ix+27)',
         'ld bc,$38','jp done_27',
         'ei_slow:', 'ld (ix+28),1','ld (ix+29),1','inc (ix+27)','ld de,4','add iy,de','jr c,ei_stop',
         'call stack_pop','ld b,d','ld c,e','inc (ix+27)','ld de,10','add iy,de','jp finished',
         'ei_clear:',
         'ld (ix+28),1','ld (ix+29),1','inc (ix+27)',
         'ld de,4','add iy,de','jp nc,next_op',
         'ei_stop:', 'ld (ix+32),1','jp finished')
    # Port 03 masks and acknowledges pending bits together, so OUT
    # cannot assert an interrupt. Only direct flash mappings bypass C.
    emit('op_out:', 'call fetch','ld e,a','ld a,(_model)','or a','ld a,e','jp nz,out_model','cp 6','jr z,out_bank',
         # Port 01 only changes the keyboard row latch.
         'dec a','jr nz,out_other','ld a,(ix+4)','ld (_g_keypad_row),a','jp done_11',
         'out_other:','inc a','jp out_device','out_bank:',
         'bit 7,(ix+4)','jp nz,out_device','ld a,(_g_mem_mode)','or a','ld a,6','jp nz,out_device',
         'ld a,(_g_bank_a_page)','cp (ix+4)','jp z,done_11',
         'ld hl,3','ld h,(ix+4)','page_direct:','mlt hl','ld de,_g_page_ptr','add hl,de',
         'ld hl,(hl)','ld a,h','or l','ld a,6','jp z,out_device',
         'ld a,(ix+4)','ld (_g_bank_a_page),a','commit_a:',
         'ld (_g_rdbase+3),hl','ld de,-16384','add hl,de','ld (_fast_read_bias+3),hl',
         'ld hl,0','ld (_fast_limit),hl','ld (_fast_write_bias+3),hl','ld (_g_wrbase+3),hl',
         'ld hl,_g_map_gen','inc (hl)','jp nz,done_11','inc hl','inc (hl)','jp nz,done_11',
         'inc hl','inc (hl)','jp nz,done_11','inc hl','inc (hl)','jp done_11',
         'out_device:', 'or a','jp z,index_back','cp $10','jp z,t6_cmd','cp $11','jp z,t6_write',
         'out_generic:', 'dec.sis bc','dec.sis bc','ld hl,_g_dbg_cur_pc','ld (hl),c','inc hl','ld (hl),b',
         'inc.sis bc','inc.sis bc','ld e,a','ld d,(ix+4)',
         'push bc','push iy','push ix','ld l,d','push hl','push de',
         'call _mem_out','pop de','pop hl','pop ix','pop iy','pop bc')
    end(11)
    # CSE bank A uses bit 0 of port 0E above its 7 low flash bits.
    # Unchanged upper bits need only latch the value for readback.
    # Fall back to the memory bus for RAM, paired banks, diagnostics
    # involving programmed pages, and split pages. The high bit can also change independently.
    emit('out_model:', 'ld a,(_model)','cp 5','ld a,e','jp nz,out_generic',
         'and $FE','cp 16','jp z,cse_lcd','ld a,e',
         'cp 14','jp z,upper_a','cp 15','jp z,upper_b','cp 5','jr z,cse_out5','cp 7','jp z,cse_out7','cp 6','jp nz,out_generic',
         # Share the guarded BootFree RAM-copy decision with the interpreter.
         'ld a,b','cp $81','jr nz,cse_out6','ld a,c','cp 8','jp z,index_back',
         'cse_out6:','extern _cse_window','ld a,(_cse_window)','or a','ld a,6','jp nz,out_generic',
         'bit 7,(ix+4)','jp nz,out_generic','ld a,(_g_mem_mode)','or a','ld a,6','jp nz,out_generic',
         'ld a,(_g_bank_a_page)','cp (ix+4)','jp z,done_11',
         'ld a,(_g_portreg+14)','rrca','and $80','or (ix+4)','ld hl,3','ld h,a','jp page_direct',
         'cse_out5:','ld a,(_g_mem_mode)','or a','ld a,5','jp nz,out_generic',
         'ld a,(_g_bank_c_sel)','xor (ix+4)','and 3','ld a,5','jp nz,out_generic',
         'ld a,(ix+4)','ld (_g_bank_c_sel),a','jp done_11',
         'cse_lcd:','bit 0,e','jp z,cse_lcd_c',
         'ld a,(ix+4)','inc a','jr nz,cse_lcd_fast',
         'ld a,iyh','inc a','jr z,cse_lcd_fast',
         'inc hl','ld a,(hl)','cp $D3','jr nz,cse_lcd_fast',
         'inc hl','ld a,(hl)','cp 17','jr nz,cse_lcd_fast',
         'ld a,b','and $3F','jr nz,cse_lcd_p','ld a,c','cp 3','jr c,cse_lcd_fast',
         'cse_lcd_p:','dec hl','dec hl','dec hl','dec hl','ld a,(hl)','cp $3D','jp z,index_back','inc a','jp z,index_back',
         'cse_lcd_fast:',
         'extern _half','extern _hi','extern _select_reg',
         'extern _x','extern _y','extern _color_row_y','extern _color_x_lim','extern _color_row_ptr',
         'ld a,(_half)','or a','jr nz,cse_lcd_lo',
         'ld a,(ix+4)','ld (_hi),a','ld a,1','ld (_half),a','jp done_11',
         'cse_lcd_lo:','ld a,(_select_reg)','cp $22','jr nz,cse_lcd_c17',
         'ld hl,(_y)','ld de,(_color_row_y)','or a','sbc.sis hl,de','jr nz,cse_lcd_c17',
         'ld hl,(_x)','ld de,(_color_x_lim)','or a','sbc.sis hl,de','jr nc,cse_lcd_c17',
         'ld de,0','ld hl,(_x)','ld e,l','ld d,h','ld hl,(_color_row_ptr)','add hl,de',
         'ld a,(_hi)','ld d,a','ld a,(ix+4)','rrca','rrca','rrca','and 3','ld e,a',
         'ld a,d','and 7','rlca','rlca','or e','ld e,a','ld a,d','and $E0','or e','ld (hl),a',
         'ld hl,_x','inc (hl)','jr nz,cse_lcd_xok','inc hl','inc (hl)','cse_lcd_xok:',
         'xor a','ld (_half),a','jp done_11',
         'cse_lcd_c17:','ld e,17',
         'cse_lcd_c:','ld l,(ix+4)','push bc','push iy','push ix','push hl','push de',
         'call _color_write','pop de','pop hl','pop ix','pop iy','pop bc','jp done_11',
         'cse_out7_bus:','ld a,7','jp out_generic',
         'cse_out7:','ld a,(_g_mem_mode)','or a','jr nz,cse_out7_bus',
         'bit 7,(ix+4)','jr z,cse_out7_bus','bit 7,b','jr nz,cse_out7_bus',
         'ld a,(fast_store_2)','cp $21','jr nz,cse_out7_bus',
         'ld e,0','ld a,(bank_fetch)','cp $21','jr nz,cse_out7_map',
         'ld a,b','and $3F','jr nz,cse_out7_rd','ld a,c','cp 2','jr c,cse_out7_map',
         'cse_out7_rd:','inc hl','ld e,(hl)',
         'cse_out7_map:','ld a,(_g_bank_b_sel)','ld d,a','ld a,(ix+4)','cp d','jr z,cse_out7_peek',
         'ld (_g_bank_b_sel),a','xor d','and $83','jr z,cse_out7_peek',
         'push de','ld hl,$D52C00','ld a,(ix+4)','and 3','rrca','rrca','add a,h','ld h,a',
         'ld (_g_rdbase+6),hl','ld (_g_wrbase+6),hl','ld de,-32768','add hl,de',
         'ld (_fast_read_bias+6),hl','ld (_fast_write_bias+6),hl',
         'ld (high_fetch+1),hl','ld (read_2+1),hl','ld (fast_store_2+1),hl','ld (fd_bias+1),hl',
         # The guard above requires an already writable RAM mapping.
         'ld (word_base_42+1),hl','ld (word_base_34+1),hl',
         'ld hl,(_g_map_gen)','inc hl','ld (_g_map_gen),hl','pop de',
         'cse_out7_peek:','ld a,iyh','inc a','jp z,done_11',
         'ld a,e','cp $7E','jr z,cse_out7_exit','cp $CB','jp nz,done_11',
         'cse_out7_exit:','exx','inc d','ld c,11','add iy,bc','exx','jp finished')
    # The lower seven bits and the port latch are independent. Do not
    # commit the latch before a failed lookup, the bus needs the old bit.
    emit('upper_a:', 'ld a,(_g_portreg+14)','xor (ix+4)','and 1','jr z,latch_a',
         'ld a,(_g_mem_mode)','or a','jr nz,upper_bus',
         'ld a,(_cse_window)','or a','jr nz,upper_bus',
         'ld a,(_g_bank_a_page)','bit 7,a','jr nz,upper_bus','ld e,a',
         'ld a,(ix+4)','rrca','and $80','or e','ld hl,3','ld h,a','mlt hl',
         'ld de,_g_page_ptr','add hl,de','ld hl,(hl)','ld a,h','or l','jr z,upper_bus',
         'ld a,(ix+4)','and 3','ld (_g_portreg+14),a','jp commit_a',
         'upper_bus:','ld a,14','jp out_generic',
         'latch_a:','ld a,(ix+4)','and 3','ld (_g_portreg+14),a','jp done_11')
    for port,label in ((15,'upper_b'),):
        emit(label+':',f'ld a,(_g_portreg+{port})','xor (ix+4)','and 1',
             'ld a,e','jp nz,out_generic','ld a,(ix+4)','and 3',f'ld (_g_portreg+{port}),a','jp done_11')
    for op,ins in [(7,'rlca'),(15,'rrca'),(23,'rla'),(31,'rra')]:
        emit(f'rot_{op}:')
        if op==31:
            emit('inc hl','ld a,(hl)','dec hl','cp $CB','jp z,rr_pair','rr_single:')
        emit('ld a,(ix+5)','rrca','ld a,(ix+4)',ins)
        if op!=31:emit('jr rot_done')
    emit('rot_done:','ld (ix+4),a','ld d,a','ld a,0','rla','ld e,a',
         'ld a,d','and $28','or e','ld e,a','ld a,(ix+5)','and $C4','or e','ld (ix+5),a',
         'inc (ix+27)','ld de,4','add iy,de','jp nc,linear_next','jp finished')
    from native import cb
    cb(emit,flags)

    emit('masks:', 'db 1,2,4,8,16,32,64,128')
    # Non-repeating block I/O to the ASIC register file. The device
    # still sees one ordered byte per instruction. Use the bus for reads.
    # Other ports may alter paging, IRQs or start an LCD burst.
    # OUTI reads the guest byte once. The T6A04 fast path and bus
    # fallback both consume L. Keep the CSE on its paired pixel path.
    emit('io_send:', 'ld a,(ix+7)','cp $11','jr nz,io_other',
         'ld a,(_model)','cp 5','jp z,index_back','io_lcd:')
    load(2)
    emit('call read','ld l,a','call t6_put','jp c,io_done','jp io_bus',
         'io_other:', 'and $F8','cp $18','jp nz,index_back')
    load(2)
    # Each OUTI shifts a single byte into the selected 32-bit latch.
    # A 24-bit ADL load/store moves its three surviving bytes. Only the
    # two tested devices use this direct path. Other models use mem_out.
    emit('extern _md','extern _md_pending',
         'call read','ld l,a','ld a,(ix+7)','cp $1E','jr nc,io_bus',
         'ld a,(_model)','or a','jr z,io_latch','cp 5','jr nz,io_bus',
         'io_latch:', 'ld a,l','ld de,0','ld e,(ix+7)','ld d,4','mlt de',
         'ld hl,_md-95','add hl,de','ld de,(hl)','dec hl','ld (hl),de',
         'inc hl','inc hl','inc hl','ld (hl),a',
         'ld a,1','ld (_md_pending),a','jp io_done',
         'io_bus:','ld e,(ix+7)','ld d,(ix+6)','dec d',
         'push bc','push iy','push ix','push hl','push de','call _mem_out',
         'pop de','pop hl','pop ix','pop iy','pop bc','jr io_done',
         'io_receive:', 'ld a,(ix+7)','and $FC','cp $1C','jp nz,index_back',
         'ld e,(ix+7)','ld d,(ix+6)',
         'push bc','push iy','push ix','push de','call _mem_in',
         'pop de','pop ix','pop iy','pop bc')
    load(2)
    emit('call fast_store','io_done:', 'inc (ix+11)','jr nz,io_hl_ok',
         'inc (ix+10)','io_hl_ok:', 'dec (ix+6)','ld a,$42','jr z,io_flags',
         'ld a,(ix+6)','and $A8','or 2','io_flags:', 'ld (ix+5),a','inc (ix+27)')
    # ED block I/O and LD DE,(nn) often feed ADD HL,DE. Fetch
    # again after I/O, since the bus may have switched banks. Only
    # inspect the next instruction in the interior of directly mapped high RAM.
    emit('inc (ix+27)','ld de,16','add iy,de','jp c,finished',
         'chain_add:','ld e,$19','chain_high:','ld a,b','sub $C0','cp $3F','jp nc,next_op',
         'ld hl,(_fast_write_bias+9)','ld a,h','or l','jp z,next_op',
         'add hl,bc','ld a,(hl)','cp e','jp nz,next_op','inc bc',
         'cp $11','jr z,push_de_try',
         # POP AF overwrites every ADD flag. Only omit them if POP
         # will start before the deadline. Keep the normal stack bus.
         'inc hl','ld a,(hl)','cp $F1','jp nz,op_19',
         'lea hl,iy','ld de,11','add hl,de','jp c,op_19',
         'chain_pop:','add iy,de','inc bc','inc (ix+27)')
    load(2,'hl',short=True)
    load(1,short=True)
    emit('add.sis hl,de')
    save(2,'hl')
    emit('jp restore_plain',
         # A preceding PUSH AF has retired. BC now points at the low
         # immediate. Finish LD DE and check time before the prefix.
         'push_de_try:','inc hl','ld de,(hl)')
    save(1)
    emit('inc bc','inc bc','inc (ix+27)','ld de,10','add iy,de','jp c,finished',
         'inc hl','inc hl','ld a,(hl)','cp $ED','jp nz,next_op',
         'ld a,(ix+7)','cp $11','jp z,stride_out','push_ed:','inc bc','jp do_ed')

    emit('do_ed:', 'call fetch','cp $5B','jp z,ed_91','cp $B0','jp z,short_ldir',
         'cp $A0','jp z,ed_160','ed_tail:','cp $52','jp z,ed_82','cp $A3','jp z,io_send','cp $A2','jp z,io_receive','cp $4D','jr nz,ed_other',
         'ld a,(_g_int_line)','or a','jp nz,index_back',
         'ld a,(ix+29)','ld (ix+28),a','ld a,(ix+35)','or a','jr z,no_depth','dec (ix+35)',
         'no_depth:', 'call stack_pop','ld b,d','ld c,e','inc (ix+27)')
    end(14)
    emit('ed_other:', 'cp $67','jp z,chain_rrd','cp $6F','jp nz,ed_rest',
         'ld a,b','cp $1C','jp z,chain_rld','one_rld:')
    load(2)
    # RLD cannot use a host RLD on a mapped ROM address. Rotate a
    # scratch byte and honor the guest write map.
    emit('call read','ld hl,scratch','ld (hl),a','ld a,(ix+4)','rld',
         'rr_save:','ld (ix+4),a','ld a,(hl)','call fast_store','inc (ix+27)','ld a,(ix+5)','and 1','ld e,a','ld a,(ix+4)','or a')
    flags()
    emit('ld a,(ix+5)','or e','ld (ix+5),a')
    end(18)
    emit('one_rrd:')
    load(2)
    emit('call read','ld hl,scratch','ld (hl),a','ld a,(ix+4)','rrd','jr rr_save')
    from native import short_ldir
    short_ldir(emit,load)
    emit('ed_rest:', 'cp $5F','jr nz,ed_more',
         'exx','ld a,d','exx','add a,(ix+27)','add a,2','and $7F','ld h,a','ld a,(refresh_top)','or h',
         'inc (ix+27)','jp ldai_common','ed_more:')
    for op in [0x42,0x4b,0x6a,0x62,0x4a,0x5a,0x72,0x7a,0x57,0x73,0x7b,0x56,0x53,0x43]:
        emit(f'cp {op}',f'jp z,ed_{op}')
    # OUT (C),r on the colour LCD does not change the bus or IRQ.
    # Preserve the scheduler-aware fill and restore kernels for the
    # ED 51/59 and ED 61/69 pairs when enough slice budget remains.
    # All other devices still use the byte bus.
    emit('and $C7','cp $41','jp nz,index_back','ld a,(hl)',
         'cp $51','jr z,ed_out_2','cp $61','jr z,ed_out_4',
         'rrca','rrca','rrca','and 7','ld l,0','cp 6','jr z,ed_out_bus',
         'ld de,0','ld e,a','cp 7','jr nz,ed_out_reg','ld l,(ix+4)','jr ed_out_bus',
         'ed_out_reg:','lea hl,ix+6','add hl,de','ld l,(hl)','jr ed_out_bus','extern _color_write')
    for i,offset in ((2,8),(4,10)):
        emit(f'ed_out_{i}:')
        ready=f'ed_out_single_{i}'
        emit('inc hl','ld a,(hl)','cp $ED','jr nz,'+ready,
             'inc hl','ld a,(hl)')
        if i==4:
            emit('cp $61','jr z,ed_out4_sep','cp $69','jr nz,'+ready,
                 'ld a,b','cp $80','jp nc,index_back',
                 'ld a,(bank_fetch)','cp $21','jp nz,index_back',
                 'ld a,c','sub 2','cp 252','jr nc,'+ready,
                 'inc hl','ld a,(hl)','cp $1B','jr z,ed_out4_go',
                 'cp $10','jr nz,'+ready,'ed_out4_go:')
        else:
            emit(f'cp {0x49+8*i}','jr nz,'+ready)
        emit('lea hl,iy','ld de,83','add hl,de','jp nc,index_back',ready+':')
        if i==4:
            emit('jr ed_out4_bus','ed_out4_sep:','ld a,iyh','inc a','jp nz,index_back','ed_out4_bus:')
        emit(f'ld l,(ix+{offset})','jr ed_out_bus')
    emit('ed_out_bus:','ld a,(_model)','cp 5','jp nz,index_back',
         'ld a,(ix+7)','and $FE','cp 16','jp nz,index_back',
         'push bc','push iy','push ix','push hl','ld e,(ix+7)','push de',
         'call _color_write','pop de','pop hl','pop ix','pop iy','pop bc','inc (ix+27)')
    end(12)
    for op in [0x4b,0x73,0x7b,0x5b,0x53,0x43]:
        emit(f'ed_{op}:','call fetch16')
        p=(op>>4)&3
        if op&8:
            emit(f'ed_ld_{op}:','call read16')
            save(p)
            emit('inc (ix+27)',f'ed_ld_end_{op}:')
            if op==0x5b:
                emit('inc (ix+27)','ld de,20','add iy,de','jp nc,chain_add','jp finished')
            else:
                end(20)
        else:
            hi,lo = [(6,7),(8,9),(10,11),(3,2)][p]
            emit(f'ld h,(ix+{hi})',f'ld l,(ix+{lo})','jp ed_store16')
    emit('ed_store16:','inc (ix+27)','push hl','ld a,l','call fast_store',
         'inc.sis de','pop hl','ld a,h','call fast_store')
    end(20)
    for p in range(4):
        for add in [0,1]:
            emit(f'ed_{66+16*p+8*add}:')
            if not add and p<2:emit(f'jit_sbc_{p}:')
            emit('inc (ix+27)')
            load(2,'hl',short=True);load(p,short=True)
            emit('ld a,(ix+5)','rrca',('adc' if add else 'sbc')+'.sis hl,de')
            if not add and p<2:
                save(2,'hl')
                emit('ld d,h')
                flags('d')
                emit(f'jit_sbc_end_{p}:')
                end(15)
            else:
                emit('jp ed_hl_done')
    emit('ed_hl_done:')
    save(2,'hl')
    emit('ld d,h')
    flags('d')
    end(15)
    emit('ed_86:', 'inc (ix+27)','ld (ix+30),1')
    end(8)
    emit('ed_87:', 'inc (ix+27)','ld a,(ix+26)','ldai_common:','ld (ix+4),a','or a',
         'jr nz,ldai','ld a,$40','jr ldai_save','ldai:', 'and $A8','ldai_save:','ld l,a','ld a,(ix+5)',
         'and 1','or l','bit 0,(ix+29)','jr z,no_pv','or 4','no_pv:','ld (ix+5),a')
    end(9)
    emit('ed_160:', 'ld a,b','cp $1A','jp z,copy_decimal','one_ldi:', 'inc (ix+27)')
    load(2)
    emit('call read','inc.sis de')
    save(2);load(1)
    emit('call fast_store','inc.sis de')
    save(1);load(0)
    emit('dec.sis de')
    save(0)
    emit('add a,(ix+4)','ld h,a','and 8','bit 1,h','jr z,ldi_xy','or $20',
         'ldi_xy:', 'ld l,a','ld a,d','or e','jr z,ldi_done','set 2,l',
         'ldi_done:', 'ld a,(ix+5)','and $C1','or l','ld (ix+5),a')
    end(16)


    from decimal_ops import decimal_ops
    emit('extern _decimal_pattern')
    decimal_ops(emit,load,save,flags)
