"""Native blocks for repeated Z80 arithmetic and copy setup sequences.
The dispatcher enters with BC pointing just beyond the first opcode.
Reject partial instructions, mappings and short time slices before committing.
"""

def emit_blocks(emit,load,save,flags):
    stride_output(emit,load,save)
    divide(emit,load,save,flags)
    emit('scale_add:','inc.sis bc','inc.sis bc')
    load(2,'hl',short=True)
    load(1,short=True)
    emit('add.sis hl,hl','add.sis hl,de','add.sis hl,hl')
    save(2,'hl')
    emit('call add16_flags','exx','inc d','inc d','inc d',
         'ld c,33','add iy,bc','exx','jp nc,next_op','jp finished')
    # RRA / RR E / DJNZ. A shift through the carry bit. The final RR
    # supplies all the flags, including the two undocumented result bits.
    emit('rr_pair:', 'ld a,b','sub $C1','cp $3E','jp nc,rr_single',
         'push hl','inc hl','inc hl','ld a,(hl)','cp $1B','jr nz,rr_miss',
         'inc hl','ld a,(hl)','cp $10','jr nz,rr_miss',
         'inc hl','ld a,(hl)','cp $FB','jr nz,rr_miss',
         'ld a,(ix+6)','dec a','cp 8','jr nc,rr_miss',
         'lea hl,iy','ld de,199','add hl,de','jr c,rr_miss','pop hl',
         'push bc','ld b,(ix+6)','ld e,(ix+9)','ld a,(ix+5)','rrca',
         'ld a,(ix+4)','rr_loop:', 'rra','rr e','djnz rr_loop',
         'ld (ix+4),a','ld (ix+9),e')
    flags('e')
    emit('ld a,(ix+6)','ld (ix+6),b','ld hl,25','ld h,a','mlt hl',
         'add a,a','add a,a','add a,(ix+27)','ld (ix+27),a',
         'ld de,-5','add hl,de','ex de,hl','add iy,de','pop bc',
         'ld hl,4','add hl,bc','ld c,l','ld b,h','jp next_op',
         'rr_miss:','pop hl','jp rr_single')
    # Multiply one byte by repeated shifts and conditional 16-bit adds.
    # DJNZ preserves the flags of ADD A,A or the conditional ADD HL,DE.
    emit('mul_try:', 'ld a,b','sub $C1','cp $3E','jp nc,mul_plain',
         'push hl','inc hl','inc hl')
    for v in (0x30,1,0x19,0x10,0xf9):
        emit('ld a,(hl)',f'cp {v}','jr nz,mul_reject','inc hl')
    emit('ld a,(ix+6)','dec a','cp 8','jr nc,mul_reject',
         'lea hl,iy','ld de,367','add hl,de','jr c,mul_reject',
         'pop hl','push bc','ld b,(ix+6)','ld c,(ix+27)')
    load(2,'hl')
    load(1)
    emit('ld a,(ix+4)','mul_loop:', 'add.sis hl,hl','add a,a','jr c,mul_plus',
         'djnz mul_even','jr mul_finish_even',
         'mul_plus:', 'push af','add.sis hl,de','djnz mul_odd','jr mul_finish_odd',
         'mul_odd:', 'pop af','push de','ld de,46','add iy,de','pop de',
         'inc c','jr mul_r',
         'mul_even:', 'push de','ld de,40','add iy,de','pop de',
         'mul_r:', 'inc c','inc c','inc c','inc c','jr mul_loop',
         'mul_reject:', 'pop hl','jp mul_plain',
         'mul_finish_odd:', 'push af','pop de','ld a,e','and $11','ld e,a',
         'ld a,h','and $28','or e','ld e,a','pop af','ld (ix+4),a')
    # Preserve result HL before using it as a flag temporary.
    save(2,'hl')
    emit('push af','pop hl','ld a,l','and $C4','or e','ld (ix+5),a',
         'inc c','ld de,41','jr mul_done',
         'mul_finish_even:', 'ld (ix+4),a')
    save(2,'hl')
    flags()
    emit('ld de,35','mul_done:', 'ld (ix+6),b','ld a,c','add a,4','ld (ix+27),a',
         'add iy,de','pop bc','ld hl,6','add hl,bc','ld c,l','ld b,h','jp next_op')

    # PUSH HL / LD HL,(base) / LD DE,(offset) / ADD HL,DE followed by
    # one of three common ways to set up HL, DE and BC for a block copy.
    # The immediate pointers are read only after all opcode guards pass.
    # Code, input words and the pushed words occupy disjoint offsets even
    # when two slots alias. Require enough budget to start the copy.
    emit('copy_try:', 'ld a,b','sub $C1','cp $2E','jp nc,copy_plain',
         'ld a,(ix+3)','cp $F1','jp c,copy_plain',
         'push hl','lea hl,iy','ld de,194','add hl,de','jp c,copy_restore',
         'ld hl,(_fast_read_bias+6)','ld a,h','or l','jp z,copy_restore',
         'ld hl,(_fast_write_bias+9)','ld a,h','or l','jp z,copy_restore',
         'pop hl','push iy','push hl','pop iy')
    def verify(seq,off=0):
        # Compare fixed opcode runs as native 24-bit words. Never read
        # beyond the verified span or across a variable guest operand.
        branch='jp' if off==10 else 'jr'
        i=off
        while i<off+len(seq):
            chunk=seq[i-off:i-off+3]
            if len(chunk)==3 and all(isinstance(v,int) for v in chunk):
                emit(f'ld hl,(iy+{i})',f'ld de,{int.from_bytes(bytes(chunk),"little")}',
                     'or a','sbc hl,de',f'{branch} nz,copy_reject')
                i+=3
                continue
            t=chunk[0]
            if t=='@':
                # Word starts in 8000h..AEFFh, never touches the stack.
                emit(f'ld a,(iy+{i+1})','sub $80','cp $2F',f'{branch} nc,copy_reject')
            elif t is not None:
                emit(f'ld a,(iy+{i})',f'cp {t}',f'{branch} nz,copy_reject')
            i+=1
    # Every accepted setup now includes ED B0. Make the two-byte
    # lookahead part of the same code validation as the stack operations.
    # BC holds slot 2's mapping bias until all indirect operands are read.
    def word(off):
        emit('ld hl,0',f'ld l,(iy+{off})',f'ld h,(iy+{off+1})',
             'add hl,bc','ld hl,(hl)')
    def begin():
        emit('push bc','ld bc,(_fast_read_bias+6)')
    def retire(size,ticks,refresh):
        # DE = destination and HL = count, low 16 bits only. No write
        # to guest registers until either copy completion or a miss.
        emit('pop bc','pop iy','push hl',f'ld hl,{size-1}',
             'exx',f'ld a,{refresh}','add a,d','ld d,a',
             f'ld c,{ticks}','add iy,bc','exx','jp copy_exit')
    verify([0xed,0x5b,'@',None,0x19],4)
    verify(['@'],2)
    emit('ld a,(iy+9)','cp $ED','jp z,copy_length','cp $11','jr nz,copy_reject')
    verify([0x19],12)
    emit('ld a,(iy+13)','cp $ED','jr z,copy_word')
    verify([1,None,None,0xeb,0xe1,0xed,0xb0],13)
    begin()
    emit('call copy_address','ld hl,(iy+14)')
    retire(20,103,10)
    emit('copy_reject:', 'push iy','pop hl','pop iy','jp copy_plain',
         'copy_word:')
    verify([0x4b,'@',None,0xeb,0xe1,0xed,0xb0],14)
    begin()
    emit('call copy_address')
    word(15)
    retire(21,113,11)
    emit('copy_length:')
    verify([0x5b,'@',None,0x19,0xe5,0x2a,'@',None,0xed,0x5b,'@',None,0xb7,0xed,0x52,0xd1,0xe3,0xc1,0xed,0xb0],10)
    begin()
    emit('call copy_sum','push hl')
    word(11)
    emit('pop de','add.sis hl,de','push hl')
    word(16)
    emit('push hl')
    word(20)
    emit('ex de,hl','pop hl','or a','sbc.sis hl,de','ld d,h','push hl')
    flags('d')
    emit('call stack_slot','pop bc','pop de',
         'ld (hl),b','dec hl','ld (hl),c','dec hl','ld (hl),d','dec hl','ld (hl),e',
         'push bc','pop hl')
    retire(30,194,18)
    emit('copy_exit:', 'add hl,bc','ld c,l','ld b,h','pop hl','jp ldir_live',
         'copy_restore:', 'pop hl','jp copy_plain',
         'copy_sum:')
    word(2)
    emit('push hl')
    word(6)
    emit('pop de','add.sis hl,de','ret',
         'stack_slot:', 'ld hl,(_fast_write_bias+9)','ld de,0','ld d,(ix+3)','ld e,(ix+2)',
         'add hl,de','dec hl','ret',
         'copy_address:', 'call stack_slot','ld a,(ix+10)','ld (hl),a',
         'dec hl','ld a,(ix+11)','ld (hl),a','call copy_sum',
         'ld de,(iy+10)','add.sis hl,de','call add16_flags','ex de,hl','ret')


