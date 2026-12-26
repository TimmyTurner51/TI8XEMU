"""Z80 instruction groups selected by bytes and memory capabilities only."""

def arithmetic(emit,load,save,flags):
    # LD A,(DE) / ADD or ADC A,(HL) / DAA / LD (DE),A / DEC DE / DEC HL.
    # Decode a variable number of consecutive groups, at most eight.
    # No lookup by OS version, guest PC, operand address or page number.
    # BC = PC+1. Stay inside a direct 16 KiB region for all 48 bytes.
    # Reject the ambiguous low-byte wrap and split slot 1 mappings.
    emit('digits_try:', 'ld a,c','or a','jp z,plain_1a',
         'ld a,b','and $3F','cp $3F','jr nz,digits_span',
         'ld a,c','cp 210','jp nc,plain_1a','digits_span:',
         'ld a,b','and $C0','cp $40','jr nz,digits_mapped',
         'ld de,(_fast_read_bias+3)','ld a,d','or e','jp z,plain_1a',
         'digits_mapped:', 'ld a,(ix+8)','sub $81','cp $3F','jp nc,plain_1a',
         'ld a,(ix+10)','sub $81','cp $3F','jp nc,plain_1a',
         # Even a mirrored bank must not let the write touch code.
         'ld a,(ix+8)','sub b','and $3F','cp 3','jp c,plain_1a',
         'ld de,(_fast_write_bias+6)','ld a,d','or e','jp z,plain_1a',
         'push hl','lea hl,iy','ld de,295','add hl,de','pop hl','jp c,plain_1a',
         # The dispatcher checked the first two bytes. ADD starts a
         # new chain, ADC takes carry from the guest. All later groups
         # must use ADC. Keep the initial carry outside the decode loop.
         'push bc','inc hl','ld a,(hl)','inc hl','cp $86','ld a,0','jr z,digits_first',
         'ld a,(ix+5)','digits_first:',"ex af,af'",'ld b,0','jr digits_tail','digits_decode:')
    for v in (0x1a,0x8e,0x27,0x12,0x1b,0x2b):
        if v==0x27: emit('digits_tail:')
        emit('ld a,(hl)',f'cp {v}','jr nz,digits_count','inc hl')
    emit('inc b','ld a,b','cp 8','jr nz,digits_decode','digits_count:',
         'ld a,b','or a','jr nz,digits_start','pop bc','jp plain_1a',
         'digits_start:','ld c,b')
    load(1)
    emit('ld hl,(_fast_write_bias+6)','add hl,de','push hl')
    load(2)
    emit('ld hl,(_fast_read_bias+6)','add hl,de','pop de',"ex af,af'",'rrca',
         'digits_run:','ld a,(de)','adc a,(hl)','daa','ld (de),a','dec de','dec hl',
         'djnz digits_run','ld (ix+4),a')
    flags()
    for high,low in [(8,9),(10,11)]:
        emit(f'ld a,(ix+{low})','sub c',f'ld (ix+{low}),a',f'ld a,(ix+{high})','sbc a,0',f'ld (ix+{high}),a')
    emit('ld de,37','ld d,c','mlt de','add iy,de','ld hl,6','ld h,c','mlt hl',
         'ld a,l','add a,(ix+27)','ld (ix+27),a','pop bc','dec.sis bc','add.sis hl,bc',
         'ld b,h','ld c,l','jp next_op')

def bit_branch(emit):
    # BIT 7,H followed by JR Z/NZ. The first four bytes are already
    # available even for a cross-page fetch. Keep the archive-copy
    # candidate (JR Z,+8) available to the existing bulk copier.
    emit('bit_h7:', 'inc hl','ld a,(hl)','cp $28','jr nz,bit_h_nz',
         'inc hl','ld a,(hl)','cp 8','jp z,index_back','dec hl','jr bit_h_pair',
         'bit_h_nz:','cp $20','jp nz,bit_no_loop',
         'bit_h_pair:', 'push hl','lea hl,iy','ld de,19','add hl,de','pop hl','ld e,$7C','jp c,bit_no_loop',
         'ld a,(ix+5)','and 1','ld d,a','ld a,(ix+10)','and $A8','or d','or $10',
         'bit 7,a','jr nz,bit_h_set','or $44','bit_h_set:','ld (ix+5),a',
         'ld a,(ix+27)','add a,3','ld (ix+27),a','inc.sis bc','inc.sis bc',
         'ld a,(hl)','and 8','rlca','rlca','rlca','xor (ix+5)','and $40','jr nz,bit_h_skip',
         'inc hl','ld a,(hl)','ld e,a','add a,a','sbc a,a','ld d,a','ld h,b','ld l,c',
         'add.sis hl,de','ld b,h','ld c,l','ld de,20','jr bit_h_done',
         'bit_h_skip:','ld de,15','bit_h_done:','add iy,de','jp nc,next_op','jp finished')

def restore(emit,load,save):
    # POP AF / RET only reads memory. No alias restrictions are needed.
    emit('restore_return:', 'ld a,(ix+3)','cp $C0','jp c,restore_plain',
         'cp $FF','jr nz,restore_span','ld a,(ix+2)','cp $FD','jp nc,restore_plain',
         'restore_span:', 'lea hl,iy','ld de,19','add hl,de','jp c,restore_plain',
         'ld hl,(_fast_read_bias+9)','ld a,h','or l','jp z,restore_plain')
    load(3)
    emit('add hl,de','ld a,(hl)','ld (ix+5),a','inc hl','ld a,(hl)','ld (ix+4),a',
         'inc hl','ld c,(hl)','inc hl','ld b,(hl)','ld hl,4','add.sis hl,de')
    save(3,'hl')
    emit('inc (ix+27)','jp done_20')

def pointer_runs(emit,load,save):
    # Four instruction lookahead is always safe, including the scratch
    # path. INC/DEC HL do not change the guest flags or access memory.
    for op,amount in ((0x23,1),(0x2b,-1)):
        fall=f'pointer_one_{op}'
        emit(f'pointer_run_{op}:','inc hl','inc hl','ld a,(hl)',f'cp {op}',f'jr nz,pointer_miss2_{op}',
             'inc hl','ld a,(hl)',f'cp {op}',f'jr nz,pointer_miss3_{op}',
             'push hl','lea hl,iy','ld de,23','add hl,de','pop hl',f'jr c,pointer_miss3_{op}')
        load(2)
        emit(f'ld hl,{amount*4}','add.sis hl,de')
        save(2,'hl')
        emit('inc.sis bc','inc.sis bc','inc.sis bc',
             'ld a,(ix+27)','add a,4','ld (ix+27),a','ld de,24',
             'add iy,de','jp nc,next_op','jp finished',
             f'pointer_miss3_{op}:','dec hl',
             f'pointer_miss2_{op}:','dec hl','dec hl',f'jp {fall}')
