"""Offline selection and lowering of guarded Z80 paths from CEmu traces.

Only known operation shapes have emitters. A trace supplies weights, never
guest addresses, immediates or executable bytes. The same paths are used
by the fixed dispatcher and by the runtime linker's handler continuations.
"""
import json
from pathlib import Path

PROFILE = Path(__file__).with_name("hotpaths.json")
# Each entry describes a fall-through path. None denotes a live operand.
SHAPES = {
    "compare_stride": (0x19,0x3a,None,None,0xbe,0x28,None,0x0e,None,
                       0xb7,0xed,0x42,0x18,0xe9),
    "scale_store": (0x29,0x19,0x29,0x22,None,None,0x29,0xed,0x5b,
                    None,None,0xb7,0xed,0x52,0x22,None,None),
}


def train(paths):
    # TRACE counts are per entry PC with one observed byte sample.
    # They are a ranking hint only, including for self-modifying code.
    scores = {name: [0, 0] for name in SHAPES}
    for path in paths:
        with path.open() as stream:
            for line in stream:
                if not line.startswith("TRACE "):
                    continue
                _, window, pc, count, cost, sample = line.split()
                code = bytes.fromhex(sample)
                for name, shape in SHAPES.items():
                    if len(code) >= len(shape) and all(
                            op is None or code[i] == op for i, op in enumerate(shape)):
                        scores[name][0] += int(count)
                        scores[name][1] += int(cost)
    return {name: dict(entries=n, entry_cycles=c) for name, (n,c) in scores.items()}


def selected():
    profile = json.loads(PROFILE.read_text())
    return {name for name, weight in profile.items() if name in SHAPES
            and weight["entries"] >= 1000 and weight["entry_cycles"] >= 1000000}


def guard(emit, name, start, bias, miss):
    # The caller already checked the prefix and direct fetch span. Coalesce
    # runs of three constant bytes into one eZ80 compare. IY holds code.
    shape = SHAPES[name]
    i = start
    while i < len(shape):
        triple = shape[i:i+3]
        if shape[i] is None:
            i += 1
            continue
        if len(triple) == 3 and None not in triple:
            emit(f'ld hl,(iy+{i-bias})',f'ld de,{int.from_bytes(bytes(triple),"little")}',
                 'or a','sbc hl,de',f'jr nz,{miss}')
            i += 3
        else:
            emit(f'ld a,(iy+{i-bias})',f'cp {shape[i]}',f'jr nz,{miss}')
            i += 1


def inline_leaf(emit):
    # Validate a back edge into LD A,(HL) / CALL nn / AND n / SBC HL,DE.
    # IY points to JR Z. The earlier direct fetch guard left a full
    # page margin for this lookahead. Reject writable caller mappings.
    emit('ld a,(_g_wrbase+5)','or a','jr nz,stride_body',
         'ld a,(ix+3)','inc a','jr nz,stride_body','ld a,(ix+2)','cp 2','jr c,stride_body',
         'ld hl,(top_write_val)','ld a,h','or l','jr z,stride_body')
    for off,op in [(-14,0x7e),(-13,0xcd),(-10,0xe6),(-8,0xed),(-7,0x52)]:
        emit(f'ld a,(iy{off})',f'cp {op}','jr nz,stride_body')
    emit('ld de,0','ld d,(iy-11)','ld a,d','cp $3F','jr nc,stride_body',
         'ld e,(iy-12)','ld hl,(low_fetch+1)','add hl,de','ld a,$2B')
    for _ in range(6):
        emit('cp (hl)','jr nz,stride_body','inc hl')
    emit('ld a,(hl)','cp $C9','jp z,stride_leaf')


