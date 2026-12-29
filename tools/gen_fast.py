"""Generate the CE's fixed native opcode handlers. No guest bytes are executable."""
from pathlib import Path
import os
import hotpaths
paths=hotpaths.selected()
from extended import extras
from bank import bank_gates
from blocks import blocks, prefix

v2 = os.getenv("JIT_V2") == "1"
asm = []
def emit(*lines):
    for line in lines:
        # On entry HL points at four contiguous guest code bytes. PC
        # advances only for bytes actually consumed by this instruction.
        if line=='call fetch':
            emit('inc hl','ld a,(hl)','inc.sis bc')
            continue
        if line=='call fetch16':
            emit('inc hl','ld de,0','ld e,(hl)','inc hl','ld d,(hl)','inc.sis bc','inc.sis bc')
            continue
        # BC' holds a zero-extended opcode. Restore after external C calls
        # without changing the return value in A or the main registers.
        if line=='ld (_fast_read_bias+3),hl':
            # Direct bank switches also supersede a prior split mapping.
            emit('ld (bank_fetch+1),hl','ld (read_1+1),hl','ld (hot_fetch+1),hl',
                 'ld a,$40','ld (hot_sub+1),a','ld a,$21',
                 'ld (bank_fetch),a','ld (read_1),a',
                 'ld a,$C3','ld (fast_store_1),a','ld de,no_write','ld (fast_store_1+1),de')
            asm.append('\t'+line)
            emit('call sync_traces')
            continue
        # D' accumulates M1 fetches across the slice. C calls may
        # clobber the shadow registers. Keep arguments at their ABI offsets.
        if line.startswith('call _'):
            emit('exx','ld (refresh_save),de','exx')
        if line=='call _mem_out':
            # The device bus tracks mapping changes. Refresh both code
            # and data after a change, even within a native slice.
            asm.append('\t'+line)
            emit('ld a,(_fetch_dirty)','or a','call nz,map_fetch',
                 'exx','ld bc,0','ld de,(refresh_save)','exx')
            continue
        if line.startswith('call _'):
            asm.extend(['\t'+line,'\texx','\tld bc,0','\tld de,(refresh_save)','\texx'])
            continue
        asm.append(line if line.endswith(':') or line.startswith(';') else '\t' + line)

# Keep mapping updates identical on dispatch entry and after port I/O.
# Publish either LD HL,bias or JP to the corresponding slow path.
# Both are four-byte ADL instructions. Only the operand of LD comes
# from a mapping. JP always targets a permanent, local code label.
fetch_bias=['extern _fetch_dirty','ld a,(_fetch_dirty)','or a','call nz,map_fetch']
# IX addresses the C state, BC holds the guest PC, IY counts up from -budget.
# All instructions, including the stack and calls, run with ADL=1. Use SIS
# for 16-bit pair operations. Keep all mapped addresses zero extended.
emit('assume adl=1','section .text','public _fast_dispatch',
     'extern _fast_read_bias','extern _fast_write_bias','extern _mem_in','extern _g_dbg_cur_pc',
     '_fast_dispatch:', 'push ix','push iy','ld ix,0','add ix,sp',
     'ld iy,(ix+12)','ld ix,(ix+9)','ld bc,0','ld c,(ix+0)','ld b,(ix+1)',
     'exx','ld bc,0','ld d,0','exx','ld a,(ix+27)','and $80','ld (refresh_top),a',
     'ld hl,(_fast_read_bias)','ld a,h','or l','jp z,finished',
     'ld (low_fetch+1),hl','ld (read_0+1),hl','ld (hot_fetch+1),hl',
     'xor a','ld (hot_sub+1),a',*fetch_bias,
     'jp next_op','refresh_save:','dl 0','refresh_top:','db 0',
     'fallback:', 'dec.sis bc',
     'finished:', 'exx','ld a,d','exx','add a,(ix+27)','ld (ix+27),a','ld (ix+0),c','ld (ix+1),b','lea hl,iy','pop iy','pop ix','ret')
# d:e is preserved on reads. Slow paths include 16 KiB pages split between
# ROM AppVars. A low 16 bits of zero also takes this path (conservative).
def map_address(write):
    name = 'fast_store' if write else 'read'
    emit(name+':')
    if write: emit('push af')
    emit('ld a,d','add a,a','jp m,'+name+'_odd','jr c,'+name+'_hi')
    for slot in range(4):
        if slot == 1: emit(name+'_odd:', 'jr c,'+name+'_3')
        if slot == 2: emit(name+'_hi:')
        emit(name+'_'+str(slot)+':')
        if slot == 0 and write:
            emit('jr no_write')
            continue
        if not write:
            emit('ld hl,0','add hl,de','ld a,(hl)','ret')
            continue
        emit('ld hl,0','add hl,de','pop af','ld (hl),a','ret')
emit('public _jit_read','_jit_read:')
map_address(False)
emit('slow_read:', 'push bc','push iy','push ix','push de','call _mem_read',
     'pop de','pop ix','pop iy','pop bc','ret')
map_address(True)
emit('extern _mem_flash_write','no_write:','pop af','ld l,a','ld a,(_model)','cp 5','ret nz',
     'ld a,(_g_flash_unlocked)','or a','ret z','push bc','push ix','push iy','push hl','push de',
     'call _mem_flash_write','call map_fetch','pop de','pop hl','pop iy','pop ix','pop bc','ret')
# Contiguous, writable words. Keep split and unmapped cases on the
# byte bus, including guest ffff -> 0000 wrap.
emit('write16:', 'ld a,d','sub $80','cp $3F','jr nc,write_upper',
     'ld hl,(_fast_write_bias+6)','write_word:','ld a,h','or l','jr z,write_split',
     'add hl,de','ld a,(ix+11)','ld (hl),a','inc hl','ld a,(ix+10)','ld (hl),a','ret',
     'write_upper:', 'cp $40','jr c,write_split','cp $7F','jr nc,write_split',
     'ld hl,(_fast_write_bias+9)','jr write_word',
     'write_split:','ld a,(ix+11)','call fast_store','inc.sis de','ld a,(ix+10)','jp fast_store')
emit('read16:', 'ld a,d','sub $80','cp $3F','jr nc,read_upper',
     'ld hl,(_fast_read_bias+6)','read_word:','ld a,h','or l','jr z,word_split',
     'add hl,de','ld e,(hl)','inc hl','ld d,(hl)','ret',
     'read_upper:', 'cp $40','jr c,word_split','cp $7F','jr nc,word_split',
     'ld hl,(_fast_read_bias+9)','jr read_word',
     'word_split:', 'call read','push af','inc.sis de','call read','ld d,a','pop af','ld e,a','ret',
     # The previous instruction was at most three bytes long. The
     # range 04..FC excludes scratch fetches, wrap and all crossings
     # in the next four-byte window. A split ROM disables this path.
     'linear_done_4:', 'inc (ix+27)','ld de,4','add iy,de','jp c,finished',
     'linear_next:', 'ld a,c','add a,3','cp 7','linear_gate:','jr c,next_op',
     'inc hl','ld a,(hl)','inc bc',
     'exx','ld c,a','ld hl,ops','add hl,bc','add hl,bc','add hl,bc','ld hl,(hl)','jp (hl)',
     'done_10:', 'inc (ix+27)','ld de,10','add iy,de','jp c,finished',
     'next_op:', 'ld a,b','hot_sub:','sub 0','cp $3F','jr nc,code_miss',
     'hot_fetch:','ld hl,0',
     # Contiguous fetches never start at FFFF. The scratch route
     # below owns the 16-bit wrap case.
     'code_ok:', 'code_mapped:', 'add hl,bc','ld a,(hl)','inc bc',
     *(('public _v2_ready','_v2_ready:') if v2 else ()), 'code_ready:',
     'exx','ld c,a','ld hl,ops','add hl,bc','add hl,bc','add hl,bc','ld hl,(hl)','jp (hl)',
     'code_miss:', 'ld a,b','cp $3F','jr nc,code_upper',
     # Slot zero cannot change during a native slice. This immediate
     # is a host mapping bias, refreshed after relocation at entry.
     'low_fetch:','ld hl,0','xor a',
     'hot_set:','ld (hot_sub+1),a','ld (hot_fetch+1),hl','jr code_ok',
     # Entire low pages 00..3E can fetch four bytes without another
     # boundary test. Only page 3F can straddle the first bank.
     'code_upper:', 'jr z,code_last','cp $7F','jr nc,code_even',
     'code_odd:','code_1:','bank_fetch:', 'ld hl,0','ld a,$40','jr hot_set',
     'code_even:', 'cp $C0','jr nc,code_stack','cp $7F','jr z,bank_last','cp $BF','jr z,hi_last',
     'code_hi:', 'high_fetch:', 'ld hl,0','ld a,$80','jr hot_set',
     'code_stack:', 'inc a','jr z,stack_last',
     'stack_fetch:', 'ld hl,0','ld a,$C0','jr hot_set',
     'code_direct:',
     'extern _fast_first','extern _fast_second','extern _fast_limit',
     'code_last:', 'ld a,c','cp $FD','jr c,low_fetch','jr code_slow',
     'bank_last:', 'ld a,c','cp $FD','jr c,bank_fetch','jr code_slow',
     'hi_last:', 'ld a,c','cp $FD','jr c,high_fetch','jr code_slow',
     'stack_last:', 'ld a,c','cp $FD','jr c,stack_fetch','jr code_slow',
     'code_check:', 'ld a,c','cp $FD','jp c,code_mapped','ld a,b','cp $7F','jp nz,code_mapped','jr code_slow',
     'code_split:', 'ld hl,(_fast_limit)','ld a,h','or l','jr z,code_slow',
     'or a','sbc hl,bc','jr c,split_high','jr z,split_high',
     'ld a,h','or a','jr nz,split_low','ld a,l','cp 4','jr c,code_slow',
     'split_low:', 'ld hl,(_fast_first)','jp code_check',
     'split_high:', 'ld hl,(_fast_second)','jp code_check',
     'code_slow:', 'ld de,0','ld d,b','ld e,c')
