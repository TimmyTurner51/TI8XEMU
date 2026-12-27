"""Mark relocatable native spans in the fixed eZ80 instruction bodies.

The runtime linker can only select these audited fragments. PC updates,
immediate operands, timing and dispatch are outside each span.
"""
def mark(asm,op,t,metadata):
    byte = op&0xc7 in (6,0xc6)
    word = op&0xcf==1 or op in (0x22,0x2a,0x32,0x3a)
    allowed = (op==0 or 0x40<=op<0xc0 and op!=0x76 or op&0xc7==3
               or op&0xc6==4 or op&0xcf in (9,0xc5,0xc1)
               or op in (2,0x12,0x0a,0x1a,0x27,0xeb,0x2f,0xf9,0x08,0xd9))
    if not (allowed or byte or word):
        return
    start=asm.index(f'op_{op:02x}:')+1
    if op in (0x22,0x2a):
        start=asm.index(f'word_generic_{op}:')+1
    elif byte or word:
        start=len(asm)-asm[::-1].index('\tinc.sis bc')
    elif op&0xcf==0xc5:
        start=asm.index(f'ordinary_{op}:')+1
    elif op in (0x54,0x7c):
        start=asm.index(f'single_{op}:')+1
    elif op==0x47:
        start=asm.index("byte_plain:")+1
    elif op==0xb7:
        start=asm.index("or_plain:")+1
    elif op in (0x7e,0x1a,0x29,0x23,0x2b,0x0b,0xf1):
        tag={0x7e:'op_7e_single',0x1a:'plain_1a',0x29:'mul_plain',
             0x23:'pointer_one_35',0x2b:'pointer_one_43',
             0x0b:'dec_bc_plain',0xf1:'restore_plain'}[op]
        start=asm.index(tag+':')+1
    body=asm[start:]
    for ins in body:
        # Only local relative branches can move without relocation.
        if ins.startswith('\tjr '):
            assert ins.split()[-1].split(',')[-1]+':' in body,(op,ins)
        assert not ins.startswith(('\tjp ','\tret','\tdjnz','\tinc.sis bc','\texx')),(op,ins)
    asm.insert(start,f'part_{op}:')
    asm.append(f'part_end_{op}:')
    metadata[op]=(1+byte+2*word,t)

