"""Native decimal shifts and copies for matching SE routines."""
signatures = [0x1beb, 0x1c1f, 0x1a8e, 0x23c4, 0x2414, 0x2597]
mantissas = [(0x23c4,0x8497,0x8481,False),(0x2414,0x8497,0x8481,False),
             (0x2597,0x8481,0x848c,True)]

def decimal_ops(emit,load,save,flags):
    # Enter after fetching both bytes. The pointer must stay in slot 2
    # across all eight writes and code must be immutable in slot 0.
    for pc,op,step,fall in [(0x1beb,'rrd','inc','one_rrd'), (0x1c1f,'rld','dec','one_rld')]:
        emit('chain_'+op+':','ld a,b',f'cp {pc>>8}',f'jp nz,{fall}',
             'ld a,c',f'cp {(pc+2)&255}',f'jp nz,{fall}',
             f'ld a,(_decimal_pattern+{list(signatures).index(pc)})','or a',f'jp z,{fall}',
             'ld a,(ix+10)','sub $81','cp $3E',f'jp nc,{fall}',
             'lea hl,iy','ld de,191','add hl,de',f'jp c,{fall}',
             'ld hl,(_fast_write_bias+6)','ld a,h','or l',f'jp z,{fall}')
        load(2)
        emit('add hl,de','ld a,(ix+4)')
        for _ in range(8):
            emit(op,step+' hl')
        emit('ld (ix+4),a','ld hl,'+('8' if step=='inc' else '-8'),'add.sis hl,de')
        save(2,'hl')
        emit(f'ld bc,{pc+24}', 'jr chain_rr_end' if op=='rrd' else 'chain_rr_end:')
    emit('ld a,(ix+5)','and 1','ld e,a','ld a,(ix+4)','or a')
    flags()
    emit('ld a,(ix+5)','or e','ld (ix+5),a',
         'ld a,(ix+27)','add a,24','ld (ix+27),a',
         'ld de,192','add iy,de','jp nc,next_op','jp finished')

    # LDIs share a suffix. After the first ED A0, C is in 90h..A4h. Leave a single final LDI on the ordinary path.
    # BC' holds the dispatch table and is not used by this native block.
    emit('copy_decimal:', 'ld a,c','sub $90','cp 19','jp nc,one_ldi',
         'and 1','jp nz,one_ldi','ld a,(_decimal_pattern+2)','or a','jp z,one_ldi',
         'lea hl,iy','ld de,176','add hl,de','jp c,one_ldi')
    for reg in (10,8):
        emit(f'ld a,(ix+{reg})','sub $80','cp $3F','jp nc,one_ldi')
    emit('ld hl,(_fast_write_bias+6)','ld a,h','or l','jp z,one_ldi',
         'ld a,$A6','sub c','srl a','ld c,a','ld b,0')
    # Update guest pairs with the byte count. Preserve original pointers.
    for p in (2,1):
        load(p)
        emit('push de','ex de,hl','add.sis hl,bc')
        save(p,'hl')
    load(0,'hl')
    emit('or a','sbc.sis hl,bc')
    save(0,'hl')
    emit('ld a,(ix+5)','and $C1','ld e,a',
         'ld a,h','or l','jr z,decimal_flags','set 2,e','decimal_flags:',
         'ld a,e','ld (ix+5),a',
         'ld a,c','add a,a','ld e,a','add a,(ix+27)','ld (ix+27),a',
         'ld a,e','add a,a','add a,a','add a,a','ld de,0','ld e,a','add iy,de',
         'ld hl,(_fast_write_bias+6)','pop de','add hl,de','ex de,hl',
         'pop hl','push de','ld de,(_fast_read_bias+6)','add hl,de','pop de',
         'ldir','dec de','ld a,(de)','add a,(ix+4)','ld h,a','and 8',
         'bit 1,h','jr z,decimal_xy','or $20','decimal_xy:','or (ix+5)','ld (ix+5),a',
         'ld bc,$1AA4','jp next_op')

    # Each entry consumes LD DE,nn, four word loads, eight sets of
    # LD A,(DE) / ADD or SUB with carry chain / DAA / LD (DE),A and
    # seven DEC DE. Interrupts cannot bisect a committed block.
    for idx,(pc,dst,src,sub) in enumerate(mantissas):
        emit(f'mantissa_{pc}:','ld a,b',f'cp {pc>>8}','jp nz,plain_de',
             f'ld a,(_decimal_pattern+{list(signatures).index(pc)})','or a','jp z,plain_de',
             f'ld de,{dst}','push de',f'ld de,{src}','push de',f'ld de,{pc+54}',
             f'ld a,{1 if sub else 0}','jp mantissa_go')
    emit('mantissa_go:','push de','push af',
         'ld de,(_fast_write_bias+6)','ld a,d','or e','jr z,mantissa_miss',
         'push hl','lea hl,iy','ld de,291','add hl,de','pop hl','jr c,mantissa_miss',
         'pop af','pop hl','pop de','pop bc','push hl','push bc',
         'ld hl,(_fast_write_bias+6)','add hl,bc','push hl',
         'ld hl,(_fast_read_bias+6)','add hl,de','pop de',
         'ld b,8','or a','jr nz,mantissa_sub',
         'mantissa_add:','ld a,(de)','adc a,(hl)','daa','ld (de),a',
         'dec de','dec hl','djnz mantissa_add','jr mantissa_fin',
         'mantissa_sub:','or a',
         'mantissa_sub_lp:','ld a,(de)','sbc a,(hl)','daa','ld (de),a',
         'dec de','dec hl','djnz mantissa_sub_lp',
         'mantissa_fin:','inc hl','ld (ix+4),a','push hl')
    flags()
    emit('pop hl','ld a,(hl)','ld (ix+11),a','inc hl','ld a,(hl)','ld (ix+10),a',
         'pop de','ld a,e','sub 7','ld (ix+9),a','ld (ix+8),d',
         'ld a,(ix+27)','add a,44','ld (ix+27),a',
         'pop bc','ld de,292','add iy,de','jp nc,next_op','jp finished',
         'mantissa_miss:','pop af','pop de','pop de','pop de','jp plain_de')