# Cross-slot immediates and pages split across two AppVars.
for i in range(4):
    emit('call read',f'ld (scratch+{i}),a','inc.sis de')
emit('ld hl,scratch','ld a,(hl)','inc.sis bc','jp code_ready','scratch:','db 0,0,0,0')

emit('map_fetch:', 'push bc','xor a','ld (_fetch_dirty),a','ld (hot_sub+1),a',
     'ld hl,(low_fetch+1)','ld (hot_fetch+1),hl')
for slot,label in enumerate(('bank_fetch','high_fetch','stack_fetch'),1):
    slow='code_split' if slot==1 else 'code_slow'
    emit(f'ld hl,(_fast_read_bias+{slot*3})','ld de,'+label,'ld bc,'+slow,'call patch_bias',
         f'ld hl,(_fast_read_bias+{slot*3})',f'ld de,read_{slot}','ld bc,slow_read','call patch_bias',
         f'ld hl,(_fast_write_bias+{slot*3})',f'ld de,fast_store_{slot}','ld bc,no_write','call patch_bias')
emit('ld a,(bank_fetch)','cp $21','ld a,$38','jr z,linear_ok',
     'ld a,$18','linear_ok:','ld (linear_gate),a')
emit('ld a,(bank_fetch)','cp $21','jr nz,fd_gate_off',
     'ld a,(high_fetch)','cp $21','jr nz,fd_gate_off',
     'ld a,(stack_fetch)','cp $21','jr nz,fd_gate_off',
     'ld a,$D2','jr fd_gate_set','fd_gate_off:','ld a,$C3',
     'fd_gate_set:','ld (fd_gate),a')
# Install ordinary slot-2 word loads and stores at map time. patch_bias
# emits a jump to the bus helper for flash, split pages or null bases.
for kind,op in [('read',42),('write',34)]:
    emit(f'ld hl,(_fast_{kind}_bias+6)',f'ld de,word_base_{op}',
         f'ld bc,word_generic_{op}','call patch_bias')
emit('ld hl,(_fast_write_bias+6)','ld de,fd_bias','ld bc,fd_unmapped','call patch_bias')
# Precompute lcd_call eligibility and host pointers once per mapping change.
emit('ld hl,0','ld a,(_fast_pattern+3)','ld de,_fast_pattern+6','ex de,hl','and (hl)','ex de,hl','jr z,set_lcd_call',
     'ld hl,(_fast_read_bias+6)','ld a,h','or l','jr z,set_lcd_call',
     'ld de,$8A31','add hl,de','ld (lcd_flag_ptr+1),hl',
     'ld hl,(_fast_write_bias+9)',
     'set_lcd_call:','ld de,lcd_call_bias','ld bc,call_plain','call patch_bias')
# When the final guest page maps to an aligned host page, SP's low
# byte is also the host pointer's low byte. Publish read and write
# mappings separately. Zero in H disables this optional shortcut.
emit('ld hl,(_fast_read_bias+9)','call aligned_top',
     'push hl','ld de,top_read','ld bc,ordinary_pop','call patch_bias',
     'pop hl','ld de,ret_top_read','ld bc,ret_full','call patch_bias',
     'ld hl,(_fast_write_bias+9)','call aligned_top','ld (top_write_val),hl',
     'ld de,top_write','ld bc,call_slow','call patch_bias','call sync_traces','pop bc','ret',
     'sync_traces:','ld de,entry_op_cd','ld a,(_model)','cp 5','jr nz,st_set',
     *(['public _v2_cd_source','_v2_cd_source:'] if os.getenv("JIT_V2")=="1" else []),
     'ld de,entry_cse_cd','st_set:','ld (ops+3*$CD),de','ret',
     'aligned_top:','ld a,h','or l','ret z','ld a,l','or a','jr nz,at_zero',
     'ld de,$FF00','add hl,de','ret','at_zero:','ld hl,0','ret',
     'patch_bias:','ld a,h','or l','jr nz,pb_ok','ex de,hl','ld (hl),$C3','inc hl','ld (hl),bc','ret',
     'pb_ok:','ex de,hl','ld (hl),$21','inc hl','ld (hl),de','ret',
     'top_write_val:','dl 0')
regs = [6,7,8,9,10,11,None,4]  # B C D E H L (HL) A
pairs = [(6,7),(8,9),(10,11),(3,2),(4,5)]
def load(pair, dest='de', *, short=False):
    h,l = pairs[pair]
    # Skip zero extension only for .sis arithmetic, never for a pointer.
    if not short: emit(f'ld {dest},0')
    emit(f'ld {dest[0]},(ix+{h})', f'ld {dest[1]},(ix+{l})')
def save(pair, src='de'):
    h,l = pairs[pair]
    emit(f'ld (ix+{h}),{src[0]}',f'ld (ix+{l}),{src[1]}')
def get(r):
    if r == 6: load(2); emit('call read')
    else: emit(f'ld a,(ix+{regs[r]})')
def put(r):
    if r == 6: load(2); emit('call fast_store')
    else: emit(f'ld (ix+{regs[r]}),a')
def stack_ptr(bias, slow):
    # DE is the low guest address. Keep page crossings, absent mappings
    # and ROM stacks on the byte-wise path.
    emit('ld a,d','cp $C0',f'jr c,{slow}','and e','cp $FF',f'jr z,{slow}',
         f'ld hl,(_fast_{bias}_bias+9)','ld a,h','or l',f'jr z,{slow}','add hl,de')
def push(src):
    done=f'stack_end_{op}'
    if op not in (0xcd,0xc7):
        # PUSH is also a relocatable template. All branch targets are
        # internal to it, and the top-page operand is refreshed per map.
        emit('ld a,(ix+3)','inc a',f'jr nz,push_full_{op}',
             'ld hl,(top_write_val)','ld a,h','or a',f'jr z,push_full_{op}',
             'ld a,(ix+2)','sub 2',f'jr c,push_full_{op}',
             'ld (ix+2),a','ld l,a',
             f'ld a,{src[1]}','ld (hl),a','inc hl',f'ld a,{src[0]}','ld (hl),a',
             f'jr {done}',f'push_full_{op}:')
    emit(f'ld h,{src[0]}',f'ld l,{src[1]}','call stack_push_hl',done+':')
def pop():
    emit('call stack_pop')
emit('stack_push_hl:','push hl')
load(3)
emit('dec.sis de','dec.sis de')
save(3)
stack_ptr('write','sp_slow')
emit('pop de','ld (hl),e','inc hl','ld (hl),d','ret',
     'sp_slow:','inc.sis de','pop hl','push hl','ld a,h','call fast_store',
     'dec.sis de','pop hl','ld a,l','jp fast_store')
emit('jp_skip:','inc.sis bc','inc.sis bc','jp done_10','stack_pop:',
     'ld a,(ix+3)','inc a','jr nz,ordinary_pop',
     'top_read:','ld hl,0',
     'ld l,(ix+2)','ld a,l','add a,2','jr c,ordinary_pop',
     'ld (ix+2),a','ld e,(hl)','inc hl','ld d,(hl)','ret','ordinary_pop:')
load(3)
emit('ld hl,2','add.sis hl,de')
save(3,'hl')
stack_ptr('read','pop_slow')
emit('ld e,(hl)','inc hl','ld d,(hl)','ret','pop_slow:', 'jp read16')
def condition(cc, skip):
    emit(f'bit {[6,0,2,7][cc//2]},(ix+5)',f'jp {["nz","z"][cc%2]},{skip}')
def relative():
    # Sign-extend the displacement in HL and add the already advanced
    # PC directly. Only the low word of BC may be replaced.
    emit('ld l,a','add a,a','sbc a,a','ld h,a','add.sis hl,bc','ld b,h','ld c,l')
def flags(xy='h',*,keep_code=False):
    # The CE does not reproduce Z80 X/Y. Source them explicitly.
    # Select just bits 3 and 5 from the source with a masked XOR.
    # Ordinary ALU operations can leave the mapped code pointer in HL.
    if xy=='h' and keep_code and op in (
            0x04,0x05,0x0d,0x14,0x15,0x1c,0x1d,0x24,0x25,0x2c,0x2d,
            0x80,0x81,0x82,0x83,0x84,0x85,0x87,0x88,0x89,0x8a,0x8b,0x8c,0x8d,0x8f,
            0x90,0x91,0x92,0x93,0x94,0x95,0x98,0x99,0x9a,0x9b,0x9c,0x9d,0x9f,
            0xa0,0xa1,0xa2,0xa3,0xa4,0xa5,0xa8,0xa9,0xaa,0xab,0xac,0xad,
            0xb2,0xb3,0xb4,0xb5,0xb8,0xb9,0xba,0xbb,0xbc,0xbd,0xc6,0xce,0xd6,0xde,0xee,0xf6):
        emit('call cold_flags')
    elif keep_code:
        src = 'd' if xy=='h' else xy
        emit('push af','pop de',f'ld a,{src}','xor e','and $28','xor e','ld (ix+5),a')
    elif xy=='h' and op in (0x27,0x34,0x35,0x86,0x8e,0x96,0x9e,0xa6,0xae,0xb6):
        emit('call cold_flags_h')
    else:
        # Preserve H (result) and DE (address). L holds the eZ80 F
        # byte until the masked XOR replaces just the two guest bits.
        emit('push af','pop hl',f'ld a,{xy}','xor l','and $28','xor l','ld (ix+5),a')
