"""Experimental, desktop-side eZ80 loop compiler for the TI8XEMU dispatcher ABI.

Only emits bounded DJNZ loops for the disposable CEmu benchmark.
Addresses are fixture reservations, not a CE memory allocator.
"""
from dataclasses import dataclass

ENTRY = 0xD41000
PC = 0xD900
SRC = 0xD42000
DEST = 0xD46000
MODES = ("adl", "sis", "z80")
# Opcode -> T-states. No accepted body reads incoming flags or uses B.
# The ADC case consumes a carry produced inside that same body.
COST = {
    0x81: 4, 0x82: 4, 0x83: 4, 0x85: 4, 0x91: 4,
    0xaa: 4, 0xab: 4, 0xac: 4, 0xad: 4, 0xa9: 4, 0x7c: 4,
    0x89: 4, 0x19: 11, 0x13: 6, 0x23: 6, 0x7e: 7, 0x12: 7,
}
FLAG_A = set(COST) - {0x7c, 0x19, 0x13, 0x23, 0x7e, 0x12}
WIDTH = {0x19, 0x13, 0x23, 0x7e, 0x12}
CARRY = bytes.fromhex('19 89 19 89')  # 16-bit ADD feeds ADC A,C twice
STREAM = bytes.fromhex("7e a9 12 23 13")  # read, xor, store, advance both


@dataclass(frozen=True)
class Block:
    code: bytes
    begin: int
    end: int
    ticks: int
    instructions: int
    short_ops: int


def u24(n):
    return (n & 0xffffff).to_bytes(3, "little")