def divide(emit,load,save,flags):
    # Restoring division. Link the carry, compare and subtract paths of
    # ADD HL,HL / RLA / JR C / CP E / JR C / SUB E / INC L / DJNZ.
    # The loop contains no stores. Check live bytes including both
    # displacements before using it on mutable memory. Only accept the
    # interior of a directly mapped slot, never the four-byte scratch.
    emit('divide_try:', 'ld a,b','and $3F','dec a','cp $3E','jp nc,mul_plain',
         'ld a,b','rlca','rlca','and 3','ld de,0','ld e,a',
         'push hl','ld hl,_fast_read_bias','add hl,de','add hl,de','add hl,de',
         'ld hl,(hl)','add hl,bc','dec hl','pop de','or a','sbc hl,de',
         'jp nz,mul_plain','ex de,hl','inc hl')
    emit('inc hl','ld a,(hl)','cp $B9','jp z,divide_short',
         'cp $38','jp nz,mul_plain')
    for v in (3,0xbb,0x38,2,0x93,0x2c,0x10,0xf5):
        emit('inc hl','ld a,(hl)',f'cp {v}','jp nz,mul_plain')
    emit('ld a,(ix+6)','dec a','cp 16','jp nc,mul_plain',
         'lea hl,iy','ld de,859','add hl,de','jp c,mul_plain',
         'push bc','ld b,(ix+6)','ld c,(ix+27)','ld e,(ix+9)')
    load(2,'hl')
    emit('ld a,(ix+4)','div_loop:', 'add.sis hl,hl','rla',
         'jr c,div_carry','cp e','jr c,div_less',
         'sub e','inc l','djnz div_sub_again','ld d,49','jr div_sub_end',
         'div_carry:', 'sub e','inc l','djnz div_carry_again',
         'ld d,43','jr div_sub_end',
         'div_less:', 'djnz div_less_again','ld d,46','jr div_finish')
    # Non-final passes discard flags. The next shift sets carry and
    # either CP E or SUB E defines all flags before the next exit.
    for name,t,r in [('sub',54,8),('carry',48,6),('less',51,6)]:
        emit('div_'+name+'_again:', 'push de',f'ld de,{t}','add iy,de',
             'pop de',*(['inc c']*(r-6)), 'jr div_again')
    emit('div_again:',*(['inc c']*6),'jr div_loop',
         'div_sub_end:', 'ld e,l')
    # Preserve AF until the flag extraction. Extra refresh on the
    # eight-instruction path is added after saving flags.
    emit('div_finish:', 'ld (ix+4),a')
    save(2,'hl')
    flags('e')
    emit('ld (ix+6),b','ld a,d','cp 49','jr nz,div_short',
         'inc c','inc c','div_short:', 'ld a,c','add a,6','ld (ix+27),a',
         'ld hl,0','ld l,d','ex de,hl','add iy,de','pop bc','ld hl,10',
         'add hl,bc','ld c,l','ld b,h','jp next_op')
    # ADD HL,HL / RLA / CP C / JR C,+2 / SUB C / INC L / DJNZ -9.
    # This version always compares after RLA, even on carry out.
    emit('divide_short:')
    for v in (0x38,2,0x91,0x2c,0x10,0xf7):
        emit('inc hl','ld a,(hl)',f'cp {v}','jp nz,mul_plain')
    emit('ld a,(ix+6)','dec a','cp 16','jp nc,mul_plain',
         'lea hl,iy','ld de,747','add hl,de','jp c,mul_plain',
         'push bc','ld b,(ix+6)','ld c,(ix+27)','ld e,(ix+7)')
    load(2,'hl',short=True)
    emit('ld a,(ix+4)','quotient_loop:','add.sis hl,hl','rla','cp e',
         'jr c,quotient_less','sub e','inc l','djnz quotient_sub_next',
         'ld e,l','ld d,42','jr quotient_done',
         'quotient_less:','djnz quotient_less_next','ld d,39','jr quotient_done',
         'quotient_sub_next:','inc c','inc c','push de','ld de,47','jr quotient_next',
         'quotient_less_next:','push de','ld de,44',
         'quotient_next:','add iy,de','pop de',*(['inc c']*5),'jr quotient_loop',
         'quotient_done:','ld (ix+4),a')
    save(2,'hl')
    flags('e')
    emit('ld (ix+6),b','ld a,d','cp 42','jr nz,quotient_exit','inc c','inc c',
         'quotient_exit:','ld a,c','add a,5','ld (ix+27),a',
         'ld hl,0','ld l,d','ex de,hl','add iy,de','pop bc','ld hl,8',
         'add hl,bc','ld c,l','ld b,h','jp next_op')