for ticks in (6,7,8,10):
    emit(f'linear_done_{ticks}:','inc (ix+27)',f'ld de,{ticks}','add iy,de','jp nc,linear_next','jp finished')
emit('cold_flags:','push af','pop de','ld a,d','xor e','and $28','xor e','ld (ix+5),a','ret',
     'cold_flags_h:','push af','pop hl','ld a,h','xor l','and $28','xor l','ld (ix+5),a','ret')
jit_meta = {}
def end(t):
    if len(table)==op+1 and op<256 and op not in jit_meta:
        from jit_templates import mark
        mark(asm,op,t,jit_meta)
    times.add(t)
    if op in (0x22,0x2a) and len(table)==op+1:
        emit(f'word_retire_{op}:')
    if op==0xf5 and len(table)==op+1:
        # Look ahead after PUSH has written both bytes, including
        # when the destination aliases the following instruction.
        emit('inc (ix+27)','ld de,11','add iy,de','jp c,finished',
             'ld e,$11','jp chain_high')
        return
    if op==0x11 and len(table)==op+1:
        # HL still points at byte three. A fourth contiguous byte
        # is guaranteed, including the cross-page scratch path.
        emit('inc (ix+27)','ld de,10','add iy,de','jp c,finished',
             'inc hl','ld a,(hl)','cp $19','jr nz,de_branch',
             'inc.sis bc','jp op_19','de_branch:', 'cp $D2','jp nz,next_op',
             # The immediate of JP NC extends beyond the lookahead.
             # Only use a direct operand on an interior low ROM page.
             'ld a,b','dec a','cp $3E','jp nc,next_op','inc.sis bc','jp op_d2')
        return
    if t<=23:
        # The following fixed handlers retain HL pointing to their last
        # consumed source byte. Never branch here from a relocated span.
        linear=(len(table)==op+1 and op<256 and (
            (0x40<=op<0x80 and r!=6 and s!=6) or
            (0x80<=op<0xc0 and s!=6) or
            ((op&0xc7)==0xc6 and op!=0xfe) or
            ((op&0xc6)==4 and r!=6) or ((op&0xc7)==6 and r!=6) or
            op in (0,1,0x21,0x31,3,0x0b,0x13,0x1b,0x23,0x2b,0x33,0x3b,0x2f,0x37,0x3f)))
        # Share the retirement sequence. Keep linear fetch for the
        # common arithmetic and register handlers.
        # Rare register handlers share the existing retirement path.
        # Keep the linear fallthroughs sampled in the OS and game hot.
        if linear and op in (0x00,0x01,0x03,0x04,0x05,0x06,0x0b,0x0d,0x0e,0x13,0x14,0x15,0x16,0x1c,0x1d,0x1e,
                              0x25,0x26,0x2f,0x37,0x3f,
                              0x41,0x42,0x44,0x47,0x4b,0x4d,0x4f,0x54,0x57,0x58,0x59,0x5d,0x5f,0x60,0x67,0x69,0x6f,
                              0x80,0x81,0x82,0x83,0x84,0x87,0x8a,0x8c,0x8d,
                              0x90,0x91,0x92,0x93,0x94,0x95,0x9a,0x9f,0xa1,0xa2,0xa3,
                              0xa8,0xa9,0xb4,0xb5,0xb8,0xb9,0xba,0xbb,0xbc,0xbd,0xc6,0xd6,0xee,0xf6):
            emit(f'jp linear_done_{t}')
            return
        if linear and op in (
                0x24,0x2c,0x2d,0x2e,0x31,0x33,0x3b,0x40,0x43,0x45,0x48,
                0x49,0x4a,0x4c,0x50,0x51,0x52,0x53,0x55,0x5a,0x5b,0x5c,
                0x61,0x62,0x63,0x64,0x65,0x68,0x6a,0x6b,0x6c,0x6d,0x7f,
                0x85,0x88,0x89,0x8b,0x8f,0x97,0x98,0x99,0x9b,0xa0,0xa4,
                0xa5,0xaa,0xab,0xac,0xad,0xb2,0xb3,0xce,0xde):
            emit(f'jp done_{t}')
            return
        if not linear and op not in (
                0xcd,0xc9,0x18,0x20,0x28,0x30,0x38,0x10,0x19,0x29,0x7e,0x77,
                0xfd,0xdd,0xc3,0x3a,0xfe,0xb7,0xd3,0xdb,0xc5,0xc1,0xd5,0xd1,
                0xe5,0xe1,0xf5,0xf1,0x23,0x2b,0x1a,0xeb,0xc2,0xca,
                0x12,0x22,0x2a,0xbe):
            emit(f'jp done_{t}')
            return
        emit('inc (ix+27)',f'ld de,{t}','add iy,de',
             'jp nc,linear_next' if linear else 'jp nc,next_op','jp finished')
    else: emit(f'jp done_{t}')