def descriptors(emit,meta,entries):
    emit('public _jit_parts','_jit_parts:')
    for op in range(256):
        if op in meta:
            size,t=meta[op]
            assert 0<size<8 and 0<t<32
            emit(f'dw part_{op}-_fast_dispatch',f'db part_end_{op}-part_{op},{size+8*t}')
        else: emit('dw 0,0')
    for i in range(2):
        emit(f'dw jit_sbc_{i}-_fast_dispatch',f'db jit_sbc_end_{i}-jit_sbc_{i},{4+8*15}')
    # Internal width 5 is a two-byte prefix followed by a 16-bit address.
    for op in (0x4b,0x5b,0x7b):
        emit(f'dw ed_ld_{op}-_fast_dispatch',f'db ed_ld_end_{op}-ed_ld_{op},{5+8*20}')
    emit('public _jit_enter','public _jit_leave','public _jit_exit','_jit_enter:')
    for i,r in enumerate('bcdehl'):emit(f'ld {r},(ix+{i+6})')
    emit('ld a,(ix+4)','_jit_leave:')
    for i,r in enumerate('bcdehl'):emit(f'ld (ix+{i+6}),{r}')
    emit('ld (ix+4),a','live_flags:','push af','pop hl','ld a,h','xor l','and $28',
         'xor l','ld (ix+5),a','_jit_exit:','ret')
    # The ED successor consumes the preceding live carry. Keep A as
    # guest data but use H for the undocumented bits of the word result.
    emit('public _jit_sbc_bc','public _jit_sbc_de','_jit_sbc_bc:',
         'sbc.sis hl,bc','jr live_word','_jit_sbc_de:','sbc.sis hl,de','live_word:')
    for i,r in enumerate('bcde'):emit(f'ld (ix+{i+6}),{r}')
    emit('live_hl:','ld (ix+10),h','ld (ix+11),l','ld (ix+4),a','ld a,h','jr live_flags',
         'public _jit_short_de','_jit_short_de:','sbc.sis hl,de','jr live_hl')
    # Preserve all live registers, including the alternate AF used by loops.
    # The saved A slot is temporary until jit_leave commits guest state.
    emit('public _jit_mapped','_jit_mapped:', 'push hl','push de','push af',
         "ex af,af'",'push af','ld de,0','ld d,h','ld e,l','call read',
         'ld (ix+4),a','pop af',"ex af,af'",'pop af','pop de','pop hl','ret')
    # BC and both AFs survive. The address is the low 16 bits only.
    emit('public _jit_put','_jit_put:','push hl','push de','push af',
         "ex af,af'",'push af','ld de,0','ld d,h','ld e,l','ld a,(ix+4)',
         'call fast_store','pop af',"ex af,af'",'pop af','pop de','pop hl','ret')
    # Only a full, directly mapped stack word in the high page is
    # eligible. All failure exits restore the dispatcher's BC and HL.
    emit('public _jit_retcheck','_jit_retcheck:',
         'ld a,(ix+3)','cp $c0','ret c','cp $ff',
         'jr nz,ret_not_top','ld a,(ix+2)','cp $fe','ccf','ret c',
         'ret_not_top:','push hl','push bc','ld hl,(_fast_read_bias+9)',
         'ld a,h','or l','jr z,ret_miss','ld bc,0','ld b,(ix+3)','ld c,(ix+2)',
         'add hl,bc','ld a,(hl)','cp e','jr nz,ret_miss','inc hl',
         'ld a,(hl)','cp d','jr nz,ret_miss','pop bc','pop hl','ret',
         'ret_miss:','pop bc','pop hl','scf','ret',
         'public _jit_retpop','_jit_retpop:',
         'ld a,(ix+2)','add a,2','ld (ix+2),a','ret nc','inc (ix+3)','ret')
    # A complete CALL/RET leaf requires a contiguous writable stack.
    # A carry miss must leave the dispatch fetch pointer intact.
    emit('public _jit_spcheck','_jit_spcheck:', 'bit_sp:', 'ld a,(ix+3)','cp $C0','ret c',
         'jr nz,sp_page','ld a,(ix+2)','cp 2','ret c','sp_page:',
         'ld de,(_fast_write_bias+9)','ld a,d','or e','ret nz','scf','ret',
         'public _jit_pushpc','_jit_pushpc:','leaf_push:','push af','push hl','push de',
         'ld hl,0','ld h,(ix+3)','ld l,(ix+2)','dec hl','dec hl',
         'ld de,(_fast_write_bias+9)','add hl,de','pop de',
         'ld (hl),e','inc hl','ld (hl),d','pop hl','pop af','ret')
    # The linker patches only the charge, refresh and local branch bytes.
    emit('public _jit_rejoin','_jit_rejoin:',"ex af,af'",'exx','lea hl,iy',
         'ld c,0','add hl,bc','jr c,arm_stop','ld c,0','add iy,bc',
         'ld a,d','add a,0','ld d,a','exx',"ex af,af'",'jr arm_stop',
         'arm_stop:','exx',"ex af,af'",'public _jit_charge','_jit_charge:',
         "ex af,af'",'exx','ld a,d','add a,0','ld d,a','ld c,0',
         'add iy,bc','exx',"ex af,af'",'ret')
    # When a RAM operand changes, unpublish a head immediately. The
    # next comparator is entered with EXX on a fresh dispatch. A stale
    # non-head remains guarded until the sampling boundary detaches it.
    emit('public _jit_drop','_jit_drop:','push hl','ld hl,(hl)',
         'or a','sbc hl,de','pop hl','ret nz','ex de,hl',
         'inc hl','inc hl','inc hl','inc hl','inc hl','ld hl,(hl)',
         'dec hl','ex de,hl','ld (hl),de','ret')
    # Only AE and B6 from the decoder can reach stride_logic.
    # Recheck data and deadline on every iteration. The stack keeps
    # the original fetch pointer for an exact single-op fallback.
    emit('public _jit_stride','_jit_stride:','ld (stride_logic),a','push hl',
         'ld hl,(_g_wrbase+6)','ld a,h','or l','jr z,stride_miss',
         'ld de,(_g_wrbase+9)','or a','sbc hl,de','jr z,stride_miss',
         'stride_next:','lea hl,iy','ld de,41','add hl,de','jr c,stride_miss',
         'ld de,0','ld d,(ix+10)','ld e,(ix+11)','ld a,d','and $c0','cp $80',
         'jr nz,stride_miss','ld hl,(_fast_write_bias+6)','add hl,de',
         'ld a,(ix+7)','stride_logic:','xor (hl)','ld (hl),a','ld (ix+4),a',
         'push af','pop hl','ld a,l','and $c4','ld (ix+5),a','ld h,d','ld l,e',
         'ld d,(ix+8)','ld e,(ix+9)','add.sis hl,de','ld (ix+10),h','ld (ix+11),l',
         'push af','pop de','ld a,e','and $11','ld e,a','ld a,h','and $28',
         'or e','or (ix+5)','ld (ix+5),a','ld a,(ix+27)','add a,5','ld (ix+27),a',
         'dec (ix+6)','jr z,stride_exit','ld de,42','add iy,de',
         'jr nc,stride_next','pop hl','dec.sis bc','jp finished',
         'stride_miss:','pop hl','jp op_79',
         'stride_exit:','pop hl','ld hl,5','add hl,bc','ld b,h','ld c,l',
         'ld de,37','add iy,de','jp nc,next_op','jp finished')
    control(emit)
    leaf(emit)
    emit('public _jit_lea','_jit_lea:','lea hl,iy')
    emit('public _jit_next','public _jit_done','_jit_next:','jp next_op',
         '_jit_done:','jp finished')


