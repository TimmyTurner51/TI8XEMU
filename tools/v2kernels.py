"""Native fast-core entries for jit-v2. All matches use current instruction bytes."""


def kernels(emit):
    # Cross-bank exits use map_fetch's four patchable stubs. The JIT
    # never stores a host pointer into a separately switchable page.
    emit('public _v2_fetch','_v2_fetch:','dl low_fetch,bank_fetch,high_fetch,stack_fetch')
    # BC and HL are the fall-through and taken PCs. The mask is
    # bounded by seven, so the complete variable loop fits the guard.
    # RRA takes carry from AND, then from RR E on subsequent trips.
    emit('public _v2_shift','_v2_shift:','push hl','push bc','and (ix+4)',
         'jr z,v2_shift_zero','ld b,a','ld de,25','ld d,a','mlt de',
         'add iy,de','add a,a','add a,a','add a,10',
         'exx','add a,d','ld d,a','ld c,57','add iy,bc','exx',
         'ld e,(ix+9)','or a','ld a,(ix+8)',
         'v2_spin:','rra','rr e','djnz v2_spin',
         'ld a,e','ld (ix+4),a','call cold_flags','jr v2_unstack',
         'v2_shift_zero:','ld (ix+5),$54','ld a,(ix+9)','ld (ix+4),a',
         'exx','ld a,9','add a,d','ld d,a','ld c,63','add iy,bc','exx',
         'v2_unstack:','call stack_pop','ld (ix+8),d',
         'ld a,(ix+7)','ld (ix+9),a','call stack_pop','dec d','ld (ix+6),d',
         'pop bc','pop hl','ret z','ld c,l','ld b,h',
         'exx','ld c,5','add iy,bc','exx','ret')

    # Keep the counter's untaken edge inside native code. BC is
    # already past ADD HL,HL. Its handler owns the next time charge.
    emit('public _v2_scale','_v2_scale:',
         'ld a,(ix+8)','ld (ix+10),a','ld a,(ix+9)','ld (ix+11),a',
         'exx','ld a,12','add a,d','ld d,a','ld c,105','add iy,bc',
         'exx','jp op_29')

    # CSE CALL to any mapped low-page routine. Read both opcodes live,
    # preserve the DEC A device exit and use ordinary stack semantics.
    # Calls with a tight budget use the existing dispatcher instead.
    emit('public _v2_call','_v2_call:','exx','v2_cd_body:',
         'ld a,iyh','inc a','jp z,direct_cd',
         'inc hl','inc hl','inc hl','ld a,(hl)','dec hl','dec hl','dec hl',
         'cp $3D','jp z,fallback',
         'ld a,c','cp $A7','jr nz,v2_cd_safe','ld a,b','cp $18','jp z,fallback',
         'v2_cd_safe:',
         'ld a,(ix+3)','cp $C1','jp c,direct_cd',
         'ld de,0','inc hl','ld e,(hl)','inc hl','ld d,(hl)','dec hl','dec hl',
         'ld a,d','cp $3F','jp nc,direct_cd',
         'inc.sis bc','inc.sis bc',
         # Use the aligned word shortcut only when both bytes are
         # inside the page. Keep the live target in DE across the push.
         'ld a,(ix+3)','inc a','jr nz,v2_push_slow',
         'ld hl,(top_write_val)','ld a,h','or a','jr z,v2_push_slow',
         'ld a,(ix+2)','sub 2','jr c,v2_push_slow',
         'ld (ix+2),a','ld l,a','ld (hl),c','inc hl','ld (hl),b',
         'ld b,d','ld c,e','jr v2_called',
         'v2_push_slow:','push de','ld h,b','ld l,c','call stack_push_hl','pop bc',
         'v2_called:','ld hl,(low_fetch+1)','add hl,bc','ld a,(hl)','inc bc',
         # Resolve the callee after writing the return word. Any
         # opcode can enter through the live vector. Fold two NOPs
         # only when the following DI has its full fetch window.
         'exx','inc d','ld c,17','add iy,bc','exx','or a','jr z,v2_nops',
         'cp $21','jp nz,code_ready','exx','ld hl,(ops+3*$21)','jp (hl)','v2_nops:',
         'inc hl','ld a,(hl)','or a','jr nz,v2_one_nop',
         'inc hl','ld a,(hl)','cp $F3','jr nz,v2_two_nops',
         'inc bc','inc bc','exx','inc d','inc d','ld c,8','add iy,bc','jp _v2_di',
         'v2_two_nops:','dec hl','v2_one_nop:','dec hl','xor a','jp code_ready')

    # Resolve the actual popped PC, including a modified return word.
    # Never retain a native pointer across a stack change or a remap.
    emit('v2_link_return:','ld a,(ix+3)','inc a','jr nz,v2_pop_slow',
         'ld a,(ret_top_read)','cp $21','jr nz,v2_pop_slow',
         'ld hl,(ret_top_read+1)','ld l,(ix+2)','ld a,l','add a,2',
         'jr c,v2_pop_slow','ld (ix+2),a','ld c,(hl)','inc hl','ld b,(hl)',
         'jr v2_popped','v2_pop_slow:','call ordinary_pop','ld b,d','ld c,e','v2_popped:',
         'exx','inc d','ld c,10','add iy,bc','exx','jp c,finished',
         'ld a,b','sub $40','cp $3F','jp nc,next_op',
         'ld a,(bank_fetch)','cp $21','jp nz,next_op',
         'ld hl,(bank_fetch+1)','add hl,bc','ld a,(hl)','cp $FD','jr z,v2_ret_fd',
         'jp v2_fetched','v2_ret_fd:','inc bc','exx','ld hl,(ops+3*$FD)','jp (hl)')

    # The carry exit performs a real conditional return. On the other
    # two paths the ADD flags die at CP. DE retains the summed address.
    emit('public _v2_carry','_v2_carry:','jp ret_cc_take',
         'public _v2_compare','_v2_compare:','ld (ix+4),a',
         'ld hl,0','ld h,(ix+10)','ld l,(ix+11)','ld d,(ix+8)','ld e,(ix+9)',
         'add.sis hl,de','ld de,0','ld d,h','ld e,l','call read',
         'ld l,a','ld a,(ix+4)','cp l','ret nz',
         'ld (ix+10),d','ld (ix+11),e','and $28','or $42','ld (ix+5),a','xor a','ret',
         'public _v2_step','_v2_step:','ex de,hl','ld (ix+7),a','ld e,a',
         'ld d,(ix+6)','or a','sbc.sis hl,de','ld (ix+10),h','ld (ix+11),l',
         'ld a,h','jp cold_flags')

    # BC holds the return address left on the guest stack. The read
    # must precede the write in case HL aliases the stack slot.
    emit('public _v2_loop','_v2_loop:','ex de,hl','ld (ix+7),a','ld e,a',
         'ld d,(ix+6)','or a','sbc.sis hl,de','ld de,0','ld d,h','ld e,l',
         'call read','push de','ld de,0','ld d,(ix+3)','ld e,(ix+2)',
         'ld hl,(_fast_write_bias+9)','add hl,de','dec hl','ld (hl),b',
         'dec hl','ld (hl),c','pop hl','ret')

    # The prior six fetches used 54 ticks. For pending interrupts
    # resume directly at EI with its original fetch pointer and PC+1.
    emit('public _v2_finish','_v2_finish:','xor a','ld (ix+28),a','ld (ix+29),a',
         'exx','ld a,6','add a,d','ld d,a','ld c,54','add iy,bc','exx',
         'ld a,(_g_int_line)','or a','jp nz,do_ei','ld (ix+28),1','ld (ix+29),1',
         'exx','inc d','ld c,4','add iy,bc','exx','jp v2_link_return')

    # Sampled LDIs share one mapped copy. BC is the run length,
    # independent of the guest counter (which may wrap through zero).
    emit('public _v2_ret','_v2_ret:','jp op_c9',
         'public _v2_ldi','_v2_ldi:',
         'ld h,(ix+6)','ld l,(ix+7)','or a','sbc.sis hl,bc',
         'ld (ix+6),h','ld (ix+7),l','ld a,(ix+5)','and $C1','ld e,a',
         'ld a,h','or l','jr z,v2_no_pv','set 2,e','v2_no_pv:','push de')
    for off,bias in ((10,'read'),(8,'write')):
        emit('ld hl,0',f'ld h,(ix+{off})',f'ld l,(ix+{off+1})',
             f'ld de,(_fast_{bias}_bias+6)','push hl','add.sis hl,bc',
             f'ld (ix+{off}),h',f'ld (ix+{off+1}),l','pop hl','add hl,de')
        if off==10:
            emit('push hl')
    emit('ex de,hl','pop hl','ldir','dec de','ld a,(de)','add a,(ix+4)',
         'ld h,a','and 8','bit 1,h','jr z,v2_xy','or $20','v2_xy:',
         'pop de','or e','ld (ix+5),a','ret')

    # POP AF / EI / RET. Keep pending interrupts and EI delay on
    # the ordinary path. All three bytes fit the mapped fetch window.
    emit('public _v2_save','public _v2_restore')
    emit('public _v2_pop','_v2_pop:','exx','inc hl','ld a,(hl)','cp $FB',
         'jr nz,v2_pop_miss','inc hl','ld a,(hl)','dec hl','cp $C9',
         'jr nz,v2_pop_miss','ld a,(_g_int_line)','or a','jr nz,v2_pop_miss',
         'push hl','lea hl,iy','ld de,23','add hl,de','pop hl','jr nc,_v2_restore','jr v2_pop_miss',
         '_v2_restore:','call stack_pop','ld (ix+4),d','ld (ix+5),e',
         'ld (ix+28),1','ld (ix+29),1','exx','inc d','inc d',
         'ld c,14','add iy,bc','exx','jp v2_link_return',
         'v2_pop_miss:','dec hl','jp op_f1')

    # DI / PUSH AF followed by IN n. The push cannot alias the
    # following instruction in fixed ROM. Enter the input kernel
    # after EXX and preserve the actual two-byte stack write.
    emit('public _v2_di','_v2_di:','exx','ld a,b','cp $3F','jp nc,do_di',
         'ld a,(ix+3)','cp $C1','jp c,do_di','ld a,iyh','inc a','jp z,do_di',
         'inc hl','ld a,(hl)','cp $F5','jp nz,do_di','inc hl','ld a,(hl)',
         'cp $DB','jr z,_v2_save','jp do_di','_v2_save:','xor a','ld (ix+28),a','ld (ix+29),a',
         'push hl','ld h,(ix+4)','ld l,(ix+5)','call stack_push_hl','pop hl',
         'inc bc','inc bc','exx','inc d','inc d','ld c,15','add iy,bc',
         'jp _v2_input')

    # A live fetch with a verified four-byte window can always enter
    # the current vector, even after a modified return or bank change.
    emit('v2_fetched:','inc bc','jp code_ready')
    # Taken branch after OR A. Preserve parity and take X/Y from A.
    emit('public _v2_or_exit','_v2_or_exit:',
         'ld (ix+24),e','ld (ix+25),d','push af','pop de',
         'xor e','and $28','xor e','ld (ix+5),a','call v2_bit_commit','jp next_op')

    emit('public _v2_bit_tail','_v2_bit_tail:','call _v2_bit_exit','jp next_op')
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
         'ld de,0','ld e,l','add iy,de','ret nc','pop hl','jp _jit_done')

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
         'v2_absolute:','inc hl','ld c,(hl)','inc hl','ld b,(hl)',
         'ld a,d','or e','jr nz,v2_abs_done',
         # OR A tested zero. The JP destination can itself start a CALL.
         'ld (ix+5),$44','exx','inc d','ld c,10','add iy,bc','exx',
         'ld a,b','sub $40','cp $3F','jp nc,next_op',
         'ld hl,(bank_fetch+1)','add hl,bc','ld a,(hl)','cp $CD','jp nz,v2_fetched',
         'inc bc','jp v2_cd_body',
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
         'inc hl','inc hl','ld a,(hl)','cp $CB','jp nz,v2_short',
         'inc hl','ld a,(hl)','and $C7','cp $47','jp nz,v2_short',
         'ld a,(hl)','dec a','inc hl','ld l,(hl)','ld h,a',
         'ld a,l','cp $C4','jp nz,v2_short',
         'ld a,h','exx','ld c,a','ld hl,bit_table','add hl,bc',
         'ld a,(hl)','exx','and e','jp nz,v2_short',
         'ld a,e','and $28','or $54','ld (ix+5),a',
         'ld hl,5','add hl,bc','ld b,h','ld c,l',
         'exx','ld a,4','add a,d','ld d,a','ld c,25','add iy,bc','exx',
         # The branch behind the skipped CALL may return to POP AF.
         # The original AND reserved at least 257 ticks at entry.
         'ld a,b','cp $3F','jp nc,next_op','ld hl,(low_fetch+1)','add hl,bc',
         'ld a,(hl)','cp $18','jp nz,v2_fetched','inc hl','ld a,(hl)',
         'inc bc','inc bc','ld l,a','add a,a','sbc a,a','ld h,a','add.sis hl,bc',
         'ld c,l','ld b,h','exx','inc d','ld c,12','add iy,bc','exx',
         'ld a,b','cp $3F','jp nc,next_op','ld hl,(low_fetch+1)','add hl,bc',
         'ld a,(hl)','cp $F1','jp nz,v2_fetched','inc bc','exx','jp _v2_pop',
         'v2_short:','ld a,7',
         'v2_edge:','exx','inc d','ld c,a','add iy,bc','exx',
         'v2_materialize:','ld a,e','or a','push af','pop hl','xor l','and $28',
         'xor l','or d','ld (ix+5),a','jp next_op')

    # LDI / LD A,B / OR C. Only the final logical flags are observable.
    # All four bytes are in the fetch window, even at a page boundary.
    # Restrict the write to direct RAM and exclude aliasing code pages.
    emit('public _v2_ed','_v2_ed:','exx','inc hl','ld a,(hl)','inc.sis bc',
         'cp $5B','jp z,ed_91','cp $B0','jp z,short_ldir',
         'cp $A0','jp nz,ed_tail','dec hl','dec.sis bc',
         'public _v2_gate','_v2_gate:','jp v2_default',
         'public _v2_normal','_v2_normal:','exx','v2_default:','inc hl','inc.sis bc','ld a,b','cp $1A','jp z,copy_decimal','inc hl','ld a,(hl)','cp $78','jr nz,v2_ed_three',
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