times={8}
table=[]
for op in range(256):
    label=f'op_{op:02x}'
    table.append(label)
    r, s, p = (op>>3)&7, op&7, (op>>4)&3
    emit(label+':')
    # Plain LD A,(HL) / LD (HL),A may start a counted bus delay.
    # Check the remaining bytes and the memory map in run_repeat.
    if op==0x47:
        # LD B,A followed by LD A,E and SLA B. Recheck the full row in C.
        emit('inc hl','ld a,(hl)','dec hl','cp $7B','jr nz,byte_plain',
             'ld a,(_model)','cp 5','jp z,fallback','byte_plain:')
    if op==0x7e:
        # run_repeat will decline a short slice. Keep a single load
        # native in that case and check the event before the store.
        emit('ld a,c','cp $c8','jr nz,op_7e_not18',
             'ld a,b','cp $18','jp z,fallback','op_7e_not18:',
             'inc hl','ld a,(hl)','dec hl','cp $77','jr nz,load_7e_step',
             'lea hl,iy','ld de,83','add hl,de','jp nc,fallback','jr op_7e_single',
             'load_7e_step:','cp $23','jr nz,load_7e_cb',
             'ld a,iyh','inc a','jr z,op_7e_single',
             'inc.sis bc')
        load(2)
        emit('call read','ld (ix+4),a','inc.sis de')
        save(2)
        emit('done2_13:','exx','inc d','inc d','ld c,13','add iy,bc','exx','jp next_op',
             'load_7e_cb:','cp $CB','jr nz,op_7e_single',
             'ld a,(_model)','cp 5','jr nz,op_7e_single',
             'ld a,iyh','inc a','jp nz,fallback',
             'op_7e_single:')
    if op==0xcd:
        emit('ld a,c','cp $a7','jr nz,op_cd_single',
             'ld a,b','cp $18','jp z,fallback','op_cd_single:')
    if op==0: end(4)
    elif 0x40<=op<0x80 and op!=0x76:
        # LD D,H / LD E,L and LD A,H / OR L have no intervening bus
        # side effects. Only skip the second lookup with time for it.
        if op in (0x54,0x7c):
            second=0x5d if op==0x54 else 0xb5
            emit('inc hl','ld a,(hl)','dec hl',f'cp {second}',f'jr nz,single_{op}',
                 'ld a,iyh','inc a',f'jr z,single_{op}',
                 'inc.sis bc','inc hl','inc (ix+27)')
            if op==0x54:
                get(4);put(2);get(5);put(3)
            else:
                get(4);emit('or (ix+11)');put(7);flags(keep_code=True)
            emit('jp linear_done_8',f'single_{op}:')
        if r!=s: get(s); put(r)
        end(7 if 6 in (r,s) else 4)
    elif 0x80<=op<0xc0 or op&0xc7==0xc6:
        imm=op>=0xc0
        if op==0xb7:
            # OR A / SBC HL,DE or BC. The subtraction consumes only carry,
            # defines every flag and leaves A unchanged.
            emit('inc hl','ld a,(hl)','cp $ED','jr nz,or_dec1',
                 'inc hl','ld a,(hl)','cp $52','jp z,or_sbc','cp $42','jp z,or_sbc_bc',
                 'or_dec2:','dec hl','or_dec1:','dec hl','or_plain:')
        if op in (0x97,0xaf):
            emit('ld (ix+4),0',f'ld (ix+5),{0x42 if op==0x97 else 0x44}')
        elif op==0xbf:
            emit('ld a,(ix+4)','and $28','or $42','ld (ix+5),a')
        else:
            # Native indexed arithmetic can read a guest register in
            # place. Only bus reads and immediates need a temporary.
            if imm or s==6:
                if imm: emit('call fetch')
                else: get(s)
                emit('ld e,a')
                operand='e'
            else:
                operand='a' if s==7 else f'(ix+{regs[s]})'
            if r in (1,3): emit('ld a,(ix+5)','rrca')
            get(7)
            emit(['add a,','adc a,','sub ','sbc a,','and ','xor ','or ','cp '][r]+operand)
            if r!=7 and op not in (0xb7,0xa7): put(7)
            flags(operand if r==7 else 'h',keep_code=(r!=7) or (not imm and s!=6))
        end(7 if imm or s==6 else 4)
    elif op&0xc7==6:
        if op==6:emit('inc hl','ld a,(hl)','dec hl','cp 12','jr nz,ld_b_plain',
                      'inc hl','inc hl','ld a,(hl)','dec hl','dec hl','cp $D3','jp z,fallback','ld_b_plain:')
        emit('call fetch');put(r);end(10 if r==6 else 7)
    elif op&0xc6==4:
        if r==6:
            get(r)
            emit('ld l,a','ld a,(ix+5)','rrca','ld a,l')
        else:
            emit('ld a,(ix+5)','rrca')
            get(r)
        emit(('dec' if op&1 else 'inc')+' a')
        put(r);flags(keep_code=r!=6);end(11 if r==6 else 4)
    elif op&0xcf==1:
        if op==0x11:
            # PC+1 is zero-extended on the dispatch side. Restrict the
            # learned entry to direct ROM, excluding address wrap to zero.
            emit('extern _decimal_pc','ld a,b','cp $40','jr nc,plain_de')
            for slot in range(3):
                emit(f'ld a,(_decimal_pc+{slot*2})','cp c',f'jp z,decimal_{slot}')
            emit('plain_de:')
        # Four safe bytes are available, including on the scratch path.
        # Only D/E are saved. The upper byte is never used as an address.
        emit('inc hl','ld de,(hl)','inc hl','inc.sis bc','inc.sis bc')
        save(p);end(10)
    elif op&0xc7==3:
        if op in (0x23,0x2b):
            emit('inc hl','ld a,(hl)','dec hl',f'cp {op}',f'jp z,pointer_run_{op}')
            if op==0x2b:
                emit('cp $7C','jr z,dec_hl_test','cp $7D','jr nz,pointer_one_43',
                     'dec_hl_test:','ld a,iyh','inc a','jr z,pointer_one_43',
                     'inc hl','inc hl','ld a,(hl)','dec hl','dec hl',
                     'xor $01','ld e,a','inc hl','ld a,(hl)','dec hl',
                     'cp $7C','jr z,dec_hl_chk7c','ld a,e','cp $B5','jr nz,pointer_one_43','jr dec_hl_go',
                     'dec_hl_chk7c:','ld a,e','cp $B4','jr nz,pointer_one_43',
                     'dec_hl_go:','inc.sis bc','inc.sis bc')
                load(2,short=True)
                emit('dec.sis de')
                save(2)
                emit('jp dec_pair_nz')
            emit(f'pointer_one_{op}:')
        elif op==0x0b:
            emit('ld a,iyh','inc a','jr z,dec_bc_plain',
                 'inc hl','ld a,(hl)','cp $78','jr z,dec_bc_78','cp $79','jr nz,dec_bc_back',
                 'inc hl','ld a,(hl)','dec hl','dec hl','cp $B0','jr nz,dec_bc_plain','jr dec_bc_go',
                 'dec_bc_78:','inc hl','ld a,(hl)','dec hl','dec hl','cp $B1','jr nz,dec_bc_plain',
                 'dec_bc_go:','inc.sis bc','inc.sis bc')
            load(0,short=True)
            emit('dec.sis de')
            save(0)
            emit('dec_pair_nz:','ld a,d','or e','ld (ix+4),a')
            flags()
            emit('exx','inc d','inc d','inc d','ld c,14','add iy,bc','exx','jp next_op',
                 'dec_bc_back:','dec hl','dec_bc_plain:')
        # INC/DEC rr preserve guest F. Only touch the high byte on
        # carry/borrow. The relative branch stays in the JIT fragment.
        hi,lo=pairs[p]
        if op&8:
            emit(f'ld a,(ix+{lo})','sub 1',f'ld (ix+{lo}),a',
                 f'jr nc,pair_done_{op}',f'dec (ix+{hi})')
        else:
            emit(f'inc (ix+{lo})',f'jr nz,pair_done_{op}',f'inc (ix+{hi})')
        emit(f'pair_done_{op}:')
        end(6)
    elif op in (2,0x12,0x0a,0x1a,0x32,0x3a):
        if op==0x1a:emit('inc hl','ld a,(hl)','dec hl','cp $8E','jp z,digits_try','cp $86','jp z,digits_try',
                         'cp $13','jr nz,chk_1a_ae',
                         'ld a,iyh','inc a','jr z,plain_1a','inc.sis bc',
                         'ld de,0','ld d,(ix+8)','ld e,(ix+9)','call read','ld (ix+4),a',
                         'inc.sis de','ld (ix+8),d','ld (ix+9),e','jp done2_13',
                         'chk_1a_ae:','cp $AE','jr nz,plain_1a',
                         'push hl','lea hl,iy','ld de,83','add hl,de','pop hl','jp nc,fallback','plain_1a:')
        if p==3:emit('call fetch16')
        else:load(p)
        if op&8:emit('call read');put(7)
        else:get(7);emit('call fast_store')
        end(13 if p==3 else 7)
    elif op in (0x22,0x2a):
        emit('call fetch16')
        if op==0x2a:
            emit('ld a,b','sub $C1','cp $3E','jr nc,word_single',
                 'inc hl','ld a,(hl)','cp $ED','jp z,word_follow',
                 'cp $11','jp z,word_follow','word_single:')
        # Only the fixed handler uses the inline word path. The JIT
        # copies the original generic call, since an external branch
        # cannot move with the template. A split word stays on the bus.
        kind='write' if op==0x22 else 'read'
        emit('ld a,d','sub $80','cp $3F',f'jr nc,word_generic_{op}',
             f'word_base_{op}:','ld hl,0',
             'add hl,de')
        if op==0x22:
            emit('ld a,(ix+11)','ld (hl),a','inc hl','ld a,(ix+10)','ld (hl),a')
        else:
            # The $BFxx exclusion leaves room for the unused third byte.
            emit('ld de,(hl)')
            save(2)
        emit(f'jr word_retire_{op}',f'word_generic_{op}:',f'call {kind}16')
        if op==0x2a:save(2)
        end(16)
    elif op&0xcf==9:
        if op==0x29:
            # Only the last ADD supplies H, X, Y and carry. SZPV
            # survive all three. Never copy the guard into a JIT span.
            emit('inc hl','ld a,(hl)','dec hl','cp $87','jp z,mul_try',
                 'cp $17','jp z,divide_try','cp $19','jr nz,mul_plain',
                 'inc hl','inc hl','ld a,(hl)','cp $29','jr nz,mul_plain',
                 *(['push hl'] if 'scale_store' in paths else []),
                 'lea hl,iy','ld de,32','add hl,de',
                 *(['pop hl','jp nc,scale_try'] if 'scale_store' in paths else ['jp nc,scale_add']),
                 'mul_plain:')
        load(2,'hl',short=True)
        if p==2:
            emit('add.sis hl,hl')
        else:
            load(p,short=True)
            emit('add.sis hl,de')
        save(2,'hl')
        if op in (0x09,0x39):
            emit('call add16_flags')
        else:
            emit('push af','pop de','ld a,e','and $11','ld e,a','ld a,h','and $28',
                 'or e','ld e,a','ld a,(ix+5)','and $C4','or e','ld (ix+5),a')
        end(11)
    elif op in (0x18,0x20,0x28,0x30,0x38,0x10):
        emit('call fetch')
        if op==0x10:
            # DJNZ $ is a delay. The only observable changes are B, R,
            # elapsed time and PC. Stop even mid-delay at the next event.
            emit('cp $FE','jr nz,djnz_once',
                 # Price the complete self-loop in one multiply. B=0
                 # means 256 iterations. Fall back near an event.
                 'ld a,(ix+6)','dec a','ld de,$0d00','ld e,a','mlt de',
                 'lea hl,iy','add hl,de','jr c,delay_partial',
                 'add iy,de','add a,(ix+27)','ld (ix+27),a',
                 'xor a','ld (ix+6),a','jp done_8',
                 'delay_partial:','ld de,13','ld h,(ix+6)',
                 'delay:', 'dec h','jr z,delay_exit','inc (ix+27)',
                 'add iy,de','jr nc,delay','ld (ix+6),h',
                 'dec.sis bc','dec.sis bc','jp finished',
                 'delay_exit:', 'ld (ix+6),h','jp done_8',
                 'djnz_once:', 'dec (ix+6)','jp z,done_8',
                 # Only request a transfer check for a taken 9-byte loop
                 # on direct bank-A code with multiple iterations left.
                 'cp $F7','jr nz,djnz_plain','ld a,b','and $C0','cp $40','jr nz,djnz_f7',
                 'ld a,(ix+6)','cp 3','jr c,djnz_f7','ld a,(bank_fetch)','cp $21','jr nz,djnz_f7',
                 'ld hl,-9','add hl,bc','ld a,h','cp $40','jr c,djnz_f7',
                 'ld de,(bank_fetch+1)','add hl,de','ld a,(hl)','cp $CD','jr nz,djnz_f7',
                 'ld hl,-9','add.sis hl,bc','ld b,h','ld c,l',
                 'inc (ix+27)','ld de,13','add iy,de','jp finished',
                 'djnz_f7:','ld a,$F7','djnz_plain:')
        elif op!=0x18:condition(r-4,'done_7')
        if op==0x20:
            # Only a taken branch can enter the two short fill kernels.
            # Commit the JR itself, even if it exhausts the current slice.
            emit('cp $F1','jr z,fill_branch','cp $EF','jr nz,jr_plain',
                 'fill_branch:','ld e,a','ld a,(_model)','cp 5','ld a,e','jr nz,jr_plain')
            relative()
            emit('inc (ix+27)','ld de,12','add iy,de','jp finished','jr_plain:')
        relative();end(13 if op==0x10 else 12)
    elif op==0xc3 or op&0xc7==0xc2:
        # A taken JP overwrites the whole guest PC. Leave the zero
        # extension of BC intact, even on the split-page scratch path.
        if op!=0xc3:
            condition(r,'jp_skip')
            if op not in (0xc2,0xca):
                emit('jp direct_jump')
                continue
        if op==0xc3:emit('direct_jump:')
        emit('inc hl','ld c,(hl)','inc hl','ld b,(hl)')
        end(10)
    elif op==0xcd or op&0xc7==0xc4:
        # Conditional CALL has the same untaken PC and cost as JP cc.
        # The four-byte fetch window permits an ADL load. The high byte
        # is lookahead only; targets are committed by copying D and E.
        if op!=0xcd:
            condition(r,'jp_skip')
            if op!=0xc4:
                emit('jp call_cc_take')
                continue
            emit('call_cc_take:')
        emit('inc hl','ld de,(hl)','inc.sis bc','inc.sis bc')
        if op!=0xcd:
            emit('jp call_plain')
            continue
        if op==0xcd:
            emit('call_resolved:','ld a,e','cp $C3','jr nz,try_leaf','ld a,d','cp $0C','jp z,lcd_call','ld a,e',
                 'try_leaf:', 'public _jit_bit_tag','_jit_bit_tag:', 'cp 0','jp z,bit_leaf',
                 'try_pair:', 'public _jit_target','_jit_target:', 'cp 0','jp z,leaf_check','call_plain:')
        if op==0xcd:
            # Preserve DE (the target) without saving it on the CE stack.
            # Even a self-overwriting CALL has already fetched its target.
            emit('ld a,(ix+3)','inc a','jr nz,call_slow',
                 'top_write:','ld hl,0',
                 'ld a,(ix+2)','sub 2','jr c,call_slow',
                 'ld (ix+2),a','ld l,a','ld (hl),c','inc hl','ld (hl),b',
                 'call_commit:','ld b,d','ld c,e')
            end(17)
            emit('call_slow:','push de');push('bc');emit('pop de','jr call_commit')
            continue
        emit('push de');push('bc');emit('pop de')
        emit('ld b,d','ld c,e');end(17)
    elif op==0x27:
        # Decimal code often stores its result immediately. Retire DAA
        # first, preserving HL for the lookahead and the event boundary.
        # The JIT copies only the arithmetic span, never this direct edge.
        emit('ld d,(ix+4)','ld e,(ix+5)','push de','pop af','daa','ld (ix+4),a')
        flags(keep_code=True)
        from jit_templates import mark
        mark(asm,op,4,jit_meta)
        emit('inc (ix+27)','ld de,4','add iy,de','jp c,finished',
             'inc hl','ld a,(hl)','cp $12','jp nz,next_op','inc.sis bc','jp op_12')
    elif op in (0x2f,0x37,0x3f):
        if op==0x37:emit('inc hl','ld a,(hl)','dec hl','cp $CB','jp z,div_try','scf_plain:')
        emit('ld a,(ix+5)','and $C4','ld e,a','ld a,(ix+4)')
        if op==0x2f:
            emit('cpl','ld (ix+4),a','ld a,(ix+5)','and 1','or $12')
        elif op==0x37: emit('ld a,1')
        else: emit('ld a,(ix+5)','and 1','ld a,1','jr z,cpl_ok','ld a,$10','cpl_ok:')
        emit('or e','ld e,a','ld a,(ix+4)','and $28','or e','ld (ix+5),a')
        end(4)
    elif op==0xe9:load(2,'bc');end(4)
    elif op==0xc9 or op&0xc7==0xc0:
        if op!=0xc9:condition(r,'done_5');times.add(5)
        if op==0xc9:
            # The aligned top-page pop can load the return PC directly.
            # A page crossing must use the complete bus-aware pop.
            emit('ld a,(ix+3)','inc a','jr nz,ret_full',
                 'ret_top_read:','ld hl,0',
                 'ld l,(ix+2)','ld a,l','add a,2','jr c,ret_full',
                 'ld (ix+2),a','ld c,(hl)','inc hl','ld b,(hl)','ret_done:')
            end(10)
            emit('ret_full:','call ordinary_pop','ld b,d','ld c,e','jr ret_done')
            continue
        else:
            if op!=0xc0:
                emit('jp ret_cc_take')
                continue
            emit('ret_cc_take:')
            pop();emit('ld b,d','ld c,e')
        end(10 if op==0xc9 else 11)
    elif op&0xc7==0xc7:
        if op==0xef:emit('extern _cse_watch','ld a,(_cse_watch)','or a','jp nz,fallback')
        emit(f'ld a,{op&56}','jp rst_go' if op!=0xc7 else 'rst_go:')
        if op==0xc7:
            emit('push af')
            push('bc')
            emit('pop af','ld bc,0','ld c,a','jp done_11')
    elif op&0xcf==0xc5:
        if op==0xc5:emit('inc hl','ld a,(hl)','dec hl','cp $41','jr nz,push_bc_plain',
                         'inc hl','inc hl','ld a,(hl)','dec hl','dec hl','cp $DD','jp z,sprite_try','push_bc_plain:')
        if op==0xe5:emit('inc hl','ld a,(hl)','dec hl','cp $2A','jp z,copy_try','copy_plain:','bit 7,b','jp nz,ordinary_229','ld a,c','cp $0A',f'jp z,gate_{0x2b09}','gate_push:')
        if op==0xf5:
            # Neither the display leaves nor the ROM delay and bank
            # helpers can match when PC+1 is in the upper half.
            emit('bit 7,b','jp nz,ordinary_245','ld a,(_lcd_leaf)','cp c','jp z,leaf_first','leaf_other:',
                 'ld a,(_lcd_leaf+9)','cp c','jp z,leaf_second','leaf_plain:')
            # PUSH AF / INC HL / DEC HL / POP AF. Match all four bytes
            # and verify the stack is ordinary top-page RAM, code in ROM.
            emit('inc hl','ld a,(hl)','dec hl','cp $23','jr nz,delay_other',
                 'ld a,b','cp $80','jr nc,delay_other','push hl',
                 'ld a,(_g_wrbase+5)','or a','jr nz,delay_miss','inc hl','inc hl',
                 'ld a,(hl)','cp $2B','jr nz,delay_miss','inc hl','ld a,(hl)',
                 'cp $F1','jr nz,delay_miss','ld a,(ix+3)','cp $FF','jr nz,delay_miss',
                 'ld a,(ix+2)','sub 2','jr c,delay_miss','ld hl,(top_write_val)','ld l,a',
                 'ld a,h','or a','jr z,delay_miss','push hl','lea hl,iy',
                 'ld de,32','add hl,de','pop hl','jr c,delay_miss',
                 'ld a,(ix+5)','ld (hl),a','inc hl','ld a,(ix+4)','ld (hl),a','pop hl',
                 'inc.sis bc','inc.sis bc','inc.sis bc','exx','ld a,4','add a,d','ld d,a',
                 'ld c,33','add iy,bc','exx','jp nc,next_op','jp finished',
                 'delay_miss:','pop hl','delay_other:')
        prefix(emit,op)
        hi,lo=pairs[4 if p==3 else p]
        push([f'(ix+{hi})',f'(ix+{lo})']);end(11)
    elif op&0xcf==0xc1:
        if op==0xf1:emit('inc hl','ld a,(hl)','cp $C9','jp z,restore_return','restore_plain:')
        pop();save(4 if p==3 else p);end(10)
    elif op==0xe3:
        emit("ld a,c","cp $42",f"jp z,gate_{0x2b41}","gate_ex:")
        load(3);emit('push de','call read16','pop hl','push de',
                     'ex de,hl','ld a,(ix+11)','call fast_store','inc.sis de',
                     'ld a,(ix+10)','call fast_store','pop de');save(2);end(19)
    elif op==0xdb:
        # Only inspect contiguous bytes. The repeat kernel verifies the
        # complete polling sequence before advancing the guest.
        emit('inc hl','ld a,(hl)','cp 17','jr nz,in_status_check','inc hl',
             'ld a,(hl)','dec hl','cp $DB','jr nz,in_normal','ld a,(_model)',
             'cp 5','jp z,fallback','jr in_normal','in_status_check:',
             'cp 4','jr nz,in_normal','inc hl',
             'ld a,(hl)','dec hl','cp $E6','jp z,fallback','cp $CB','jr nz,in_normal','ld a,(_model)','cp 5','jr nz,in_normal',
             # IN A,(04) followed by BIT 3,A. Read the live ON line and
             # retire only IN. Keep the regular BIT/interrupt boundary.
             'inc hl','inc hl','ld a,(hl)','cp $5F','jp nz,fallback',
             'inc.sis bc','ld hl,_g_port_reads+16','call count_in','ld a,(_g_on_pressed)','or a','ld a,(_g_int_status)',
             'jp nz,in_done','or 8','jp in_done','in_normal:','dec hl')
        emit('extern _model','call fetch','ld e,a','ld a,(_model)','or a','jr z,in_se','cp 5','ld a,e','jp nz,in_generic',
             # CSE boot polls the link latch and ports 09h and 45h. Keep
             # the full 32-bit counters, including the high byte on wrap.
             'or a','jr z,cse_link_in','cp 9','jr z,cse_latch_in','cp $45','jp z,poll_45',
             'cp 6','jr z,in_bank','cp 14','jr z,in_high','cp 15','jp nz,in_generic',
             'ld a,(_g_portreg+15)','jp in_done','in_high:','ld a,(_g_portreg+14)','jp in_done',
             'in_bank:','ld a,(_g_bank_a_page)','jp in_done',
             'cse_link_in:','exx','ld hl,_g_port_reads','call count_in','ld a,(_g_link_data)','jp masked_input',
             'cse_latch_in:','exx','ld hl,_g_port_reads+36','call count_in','ld a,(_g_portreg+9)','jp masked_input',
             'count_in:','inc (hl)','ret nz','inc hl','inc (hl)','ret nz','inc hl','inc (hl)','ret nz','inc hl','inc (hl)','ret',
             'in_se:','ld a,e','cp $11','jp z,t6_read','or a','jp z,link_read','cp 2','jp z,status_read')
        for port,name in [(0x20,'_g_portreg+32'),(9,'_g_portreg+9'),(0x21,'_g_port21'),(6,'_g_bank_a_page')]:
            emit(f'cp {port}',f'jr nz,in_next_{port}',f'ld a,({name})','jp in_done',f'in_next_{port}:')
        # The SE polls the ordinary port latch 45h. Preserve port read
        # count and the current value, even after guest writes.
        emit('cp $45','jr nz,in_generic',
             'poll_45:','exx','ld hl,_g_port_reads+276','call count_in',
             'ld a,(_g_portreg+$45)','jp masked_input')
        emit('in_generic:','dec.sis bc','dec.sis bc','ld hl,_g_dbg_cur_pc','ld (hl),c','inc hl','ld (hl),b',
             'inc.sis bc','inc.sis bc','ld e,a','ld d,(ix+4)',
             'push bc','push iy','push ix','push de','call _mem_in','pop de',
             'pop ix','pop iy','pop bc','jp in_done',
             'status_read:', 'ld a,(_g_flash_unlocked)','rlca','rlca','or $E3','jp in_done',
             'link_read:', 'ld a,c','cp $FC','jr nz,in_link','ld a,b','cp $68','jp z,poll',
             'in_link:', 'ld a,(_g_link_data)','in_done:', 'ld (ix+4),a')
        end(11)
    elif op in (0xdd,0xfd):
        # Commit nothing until the prefix and operands are recognized.
        off=20 if op==0xdd else 22
        if op==0xfd:
            # Fast path for OS flag bytes. Require a RAM mapping and
            # bound the entire signed displacement range to slot 2.
            emit('inc hl','ld a,(hl)','cp $CB','jp nz,fd_plain',
                 # Load guest IY once. Reuse D for the slot guard
                 # and DE for the indexed address. SIS drops WZ's byte.
                 'ld de,(ix+22)','ld a,d','sub $81','cp $3E','jp nc,fd_plain',
                 'inc hl','ld a,(hl)',"ex af,af'",'inc hl','ld a,(hl)','push hl',
                 "ex af,af'",'ld l,a','add a,a','sbc a,a','ld h,a','add.sis hl,de',
                 'ex de,hl','fd_bias:','ld hl,0','add hl,de',
                 "ex af,af'",'inc.sis bc','inc.sis bc','inc.sis bc',
                 # Inline fd_ram to save a 4-cycle jump on every OS flag test/edit.
                 'fd_ram:','exx','ld c,a','ld hl,bit_table','add hl,bc',
                 'ld a,(hl)','or a','jr z,fd_back','inc d','bit 7,c','jr z,fd_test',
                 'bit 6,c','exx','jr z,fd_clear','or (hl)','jr fd_write',
                 'fd_clear:','cpl','and (hl)','fd_write:','ld (hl),a','ld (ix+24),e','ld (ix+25),d',
                 'pop hl','jp done_23',
                 'fd_back:','exx','pop hl','jp cb_back',
                 'fd_test:','exx','ld (ix+24),e','ld (ix+25),d',
                 'and (hl)','ld l,$54','jr z,fd_flags','and $80','or $10','ld l,a',
                 'fd_flags:','ld a,d','and $28','or l','ld l,a',
                 'ld a,(ix+5)','and 1','or l','ld (ix+5),a',
                 'ld e,a','pop hl','exx','inc d','ld c,20','add iy,bc','exx','jp c,finished',
                 'ld a,c','sub 4','cp 249','fd_gate:','jp nc,next_op',
                 'inc hl','fd_ready:','ld a,(hl)',
                 'cp $28','jr z,fd_jrz','cp $20','jr nz,fd_ret',
                 'inc bc','inc bc','bit 6,e','jr nz,fd_untaken','jr fd_taken',
                 'fd_jrz:','inc bc','inc bc','bit 6,e','jr z,fd_untaken',
                 'fd_taken:','inc hl','ld a,(hl)')
            relative()
            emit('inc (ix+27)','ld de,12','add iy,de','jp nc,next_op','jp finished',
                 'fd_untaken:','inc hl','inc (ix+27)','ld de,7','add iy,de','jp nc,linear_next','jp finished',
                 'fd_ret:','cp $C8','jr z,fd_retz','cp $C0','jr nz,fd_other',
                 'inc bc','bit 6,e','jp z,ret_cc_take',
                 'fd_ret_no:','inc (ix+27)','ld de,5','add iy,de','jp nc,linear_next','jp finished',
                 'fd_retz:','inc bc','bit 6,e','jp nz,ret_cc_take','jr fd_ret_no',
                 'fd_other:','inc bc','jp code_ready',
                 'fd_unmapped:', 'pop hl','dec hl','dec hl',
                 'fd_plain:', 'dec hl')
        emit('call fetch','cp $CB','jp z,'+label+'_cb',
             'cp $E1','jp z,'+label+'_pop','cp $23','jr nz,'+label+'_other',
             f'ld e,(ix+{off})',f'ld d,(ix+{off+1})','inc.sis de',
             f'ld (ix+{off}),e',f'ld (ix+{off+1}),d','inc (ix+27)','jp done_10',
             label+'_other:', 'cp $E5','jp z,'+label+'_push','cp $66','jp z,'+label+'_load_h','cp 9','jp z,'+label+'_add',
             'cp $46','jp z,'+label+'_load_b','cp $4E','jp z,'+label+'_mem','cp $7E','jp z,'+label+'_mem',
             'cp $77','jp z,'+label+'_mem','cp $AE','jp z,'+label+'_mem',
             'cp $B6','jp nz,'+label+'_extra',label+'_mem:', 'push af',
             'call fetch',f'ld l,(ix+{off})',f'ld h,(ix+{off+1})','call index_addr',
             'jp idx_mem_tail' if op==0xfd else '')
        if op==0xdd:
            emit('idx_mem_tail:','pop af','cp $4E','jp z,idx_load_c',
                 'cp $77','jr z,idx_store','cp $7E','jr z,idx_load',
                 'cp $AE','jr z,idx_xor','call read','or (ix+4)','jr idx_logic',
                 'idx_xor:', 'call read','xor (ix+4)','idx_logic:', 'ld (ix+4),a','call cold_flags_h')
            emit('jr idx_done','idx_store:', 'ld a,(ix+4)','call fast_store',
                 'jr idx_done','idx_load:', 'call read','ld (ix+4),a',
                 'idx_done:', 'inc (ix+27)','jp done_19',
                 'idx_load_c:', 'call read','ld (ix+7),a','jr idx_done')
        emit(label+'_cb:', f'ld e,(ix+{off})',f'ld d,(ix+{off+1})','jp idx_cb_do' if op==0xfd else 'idx_cb_do:')
        if op==0xdd:
            emit('push de','call fetch','ld e,a','call fetch','pop hl','push af','ld a,e',
                 'call index_addr','jp indexed_cb')
        emit(label+'_load_b:',f'ld e,(ix+{off})',f'ld d,(ix+{off+1})','jp idx_ld_b' if op==0xfd else 'idx_ld_b:')
        if op==0xdd:
            emit('call fetch','ex de,hl','call index_addr','call read','ld (ix+6),a','jp idx_done')
        emit(label+'_add:', f'ld l,(ix+{off})',f'ld h,(ix+{off+1})',
             'ld e,(ix+7)','ld d,(ix+6)','add.sis hl,de',
             f'ld (ix+{off}),l',f'ld (ix+{off+1}),h',
             'jp idx_add_tail' if op==0xfd else 'idx_add_tail:')
        if op==0xdd:
            emit('call add16_flags','inc (ix+27)','jp done_15',
                 'add16_flags:','push af','pop de','ld a,e','and $11','ld e,a','ld a,h','and $28',
                 'or e','ld e,a','ld a,(ix+5)','and $C4','or e','ld (ix+5),a','ret')
        emit(label+'_pop:')
        pop()
        emit(f'ld (ix+{off}),e',f'ld (ix+{off+1}),d','inc (ix+27)','jp done_14',
             label+'_load_h:',f'ld e,(ix+{off})',f'ld d,(ix+{off+1})','jp idx_ld_h' if op==0xfd else 'idx_ld_h:')
        if op==0xdd:
            emit('call fetch','ex de,hl','call index_addr','call read','ld (ix+10),a','jp idx_done')
        emit(label+'_push:',f'ld h,(ix+{off+1})',f'ld l,(ix+{off})','jp idx_push_do' if op==0xfd else 'idx_push_do:')
        if op==0xdd:
            emit('call stack_push_hl','inc (ix+27)','jp done_15')
        # Additional index operations share a signed displacement decoder.
        # Only the index pair varies. Memory forms always use real H/L.
        emit(label+'_extra:', 'cp $2B','jr nz,'+label+'_word',
             f'ld e,(ix+{off})',f'ld d,(ix+{off+1})','dec.sis de',
             f'ld (ix+{off}),e',f'ld (ix+{off+1}),d','inc (ix+27)','jp done_10',
             label+'_word:', 'cp $21','jr nz,'+label+'_other_mem','call fetch16',
             f'ld (ix+{off}),e',f'ld (ix+{off+1}),d','inc (ix+27)','jp done_14',
             label+'_other_mem:', 'ld e,a','inc hl','ld a,(hl)',
             'push hl',f'ld l,(ix+{off})',f'ld h,(ix+{off+1})','jp index_extra')
    elif op==0xeb:load(1,short=True);load(2,'hl',short=True);save(1,'hl');save(2);end(4)
    elif op==0xf9:load(2);save(3);end(6)
    elif op in (0x08,0xd9):
        if op==8:
            for i in (4,5):
                emit(f'ld a,(ix+{i})',f'ld h,(ix+{i+8})',f'ld (ix+{i}),h',f'ld (ix+{i+8}),a')
        else:
            # Swap the six register bytes as two ADL words. Neither
            # operand becomes a pointer. Guest byte order is unchanged.
            for i in (6,9):
                emit(f'ld hl,(ix+{i})',f'ld de,(ix+{i+8})',f'ld (ix+{i}),de',f'ld (ix+{i+8}),hl')
        end(4)
    else:
        table[-1]='fallback'
