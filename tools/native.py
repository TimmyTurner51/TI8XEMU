"""eZ80 handlers for common register operations and bounded Z80 kernels."""
def cb(emit,flags):
    """Native CB space. Keep the guest address off the host instruction bus.
    Every computed jump indexes a closed table of fixed assembler labels."""
    emit('do_cb:', 'call fetch','ld e,a','cp $40','jp c,rotate_register',
         'cp $80','jp nc,cb_change','cp $7C','jp z,bit_h7',
         'bit_no_loop:','ld a,e','and 7','cp 6','jr z,cb_bit_mem',
         'cp 7','jr z,bit_acc','exx','ld c,a','lea hl,ix+6','add hl,bc','ld a,(hl)','exx','jr bit_value',
         'bit_acc:','ld a,(ix+4)','bit_value:','ld d,a','ld a,e',
         'exx','ld c,a','ld hl,cb_masks-64','add hl,bc','ld a,(hl)','inc d','exx',
         'and d','jr nz,bit_reg_set','ld a,$44','jr bit_reg_flags',
         'bit_reg_set:', 'and $80','bit_reg_flags:', 'or $10','ld l,a',
         'ld a,d','and $28','or l','ld l,a','ld a,(ix+5)','and 1','or l','ld (ix+5),a',
         'jp done_8',
         # BIT (HL) takes undocumented X/Y from WZ, not the operand.
         'cb_bit_mem:','ld a,e','exx','ld c,a','ld hl,cb_masks-64',
         'add hl,bc','ld a,(hl)','inc d','exx','push af',
         'ld de,0','ld d,(ix+10)','ld e,(ix+11)','call read','ld l,a',
         'pop af','and l','jr nz,cb_bit_one','ld a,$44','jr cb_bit_flags',
         'cb_bit_one:','and $80','cb_bit_flags:','or $10','ld l,a',
         'ld a,(ix+25)','and $28','or l','ld l,a','ld a,(ix+5)','and 1',
         'or l','ld (ix+5),a','jp done_12',
         # The high half of the mask table supplies complemented masks
         # for RES and positive masks for SET. Neither touches guest F.
         'cb_change:','exx','ld c,a','ld hl,cb_masks-64','add hl,bc',
         'ld e,(hl)','inc d','and 7','cp 6','jr z,cb_change_mem',
         'lea hl,ix+4','jr nc,cb_change_reg','ld b,0','push bc','ld c,a',
         'inc hl','inc hl','add hl,bc','pop bc',
         'cb_change_reg:','bit 6,c','ld a,e','jr z,cb_clear_reg',
         'or (hl)','jr cb_save_reg','cb_clear_reg:','and (hl)',
         'cb_save_reg:','ld (hl),a','exx','jp done_8',
         'cb_change_mem:','bit 6,c','ld a,e','exx','push af','ld de,0',
         'ld d,(ix+10)','ld e,(ix+11)','call read','ld l,a','pop af',
         'jr z,cb_clear_mem','or l','jr cb_store','cb_clear_mem:','and l',
         'cb_store:','call fast_store','jp done_15',
         'cb_masks:')
    for op in range(64,256,8):
        mask=1<<((op>>3)&7)
        emit('db '+','.join([str(mask^255 if 128<=op<192 else mask)]*8))

    # Use eZ80 rotate and shift instructions with an explicit carry input.
    # Keep hot rl/rr/sla/srl register shifts inline; share cold rlc/rrc/sra/sll
    # and (HL) memory shifts via 8-op dispatch.
    emit('rotate_register:','exx','ld c,a','ld hl,cb_shifts','add hl,bc',
         'add hl,bc','add hl,bc','ld hl,(hl)','jp (hl)','cb_shifts:')
    for i in range(0,64,8):
        row=[]
        for op in range(i,i+8):
            if (op&7)==6: row.append('sh_mem')
            elif (op>>3) in (2,3,4,7): row.append(f'shift_{op}')
            else: row.append('sh_reg_slow')
        emit('dl '+','.join(row))
    for op in range(64):
        if (op&7)==6 or (op>>3) not in (2,3,4,7): continue
        reg=[6,7,8,9,10,11,None,4][op&7]
        ins=['rlc','rrc','rl','rr','sla','sra',None,'srl'][op>>3]
        emit(f'shift_{op}:','exx')
        if ins in ('rl','rr'):emit('ld a,(ix+5)','rrca')
        emit(f'ld a,(ix+{reg})',f'{ins} a',f'ld (ix+{reg}),a','jp shift_flags')
    emit('sh_reg_slow:','exx','ld a,e','and 7','lea hl,ix+4','cp 7','jr z,sh_rs_go',
         'ld d,e','ld hl,0','ld l,a','ex de,hl','ld a,h','lea hl,ix+6','add hl,de','ld e,a',
         'sh_rs_go:','ld a,e','call sh_prep','ld a,(ix+5)','rrca','ld a,(hl)',
         'call sh_dispatch','ld (hl),a','jp shift_flags',
         'sh_mem:','exx','push de','ld de,0','ld d,(ix+10)','ld e,(ix+11)','call read',
         'pop hl','ld h,a','ld a,l','call sh_prep','ld a,(ix+5)','rrca','ld a,h',
         'call sh_dispatch','jp shift_mem_flags',
         'sh_prep:','rrca','rrca','rrca','and 7','exx','ld c,a','ld hl,cb_sh8',
         'add hl,bc','add hl,bc','add hl,bc','ld hl,(hl)','exx','ret',
         'sh_dispatch:','exx','jp (hl)',
         'cb_sh8:','dl sh8_0,sh8_1,sh8_2,sh8_3,sh8_4,sh8_5,sh8_6,sh8_7')
    for k,ins in enumerate(['rlc','rrc','rl','rr','sla','sra',None,'srl']):
        emit(f'sh8_{k}:','exx')
        if ins:emit(f'{ins} a','ret')
        else:emit('sla a','jr nc,sh8_6_nc','or 1','scf','ret','sh8_6_nc:','or 1','ret')
    emit('shift_mem_flags:')
    flags()
    emit('ld a,h','call fast_store','inc (ix+27)','jp done_15','shift_flags:')
    flags()
    emit('inc (ix+27)','jp done_8')

