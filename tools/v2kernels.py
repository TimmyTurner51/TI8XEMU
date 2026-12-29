"""Native fast-core entries for jit-v2. All matches use current instruction bytes."""


def kernels(emit):
    # Taken branch after OR A. Preserve parity and take X/Y from A.
    emit('public _v2_or_exit','_v2_or_exit:',
         'ld (ix+24),e','ld (ix+25),d','push af','pop de',
         'xor e','and $28','xor e','ld (ix+5),a','jr v2_bit_commit')

    # Compiled indexed BIT exits keep A/Z from the final AND, DE is
    # its guest address, BC is the continuation, H/L are M1/T deltas.
    # Use the high effective address for undocumented X/Y, even when
    # the signed displacement crosses a 256-byte boundary.
    emit('public _v2_bit_exit','_v2_bit_exit:',
         'ld (ix+24),e','ld (ix+25),d','jr z,v2_bit_zero',
         'and $80','or $10','jr v2_bit_flags','v2_bit_zero:','ld a,$54',
         'v2_bit_flags:','ld e,a','ld a,d','and $28','or e','ld e,a',
         'ld a,(ix+5)','and 1','or e','ld (ix+5),a',
         'v2_bit_commit:','ld a,(ix+27)','add a,h','ld (ix+27),a',
         'ld de,0','ld e,l','add iy,de','jp c,_jit_done','jp _jit_next')

    # BC holds PC+1 and HL points to the opcode. Only look beyond the
    # four-byte fetch window in an interior, directly mapped code bank.
    # A negative budget with IYH != ff leaves at least 257 guest ticks.
    def entry(tag, slow):
        emit('public _v2_'+tag, '_v2_'+tag+':','exx',
             'ld a,iyh','inc a','jp z,'+slow,
             'ld a,c','or a','jp z,'+slow,
             'ld a,b','and $3F','cp $3F','jp z,'+slow,
             'ld a,(fd_gate)','cp $D2','jp nz,'+slow)

    # LD A,(nn) / OR A / branch. The native condition survives until
    # the branch decision. F is reconstructed once on the outgoing edge.
    entry('test','op_3a')
    emit('inc hl','inc hl','inc hl','ld a,(hl)','cp $B7','jr z,v2_test_read',
         'dec hl','dec hl','dec hl','jp op_3a',
         'v2_test_read:','dec hl','ld de,0','ld d,(hl)','dec hl','ld e,(hl)',
         'inc hl','inc hl','inc hl','push hl','call read','pop hl',
         'ld (ix+4),a','ld e,a','inc bc','inc bc','inc bc',
         'exx','inc d','inc d','ld c,17','add iy,bc','exx','ld d,0','jp v2_logic')

    # Device latches are stable between scheduler events. Sample once
    # per iteration, preserving all four bytes of the port read count.
    # Only installed on CSE with normal device mappings.
    entry('input','op_db')
    emit('inc hl','inc hl','ld a,(hl)','dec hl','cp $E6','jr nz,v2_in_miss',
         'v2_sample:','ld a,(hl)','or a','jr z,v2_in_link','cp 9','jr z,v2_in_9',
         'cp $45','jr z,v2_in_45','v2_in_miss:','dec hl','jp op_db')
    for name,port,addr in [('link',0,'_g_link_data'),('9',9,'_g_portreg+9'),('45',69,'_g_portreg+69')]:
        emit('v2_in_'+name+':','exx',f'ld hl,_g_port_reads+{port*4}',
             'call count_in',f'ld a,({addr})','exx','jr v2_mask')
    emit('v2_mask:','inc hl','inc hl','and (hl)','inc hl','ld (ix+4),a','ld e,a',
         'inc bc','inc bc','inc bc','exx','inc d','inc d','ld c,18','add iy,bc','exx',
         'ld d,$10','ld a,(hl)','cp $FE','jr nz,v2_logic',
         # An immediate CP overwrites AND's flags. On Z80 its X/Y come
         # from the operand, not the difference or masked accumulator.
         'inc hl','ld a,e','cp (hl)','push af','pop de','ld a,(hl)','xor e',
         'and $28','xor e','ld (ix+5),a','inc bc','inc bc','inc hl',
         'exx','inc d','ld c,7','add iy,bc','exx',
         'ld a,(hl)','cp $18','jp nz,next_op','inc bc','jp op_18',
         'v2_logic:','ld a,(hl)','cp $28','jr z,v2_z','cp $20','jr z,v2_nz',
         'cp $CA','jr z,v2_jz','cp $C2','jr z,v2_jnz','jp v2_materialize',
         'v2_jz:','ld a,e','or a','jr z,v2_absolute','jr v2_advance',
         'v2_jnz:','ld a,e','or a','jr z,v2_advance',
         'v2_absolute:','inc hl','ld c,(hl)','inc hl','ld b,(hl)','jr v2_abs_done',
         'v2_advance:','inc bc','inc bc','inc bc','v2_abs_done:','ld a,10','jp v2_edge',
         'v2_z:','ld a,e','or a','jr z,v2_relative','jr v2_skip',
         'v2_nz:','ld a,e','or a','jr z,v2_skip',
         # A taken JR -6 returns to the IN without touching dispatch.
         # Skip flag materialization only when the next AND is certain
         # to execute. Inputs here cannot change mapping or raise IRQs.
         'v2_relative:','inc hl','ld a,d','or a','jr z,v2_branch',
         'ld a,(hl)','cp $FA','jr nz,v2_branch','ld a,iyh','inc a','jr z,v2_branch',
         'exx','inc d','ld c,12','add iy,bc','exx',
         'dec bc','dec bc','dec bc','dec hl','dec hl','dec hl','dec hl','jp v2_sample',
         'v2_branch:','ld a,(hl)','inc bc','inc bc','ld l,a',
         'add a,a','sbc a,a','ld h,a','add.sis hl,bc','ld b,h','ld c,l',
         'ld a,12','jp v2_edge','v2_skip:','inc bc','inc bc',
         # A second test after an untaken relative branch often skips
         # a conditional call. Retain Z and carry in the native path.
         # If BIT will clear Z, let the normal CALL handler see it.
         'inc hl','inc hl','ld a,(hl)','cp $CB','jr nz,v2_short',
         'inc hl','ld a,(hl)','and $C7','cp $47','jr nz,v2_short',
         'ld a,(hl)','dec a','inc hl','ld l,(hl)','ld h,a',
         'ld a,l','cp $C4','jr nz,v2_short',
         'ld a,h','exx','ld c,a','ld hl,bit_table','add hl,bc',
         'ld a,(hl)','exx','and e','jr nz,v2_short',
         'ld a,e','and $28','or $54','ld (ix+5),a',
         'ld hl,5','add hl,bc','ld b,h','ld c,l',
         'exx','ld a,4','add a,d','ld d,a','ld c,25','add iy,bc','exx','jp next_op',
         'v2_short:','ld a,7',
         'v2_edge:','exx','inc d','ld c,a','add iy,bc','exx',
         'v2_materialize:','ld a,e','or a','push af','pop hl','xor l','and $28',
         'xor l','or d','ld (ix+5),a','jp next_op')

    # LDI / LD A,B / OR C. Only the final logical flags are observable.
    # All four bytes are in the fetch window, even at a page boundary.
    # Restrict the write to direct RAM and exclude aliasing code pages.
    emit('public _v2_ed','_v2_ed:','exx','inc hl','ld a,(hl)','inc.sis bc',
         'cp $5B','jp z,ed_91','cp $B0','jp z,short_ldir',
         'cp $A0','jp nz,ed_tail','ld a,b','cp $1A','jp z,copy_decimal','inc hl','ld a,(hl)','cp $78','jr nz,v2_ed_three',
         'inc hl','ld a,(hl)','cp $B1','jr nz,v2_ed_three',
         'ld a,b','sub (ix+8)','and $3F','cp 2','jr c,v2_ed_three',
         'cp $3F','jr z,v2_ed_three','ld a,(ix+8)','and $C0','cp $80','jr nz,v2_ed_three',
         'ld de,(_fast_write_bias+6)','ld a,d','or e','jr z,v2_ed_three',
         'ld a,iyh','inc a','jr nz,v2_move',
         'v2_ed_three:','jp one_ldi',
         'v2_move:','ld de,0','ld d,(ix+10)','ld e,(ix+11)','call read',
         'inc.sis de','ld (ix+10),d','ld (ix+11),e',
         'ld de,0','ld d,(ix+8)','ld e,(ix+9)','ld hl,(_fast_write_bias+6)',
         'add hl,de','ld (hl),a','inc.sis de','ld (ix+8),d','ld (ix+9),e',
         'ld d,(ix+6)','ld e,(ix+7)','dec.sis de','ld (ix+6),d','ld (ix+7),e',
         'ld a,d','or e','ld (ix+4),a','call cold_flags',
         'inc.sis bc','inc.sis bc','exx','ld a,4','add a,d',
         'ld d,a','ld c,24','add iy,bc','exx','jp next_op')