def control(emit):
    # The linker supplies BC = fallthrough PC and DE = branch target.
    # All control transfers stay in guest address space. Each exit
    # charges its own latency, including the untaken conditional path.
    emit('public _jit_ctl','_jit_ctl:')
    for kind,count in [('jr',4),('jp',8),('call',8)]:
        emit('dl '+','.join(f'jc_{kind}_{i}' for i in range(count)))
    emit('dl jc_jr,jc_jp,call_resolved,jc_djnz,done_8')
    for kind,count,cost in [('jr',4,7),('jp',8,10),('call',8,10)]:
        for i in range(count):
            emit(f'jc_{kind}_{i}:',f'bit {[6,0,2,7][i//2]},(ix+5)',
                 f'jp {["nz","z"][i%2]},done_{cost}',
                 'jp '+('call_plain' if kind=='call' else 'jc_'+kind))
    for kind,cost in [('jr',12),('jp',10)]:
        emit('jc_'+kind+':','ld b,d','ld c,e',f'jp done_{cost}')
    emit('jc_djnz:', 'dec (ix+6)','jp z,done_8','ld b,d','ld c,e','jp done_13')
    emit('public _jit_loads','_jit_loads:','dl read_0,read_1,read_2,read_3')
    emit('public _jit_stores','_jit_stores:','dl '+','.join(f'js_{s}' for s in range(4)))
    for s in range(4):
        emit(f'js_{s}:','push af',f'jp fast_store_{s}')
    emit('public _jit_words','_jit_words:')
    for mode in ['read','write']:
        emit('dl '+','.join(f'jw_{mode}_{s}' for s in range(4)))
    for mode,slow in [('read','word_split'),('write','write_split')]:
        for s in range(4):
            emit(f'jw_{mode}_{s}:',f'ld hl,(_fast_{mode}_bias+{s*3})',
                 'ld a,h','or l','jp z,'+slow,'add hl,de')
            if mode=='read':
                emit('ld e,(hl)','inc hl','ld d,(hl)','ret')
            else:
                emit('ld a,(ix+11)','ld (hl),a','inc hl','ld a,(ix+10)','ld (hl),a','ret')