def native(emit):
    # Current, previous and older are independent 1bpp planes. Compute
    # the two planes of their sum, then expand each four-pixel half
    # through the same color table as the portable blitter.
    import os
    halves = os.getenv("JIT_V2") == "1"
    emit('public _fast_gray_line','_fast_gray_line:')
    if halves:
        emit('ld a,12','gray_width:')
    emit('push ix','ld ix,0','add ix,sp',
         'push iy','ld de,(ix+6)','exx','ld hl,(ix+9)','ld b,a' if halves else 'ld b,12',
         'ld iy,(ix+12)','ld ix,(ix+15)',
         'gray_byte:','ld d,(hl)','inc hl','ld e,(ix+0)','inc ix','ld c,(iy+0)','inc iy',
         'ld a,c','xor e',"ex af,af'",'ld a,c','and e','ld c,a',"ex af,af'",
         'ld e,a','and d','or c','ld c,a','ld a,e','xor d','ld e,a',
         'rrca','rrca','rrca','rrca','xor c','and 15','xor c',
         'exx','ld hl,12','ld h,a','mlt hl','ld bc,$D62C00','add hl,bc',
         'ld bc,12','ldir','exx',
         'ld a,c','rlca','rlca','rlca','rlca','xor e','and $F0','xor e',
         'exx','ld hl,12','ld h,a','mlt hl','ld bc,$D62C00','add hl,bc',
         'ld bc,12','ldir','exx',
         'djnz gray_byte','exx','pop iy','pop ix','ret')
    # Shared byte bus for the C interpreter and slow native reads.
    # A call adds one three-byte return PC to the caller's frame.
    # Keep DE zero extended and check the entire 24-bit page pointer.
    # Both slow exits tail-call C with the original arguments intact.
    emit('public _mem_read','public _mem_write','extern _mem_read_slow',
         '_mem_read:','ld bc,_g_rdbase','call byte_page','jp z,_mem_read_slow',
         'add hl,de','ld a,(hl)','ret',
         '_mem_write:','ld bc,_g_wrbase','call byte_page','jp z,_mem_flash_write',
         'add hl,de','ex de,hl','ld hl,6','add hl,sp','ld a,(hl)','ld (de),a','ret',
         'byte_page:','ld hl,6','add hl,sp','ld de,0','ld e,(hl)','inc hl',
         'ld a,(hl)','and $3f','ld d,a','ld a,(hl)','rlca','rlca','and 3',
         'ld hl,3','ld h,a','mlt hl','add hl,bc','ld hl,(hl)',
         'ld bc,0','or a','sbc hl,bc','ret')
    # Retire a batch from C. R wraps at seven bits. Add the low 24
    # bits directly and propagate carry to the fourth byte of cycles.
    emit('public _charge','_charge:','ld iy,0','add iy,sp','ld a,(iy+6)',
         'ld de,(iy+9)','ld iy,(iy+3)','ld b,(iy+27)','add a,b',
         'xor b','and 127','xor b','ld (iy+27),a',
         'ld hl,(iy+36)','add hl,de','ld (iy+36),hl','ret nc','inc (iy+39)','ret')
    # Native dispatch returns a delta. Repeats have already advanced
    # guest time, so only update the native-cycle subtotal for those.
    emit('extern _g_fast_cycles','public _fast_account','public _fast_count',
         '_fast_account:','ld iy,0','add iy,sp','ld de,(iy+6)','ld iy,(iy+3)',
         'ld hl,(iy+36)','add hl,de','ld (iy+36),hl','jr nc,add_fast',
         'inc (iy+39)','jr add_fast',
         '_fast_count:','ld hl,3','add hl,sp','ld de,(hl)',
         'add_fast:','ld hl,(_g_fast_cycles)','add hl,de','ld (_g_fast_cycles),hl',
         'ret nc','ld hl,_g_fast_cycles+3','inc (hl)','ret')
    # LD A,B / OR C and the equivalent DE reduction use the same
    # parity calculation. Replace X and Y with the guest result bits.
    emit('public _finish_bc','public _finish_nz','public _sz53p',
         '_finish_bc:','call finish_args','ld (iy+6),d','ld (iy+7),e','jr finish_pair',
         '_finish_nz:','call finish_args',
         'finish_pair:','ld a,d','or e','ld (iy+4),a','call result_flags','ld (iy+5),a','ret',
         'finish_args:','ld iy,0','add iy,sp','ld de,(iy+9)','ld iy,(iy+6)','ret',
         '_sz53p:','ld hl,3','add hl,sp','ld a,(hl)','or a',
         'result_flags:','push af','pop hl','xor l','and $28','xor l','ret')
    # The C ABI pushes each argument in three-byte slots. Resolve the
    # top two address bits into one of four three-byte page pointers.
    # Keep the offset zero-extended, including after a guest wrap.
    emit('public _slot_rd','public _slot_wr','public _off14',
         '_slot_rd:','ld de,_g_rdbase','jr slot_base',
         '_slot_wr:','ld de,_g_wrbase','slot_base:','ld hl,4','add hl,sp',
         'ld a,(hl)','rlca','rlca','and 3','ld hl,3','ld h,a','mlt hl',
         'add hl,de','ld hl,(hl)','ret',
         '_off14:','ld hl,3','add hl,sp','ld de,0','ld e,(hl)','inc hl',
         'ld a,(hl)','and $3f','ld d,a','ex de,hl','ret')
    # The expected ID is a constant supplied by the decoder. Its slot
    # is (((id + n) ^ id) & 31). A cached hit still compares every
    # byte in RAM. On a cold ID, tail-call the original C matcher.
    emit('extern _loop_cache','extern _loop_cold','public _loop_diff',
         '_loop_diff:','push ix','ld ix,0','add ix,sp',
         'ld a,(ix+9)','add a,(ix+12)','xor (ix+12)','and 31',
         'ld hl,46','ld h,a','mlt hl','ld de,_loop_cache','add hl,de',
         'ld de,(ix+12)','push hl','ld hl,(hl)','or a','sbc hl,de',
         'pop hl','jr nz,loop_cold','inc hl','inc hl','inc hl',
         'ld a,(ix+15)','cp (hl)','jr nz,loop_cold',
         'inc hl','ld a,(ix+9)','cp (hl)','jr nz,loop_cold','or a',
         'jr z,loop_cold','ld b,a','inc hl','ld de,(ix+6)',
         'loop_compare:','ld a,(de)','cp (hl)','jr nz,loop_changed',
         'inc hl','inc de','djnz loop_compare','xor a','pop ix','ret',
         'loop_changed:','ld a,1','pop ix','ret',
         'loop_cold:','pop ix','jp _loop_cold')
    # Shift all three history planes as the blend is produced. The
    # accumulated XOR against the oldest plane identifies a dirty row.
    emit('extern _lcd_prev','extern _lcd_older','extern _g_fb',
         # Retain source, plane and dirty-map pointers between rows.
         # B in the source bank counts rows. Zero selects the one-row ABI.
         # lcd84_stream(row,x,y,mask,carry,n) handles whole rows only.
         # The planner bounds n to 1..10 and never crosses row 63.
         'public _lcd84_stream','_lcd84_stream:','push ix','ld ix,0','add ix,sp','push iy',
         'ld a,(ix+6)','add a,(ix+21)','dec a','and 63','ld (_g_x),a',
         'xor a','ld (_g_y),a','ld a,32','ld (_g_last_cmd),a',
         'ld hl,12','ld h,(ix+21)','mlt hl','ld de,(_g_data_writes)',
         'add hl,de','ld (_g_data_writes),hl','jr nc,rows_counted',
         'ld hl,_g_data_writes+3','inc (hl)','rows_counted:',
         'ld de,(ix+9)','ld hl,(ix+12)','ld c,(ix+15)','ld b,(ix+21)',
         'ld a,(ix+18)','rrca','push af','exx',
         'ld de,0','ld a,(ix+6)','and 63','ld e,a','ld hl,_g_row_dirty','add hl,de','push hl',
         'ld d,12','mlt de','jr history_start',
         'public _fast_history','_fast_history:', 'push ix','ld ix,0','add ix,sp','push iy',
         'ld de,(ix+6)','ld hl,(ix+9)','ld c,(ix+12)','ld b,0','exx','ld de,(ix+15)',
         'history_start:','ld hl,_lcd_older','add hl,de','push hl','pop ix',
         'ld hl,_lcd_prev','add hl,de','push hl','pop iy',
         'ld hl,_g_fb','add hl,de','history_row:','ld b,0')
    # Preserve the outgoing framebuffer triplet before replacing its
    # pixels. Compare with the oldest plane before advancing history.
    # ADL loads here are exactly three bytes and stay inside the row.
    for i in range(0,12,3):
        if halves and i == 6:
            emit('push bc','ld b,0')
        emit('ld de,(hl)','push de')
        for j in range(i,i+3):
            emit('exx','ld a,(de)','xor (hl)','and c','xor (hl)',
                 'inc de','inc hl','exx','ld c,a',f'xor (ix+{j})',
                 'or b','ld b,a','ld (hl),c','inc hl')
        emit(f'ld de,(iy+{i})',f'ld (ix+{i}),de','pop de',f'ld (iy+{i}),de')
    if halves:
        # The framebuffer update also computes dirty spans, with no
        # second pass through the history planes. Preserve earlier writes.
        emit('pop de','xor a','sub d','sbc a,a','and 2','ld c,a',
             'xor a','sub b','sbc a,a','and 4','or c','ld b,a')
    emit('exx','ld a,b','or a','exx','jr z,history_done',
         'pop de','ld a,b','or a','jr z,history_clean')
    if halves:
        emit('ld a,(de)','or b','ld (de),a','ld a,1','ld (_g_dirty),a')
    else:
        emit('ld a,1','ld (de),a','ld (_g_dirty),a')
    emit('history_clean:','inc de','lea ix,ix+12','lea iy,iy+12',
         'exx','pop af','dec b','jr z,history_last','rr c','push af',
         'exx','push de','jp history_row','history_last:','exx',
         'history_done:','ld a,b','pop iy','pop ix','ret')
    # Plan whole grayscale rows without crossing the guest deadline.
    # RR C rotates the nine-bit carry/mask. Stop before mask FF because
    # the guest INC BC would then change the loop counter. Only publish
    # a completed row. The caller supplies the final guest flags.
    emit('public _gray_plan','_gray_plan:','push ix','ld ix,0','add ix,sp',
         'ld hl,(ix+9)','ld ix,(ix+6)','ld de,-995',
         'ld a,192','sub (ix+4)','ld b,a','ld c,(ix+7)','ld a,(ix+5)','rrca',
         'plan_next:',"ex af,af'",'add hl,de','jr nc,plan_restore',
         "ex af,af'",'rr c','ld a,c','inc a','jr z,plan_restore',
         'inc (ix+4)','ld (ix+7),c','ld a,0','adc a,0','ld (ix+5),a','rrca',
         'djnz plan_next','pop ix','ret',
         'plan_restore:','ld de,995','add hl,de','pop ix','ret')
    # Blend a bounded partial span directly into the LCD planes. The
    # source bank holds X, Y, mask and count. In the destination bank,
    # B accumulates all differences against the outgoing oldest plane.
    emit('public _fast_span','_fast_span:','push ix','ld ix,0','add ix,sp','push iy',
         'ld de,(ix+6)','ld hl,(ix+9)','ld c,(ix+12)','ld b,(ix+18)',
         'exx','ld de,(ix+15)','ld hl,_g_fb','add hl,de','ld b,0',
         'ld a,(ix+21)','or a','jr z,span_mono','push hl',
         'ld hl,_lcd_older','add hl,de','push hl','pop ix',
         'ld hl,_lcd_prev','add hl,de','push hl','pop iy','pop hl')
    for gray in [True,False]:
        label='span_gray' if gray else 'span_mono'
        emit(label+':','exx','ld a,(de)','xor (hl)','and c','xor (hl)',
             'inc de','inc hl','exx','ld c,a',
             'xor (ix+0)' if gray else 'xor (hl)','or b','ld b,a')
        if gray:
            emit('ld a,(iy+0)','ld (ix+0),a','ld a,(hl)','ld (iy+0),a','inc ix','inc iy')
        emit('ld (hl),c','inc hl','exx','dec b','exx','jr nz,'+label,'jp history_done')
    # Carry connects RL C, RLA, ADC and SBC. The host's short operations
    # provide the 16-bit carry. Restore Z80 X/Y from the final result.
    # Native 16-bit restoring division loop (37 CB 11 17 ED 6A ED 52 30 02 19 0D 10 F2)
    # entered directly from op_37 (SCF). Avoids fallback, memcmp, and C division.
    emit('div_try:',
         'push bc','push hl','dec.sis bc',
         'ld a,b','and $3F','cp $3F','jr nz,dv_slot','ld a,c','cp $F3','jp nc,dv_abort',
         'dv_slot:','ld a,b','call sp_rdslot','jp z,dv_abort',
         'pop hl','push hl','inc hl','inc hl','ld de,div_sig','ld b,12',
         'dv_cmp:','ld a,(de)','cp (hl)','jp nz,dv_abort','inc hl','inc de','djnz dv_cmp',
         'ld a,(ix+6)','or a','jr z,dv_partial',
         'ld hl,81','ld h,a','mlt hl','dec hl','ex de,hl','lea hl,iy','add hl,de','jr nc,dv_run',
         'dv_partial:','ld a,(ix+6)','ld c,a','or a','jr nz,dv_fit_init','ld c,255',
         'dv_fit_init:','ld de,81','lea hl,iy','ld b,0',
         'dv_fit:','dec hl','add hl,de','jr c,dv_fit_done','inc hl','inc b','dec c','jr nz,dv_fit',
         'dv_fit_done:','ld a,b','or a','jp z,dv_abort',
         'dv_run:','ld (sp_n),a','pop hl','push iy','ld iy,0',
         'ld b,a','ld c,(ix+7)','ld d,(ix+8)','ld e,(ix+9)','ld h,(ix+10)','ld l,(ix+11)','ld a,(ix+4)',
         'div_next:','scf','rl c','rla','adc.sis hl,hl','sbc.sis hl,de','jr nc,div_positive',
         'inc iy','add.sis hl,de','dec c','djnz div_next','ld d,c','jr div_store',
         'div_positive:','djnz div_next','ld d,h',
         'div_store:','ld (ix+4),a','ld (ix+7),c','ld (ix+10),h','ld (ix+11),l',
         'push af','pop hl','ld a,l','and $D7','ld l,a','ld a,d','and $28','or l','ld (ix+5),a',
         'lea de,iy','pop iy','pop bc',
         'ld a,(sp_n)','ld h,a','ld l,10','mlt hl','ld a,e','add a,a','add a,l',
         'add a,(ix+27)','ld (ix+27),a',
         'ld h,10','ld l,e','mlt hl','ex de,hl',
         'ld a,(sp_n)','ld h,a','ld l,71','mlt hl','add hl,de',
         'ld a,(sp_n)','ld e,a','ld a,(ix+6)','sub e','ld (ix+6),a','jr nz,dv_partial_ret',
         'push hl','ld hl,13','add.sis hl,bc','ld b,h','ld c,l','pop hl',
         'ld de,-5','add hl,de','jp sp_finish',
         'dv_partial_ret:','dec.sis bc','jp sp_finish',
         'dv_abort:','pop hl','pop bc','jp scf_plain',
         'div_sig:','db $11,$17,$ED,$6A,$ED,$52,$30,2,$19,$0D,$10,$F2')

    # Native 8-pixel unaligned XOR sprite kernel entered directly from op_c5.
    # Preserves exact stack residue, flags (sz53p + add16), IX, HL, B, R and timing.
    emit('sprite_try:',
         'ld a,(ix+7)','dec a','cp 7','jp nc,push_bc_plain',
         'ld a,(ix+6)','dec a','cp 8','jp nc,push_bc_plain',
         'push bc','push hl','dec.sis bc',
         'ld a,b','and $3F','ld d,a','ld e,c','ld hl,0','ld h,d','ld l,e','ld (sp_pcoff),hl',
         'cp $3F','jr nz,sp_in_slot','ld a,c','cp $E6','jp nc,sp_abort',
         'sp_in_slot:','ld a,b','call sp_rdslot','jp z,sp_abort','ld (sp_base),hl',
         'pop hl','push hl','inc hl','inc hl','inc hl','ld a,(hl)','cp $4E','jp nz,sp_abort',
         # Fingerprint the candidate kernel before applying the independent bounds checks.
         'ex de,hl','ld hl,0','ld b,24',
         'sp_cmp:','push de','push hl','pop de',
         'add hl,hl','add hl,hl','add hl,hl','add hl,hl','add hl,hl','add hl,de','pop de',
         'ld a,(de)','xor l','ld l,a','inc de','djnz sp_cmp',
         'ld de,$F1E714','or a','sbc hl,de','jp nz,sp_abort',
         # Compute per-row cost = 130 + 25*c and full total = cost * c->b.
         'ld hl,25','ld h,(ix+7)','mlt hl','ld de,130','add hl,de','ld (sp_step),hl',
         'ld a,(ix+6)','ld (sp_n),a',
         'ld d,(ix+7)','ld e,a','mlt de','ld d,25','mlt de',
         'ld hl,130','ld h,a','mlt hl','add hl,de','ld (sp_cost),hl',
         'dec hl','ex de,hl','lea hl,iy','add hl,de','jr nc,sp_budget_ok',
         # Partial slice: find largest n (1..c->b-1) with n*cost <= room.
         'ld de,(sp_step)','lea hl,iy','ld b,0','ld c,(ix+6)',
         'sp_fit:','dec hl','add hl,de','jr c,sp_fit_done','inc hl','inc b','dec c','jr nz,sp_fit',
         'sp_fit_done:','ld a,b','or a','jp z,sp_abort','ld (sp_n),a',
         'ld hl,0','sp_mul:','add hl,de','djnz sp_mul','ld (sp_cost),hl',
         'sp_budget_ok:',
         'ld a,(ix+10)','call sp_wrslot','jp z,sp_abort',
         'ld de,(sp_base)','call sp_neq','jp z,sp_abort','ld (sp_dst),hl',
         'ld de,0','ld a,(ix+10)','and $3F','ld d,a','ld e,(ix+11)','or e','jp z,sp_abort',
         'ld hl,12','ld a,(sp_n)','ld h,a','mlt hl','call sp_bound','jp nz,sp_abort',
         'ld hl,(sp_dst)','add hl,de','ld (sp_dst_ptr),hl',
         'ld a,(ix+21)','call sp_rdslot','jp z,sp_abort','ld (sp_src),hl',
         'ld de,0','ld a,(ix+21)','and $3F','ld d,a','ld e,(ix+20)',
         'ld hl,0','ld a,(sp_n)','ld l,a','call sp_bound','jp nz,sp_abort',
         'ld hl,(sp_src)','add hl,de','ld (sp_src_ptr),hl',
         'ld a,(ix+3)','call sp_wrslot','jp z,sp_abort',
         'ld de,(sp_dst)','call sp_neq','jp z,sp_abort',
         'ld de,0','ld a,(ix+3)','and $3F','ld d,a','ld e,(ix+2)',
         'or a','jr nz,sp_sp_ge2','ld a,e','cp 2','jp c,sp_abort',
         # If stk == src, ensure stk[sp-2..sp-1] does not overlap src[x..x+n-1].
         'sp_sp_ge2:','push hl','ld bc,(sp_src)','or a','sbc hl,bc','pop hl','jr nz,sp_chk_base',
         'push hl','ld bc,0','ld a,(ix+21)','and $3F','ld b,a','ld c,(ix+20)',
         'ld hl,0','add hl,de','or a','sbc hl,bc','jr c,sp_src_ok2','jr z,sp_src_ok2',
         'ld a,(sp_n)','add a,2','ld bc,0','ld c,a','sbc hl,bc','jp c,sp_abort_pop1',
         'sp_src_ok2:','pop hl',
         'sp_chk_base:','push hl','ld bc,(sp_base)','or a','sbc hl,bc','pop hl','jr nz,sp_ready',
         'push hl','ld hl,(sp_pcoff)','ex de,hl','or a','sbc hl,de','jr c,sp_alias_ok','jr z,sp_alias_ok',
         'ld bc,29','sbc hl,bc','jp c,sp_abort_pop1',
         'sp_alias_ok:','pop hl','ld de,0','ld a,(ix+3)','and $3F','ld d,a','ld e,(ix+2)',
         'sp_ready:','add hl,de','dec hl','ld a,(ix+6)','ld c,a','ld a,(sp_n)','ld b,a',
         'ld a,c','sub b','inc a','ld (hl),a','dec hl','ld a,(ix+7)','ld (hl),a',
         'pop hl','push iy','ld hl,(sp_dst_ptr)','ld iy,(sp_src_ptr)',
         'ld d,(ix+8)','ld e,(ix+9)','ld a,(sp_n)',"ex af,af'",
         'sp_row:','ld c,(iy+0)','inc iy','ld b,(ix+7)','xor a',
         'sp_shift:','srl c','rra','djnz sp_shift',
         'and e','xor (hl)','ld (hl),a','dec hl',
         'ld a,c','and d','xor (hl)','ld (hl),a',
         'ld bc,13','add hl,bc',"ex af,af'",'dec a','jr z,sp_done',"ex af,af'",'jr sp_row',
         'sp_done:',"ex af,af'",'ld (ix+4),a','or a','push af','pop de',
         'ld a,(sp_n)','ld hl,12','ld h,a','mlt hl','ld bc,-13','add hl,bc',
         'ld b,(ix+10)','ld c,(ix+11)','add.sis hl,bc','ld bc,13','add.sis hl,bc',
         'ld (ix+10),h','ld (ix+11),l','push af','pop bc',
         'ld a,c','and $11','ld c,a','ld a,h','and $28','or c','ld c,a',
         'ld a,e','and $C4','or c','ld (ix+5),a',
         'ld l,(ix+20)','ld h,(ix+21)','ld de,0','ld a,(sp_n)','ld e,a','add.sis hl,de',
         'ld (ix+20),l','ld (ix+21),h',
         'ld a,(ix+7)','add a,a','add a,a','add a,19','ld h,a','ld a,(sp_n)','ld l,a','mlt hl',
         'ld a,l','add a,(ix+27)','ld (ix+27),a',
         'ld a,(ix+6)','ld hl,sp_n','sub (hl)','ld (ix+6),a',
         'pop iy','pop bc','ld hl,(sp_cost)','jr nz,sp_partial_ret',
         'push hl','ld hl,26','add.sis hl,bc','ld b,h','ld c,l','pop hl',
         'ld de,-5','add hl,de','jr sp_finish',
         'sp_partial_ret:','dec.sis bc',
         'sp_finish:','ex de,hl','add iy,de','jp nc,next_op','jp finished',
         'sp_abort_pop1:','pop hl','sp_abort:','pop hl','pop bc','jp push_bc_plain',
         'sp_neq:','or a','sbc hl,de','ret z','add hl,de','or 1','ret',
         'sp_bound:','add hl,de','ld a,h','cp $40','jr c,sp_bok','ret nz','ld a,l','or a','ret',
         'sp_bok:','xor a','ret',
         'sp_rdslot:','ld hl,_g_rdbase','jr sp_slot',
         'sp_wrslot:','ld hl,_g_wrbase',
         'sp_slot:','rlca','rlca','and 3','ld e,a','add a,a','add a,e',
         'ld de,0','ld e,a','add hl,de','ld hl,(hl)','ld de,0','or a','sbc hl,de','ret',
         'sp_n:','db 0','sp_step:','dl 0','sp_pcoff:','dl 0','sp_base:','dl 0','sp_cost:','dl 0',
         'sp_dst:','dl 0','sp_dst_ptr:','dl 0','sp_src:','dl 0','sp_src_ptr:','dl 0')