def leaf_body(emit,load,save):
    # The first SBC supplies the address. Its flags are dead through AND.
    # Read before writing the return word at SP-2. Leave SP unchanged
    # after RET. BC starts at PC+1, so the return address is BC-6.
    emit('stride_leaf:', 'pop hl','ld e,(iy+3)','ld d,(ix+6)','ld (ix+7),e',
         'or a','sbc.sis hl,de','ld de,0','ld d,h','ld e,l','call read',
         'and (iy-9)','ld (ix+4),a','pop iy',
         'ld hl,-6','add.sis hl,bc','ld b,h','ld c,l',
         'ld hl,(top_write_val)','ld l,(ix+2)','dec hl','ld (hl),b','dec hl','ld (hl),c',
         'ld hl,-6','add.sis hl,de')
    load(1,short=True)
    emit('or a','sbc.sis hl,de')
    save(2,'hl')
    emit('ld a,h','call cold_flags','ld hl,4','add hl,bc','ld b,h','ld c,l',
         'exx','ld a,21','add a,d','ld d,a','ld c,168','add iy,bc','exx','jp next_op')


def compare_stride(emit, save):
    # ADD HL,DE / LD A,(nn) / CP (HL) / JR Z / LD C,n / OR A /
    # SBC HL,BC / JR and an inlined call. The parent guaranteed a direct code
    # window and at least 257 ticks. Retain the sum in DE. If the
    # comparison hits or the suffix changes, retire just the prefix.
    emit('ld de,0','ld d,h','ld e,l','call read','exx','ld e,a','exx',
         'ld l,a','ld a,(ix+4)','cp l','pop hl','jp z,stride_prefix',
         'push iy','push hl','pop iy','push de')
    guard(emit, 'compare_stride', 5, 5, 'stride_short')
    emit('jr stride_checked','stride_short:','pop de','push iy','pop hl','pop iy','jp stride_prefix','stride_checked:')
    inline_leaf(emit)
    emit('stride_body:', 'pop de','push iy','pop hl','pop iy','stride_prefix:')
    save(2)
    emit('exx','ld a,(ix+4)','cp e','push af','pop hl','ld a,e','xor l',
         'and $28','xor l','ld (ix+5),a','inc d','inc d','inc d',
         'ld c,31','add iy,bc','exx','inc bc','inc bc','inc bc','inc bc',
         'jr test_direct')


def scale_store(emit,load,save):
    # Double, add, double, store, double, load DE, clear carry, subtract,
    # store. The first store may feed the subsequent word load. Reject
    # aliased code and split mappings before any guest-visible effects.
    emit('scale_try:', 'ld a,b','sub $C1','cp $3E','jp nc,scale_add',
         'ld a,(stack_fetch)','cp $21','jp nz,scale_add',
         'ld a,iyh','inc a','jp z,scale_add',
         'push iy','push hl','pop iy')
    guard(emit,'scale_store',3,2,'scale_short')
    for high in (5,10,16):
        emit(f'ld a,(iy+{high-2})','sub $80','cp $3F','jr nc,scale_short')
    emit('ld hl,(_g_wrbase+6)','ld a,h','or l','jr z,scale_short',
         'ld de,(_g_rdbase+9)','or a','sbc hl,de','jr z,scale_short',
         'ld hl,(_fast_write_bias+6)','ld a,h','or l','jr z,scale_short',
         'ld de,(_fast_read_bias+6)','or a','sbc hl,de','jr z,scale_body',
         'scale_short:','pop iy','jp scale_add','scale_body:',
         'push bc','ld bc,(_fast_write_bias+6)')
    load(2,'hl',short=True)
    load(1,short=True)
    emit('add.sis hl,hl','add.sis hl,de','add.sis hl,hl','ex de,hl')
    def pointer(index):
        emit('ld hl,0',f'ld l,(iy+{index-2})',f'ld h,(iy+{index-1})','add hl,bc')
    pointer(4)
    emit('ld (hl),e','inc hl','ld (hl),d')
    pointer(9)
    emit('ld hl,(hl)','ex de,hl')
    save(1)
    emit('add.sis hl,hl','or a','sbc.sis hl,de')
    save(2,'hl')
    emit('ld a,h','call cold_flags','ex de,hl')
    pointer(15)
    emit('ld (hl),e','inc hl','ld (hl),d','pop bc','pop iy','ld hl,16',
         'add hl,bc','ld b,h','ld c,l','exx','ld a,11','add a,d','ld d,a',
         'ld c,115','add iy,bc','exx','jp next_op')


if __name__ == "__main__":
    import argparse
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", nargs="+", type=Path)
    args = parser.parse_args()
    print(json.dumps(train(args.trace), indent=2, sort_keys=True))