def compile_loop(guest, count, mode, symbols, split=False, unroll=1, partial=False):
    """Specialize a guest loop for an observed initial B and RAM layout.

    With partial=True, run count taken backedges and leave the PC on the
    loop head. Any larger B is eligible, with B=0 representing 256.
    A miss returns the original negative budget and leaves the guest unchanged.
    A hit returns the adjusted budget like fast_dispatch. The caller owns
    event scheduling, R bit 7 restoration and accounting, as in z80_run.
    """
    if mode not in MODES or not 1 <= count <= 256:
        raise ValueError("unsupported mode or trip count")
    if partial and count == 256:
        raise ValueError("partial runs need at least one remaining iteration")
    if unroll not in (1, 2, 4, 8) or count % unroll:
        raise ValueError("invalid unroll factor")
    if not 3 <= len(guest) <= 32 or guest[-2:] != bytes([0x10, 256-len(guest)]):
        raise ValueError("expected one complete backward DJNZ")
    body = guest[:-2]
    if any(op not in COST for op in body):
        raise ValueError("unsupported opcode")
    stream = body == STREAM
    if 0x89 in body and body != CARRY:
        raise ValueError("unproven carry input")
    align = body == CARRY and mode == "adl"
    if not stream and (any(op in (0x7e, 0x12) for op in body) or body[-1] not in FLAG_A):
        raise ValueError("unproven memory or flag behavior")
    if split and not stream:
        raise ValueError("split mapping requires a memory loop")
    ticks = (sum(COST[op] for op in body) + 13)*count - (0 if partial else 5)
    instructions = (len(body)+1)*count
    dst = DEST + (0x10000 if split else 0)
    code = bytearray()
    emit = code.extend
    addr = lambda: ENTRY + len(code)
    misses = []

    def reject(op=0xc2):  # JP NZ or JP C, fixed up at the end
        code.append(op)
        misses.append(len(code))
        emit(u24(0))

    def guard_word(address, value):
        emit(b"\x2a" + u24(address) + b"\x11" + u24(value))  # LD HL,(nnn) / LD DE,nnn
        emit((0xb7, 0xed, 0x52))  # clear carry, SBC HL,DE
        reject()

    def guard_byte(offset, value):
        emit((0xdd, 0x7e, offset, 0xfe, value))
        reject()

    # Preserve IX/IY and load IX=Z80*, IY=-budget from the CEdev stack.
    emit(bytes.fromhex("dd e5 fd e5 dd 21 00 00 00 dd 39 dd 31 0c dd 37 09"))
    # Double the signed input to check its sign, then test the doubled
    # budget against the required cost. Zero or an expired budget misses.
    emit(bytes.fromhex("fd e5 e1 29"))
    reject(0xd2)  # JP NC
    emit(b"\x11" + u24(2*(ticks-1)) + b"\x19")
    reject(0xda)
    guard_byte(0, PC & 255)
    guard_byte(1, PC >> 8)
    if partial:
        emit((0xdd, 0x7e, 6, 0x3d, 0xfe, count))  # (B-1) < count
        reject(0xda)
    else:
        guard_byte(6, count & 255)
    # Verify the currently mapped code bank *before* touching cached bytes.
    guard_word(symbols["_g_rdbase"]+9, dst)
    if stream:
        guard_word(symbols["_g_rdbase"]+6, SRC)
        guard_word(symbols["_g_wrbase"]+9, dst)
        # Any low byte plus at most 256 advances stays within both slots
        # and disjoint from guest code, the CE stack and the host block.
        guard_byte(10, 0x82)
        guard_byte(8, 0xc2)
    for i in range(0, len(guest), 3):
        # Overlap the final compare instead of reading past the guest block.
        j = min(i, len(guest)-3)
        guard_word(dst + PC - 0xc000 + j, int.from_bytes(guest[j:j+3], "little"))

    use_mb = mode == "z80" or (mode == "sis" and stream)
    if use_mb:
        # LD A,MB / PUSH AF / LD A,bank / LD MB,A. Only execute in ADL.
        emit((0xed, 0x6e, 0xf5, 0x3e, ENTRY >> 16, 0xed, 0x6d))
    # B is guarded and never read within a body. Coalesce guest backedges
    # only when every iteration fits within this dispatch deadline.
    straight = count == unroll and unroll > 1
    if not straight:
        emit((0x06, (count // unroll) & 255))
    emit((0xdd, 0x4e, 7))
    if stream:
        emit(b"\x21" + u24(SRC+0x200) + b"\xdd\x6e\x0b")
        emit(b"\x11" + u24(dst+0x200) + b"\xdd\x5e\x09")
    else:
        emit(bytes.fromhex("dd 56 08 dd 5e 09 dd 66 0a dd 6e 0b"))
    if align:
        # In ADL, align bit 15 with host bit 23 once, so each 24-bit
        # ADD supplies the guest carry directly. DE is read-only here.
        emit(bytes.fromhex("e5 3b e1 33 2e 00 d5 3b d1 33 1e 00"))
    emit((0xdd, 0x7e, 4))
    if mode == "z80":
        emit(b"\x40\xc3" + u24(addr()+4)[:2])  # JP.SIS to short code in MB
    begin = addr()
    short_ops = 0
    for op in body:
        # A split destination needs a long store and a long increment.
        # A short INC would destroy DE's upper address byte.
        long_dest = split and op in (0x12, 0x13)
        if mode == "sis" and op in WIDTH and not long_dest:
            code.append(0x40)
            short_ops += 1
        elif mode == "z80" and long_dest:
            code.append(0x5b)
        code.append(op)
    code.extend(bytes(code[begin-ENTRY:]) * (unroll-1))
    if not straight and addr()-begin+2 > 128:
        raise ValueError("translated DJNZ out of range")
    if not straight:
        emit((0x10, (begin-addr()-2) & 255))  # DJNZ to translated loop head
    end = addr()
    if mode == "z80":
        emit(b"\x5b\xc3" + u24(addr()+5))  # JP.LIL back to ADL
    # Commit once. Restore undocumented X/Y from A, the last ALU result.
    if align:
        # Unshift HL through the stack. Only the low two bytes commit.
        emit(bytes.fromhex("e5 33 e1 3b"))
    emit(bytes.fromhex("dd 77 04"))
    if stream or 0x13 in body:
        emit(bytes.fromhex("dd 72 08 dd 73 09"))
    if stream or 0x19 in body or 0x23 in body:
        emit(bytes.fromhex("dd 74 0a dd 75 0b"))
    emit(bytes.fromhex("f5 e1 7c ad e6 28 ad dd 77 05"))
    if stream:
        for off in (8, 10):  # undo the page bias in the two high bytes
            emit((0xdd, 0x7e, off, 0xc6, 0x60, 0xdd, 0x77, off))
    if use_mb:
        emit((0xf1, 0xed, 0x6d))
    if partial:
        emit((0xdd, 0x7e, 6, 0xd6, count, 0xdd, 0x77, 6))
    else:
        emit((0xdd, 0x36, 6, 0))
        emit((0xdd, 0x36, 0, len(guest)))  # PC starts at D900, high byte unchanged
    emit((0xdd, 0x7e, 27, 0xc6, instructions & 255, 0xdd, 0x77, 27))
    emit(b"\x11" + u24(ticks) + b"\xfd\x19")  # ADD IY,DE
    for index in misses:
        code[index:index+3] = u24(addr())
    emit(bytes.fromhex("fd e5 e1 fd e1 dd e1 c9"))
    if len(code) > 0x1000:
        raise ValueError("block overlaps the source bank")
    return Block(bytes(code), begin, end, ticks, instructions, short_ops*count)


def plan_loop(guest, b, budget, symbols, split=False):
    """Select a complete run or a reusable prefix that fits the deadline.

    The caller must first establish ordinary RAM mappings and an event-free
    window. None leaves the instruction for the fixed core. This is a host
    prototype, so creating a block here does not charge the simulated CE.
    """
    body = guest[:-2]
    if not 0 <= b <= 255 or budget <= 0 or any(op not in COST for op in body):
        return None
    step = 13 + sum(COST[op] for op in body)
    count = b or 256
    partial = step*count-5 > budget
    if partial:
        room = budget // step
        if not room:
            return None
        count = 1 << (room.bit_length()-1)
    # Carry flows between two 16-bit adds and two byte ADCs per trip.
    # Two SIS prefixes cost eight cycles per trip vs 96 once for Z80.
    mode = ("sis" if count <= 12 else "z80") if body == CARRY else "adl"
    for unroll in (8, 4, 2, 1):
        if count % unroll == 0:
            try:
                block = compile_loop(guest, count, mode, symbols, split, unroll, partial)
            except ValueError:
                continue
            return block, mode, count, unroll
    return None