def stride_output(emit,load,save):
    # PUSH AF / LD DE,nn have retired. BC and HL point at ED. Match
    # OUTI / ADD HL,DE / POP AF / DJNZ back to PUSH in the live page.
    # Keep the already written AF word on the stack for every iteration.
    # The port never changes mapping and there are no other RAM stores.
    emit('out_reject:', 'pop hl','jp push_ed',
         'stride_out:', 'ld a,b','sub $C1','cp $2E','jp nc,push_ed',
         'ld a,(ix+3)','cp $F0','jp c,push_ed',
         'ld a,(ix+2)','cp $FE','jp nc,push_ed',
         'push hl','ld hl,(_fast_write_bias+9)','ld de,(_fast_read_bias+9)',
         'or a','sbc hl,de','jr nz,out_reject','pop hl','push hl',
         'ld de,(hl)','ld hl,$19A3ED','or a','sbc hl,de','jr nz,out_reject',
         'pop hl','push hl','inc hl','inc hl','inc hl','ld de,(hl)',
         'ld hl,$F610F1','or a','sbc hl,de','jr nz,out_reject',
         'ld a,(_fast_t6a04)','or a','jr z,out_reject',
         'ld a,(_g_word8)','or a','jr z,out_reject',
         'ld a,(_g_y)','cp 12','jr nc,out_reject',
         'lea hl,iy','ld de,50','add hl,de','jr c,out_reject',
         'pop hl','add iy,de','ld a,(ix+2)','add a,2','ld (ix+2),a',
         'ld a,(ix+27)','sub 2','ld (ix+27),a')
    load(2)
    emit('out_iter:', 'call read','push af',
         'ld l,(ix+9)','ld h,(ix+8)','inc.sis de','add.sis hl,de',
         'ld e,l','ld d,h','pop af','push de','ld l,a','ld a,(_g_y)',
         'call t6_store','pop de',
         # OUTI and DJNZ both decrement B. POP restores both A and F.
         'ld a,(ix+27)','add a,7','ld (ix+27),a',
         'dec (ix+6)','dec (ix+6)','jr z,out_end',
         'lea hl,iy','push de','ld de,71','add hl,de','jr c,out_pause',
         'add iy,de','pop de','jr out_iter',
         'out_pause:', 'pop de','ld hl,-4','jr out_finish',
         'out_end:', 'push de','ld de,-5','add iy,de','pop de','ld hl,6',
         'out_finish:', 'add hl,bc','ld c,l','ld b,h')
    save(2)
    emit('jp next_op')

