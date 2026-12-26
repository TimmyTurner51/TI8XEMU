"""Verified short device routines. Never change the ROM or execute guest code.

Only enter from the PUSH at a matching PC. Preserve the scratch bytes
left on the guest stack even when all registers get popped. The final
RET, when present, is executed by its ordinary handler.
"""
# Entry addresses and first opcodes, indexed as in src/patterns.h
patterns = {
    0x1837: 'c5',
    0x6bd2: 'e5',
    0x6be4: 'e5',
    0x0cc3: 'f5',
    0x0cdb: 'f5',
    0x68fa: 'db',
    0x0ce6: 'f5',
}

def prefix(emit, op):
    for pc,code in patterns.items():
        if pc!=0xce6 and int(code[:2],16)==op:
            emit('ld a,c',f'cp {(pc+1)&255}',f'jp z,block_{pc}')
    emit(f'ordinary_{op}:')

def blocks(emit):
    emit('extern _fast_pattern')
    for i,(pc,code) in enumerate(patterns.items()):
        if pc in (0x68fa,0xce6): continue
        slow = 'ordinary_'+str(int(code[:2],16))
        # Keep the entire sequence, including RET, in this slice.
        cost = [81,92,141,106,46][i]
        emit(f'block_{pc}:','ld a,b',f'cp {pc>>8}',f'jp nz,{slow}',
             f'ld a,(_fast_pattern+{i})','or a',f'jp z,{slow}',
             'lea hl,iy',f'ld de,{cost-1}','add hl,de',f'jp c,{slow}')
        if pc>=0x4000:
            emit('ld a,(_g_mem_mode)','or a',f'jp nz,{slow}',
                 'ld a,(_g_bank_a_page)','cp $7C',f'jp nz,{slow}',
                 'ld hl,(_fast_write_bias+6)','ld a,h','or l',f'jp z,{slow}')
        # SP in Fxxx ensures no wrap or alias with offsets 1CAC/1CAD.
        emit('call block_sp',f'jp c,{slow}')
        def spill(high,low):
            emit('dec hl',f'ld a,(ix+{high})','ld (hl),a',
                 'dec hl',f'ld a,(ix+{low})','ld (hl),a')
        def retire(t, r, dest='op_c9'):
            emit('ld a,(ix+27)',f'add a,{r}','ld (ix+27),a',
                 f'ld de,{t}','add iy,de',f'jp {dest}')
        if pc==0x1837:
            # Port 2 bit 7 is always one. A is restored via BC, F is
            # the result of XOR 80h applied to 80h.
            spill(6,7)
            spill(4,5)
            emit('ld (ix+5),$44')
            retire(71,8)
        elif pc==0x6bd2:
            spill(10,11)
            emit('ld hl,(_fast_write_bias+6)','ld de,$9CAC','add hl,de',
                 'ld a,(_g_portreg+32)','and 1','ld (ix+4),a','jr z,short_timer',
                 'ld (ix+5),$10','ld (hl),$FF','inc hl','ld (hl),$FF')
            retire(77,7)
            emit('short_timer:', 'ld (ix+5),$54','ld (hl),0','inc hl','ld (hl),$68')
            retire(82,8)
        elif pc==0x6be4:
            spill(10,11)
            emit('ld hl,(_fast_write_bias+6)','ld de,$9CAC','add hl,de',
                 'ld e,(hl)','inc hl','ld d,(hl)','dec.sis de',
                 'ld (hl),d','dec hl','ld (hl),e','ld a,d','or e','jr z,timer_zero',
                 'ld (ix+4),0','ld (ix+5),$44')
            retire(124,15)
            emit('timer_zero:','ld (ix+4),1','ld (ix+5),0')
            retire(131,16)
        elif pc==0x0cc3:
            # For the three conditional delays preserve the return PC
            # and temporary AF left by the final CALL/PUSH on the stack.
            spill(4,5)
            emit('push hl','ld l,(ix+22)','ld h,(ix+23)','ld de,$41','add.sis hl,de',
                 'ld e,l','ld d,h','call read','pop hl','bit 3,a','jr nz,lcd_delay',
                 'ld (ix+24),e','ld (ix+25),d')
            retire(96,10)
            emit('lcd_delay:', 'ld a,(_fast_pattern+6)','or a',f'jp z,{slow}',
                 'push hl','lea hl,iy','push de','ld de,255','add hl,de','pop de','pop hl',
                 f'jp c,{slow}','ld (ix+24),e','ld (ix+25),d',
                 'dec hl','ld (hl),$0C','dec hl','ld (hl),$D7',
                 'dec hl','ld (hl),2','dec hl','ld a,d','and $28','or $10','ld (hl),a')
            retire(246,25)
        else:
            spill(4,5)
            # Stop immediately before the real display OUT.
            emit('ld bc,$0CE3','ld a,(ix+27)','add a,4','ld (ix+27),a')
            emit('jp done_46')
    emit('block_sp:','ld a,(ix+3)','cp $F0','ret c',
         'ld hl,(_fast_write_bias+9)','ld a,h','or l','jr z,block_sp_no',
         'ld de,0','ld d,(ix+3)','ld e,(ix+2)','add hl,de','or a','ret',
         'block_sp_no:','scf','ret')


    # CALL LCD-ready through RET. Limit the fast path to the OS flag
    # location and a disjoint stack. R, WZ, and all stack residue must
    # match even when a conditional delay is taken. BC already holds
    # the return PC. Leave the next IN/OUT to its normal device handler.
    emit('lcd_call:', 'ld a,(ix+23)','cp $89','jp nz,call_plain',
         'ld a,(ix+22)','cp $F0','jp nz,call_plain',
         'ld a,(ix+3)','cp $F0','jp c,call_plain',
         'lea hl,iy','ld de,272','add hl,de','ld de,$0CC3','jp c,call_plain',
         'lcd_call_bias:','ld hl,0','ld d,(ix+3)','ld e,(ix+2)','add hl,de',
         'dec hl','ld (hl),b','dec hl','ld (hl),c',
         'dec hl','ld a,(ix+4)','ld (hl),a','dec hl','ld a,(ix+5)','ld (hl),a',
         'ld (ix+24),$31','ld (ix+25),$8A',
         'ex de,hl','lcd_flag_ptr:','ld hl,0','bit 3,(hl)','jr nz,lcd_call_long',
         'ld de,123','ld a,12','jr lcd_call_retire',
         'lcd_call_long:', 'ex de,hl','dec hl','ld (hl),$0C','dec hl','ld (hl),$D7',
         'dec hl','ld (hl),2','dec hl','ld (hl),$18','ld de,273','ld a,27',
         'lcd_call_retire:', 'exx','add a,d','ld d,a','exx','add iy,de','jp c,finished',
         # Bypass the next dispatch on common port transfers. BC holds
         # the returned guest PC. Revalidate the window after stack writes.
         'ld a,b','cp $7F','jp nc,next_op','cp $3F','jp z,next_op','jr c,return_low',
         'ld a,(bank_fetch)','cp $21','jp nz,next_op','ld hl,(bank_fetch+1)','jr return_io',
         'return_low:', 'ld hl,(low_fetch+1)','return_io:','add hl,bc',
         'ld a,(hl)','cp $D3','jr z,return_out','cp $DB','jp nz,next_op',
         'inc hl','ld a,(hl)','cp $11','jp nz,next_op','inc bc','inc bc','jp t6_read',
         'return_out:', 'inc hl','ld a,(hl)','cp $10','jr z,return_cmd',
         'cp $11','jp nz,next_op','inc bc','inc bc','jp t6_write',
         'return_cmd:', 'inc bc','inc bc','jp t6_cmd')