def dirty_gray(emit):
    # The streaming blend marks the left (2) and right (4) halves.
    # Ordinary port writes or scrolls use 1 and invalidate both.
    # Keep the two replicated rows aligned even for a 144-byte span.
    emit('public _fast_dirty_gray','_fast_dirty_gray:',
         'xor a','ld (_g_dirty),a','ld hl,_g_row_dirty','ld bc,$4000',
         'gray_scan:','ld a,(hl)','or a','jp z,gray_skip','ld (hl),0','push hl','push bc',
         'ld b,a','ld a,(_g_z)','ld e,a','ld a,c','sub e','and 63',
         'ld hl,12','ld h,c','mlt hl','ex de,hl',
         'bit 0,b','jr nz,gray_full','bit 1,b','jr nz,gray_left',
         'ld hl,6','add hl,de','ex de,hl',
         'ld c,144','jr gray_half','gray_left:','bit 2,b','jr nz,gray_full',
         'ld c,0','gray_half:','ld b,6','jr gray_start',
         'gray_full:','ld bc,$0c00','gray_start:',
         'ld hl,_lcd_older','add hl,de','push hl',
         'ld hl,_lcd_prev','add hl,de','push hl',
         'ld hl,_g_fb','add hl,de','push hl',
         'ld hl,240','ld h,a','mlt hl','add hl,hl','add hl,hl','ld de,$D41E10',
         'add hl,de','ld a,b','ld b,0','add hl,bc','push hl',
         'call gray_width','pop hl','pop bc','pop bc','pop bc',
         # DE is one past the expanded span. Subtract its start to get
         # the exact copy length. The third row is 640 bytes from HL.
         'push hl','ex de,hl','or a','sbc hl,de','push hl','pop bc',
         'ld hl,320','add hl,de','ex de,hl','push bc','ldir',
         'pop bc','pop hl','push hl','ld de,640','add hl,de','ex de,hl',
         'pop hl','ldir','pop bc','pop hl',
         'gray_skip:','inc hl','inc c','dec b','jp nz,gray_scan','ret')
