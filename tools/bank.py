"""Native ROM call gates. The ROM verifier covers 2B09h through 2B48h."""

def bank_gates(emit):
    # SP lies in the top page, and the inline descriptor must be in
    # immutable ROM page 0. All exits before commit preserve BC and IX.
    for start,fail,t in [(0x2b09,'gate_push',324),(0x2b41,'gate_ex',75)]:
        emit(f'gate_{start}:','ld a,b','cp $2B',f'jp nz,{fail}',
             'ld a,(_trace_ready)','or a',f'jp z,{fail}',
             'ld a,(_g_mem_mode)','or a',f'jp nz,{fail}',
             'lea hl,iy',f'ld de,{t-1}','add hl,de',f'jp c,{fail}',
             'ld de,0','ld d,(ix+3)','ld e,(ix+2)','ld a,d','cp $FF',f'jp nz,{fail}',
             'ld a,e','cp 10',f'jp c,{fail}','cp $FC',f'jp nc,{fail}',
             'ld hl,(_fast_write_bias+9)','ld a,h','or l',f'jp z,{fail}','add hl,de')
        if start==0x2b09:
            # DE gets the incoming return address. The descriptor contains
            # an entry PC and a page. Its three bytes must fit in slot 0.
            emit('ld e,(hl)','inc hl','ld d,(hl)','dec hl',
                 'ld a,d','cp $40',f'jp nc,{fail}','cp $3F','jr nz,desc_ok',
                 'ld a,e','cp $FE',f'jp nc,{fail}','desc_ok:',
                 'push hl','ld hl,(_fast_read_bias)','add hl,de','ld c,(hl)',
                 'inc hl','ld b,(hl)','inc hl','ld e,(hl)','pop hl',
                 'ld a,(_g_bank_a_page)','ld (hl),a','dec hl','ld (hl),$2B',
                 'dec hl','ld (hl),$41','dec hl','ld (hl),b','dec hl','ld (hl),c')
            for off in [4,5,8,9,10,11]:
                emit('dec hl',f'ld a,(ix+{off})','ld (hl),a')
            emit('dec (ix+2)','dec (ix+2)','ld a,(_g_port21)','and 3','ld a,e',
                 'jr z,masked_bank','call gate_map','ld de,322','ld a,37','jp gate_charge',
                 'masked_bank:', 'and $3F','call gate_map','ld de,324','ld a,38','jp gate_charge')
        else:
            emit('ld a,(hl)','push af','ld a,(ix+11)','ld (hl),a',
                 'inc hl','ld a,(ix+10)','ld (hl),a','inc hl','ld c,(hl)','inc hl','ld b,(hl)',
                 'dec hl','dec hl','dec hl','dec hl','ld a,(ix+4)','ld (hl),a',
                 'dec hl','ld a,(ix+5)','ld (hl),a','ld a,(ix+2)','add a,4','ld (ix+2),a',
                 'pop af','call gate_map','ld de,75','ld a,7')
    emit('gate_charge:', 'add a,(ix+27)','ld (ix+27),a','add iy,de','jp nc,next_op','jp finished',
         'gate_map:', 'ld e,a','ld a,(_g_bank_a_page)','cp e','ret z',
         'bit 7,e','jr nz,gate_slow','ld hl,3','ld h,e','mlt hl','push de',
         'ld de,_g_page_ptr','add hl,de','ld hl,(hl)','pop de','ld a,h','or l','jr z,gate_slow',
         'ld a,e','ld (_g_bank_a_page),a','ld (_g_rdbase+3),hl','ld de,-16384','add hl,de',
         'ld (_fast_read_bias+3),hl','ld hl,0','ld (_fast_limit),hl',
         'ld (_fast_write_bias+3),hl','ld (_g_wrbase+3),hl','ld hl,_g_map_gen')
    for _ in range(3):emit('inc (hl)','ret nz','inc hl')
    emit('inc (hl)','ret','gate_slow:', 'push bc','push iy','push ix','push de',
         'ld de,6','push de','call _mem_out','pop de','pop de','pop ix','pop iy','pop bc','ret')