# DDCB/FDCB ...6: BIT, RES, SET at (index + signed displacement).
# Offload other forms to C, including undocumented register copies.
# Fetch window has four guest bytes. PC is still prefix+2, including
# when the operand crosses a bank and the dispatcher supplied scratch.
emit('index_extra:', 'push de','call index_addr','pop hl','ld a,l','pop hl',
     'cp $36','jr nz,index_grid','inc hl','ld a,(hl)','inc.sis bc','jp index_write',
     'index_grid:')
for reg in (5,2,3):
    emit(f'cp {0x46+reg*8}',f'jp z,index_get_{reg}')
emit('sub $70','cp 6','jr nc,index_not_set',
     'exx','ld c,a','lea hl,ix+6','add hl,bc','ld a,(hl)','exx','jp index_write',
     'index_not_set:','add a,$70')
emit('and $C7','cp $86','jp nz,index_back',
     'dec hl','ld a,(hl)','push af','call read','ld e,a','pop af')
for k in (0,1,2,3,4,7):
    emit(f'cp {0x86+8*k}',f'jp z,index_alu_{k}')
emit('jp index_back')
for k in (0,1,2,3,4,7):
    emit(f'index_alu_{k}:')
    if k in (1,3):emit('ld a,(ix+5)','rrca')
    emit('ld a,(ix+4)',('add a,e','adc a,e','sub e','sbc a,e','and e','','','cp e')[k])
    if k==7:flags('e')
    else:emit('jp index_result')
