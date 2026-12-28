"""Native decimal shifts and copies for matching SE routines."""
signatures = [0x1beb, 0x1c1f, 0x1a8e]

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
    # Keep both guest addresses live from the page guards through
    # the arithmetic. Save the destination mapping once for LDIR.
    emit('ld hl,(_fast_write_bias+6)','ld a,h','or l','jp z,one_ldi',
         'ld d,(ix+10)','ld a,d','sub $80','cp $3F','jp nc,one_ldi',
         'ld e,(ix+8)','ld a,e','sub $80','cp $3F','jp nc,one_ldi',
         'push hl','ld a,$A6','sub c','srl a','ld c,a','ld b,0',
         'ld hl,0','ld h,d','ld l,(ix+11)','push hl','add.sis hl,bc')
    save(2,'hl')
    emit('ld h,e','ld l,(ix+9)','push hl','add.sis hl,bc')
    save(1,'hl')
    load(0,'hl',short=True)
    emit('or a','sbc.sis hl,bc')
    save(0,'hl')
    # Retain S,Z,C and PV in E' during the pointer arithmetic. Add
    # the undocumented bits from A + the last byte only at commit.
    emit('ld a,(ix+5)','and $C1','ld e,a',
         'ld a,h','or l','jr z,decimal_flags','set 2,e','decimal_flags:',
         'ld a,e','exx','ld e,a','exx',
         'ld a,c','add a,a','exx','add a,d','ld d,a','exx',
         'ld hl,16','ld h,c','mlt hl','ex de,hl','add iy,de',
         'pop de','pop hl','ex (sp),hl','add hl,de','ex de,hl',
         'pop hl','push de','ld de,(_fast_read_bias+6)','add hl,de','pop de',
         'ldir','dec de','ld a,(de)','add a,(ix+4)','ld h,a','and 8',
         'bit 1,h','jr z,decimal_xy','or $20','decimal_xy:','exx','or e','exx','ld (ix+5),a',
         'ld bc,$1AA4','jp next_op')

    # At ROM mount, scan the immutable bank for LD DE,nn followed by
    # four packed decimal word groups. The final group omits DEC DE.
    # Constrain operands to disjoint eight-byte spans in one RAM page.
    # CPIR leaves HL on the first immediate and BC = limit - (PC+1). Include the optional three-byte branch.
    emit('public _find_decimal','_find_decimal:','ld hl,0',
         'ld (_decimal_pc),hl','ld (_decimal_pc+3),hl',
         'ld hl,(_g_page_ptr)','ld de,0','or a','sbc hl,de','ret z',
         'push ix','push iy','ld iy,_decimal_pc','ld e,3','ld bc,16328',
         'dec_scan:','ld a,$11','cpir','jr nz,dec_end',
         'push hl','push bc','push de','push hl','pop ix','call dec_match',
         'pop de','pop bc','pop hl','jr nz,dec_more',
         'push hl','ld hl,16328','or a','sbc hl,bc',
         'ld (iy+0),l','ld (iy+1),h','pop hl','inc iy','inc iy','dec e','jr z,dec_end',
         'dec_more:','ld a,b','or c','jr nz,dec_scan',
         'dec_end:','pop iy','pop ix','ret',
         'dec_match:','ld a,(ix+2)','cp $2a','ret nz',
         'ld a,(ix+1)','cp (ix+4)','ret nz','ld (dec_template+2),a',
         'and $c0','cp $80','ret nz',
         'ld a,(ix+0)','sub 7','jp c,dec_fail',
         'ld a,(ix+3)','ld (dec_template+1),a','sub 6','cp 249','jp nc,dec_fail',
         'sub (ix+0)','add a,14','cp 15','jp c,dec_fail',
         'ld a,(ix+6)','ld (dec_template+4),a','and $ef','cp $84','ret nz',
         # The subtracting form also consumes JP NC to the preceding
         # INC C between iterations. Check both edges before publication.
         'ld a,(ix+6)','bit 4,a','jr z,dec_forward',
         'ld hl,16326','or a','sbc hl,bc','jp c,dec_fail',
         'ld a,(ix-2)','cp $0c','ret nz','ld a,(ix+53)','cp $d2','ret nz',
         'ld a,(ix+54)','cp l','ret nz','ld a,(ix+55)','cp h','ret nz',
         'dec_forward:','ld a,(ix+6)','or 9','ld (dec_template+9),a',
         'lea hl,ix+2','ld a,4','dec_group:','push af','ld bc,13',
         'dec a','jr nz,dec_size','dec c','dec_size:','ld de,dec_template',
         'dec_byte:','ld a,(de)','inc de','cpi','jr nz,dec_reject','jp pe,dec_byte',
         'ld a,(dec_template+4)','or 8','ld (dec_template+4),a',
         'ld a,(dec_template+1)','sub 2','ld (dec_template+1),a',
         'pop af','dec a','jr nz,dec_group','ret',
         'dec_reject:','pop af','dec_fail:','ld a,1','or a','ret',
         'dec_template:','db $2a,0,0,$1a,0,$27,$12,$1b,$1a,0,$27,$12,$1b')

    # Each entry consumes LD DE,nn, four word loads, eight sets of
    # LD A,(DE) / ADD or SUB with carry chain / DAA / LD (DE),A and
    # seven DEC DE. Interrupts cannot bisect a committed block.
    for slot in range(3):
        emit(f'decimal_{slot}:',f'ld a,(_decimal_pc+{slot*2+1})','cp b',
             'jp nz,plain_de','jr mantissa_go')
    # BC is PC+1. Fetch guest operands only after validating the entire
    # stream at ROM mount. The store address must be ordinary mapped RAM.
    emit('mantissa_go:','ld a,b','or c','jp z,plain_de',
         'ld de,(_fast_write_bias+6)','ld a,d','or e','jp z,plain_de',
         'push hl','lea hl,iy','ld de,291','add hl,de','pop hl','jp c,plain_de',
         'ex de,hl','ld hl,53','add hl,bc','push hl','ex de,hl',
         'inc hl','ld bc,0','ld c,(hl)','inc hl','ld b,(hl)','push bc',
         'inc hl','inc hl','ld de,0','ld e,(hl)','inc hl','ld d,(hl)','inc de',
         'inc hl','inc hl','ld a,(hl)','and $10',
         'ld hl,(_fast_write_bias+6)','add hl,bc','push hl',
         'ld hl,(_fast_read_bias+6)','add hl,de','pop de',
         'ld b,8','or a','jr nz,mantissa_sub',
         'mantissa_add:','ld a,(de)','adc a,(hl)','daa','ld (de),a',
         'dec de','dec hl','djnz mantissa_add','jr mantissa_fin',
         'mantissa_sub:','or a',
         'mantissa_sub_lp:','ld a,(de)','sbc a,(hl)','daa','ld (de),a',
         'dec de','dec hl','djnz mantissa_sub_lp',
         # NC repeats with both physical pointers rewound. Reserve the
         # current 292 T, JP (10), INC C (4), and the next 292 T. Keep
         # the last DAA result and flags for an exact deadline exit.
         'jr c,mantissa_fin','push af','push hl','lea hl,iy','ld bc,597',
         'add hl,bc','pop hl','jr c,mantissa_deadline','pop af',
         'ld bc,306','add iy,bc','ld a,(ix+27)','add a,46','ld (ix+27),a',
         'inc (ix+7)','ld bc,8','add hl,bc','ex de,hl','add hl,bc','ex de,hl',
         'ld b,8','jr mantissa_sub','mantissa_deadline:','pop af',
         'mantissa_fin:','inc hl','ld (ix+4),a','push hl')
    flags()
    emit('pop hl','ld a,(hl)','ld (ix+11),a','inc hl','ld a,(hl)','ld (ix+10),a',
         'pop de','ld a,e','sub 7','ld (ix+9),a','ld (ix+8),d',
         'ld a,(ix+27)','add a,44','ld (ix+27),a',
         'pop bc','ld de,292','add iy,de','jp nc,next_op','jp finished')