def leaf(emit):
    # BC contains the return PC. DE must survive every rejection.
    # A CALL/RET through a pure register leaf leaves two stack bytes
    # behind even though it restores SP, including on mirrored banks.
    for name in ('kind','hi','r','delta','cost'):
        emit('extern _jit_leaf_'+name)
    # The target and typed operands are filled by learn_bit. Check
    # current SP, map and time before touching either guest stack byte.
    emit('public _jit_bit_hi','public _jit_bit_index','public _jit_bit_offset',
         'public _jit_bit_mask','public _jit_bit_hit','public _jit_bit_branch',
         'bit_leaf:','ld a,d','cp $40','ld a,e','jp nc,try_pair','ld a,d','_jit_bit_hi:','cp $ff','ld a,e','jp nz,try_pair',
         'push de','call bit_sp','pop de','jp c,call_plain',
         'lea hl,iy','push de','ld de,46','add hl,de','pop de','jp c,call_plain',
         '_jit_bit_hit:','ld d,b','ld e,c','call leaf_push',
         '_jit_bit_index:','ld hl,(ix+22)','_jit_bit_offset:','ld a,0','call index_addr',
         'ld (ix+24),e','ld (ix+25),d','call read','_jit_bit_mask:','and 0',
         'jr nz,leaf_set','ld a,$44','jr leaf_flags','leaf_set:','and $80',
         'leaf_flags:','ld l,a','ld a,d','and $28','or l','or $10','ld l,a',
         'ld a,(ix+5)','and 1','or l','ld (ix+5),a','ld e,a',
         'exx','ld a,d','add a,4','ld d,a','ld c,47','add iy,bc','exx','jp c,finished',
         # Fetch the branch after committing the return word. Never
         # speculate through an unmapped bank or a page boundary.
         'ld a,c','cp $ff','jp z,next_op','ld a,b','cp $40','jr c,bit_low',
         'cp $80','jp nc,next_op','ld a,(bank_fetch)','cp $21','jp nz,next_op',
         'ld hl,(bank_fetch+1)','jr bit_next','bit_low:','ld hl,(low_fetch+1)',
         'bit_next:','add hl,bc','ld a,(hl)','and $f7','cp $20','jp nz,next_op',
         '_jit_bit_branch:','jp fd_ready')
    emit('leaf_check:','ld a,(_jit_leaf_hi)','cp d','jp nz,call_plain',
         'ld a,(_jit_leaf_kind)','or a','jp z,call_plain',
         'ld a,(ix+3)','cp $C1','jp c,call_plain',
         'ld hl,(_fast_write_bias+9)','ld a,h','or l','jp z,call_plain',
         'push de','lea hl,iy','ld de,(_jit_leaf_cost)','add hl,de','pop de',
         'jp c,call_plain','ld hl,(_fast_write_bias+9)',
         # A fixed CALL fetches three bytes into DE. Clear its extra byte
         # before reusing it to address the guest stack.
         'ld de,0','ld d,(ix+3)','ld e,(ix+2)','add hl,de','dec hl','ld (hl),b','dec hl','ld (hl),c',
         'ld a,(_jit_leaf_kind)','ld hl,(_jit_leaf_delta)','cp 3','jr z,leaf_hl','cp 2','jr z,leaf_de')
    for label,i in [('leaf_bc',6),('leaf_de',8),('leaf_hl',10)]:
        emit(label+':',f'ld d,(ix+{i})',f'ld e,(ix+{i+1})','add.sis hl,de',
             f'ld (ix+{i}),h',f'ld (ix+{i+1}),l','jr leaf_done')
    emit('public _jit_leaf_done','_jit_leaf_done:','leaf_done:','ld a,(_jit_leaf_r)',
         'add a,(ix+27)','ld (ix+27),a','ld de,(_jit_leaf_cost)','add iy,de','jp next_op')