emit('jp index_retire','index_result:','ld (ix+4),a','call cold_flags_h')
emit('jp index_retire')
for reg in (5,2,3):
    emit(f'index_get_{reg}:','call read',f'ld (ix+{regs[reg]}),a','jr index_retire')
emit('index_write:', 'call fast_store','index_retire:','inc.sis bc','inc (ix+27)','jp done_19')
emit('index_addr:', 'ld e,a','add a,a','sbc a,a','ld d,a','add.sis hl,de','ex de,hl','ret',
     'indexed_cb:', 'pop af','ld h,a','and 7','cp 6',
     'jr nz,cb_back','ld a,h','cp $40','jr c,cb_back',
     'push af','and $38','rrca','rrca','rrca','push de','ld de,0','ld e,a',
     'ld hl,masks','add hl,de','ld h,(hl)','pop de',
     'push hl','call read','pop hl','ld l,a',
     'ld (ix+24),e','ld (ix+25),d','inc (ix+27)','pop af',
     'cp $80','jr c,index_bit','cp $C0','jr c,index_res',
     'ld a,h','or l','jr index_put',
     'index_res:', 'ld a,h','cpl','and l',
     'index_put:', 'call fast_store','jp done_23',
     'index_bit:', 'ld a,h','and l','jr nz,bit_set','ld a,$44',
     'bit_set:', 'jr z,bit_zero','and $80','bit_zero:','ld l,a','ld a,d','and $28','or l','or $10',
     'ld l,a','ld a,(ix+5)','and 1','or l','ld (ix+5),a','jp done_20',
     'cb_back:', 'dec.sis bc','dec.sis bc',
     'index_back:', 'dec.sis bc','jp fallback')