def successors(emit,load,save,paths):
    # ADD HL,DE / LD A,(nn) / CP (HL) / JR cc. CP replaces all
    # arithmetic flags. Use ordinary reads, including across slots.
    # Only probe code in the first two banks. Exclude both
    # edges of each bank and require an unsplit second mapping.
    emit('probe_add:','inc hl','ld a,(hl)','cp $3A','jp nz,op_19',
         'ld a,iyh','inc a','jp z,op_19','ld a,b','dec a','cp $3E','jr c,add_direct',
         'sub $40','cp $3E','jp nc,op_19','ld a,(bank_fetch)','cp $21','jp nz,op_19',
         'add_direct:','inc hl','ld de,0','ld e,(hl)','inc hl','ld d,(hl)',
         'inc hl','ld a,(hl)','cp $BE','jp nz,op_19','inc hl','push hl',
         'call read','ld (ix+4),a')
    load(2,'hl',short=True)
    load(1,short=True)
    emit('add.sis hl,de')
    if 'compare_stride' in paths:
        from hotpaths import compare_stride
        compare_stride(emit,save)
    else:
        save(2,'hl')
        emit('ld de,0','ld d,h','ld e,l','call read','ld e,a',
             'ld a,(ix+4)','cp e','push af','pop hl','ld a,e','xor l','and $28',
             'xor l','ld (ix+5),a','pop hl',
             'inc bc','inc bc','inc bc','inc bc',
             'exx','inc d','inc d','inc d','ld c,31','add iy,bc','exx','jr test_direct')

    # A direct IN latch cannot change the mapping or the interrupt
    # line. HL was kept in the main bank during the counter update.
    # AND fits the four-byte fetch window even at a split mapping.
    emit('masked_input:','exx','ld e,a','inc hl','ld a,(hl)','cp $E6',
         'jr nz,mask_single','ld a,iyh','inc a','jr z,mask_single',
         'inc hl','ld a,e','and (hl)','ld (ix+4),a','call cold_flags',
         'inc.sis bc','inc.sis bc','exx','inc d','inc d','ld c,18','add iy,bc','exx',
         'ld a,b','dec a','cp $3E','jp nc,next_op','inc hl',
         'test_direct:','ld a,(hl)','cp $28','jr z,test_z',
         'cp $20','jp nz,next_op','inc bc','jp op_20','test_z:','inc bc','jp op_28',
         'mask_single:','ld a,e','jp in_done')

    # LD HL,(nn) / LD DE,nn or LD DE,(nn) / optional ADD HL,DE.
    # Bias the first read once and retain its value in a host pair.
    # The caller has checked that PC+3 is in C100..FEFF. The first
    # operand must fit a direct page including the ignored high byte.
    # The second goes through read16, which handles wrap and splits.
    emit('word_follow:',
         'ld a,(stack_fetch)','cp $21','jp nz,word_single',
         'ld a,iyh','inc a','jp z,word_single',
         'ld a,d','sub $80','cp $3F','jp nc,word_single',
         'ld a,(hl)','inc hl','cp $11','jr z,word_immediate',
         'ld a,(hl)','cp $5B','jp nz,word_single','inc hl',
         'push hl','ld hl,(_fast_read_bias+6)','ld a,h','or l','jr z,word_miss',
         'add hl,de','ld de,(hl)','pop hl','push de',
         'ld de,0','ld e,(hl)','inc hl','ld d,(hl)','inc hl',
         'push hl','call read16','pop hl','inc bc','inc bc','inc bc','inc bc',
         'exx','inc d','inc d','inc d','ld c,36','add iy,bc','exx','jr word_pair',
         'word_miss:','pop hl','jp word_single',
         'word_immediate:','push hl','ld hl,(_fast_read_bias+6)',
         'ld a,h','or l','jr z,word_miss','add hl,de','ld de,(hl)','pop hl','push de',
         'ld de,(hl)','inc hl','inc hl','inc bc','inc bc','inc bc',
         'exx','inc d','inc d','ld c,26','add iy,bc','exx','word_pair:')
    save(1)
    emit('ld a,(hl)','pop hl','cp $19','jr nz,word_result',
         'inc bc','add.sis hl,de','call add16_flags',
         'inc (ix+27)','ld de,11','add iy,de','word_result:')
    save(2,'hl')
    emit('jp next_op')

    # RLA / JR C,+2 / two skipped bytes / DJNZ back. A run of
    # high bits takes the branch every time. The alternate path
    # can contain arbitrary bytes and must never be speculated.
    # B=1..8 needs at most 227 T-states. JR and DJNZ preserve F.
    emit('probe_rotate:','ld a,(ix+4)','inc a','jp nz,rot_23',
         'ld a,b','dec a','cp $3E','jp nc,rot_23','ld a,iyh','inc a','jp z,rot_23',
         'ld a,(ix+6)','dec a','cp 8','jp nc,rot_23','push hl',
         'inc hl','ld a,(hl)','cp $38','jr nz,rotate_miss','inc hl','ld a,(hl)',
         'cp 2','jr nz,rotate_miss','inc hl','inc hl','inc hl','ld a,(hl)',
         'cp $10','jr nz,rotate_miss','inc hl','ld a,(hl)','cp $F9','jr nz,rotate_miss',
         'pop hl','ld hl,6','add hl,bc','ld b,h','ld c,l','push bc',
         'ld b,(ix+6)','ld hl,29','ld h,b','mlt hl','ld de,-5','add hl,de',
         'ex de,hl','add iy,de','ld a,b','add a,a','add a,b','add a,(ix+27)',
         'ld (ix+27),a','ld a,(ix+5)','rrca','ld a,$FF','rotate_loop:',
         'rla','djnz rotate_loop','ld (ix+6),b','pop bc','ld (ix+4),a',
         'and $28','or 1','ld e,a','ld a,(ix+5)','and $C4','or e','ld (ix+5),a',
         'jp next_op','rotate_miss:','pop hl','jp rot_23')