def short_ldir(emit,load):
    # Entry with PC past ED B0. Setup blocks already have destination
    # and count in DE and HL. Upper bytes are lookahead, never pointers.
    # Standalone block transfers have no live setup to preserve. Let
    # the bulk handler take long, unbounded and crossing copies early,
    # before loading the endpoint registers or changing JIT sampling.
    emit('short_ldir:','ld a,(ix+6)','or a','jp nz,index_back',
         'ld h,a','ld a,(ix+7)','or a','jp z,index_back','ld l,a',
         'add a,(ix+11)','jp c,index_back','ld a,l','add a,(ix+9)','jp c,index_back',
         'ld a,b','sub (ix+8)','and $3F','cp 2','jp c,index_back',
         'bit 7,(ix+8)','jp z,index_back','bit 7,(ix+10)','jp z,index_back')
    load(1,short=True)
    emit('jr ldir_time',
         'ldir_live:', 'ld a,h','or a','jp nz,ldir_miss',
         'ld a,l','or a','jp z,ldir_miss',
         # A transfer can cover two 256-byte regions. Protect ED B0,
         # including an opcode in the preceding region and aliased RAM.
         'ld a,b','sub d','and $3F','cp 3','jp c,ldir_miss',
         'bit 7,d','jp z,ldir_miss','bit 7,(ix+10)','jp z,ldir_miss',
         'ld a,e','add a,l','jr nc,ldir_source_check',
         'ld a,d','and $3F','cp $3F','jp z,ldir_miss',
         'ldir_source_check:', 'ld a,(ix+11)','add a,l','jr nc,ldir_time',
         'ld a,(ix+10)','and $3F','cp $3F','jp z,ldir_miss',
         # Reserve 21*n once. Keep the destination in HL through the
         # budget check. Restore IY on either mapping failure. On success
         # only the final, non-repeating iteration costs five ticks less.
         'ldir_time:', 'push iy','push bc','ld bc,0','ld c,l',
         'ld h,21','mlt hl','ex de,hl','add iy,de','jr c,ldir_no_time',
         'ld de,0','ld d,h','ld e,l','push de',
         'bit 6,d','ld hl,(_fast_write_bias+6)','jr z,ldir_dst',
         'ld hl,(_fast_write_bias+9)','ldir_dst:',
         'ld a,h','or l','jr z,ldir_abort','add hl,de','push hl')
    load(2)
    emit('bit 6,d','ld hl,(_fast_read_bias+6)','jr z,ldir_src',
         'ld hl,(_fast_read_bias+9)','ldir_src:',
         'ld a,h','or l','jr z,ldir_unmap','add hl,de',
         # Both mappings are now valid. Commit each endpoint once.
         'ex de,hl','add.sis hl,bc','ld (ix+10),h','ld (ix+11),l',
         'ex de,hl','pop de','ex (sp),hl','add.sis hl,bc',
         'ld (ix+8),h','ld (ix+9),l','pop hl',
         'ld a,c','ldir','pop bc','pop hl','lea iy,iy-5',
         'add a,a','exx','add a,d','ld d,a','exx','dec de','ld a,(de)',
         'add a,(ix+4)','ld d,a','and 2','rlca','rlca','rlca','rlca','ld e,a',
         'ld a,d','and 8','or e','ld e,a','ld a,(ix+5)','and $C1','or e','ld (ix+5),a',
         'xor a','ld (ix+6),a','ld (ix+7),a','jp next_op',
         'ldir_unmap:', 'pop hl','ldir_abort:', 'pop hl',
         'ldir_no_time:','ex de,hl','ld h,b','ld l,c','pop bc','pop iy',
         'ldir_miss:', 'ld (ix+6),h','ld (ix+7),l','ld (ix+8),d','ld (ix+9),e',
         'jp index_back')