# Use a table keyed by the fourth byte, zero for unsupported forms.
# Shadow C is already zero-extended. E' holds the mask and D' tracks
# refresh. Only publish the extra M1 after validating the subopcode.
emit('bit_table:')
for i in range(0,256,16):
    emit('db '+','.join(str(1<<((v>>3)&7) if v>=64 and v%8==6 else 0) for v in range(i,i+16)))

# The link latch is stable within a slice. Fold groups of 16 iterations
# (128 M1 fetches do not change the low 7 refresh bits). A short tail
# runs the actual instructions if fewer than 56 T states remain.
emit('poll:', 'ld a,(_fast_pattern+5)','or a','jp z,in_link',
     'ld a,(_g_mem_mode)','or a','jp nz,in_link','ld a,(_g_bank_a_page)','cp $7C','jp nz,in_link')
load(2)
emit('call read','ld e,a','ld a,(_g_link_data)','and 3','cp e','jp nz,in_link',
     'ld a,(ix+6)','or a','jp nz,index_back','ld a,(ix+7)','or a','jp z,index_back',
     'ld de,896','poll16:', 'cp 17','jr c,poll_small','add iy,de','jr c,poll_undo',
     'sub 16','jr poll16','poll_undo:', 'ld de,-896','add iy,de',
     'poll_small:', 'ld h,a','ld l,(ix+27)','ld de,56',
     'poll1:', 'add iy,de','jr c,poll_leave','ld a,l','add a,8','ld l,a','dec h','jr nz,poll1',
     'ld de,-5','add iy,de','ld bc,$6905','jr poll_done',
     'poll_leave:', 'ld de,-56','add iy,de',
     'poll_done:', 'ld a,h','cp (ix+7)','jp z,in_link','ld (ix+27),l','ld a,h','ld (ix+7),a','ld (ix+4),a','or a')
flags()
emit('ld a,c','cp 5','jp z,next_op','jp in_link')
times.update([19,20,23,27,46])
from portable import arithmetic,bit_branch
from portable import restore,pointer_runs
pointer_runs(emit,load,save)
restore(emit,load,save)
arithmetic(emit,load,save,flags)
bit_branch(emit)
blocks(emit)
bank_gates(emit)
extras(emit, end, load, save, flags)
from t6a04 import commands
commands(emit)
from t6a04 import command_leaves
command_leaves(emit)
from native import native
native(emit)
emit('or_sbc_bc:', 'push hl','lea hl,iy','ld de,18','add hl,de','pop hl','jp c,or_dec2',
     'inc.sis bc','inc.sis bc')
load(2,'hl',short=True)
load(0,short=True)
emit('jr or_sbc_do',
     'or_sbc:', 'push hl','lea hl,iy','ld de,18','add hl,de','pop hl','jp c,or_dec2',
     'inc.sis bc','inc.sis bc')
load(2,'hl',short=True)
load(1,short=True)
emit('or_sbc_do:','or a','sbc.sis hl,de')
save(2,'hl')
emit('ld d,h')
flags('d')
emit('ld a,(ix+27)','add a,3','ld (ix+27),a','ld de,19','add iy,de',
     'jp nc,next_op','jp finished')
from fused import emit_blocks, successors
if 'scale_store' in paths:
    hotpaths.scale_store(emit,load,save)
if 'compare_stride' in paths:
    hotpaths.leaf_body(emit,load,save)
successors(emit,load,save,paths)
emit_blocks(emit,load,save,flags)
for op,handler in [(0xf3,'do_di'),(0xfb,'do_ei'),(0xd3,'op_out'),(0xcb,'do_cb'),(0xed,'do_ed')]:
    table[op]=handler
for op in (7,15,23,31):
    table[op]=f'rot_{op}'
# Direct jumps to op_19 may have consumed the source pointer.
# Only probe a run when entering through the mapped opcode table.
table[0x19]='probe_add'
table[0x17]='probe_rotate'
for t in sorted(times):
    if t==10: continue
    emit(f'done_{t}:','inc (ix+27)',f'ld de,{t}','add iy,de','jp nc,next_op','jp finished')
# Fixed kernels use host pointers verified by C. LDIR preserves forward
# overlap (the OS uses this for fills), unlike memcpy or memmove.
emit('public _fast_copy','_fast_copy:', 'push ix','ld ix,0','add ix,sp',
     'ld hl,(ix+6)','ld de,(ix+9)','ld bc,(ix+12)','ldir',
     'dec de','ld a,(de)','pop ix','ret',
     'public _fast_back','_fast_back:', 'push ix','ld ix,0','add ix,sp',
     'ld hl,(ix+6)','ld de,(ix+9)','ld bc,(ix+12)','lddr',
     'inc de','ld a,(de)','pop ix','ret',
     'public _fast_sum','_fast_sum:', 'push ix','ld ix,0','add ix,sp','push iy',
     'ld iy,(ix+6)','ld b,(ix+9)','ld hl,(ix+12)','ld d,(ix+15)',
     'sum_loop:', 'ld e,(iy+0)','inc iy','add.sis hl,de','djnz sum_loop',
     'pop iy','pop ix','ret',
     'public _fast_bits_draw','_fast_bits_draw:','push ix','ld ix,0','add ix,sp',
     'ld hl,(ix+6)','ld e,(ix+9)','ld b,(ix+12)','ld c,(ix+15)','ld d,(ix+18)','xor a',
     'fbd_lp:','sla e','jr c,fbd_1','ld (hl),c','inc a','jr fbd_n',
     'fbd_1:','ld (hl),d',
     'fbd_n:','inc hl','djnz fbd_lp','jr nc,fbd_d','or 128',
     'fbd_d:','pop ix','ret',
     'public _fast_shadow_put','_fast_shadow_put:','push ix','ld ix,0','add ix,sp',
     'ld hl,(ix+6)','ld d,(ix+9)','ld e,0','ld b,(ix+12)','ld c,0','ld a,(ix+15)',
     'or a','jr z,fsp_w',
     'fsp_l:','srl d','rr e','srl b','rr c','dec a','jr nz,fsp_l',
     'fsp_w:','ld a,b','cpl','and (hl)','or d','ld (hl),a',
     'ld a,c','or a','jr z,fsp_d','inc hl','cpl','and (hl)','or e','ld (hl),a',
     'fsp_d:','pop ix','ret')
# Direct 3x monochrome rendering. Compare a visible byte once and
# expand changed bytes directly to the three VRAM scanlines. DE stays
# at the row base. The last write ends at x=303 on the third line.
# Dirty indices are in LCD memory order. Translate to a visible row only
# after finding a dirty byte. The guest is stopped throughout this scan.
emit('extern _last_mono','extern _g_z','public _fast_dirty_mono','_fast_dirty_mono:',
     'push ix','push iy','xor a','ld (_g_dirty),a',
     'ld hl,_g_row_dirty','ld bc,$4000','ld a,(_g_z)','ld e,a',
     'mono_scan:','ld a,(hl)','or a','jr z,mono_skip',
     'ld (hl),0','push hl','push bc','push de',
     'ld a,c','sub e','and 63',
     'ld hl,12','ld h,c','mlt hl','ld iy,_g_fb','push hl','pop de','add iy,de',
     'ld hl,12','ld h,a','mlt hl','ld ix,_last_mono','push hl','pop de','add ix,de',
     'ld hl,240','ld h,a','mlt hl','add hl,hl','add hl,hl',
     'ld de,$D41E10','add hl,de','ex de,hl','call mono_row',
     'pop de','pop bc','pop hl',
     'mono_skip:','inc hl','inc c','djnz mono_scan','pop iy','pop ix','ret')
# The dirty map is in LCD RAM order. Convert only changed rows to
# display coordinates and duplicate exactly the visible 288 bytes.
if os.getenv("JIT_V2") == "1":
    from v2kernels import dirty_gray
    dirty_gray(emit)
else:
    emit('public _fast_dirty_gray','_fast_dirty_gray:',
         'xor a','ld (_g_dirty),a','ld hl,_g_row_dirty','ld bc,$4000',
         'gray_scan:','ld a,(hl)','or a','jr z,gray_skip','ld (hl),0','push hl','push bc',
         'ld a,(_g_z)','ld e,a','ld a,c','sub e','and 63',
         'ld hl,12','ld h,c','mlt hl','ex de,hl',
         'ld hl,_lcd_older','add hl,de','push hl',
         'ld hl,_lcd_prev','add hl,de','push hl',
         'ld hl,_g_fb','add hl,de','push hl',
         'ld hl,240','ld h,a','mlt hl','add hl,hl','add hl,hl','ld de,$D41E10',
         'add hl,de','push hl','call _fast_gray_line','pop hl','pop de','pop de','pop de',
         'push hl','ld de,320','add hl,de','ex de,hl','pop hl','push hl',
         'ld bc,288','ldir','ld hl,32','add hl,de','ex de,hl','pop hl',
         'ld bc,288','ldir','pop bc','pop hl',
         'gray_skip:','inc hl','inc c','djnz gray_scan','ret')
emit('extern _s_expand','public _fast_mono_line','_fast_mono_line:',
     'push ix','ld ix,0','add ix,sp','push iy','ld iy,(ix+6)',
     'ld de,(ix+9)','ld ix,(ix+12)','call mono_row','pop iy','pop ix','ret',
     'mono_row:','ld b,12',
     'mono_lp:','ld a,(iy+0)','cp (ix+0)','jr z,mono_nx',
     'ld (ix+0),a','push bc','push de','call mono_pixels','pop de','pop bc',
     'mono_nx:','inc iy','inc ix','ld hl,24','add hl,de','ex de,hl','djnz mono_lp','ret',
     'mono_pixels:',
     'ld hl,24','ld h,a','mlt hl','ld bc,_s_expand','add hl,bc')
for line in range(3):
    if line<2: emit('push hl')
    if line==2:
        emit('extern _display_style','ld a,(_display_style)','or a','jr nz,mono_flat',
             'ld bc,$D63800-_s_expand','add hl,bc','mono_flat:')
    emit('ld bc,24','ldir')
    if line<2: emit('ld hl,296','add hl,de','ex de,hl','pop hl')
emit('ret')

for field in ['g_int_mask','g_int_status','g_keypad_row','g_kb_matrix','g_on_pressed']:
    emit('extern _'+field)
emit('extern _trace_ready','extern _g_bank_b_sel','extern _g_bank_c_sel')
# Route CSE calls followed by DEC A through the device-aware handler.
import re
idx=asm.index(table[0xcd]+':')+1
asm[idx:idx]=['\tjr direct_cd','entry_cse_cd:','\texx','\tld a,iyh','\tinc a','\tjr z,direct_cd',
              '\tinc hl','\tinc hl','\tinc hl','\tld a,(hl)','\tdec hl','\tdec hl','\tdec hl',
              '\tcp $3D','\tjp z,fallback','direct_cd:']

# Switch back immediately after the table lookup. Internal transfers
# (including EI followed by RET) enter the body directly.
targets=set(table)
entries=[]
for line in asm:
    if line.endswith(':') and line[:-1] in targets:
        entries.extend(['entry_'+line,'\texx'])
    entries.append(line)
asm=entries
table=['entry_'+name for name in table]
from jit_templates import descriptors
descriptors(emit,jit_meta,v2)
if v2:
    from v2kernels import kernels
    kernels(emit)
emit('public _jit_ops','_jit_ops:','ops:')
# Store signed differences modulo 2^24. Consecutive handlers have
# recurring sizes, so ZX0 can compress the table without another
# runtime buffer. Keep the first pointer absolute and the hot lookup
# unchanged. The 256 base template offsets likewise use 16-bit deltas.
emit('dl '+table[0])
for current,previous in zip(table[1:],table):
    emit(f'dl ({current}-{previous}) and $FFFFFF')
emit('public _fast_init','_fast_init:', 'push ix','ld ix,ops',
     'ld hl,(ix+0)','ld b,255','init_ops:', 'lea ix,ix+3',
     'ld de,(ix+0)','add hl,de','ld (ix+0),hl','djnz init_ops')
if not v2:
    emit('ld ix,_jit_parts','ld hl,0','init_parts:','ld a,(ix+3)',
         'or a','jr z,init_skip','ld de,(ix+0)','add hl,de',
         'ld (ix+0),l','ld (ix+1),h','init_skip:','lea ix,ix+4',
         'djnz init_parts')
emit('pop ix','ret')
# Preserve the pending R delta separately from the stored R. Fixed
# kernels and the linker still add their deltas to the stored byte.
# Apply after extracting relocatable spans, retaining their byte sizes.
charged=[]
i=0
while i<len(asm):
    if asm[i]=='\tinc (ix+27)':
        charged.extend(['\texx','\tinc d'])
        # BC' is zero extended and C' is dead after the opcode lookup.
        # Use its low byte for the T-state charge while already switched.
        if asm[i+1].startswith('\tld de,') and asm[i+2]=='\tadd iy,de':
            cost=int(asm[i+1].split(',')[1])
            assert 0<cost<256
            charged.extend([f'\tld c,{cost}','\tadd iy,bc'])
            i+=2
        charged.append('\texx')
    else:charged.append(asm[i])
    i+=1
# Nearby exits can share the same absolute jump when a slice ends.
# Leave the taken hot path and the relocatable fragments unchanged.
# Count at most five bytes per instruction and restart at data directives.
asm=[]
distance=999
for line in charged:
    if line=='\tjp finished':
        if distance<=119:
            line='\tjr '+island
        else:
            island='finish_near_'+str(len(asm))
            asm.append(island+':')
            distance=0
    if not line.endswith(':'):
        distance+=999 if line.strip().startswith(('db ','dw ','dl ')) else 5
    asm.append(line)
# Optional extra symbols for the desktop timing report.
if os.getenv('HOST_PROFILE'):
    for s in list(asm):
        if s.endswith(':') and s[0].isalpha():
            emit('public '+s[:-1])
Path('src/fast.asm').write_text('; Generated by tools/gen_fast.py\n'+'\n'.join(asm)+'\n',encoding='ascii')
print(f'{256-table.count("entry_fallback")} base opcodes, {len(asm)} assembly lines')
