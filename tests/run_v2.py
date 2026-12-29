"""Run native loop fixtures on a disposable CEmu instance. See tests/jit_v2.md."""
import argparse
import csv
from pathlib import Path
import re
from statistics import median
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import jit_v2 as jit

CASES = {
    "byte_alu": (bytes.fromhex("81 aa 83 91 ac 85 ab 82"), 45),
    "carry": (jit.CARRY, 43),
    "pairs": (bytes.fromhex("19 13 19 7c ad"), 49),
    "memory": (jit.STREAM, 43),
    "split": (jit.STREAM, 43),
    "loop": (b"\x81", 17),
}
EMPTY = b"\xa5" * 514
COUNTS = (*range(1, 17), 32, 64, 128, 256)
SEEDS = (0, 1, 43, 127, 128, 201, 255)


def reference(name, state, source, n, size):
    r = bytearray(state)
    dest = bytearray(EMPTY)
    a, c = r[4], r[7]
    de, hl = int.from_bytes(r[8:10], "big"), int.from_bytes(r[10:12], "big")
    for i in range(n):
        if name == "byte_alu":
            a = (((((a+c) & 255) ^ (de >> 8)) + de - c) & 255) ^ (hl >> 8)
            x, y = ((a+hl) & 255) ^ (de & 255), de >> 8
        elif name == "loop":
            x, y = a, c
        elif name == "carry":
            total = hl + de
            a = (a+c+(total >> 16)) & 255
            total = (total & 65535) + de
            x, y, carry = a, c, total >> 16
            hl = total & 65535
        elif name == "pairs":
            hl = (hl+2*de+1) & 65535
            de = (de+1) & 65535
            a = (hl >> 8) ^ (hl & 255)
        else:
            a = source[hl-0x8200] ^ c
            dest[1+de-0xc200] = a
            hl += 1
            de += 1
        if name in ("byte_alu", "loop", "carry"):
            result = x+y+(carry if name == "carry" else 0)
            a = result & 255
            f = (result > 255) | ((x ^ y ^ a) & 16) | ((~(x ^ y) & (x ^ a) & 128) >> 5)
        else:
            f = 4 if bin(a).count("1") % 2 == 0 else 0
    r[0], r[4], r[5], r[6] = size, a, f | (a & 0xa8) | (64 if not a else 0), 0
    r[6] = (state[6]-n) & 255
    if r[6]:
        r[0] = 0
    r[8:12] = de.to_bytes(2, "big") + hl.to_bytes(2, "big")
    r[27] = (r[27] & 128) | ((r[27] + n*(size-1)) & 127)
    return bytes(r), bytes(dest)


def vectors(sy):
    for name, (body, cost) in CASES.items():
        guest = body + bytes((16, 254-len(body)))
        split = name == "split"
        stream = body == jit.STREAM
        dst = jit.DEST + (0x10000 if split else 0)
        runs = [(n, False) for n in COUNTS] + [(n, True) for n in (1, 4, 8, 16)]
        for n, partial in runs:
            ticks = cost*n - (0 if partial else 5)
            variants = [("fixed", 1)] + [(m, u) for u in (1, 8) if n % u == 0 for m in jit.MODES]
            # Prime the fixed dispatcher's page patches once per mapping
            # before recording steady-state calls. Verify the warmup too.
            for mode, unroll in variants:
                index = ("fixed", *jit.MODES).index(mode)
                block = jit.compile_loop(guest, n, mode if index else "adl", sy, split, unroll, partial)
                if block.ticks != ticks or block.instructions != n*(len(body)+1):
                    raise ValueError("incorrect guest accounting")
                code = block.code if index else b""
                for seed in SEEDS:
                    state = bytearray(52)
                    initial_b = n+1+(seed % (256-n)) if partial else n
                    if partial and seed == 255:
                        initial_b = 256
                    state[:12] = bytes((0, 0xd9, 0xd0, 0xff, seed, seed ^ 0x55, initial_b & 255,
                                        seed ^ 0x85, 0xc2 if stream else seed, seed,
                                        0x82 if stream else (seed*97+13) & 255, 255-seed))
                    state[27] = seed ^ 0xf9
                    source = bytes((i*53 + i//101 + seed) & 255 for i in range(512))
                    expected, dest = reference(name, state, source, n, len(guest))
                    tests = ["hit"]
                    if not index and seed == SEEDS[0]:
                        tests.insert(0, "warm")
                    if index and seed == 43:
                        tests += ["spare", "deadline", "zero", "expired", "pc", "count", "smc", "code"]
                        if stream:
                            tests += ["read", "write", "hl", "de"]
                    for test in tests:
                        initial = state.copy()
                        mutation = {"smc": 1, "write": 2, "code": 3, "read": 4}.get(test, 0)
                        for problem, offset in (("pc", 0), ("count", 6), ("hl", 10), ("de", 8)):
                            if test == problem:
                                initial[offset] ^= 1
                        if partial and test == "count":
                            initial[6] = n
                        budget = ticks + {"deadline": -1, "spare": 7}.get(test, 0)
                        if test in ("zero", "expired"):
                            budget = 0 if test == "zero" else 0xffffff
                        line = (f"{index} {block.begin} {block.end} {dst} {budget} "
                                f"{len(guest)} {len(code)} {mutation} {initial.hex()} "
                                f"{guest.hex()} {code.hex()} {source.hex()}\n")
                        hit = test in ("hit", "spare", "warm")
                        checks = (expected if hit else initial, source, dest if hit else EMPTY, EMPTY)
                        heads = n//unroll if index and hit else 0
                        starts = n*len(body)+heads if heads else 0
                        if heads and unroll == n and n > 1:
                            starts -= 1
                        metrics = (heads, starts, starts if mode == "z80" else 0,
                                   block.short_ops if heads else 0,
                                   2*n if heads and mode == "z80" and split else 0,
                                   ((ticks if hit else 0)-budget) & 0xffffff)
                        yield (name, n, mode, unroll, partial, seed, test), line, metrics, checks, ticks, len(code)



def resume_vectors(sy):
    """One CE state and one pair of RAM pages across successive calls."""
    for name, (body, cost) in CASES.items():
        guest = body + bytes((16, 254-len(body)))
        split = name == "split"
        dst = jit.DEST + (0x10000 if split else 0)
        state = bytearray(52)
        state[:12] = bytes.fromhex("00 d9 d0 ff 5e b7 25 cf c2 23 82 78")
        state[27] = 0xf8
        source = bytes((i*97) & 255 for i in range(512))
        done = 0
        for want in (8, 2, 1, 4, 16, 6):
            partial = done+want < 37
            ticks = cost*want - (0 if partial else 5)
            plan = jit.plan_loop(guest, 37-done, ticks, sy, split)
            if not plan or plan[2] != want or plan[0].ticks != ticks:
                raise ValueError("bad slice plan")
            block, mode, n, u = plan
            index = jit.MODES.index(mode)+1
            mutation = 5 if done else 0
            line = (f"{index} {block.begin} {block.end} {dst} {ticks} {len(guest)} "
                    f"{len(block.code)} {mutation} ")
            if not done:
                line += f"{state.hex()} {guest.hex()} "
            line += block.code.hex()
            if not done:
                line += " " + source.hex()
            done += n
            expected, dest = reference(name, state, source, done, len(guest))
            heads = n//u
            starts = n*len(body) + heads - int(n == u and u > 1)
            metrics = (heads, starts, starts if mode == "z80" else 0,
                       block.short_ops, 0, 0)
            key = (name, n, mode, u, partial, done, "resume")
            yield key, line+"\n", metrics, (expected, source, dest, EMPTY), ticks, len(block.code)


def verify(v, line, i):
    key, _, metrics, checks, ticks, size = v
    fields = line.split()
    if len(fields) != 13 or int(fields[0]) != i:
        raise ValueError(f"{key}: bad output")
    total, body = map(int, fields[1:3])
    actual = tuple(map(int, fields[3:9]))
    if actual != metrics or not (0 <= body < total) or bool(body) != bool(metrics[0]):
        raise ValueError(f"{key}: {actual} != {metrics}, cycles {body}/{total}")
    for j, (want, value) in enumerate(zip(checks, fields[9:])):
        got = bytearray.fromhex(value)
        if j == 0 and (metrics[0] or key[2] == 'fixed'):  # model z80_run restoring R bit 7
            got[27] = (got[27] & 127) | (want[27] & 128)
        if got != want:
            diff = [(k, hex(a), hex(b)) for k, (a, b) in enumerate(zip(got, want)) if a != b]
            raise ValueError(f"{key}: field {j} (offset, actual, expected) {diff[:6]}")
    return total, body



def device_checks(runner, image, symbols):
    """Exercise the actual CE compiler on fresh, partially run and edited loops."""
    cases = []
    for name, (body, cost) in CASES.items():
        guest = body + bytes((16, 254-len(body)))
        for n in (1, 4, 8, 13, 15, 16, 32, 255, 256):
            for seed in SEEDS:
                for partial in (False, True):
                    if partial and n > 16:
                        continue
                    b = n+1 if partial else n
                    ticks = cost*n - (0 if partial else 5)
                    state = bytearray(52)
                    state[:12] = bytes((0, 0x99, 0xd0, 0xff, seed, seed ^ 0x55, b & 255,
                                        seed ^ 0x85, 0xc2 if body == jit.STREAM else seed, seed,
                                        0x82 if body == jit.STREAM else (seed*97+13) & 255, 255-seed))
                    state[27] = seed ^ 0xf9
                    source = bytes((i*53 + i//101 + seed) & 255 for i in range(512))
                    expected, dest = reference(name, state, source, n, len(guest))
                    mode = ("sis" if n <= 15 else "z80") if name == "carry" else "adl"
                    dst = jit.DEST + (0x10000 if name == "split" else 0)
                    for edit in range(2 if name == "byte_alu" and not partial else 1):
                        if edit:
                            state[8] = state[9]  # XOR D becomes XOR E after publication.
                            expected, dest = reference(name, state, source, n, len(guest))
                        line = (f"{len(cases)} 0 0 0 {dst} {ticks} {len(guest)} 0 {edit} "
                                f"{state.hex()} {guest.hex()} {source.hex()}\n")
                        cases.append((line, (name, n, seed, partial, edit), mode,
                                      (expected, source, dest, EMPTY)))
    proc = subprocess.run([runner, image, symbols, "--device"], text=True, stdout=subprocess.PIPE,
                          timeout=90, input="".join(case[0] for case in cases))
    lines = proc.stdout.splitlines()
    if proc.returncode or len(lines) != len(cases):
        raise RuntimeError(f"on-device runner returned {proc.returncode} after {len(lines)} calls")
    counts = dict(adl=0, sis=0, z80=0, fallback=0)
    for i, ((_, key, mode, checks), line) in enumerate(zip(cases, lines)):
        fields = line.split()
        entered, retired, short, sis, _, budget = map(int, fields[3:9])
        actual = "z80" if short else "sis" if sis else "adl"
        if (int(fields[0]) != i or entered != (key[1] if key[-1] else 1) or retired != 1-key[-1] or budget or
                actual != mode):
            raise ValueError(f"{key}: expected {mode}, got {fields[:9]}")
        counts["fallback" if key[-1] else mode] += 1
        for j, (want, value) in enumerate(zip(checks, fields[9:])):
            got = bytearray.fromhex(value)
            if j == 0:
                got[27] = (got[27] & 127) | (want[27] & 128)
            if got != want:
                diff = [(k, hex(a), hex(b)) for k, (a, b) in enumerate(zip(got, want)) if a != b]
                raise ValueError(f"{key}: field {j} (offset, actual, expected) {diff[:6]}")
    print(f"On-calculator compiler verified {len(cases)} cases: {counts}")


def kernel_checks(runner, image, symbols):
    """Compare full fixed and accelerated CE dispatches, including port reads."""
    cases = []
    # Sweep every legal final register ALU, including ADC/SBC with
    # carry from the preceding ADD. The R register wraps in long runs.
    endings = [(0, f"alu{op:02x}", f"a987{op:02x}")
               for op in range(0x80, 0xb8) if (op & 7) != 6]
    for seed in SEEDS:
        for model, name, code in endings + [
            (0, "long", "87"*12),
            (0, "shift", "87878787"),
            (0, "carry", "818a9ca3abb5"),
            (0, "copy", "eda078b1"),
            (5, "test", "3a0082b72002"),
            (5, "jump", "3a0082b7ca0a99"),
            (5, "link", "db00e603fe031802"),
            (5, "latch", "db09e6d92807cb77c481031802"),
            (5, "poll-z", "db45e60328fa"),
            (5, "poll-nz", "db45e60320fa"),
        ]:
            guest = bytes.fromhex(code).ljust(24, b"\x76")
            state = bytearray(52)
            state[:12] = bytes((0, 0x99, 0xd0, 0xff, seed, seed ^ 0x55, 0, seed,
                                0x83, 1, 0x82, 0))
            state[27] = 0xf7
            data = bytes((seed + i*53) & 255 for i in range(512))
            budgets = (12, 257) if name.startswith("alu") else (
                11, 15, 16, 17, 23, 24, 25, 255, 256, 257, 300, 1024)
            for budget in budgets:
                case = len(cases)
                line = (f"{case} {model} 0 0 {jit.DEST} {budget} {len(guest)} 0 0 "
                        f"{state.hex()} {guest.hex()} {data.hex()}\n")
                cases.append(((name, seed, budget), line))
    def replay(mode):
        proc = subprocess.run([runner, image, symbols, mode], text=True, stdout=subprocess.PIPE,
                              timeout=90, input="".join(c[1] for c in cases), check=True)
        return [line.split() for line in proc.stdout.splitlines()]
    hits = {}
    for (key, _), base, fast in zip(cases, replay("--plain"), replay("--kernels"), strict=True):
        name, seed, budget = key
        if base[0] != fast[0] or base[2] != fast[2] or base[4:] != fast[4:]:
            raise ValueError(f"{key}: fixed {base[:4]} {base[4][:104]} "
                             f"vs fast {fast[:4]} {fast[4][:104]}")
        hits[name] = hits.get(name, 0) + int(fast[1])
    if not all(hits.values()):
        raise ValueError(f"missing coverage {hits}")
    print(f"{len(cases)} fixed vs jit-v2 kernel cases matched")


def copy_checks(runner, image, symbols):
    """Compare complete stack, RAM, register and timing effects on both cores."""
    cases = []
    def fixture(name, code, ticks, value, dest=0x8301, model=0, hits=1):
        guest = bytes.fromhex(code).ljust(32, b"\x76")
        state = bytearray(52)
        state[:12] = bytes.fromhex("0099 d083 77ff 0000 0000 8200")
        state[6:8] = value.to_bytes(2, "big")
        state[8:10] = dest.to_bytes(2, "big")
        state[27] = 0xf9
        data = bytearray((value+53*i) & 255 for i in range(512))
        data[0:2] = value.to_bytes(2, "little")
        data[0x1d0:0x1d4] = bytes.fromhex("1e99 1e99")
        if name in ("call", "redirect", "leaf"):
            state[1], state[3] = 0x59, 0xc2
            state[22:24] = bytes.fromhex("0083")
        if name in ("leaf", "redirect"):
            state[2:4] = bytes.fromhex("f0ff")
            state[4] = value >> 3
            data[256:259] = bytes((value & 1, (value >> 1) & 1, (value >> 2) & 1))
        if name == "shift":
            state[4] = value & 255
            data[0x1d3] = value >> 8
        if name == "scan":
            state[5] &= 0xfe
        if name == "loop":
            state[0:4] = bytes.fromhex("0859 d0c2")
            state[5] &= 0xfe
            state[11], state[26] = 0x40, value
            state[6:8] = bytes(2)
        if name.endswith("-irq"):
            state[30] = 1
        if name in ("clear", "clear-irq"):
            state[22:24] = bytes.fromhex("0083")
        if name in ("save", "clear", "clear-irq"):
            state[1], state[3] = 0x19, 0xc2
        budgets = (ticks-1, ticks, 2*ticks-1, 2*ticks) if name == "loop" else (9, 16, ticks-1, ticks, ticks+1, 257, 512)
        edit = 1 if name == "mutate" else 2 if name.endswith("-irq") else 0
        if name in ("call", "redirect"):
            budgets = (512, 1024)
        if edit == 2:
            budgets = (ticks-1, ticks)
        for budget in budgets:
            expected = hits if budget >= ticks else 0
            if name == "loop" and budget == 2*ticks:
                expected = 4
            line = (f"{len(cases)} {model} 32 {edit} {jit.DEST} {budget} 32 0 0 "
                    f"{state.hex()} {guest.hex()} {data.hex()}\n")
            cases.append(((name, code, dest, value, budget), expected, line))
    for n in range(2, 10):
        for value in (0, n, n+1, 0xffff):
            for dest in (0x8200, 0x8201, 0x8301):
                for ret in (0, 1):
                    fixture("copy", "eda0"*n+"c9"*ret, n*16+ret*10, value, dest, hits=1+ret)
    for op in ("23", "2b"):
        for value in (0, 1, 62, 63, 64, 0x7fff, 0x8000, 0xffff):
            prefix = "2a0082"+op+"220082"
            fixture("ret", prefix+"c9", 48, value)
            for jump in ("da", "d2"):
                fixture("counter", prefix+"eb213f00b7ed52"+jump+"1e99", 81, value)
    for name in ("scan", "carry"):
        for value in (0x1234, 0xfefe, 0x813a, 0xffff):
            for delta in (0, 1):
                fixture(name, "d8193a0082be28160e03b7ed42180f", 81, value, delta)
    for n in (1, 4, 6, 12):
        fixture("loop", "7ecd0018e61fed52d8193a0082be28070e03b7ed4218e9", 137+6*n, n, 1, hits=2)
    for mask in ("9e", "c6"):
        fixture("clear", "210082f37e3600fdcbff"+mask+"fbc9", 68, 0, model=5)
    if "_v2_scale" in Path(symbols).read_text():
        # JP Z into CALL followed by an indexed test. Both banks
        # intentionally share a physical page in these fixtures.
        for value in (0, 0x100, 1, 0xffff):
            for cc in ("ca", "c2"):
                taken = (value & 255 == 0) == (cc == "ca")
                fixture("call", "3a0082b7"+cc+"085976cd1019fdcb004676"
                        "0000f3f5db09e6d9f1fbc9", 512, value, model=5,
                        hits=3 if taken else 0)
        if "_v2_ready" in Path(symbols).read_text():
            # Vary the first callee opcode, the NOP lookahead and
            # the instruction at the actual return address.
            for callee in ("3cc9", "003cc9", "00003cc9", "cb07c9",
                           "210183c9", "3cf5f1fbc9"):
                for resume in ("00", "018321", "1801", "af", "fdcb0046"):
                    code = ("cd1019" + resume + "76"*16)[:32]
                    fixture("call", code + callee, 512, 0, model=5,
                            hits=2 if callee.endswith("fbc9") else 1)
        # The callee overwrites the return address. The new PC at
        # 591E skips the indexed continuation at the original return.
        fixture("redirect", "cd1019fdcb004676" + "76"*8 +
                "211e59e3f5f1fbc9", 512, 0, model=5, hits=2)
        for value in range(16):
            for cc in ("20", "28"):
                fixture("leaf", "fdcb0046280176fdcb0146280176b7c21e59"
                        "cd1819"+cc+"0676fdcb0246c9", 137, value, model=5,
                        hits=int(value & 11 == 0))
        for value in (0, 62, 63, 0x7fff, 0xfffe, 0xffff):
            for cc in ("da", "d2"):
                taken = (((value+1) & 65535) > 63) == (cc == "da")
                fixture("scale", "2a008223220082eb213f00b7ed52"+cc+
                        "1e992a0082545d291929", 106, value, hits=1 if taken else 2)
    if "_v2_shift" in Path(symbols).read_text():
        for mask in (0, 1, 3, 7):
            for count in range(8):
                for outer in (0, 1, 2):
                    for pair in (0x0000, 0x815b, 0x7ffe):
                        fixture("shift", f"e6{mask:02x}4728067a1fcb1b10fb7bd159c14b1005",
                                63+25*mask if mask else 69, (outer << 8) | count, pair)
    fixture("pop-irq", "f1fbc9", 24, 0, model=5, hits=0)
    fixture("clear-irq", "210082f37e3600fdcbff9efbc9", 68, 0, model=5)
    fixture("mutate", "eda0eda0eda0", 48, 7, hits=0)
    fixture("alias", "eda0eda0eda0", 48, 0x76, 0x9902, hits=0)
    fixture("cross", "eda0eda0eda0", 48, 0x7654, 0xbfff, hits=0)
    fixture("pop", "f1fbc9", 24, 0, model=5)
    fixture("save", "f3f5db09e6d9f1fbc9", 257, 0, model=5, hits=2)
    def replay(mode):
        proc = subprocess.run([runner, image, symbols, mode], text=True,
                              stdout=subprocess.PIPE, timeout=90, check=True,
                              input="".join(line for _, _, line in cases))
        return [line.split() for line in proc.stdout.splitlines()]
    compiled = 0
    for (key, expected, _), a, b in zip(cases, replay("--plain"), replay("--kernels"), strict=True):
        if key[0] == "save" and 57 <= key[-1] < 257:
            expected = 1  # POP can still fuse when DI uses the fixed path.
        if a[0] != b[0] or a[2] != b[2] or a[4:] != b[4:] or int(b[1]) != expected:
            raise ValueError(f"{key}: expected {expected} hits, fixed {a[:4]} {a[4][:104]} "
                             f"vs JIT {b[:4]} {b[4][:104]}")
        compiled += int(b[1]) > 0
    print(f"{len(cases)} copy, counter and stack cases matched, {compiled} accelerated")


def bit_checks(runner, image, symbols):
    """Differential test the compiled BIT exits, including post-compile edits."""
    cases = []
    for prefix in ("dd", "fd"):
        for length in (2, 3, 4):
            for exit_at in range(length+1):
                for carry in (0, 1):
                    for edit in (0, 1, 2, 3, 4):
                        if edit and (length != 4 or prefix != "fd" or exit_at != length):
                            continue
                        # Taken edges terminate at 991E. A taken CALL must
                        # leave its guest return word in the mapped stack.
                        pairs = ("cbff7e2018", "cb0146ca1e99", "cb8056c41e99", "cb7f6e2805")
                        code = bytes.fromhex("".join(prefix+x for x in pairs[:length]))
                        guest = code.ljust(32, b"\x76")
                        state = bytearray(52)
                        state[:6] = bytes((0, 0x99, 0x10, 0xc2, 0x70, 0xfe|carry))
                        index = 0xc300 if edit == 4 else 0x8300
                        off = 20 if prefix == "dd" else 22
                        state[off:off+2] = index.to_bytes(2, "little")
                        state[24:28] = bytes((0x44, 0xbb, 0x17, 0xfb))
                        data = bytearray(512)
                        data[0xff] = 0x80 if exit_at == 0 else 0
                        data[0x101] = 0 if exit_at == 1 else 1
                        data[0x80] = 4 if exit_at == 2 else 0
                        data[0x17f] = 0 if exit_at == 3 else 0x20
                        for budget in (19, 20, 26, 27, 31, 32, 56, 57, 77, 87,
                                       32*length-1, 32*length, 240):
                            line = (f"{len(cases)} 5 7 {edit} {jit.DEST} {budget} 32 0 0 "
                                    f"{state.hex()} {guest.hex()} {data.hex()}\n")
                            key = prefix, length, exit_at, carry, edit, budget
                            cases.append((key, line))
    # Bridge the two runs via LD A,(nn) / OR A / JR cc. Check both
    # the OR flags on a side exit and cleared carry on the next BIT.
    for prefix in ("dd", "fd"):
        for sense in (0x20, 0x28):
            guest = bytes.fromhex(f"{prefix}cbff7e2018 {prefix}cb0146ca1e99 "
                                  f"3a0283b7{sense:02x}0b {prefix}cb80562005").ljust(32, b"\x76")
            state = bytearray(52)
            state[:6] = bytes.fromhex("0099 10c2 77ff")
            off = 20 if prefix == "dd" else 22
            state[off:off+2] = bytes.fromhex("0083")
            state[27] = 0xfb
            for value in (0, 1, 0x28, 0xff):
                for final in (0, 4):
                    data = bytearray(512)
                    data[0x101:0x103] = bytes((1, value))
                    data[0x80] = final
                    for budget in (119, 120, 256):
                        line = (f"{len(cases)} 5 1 0 {jit.DEST} {budget} 32 0 0 "
                                f"{state.hex()} {guest.hex()} {data.hex()}\n")
                        cases.append(((prefix, 3, value, sense, 7, budget), line))
    # Two IY chains share the same dispatch entry. The second one
    # jumps over an alternate path to another indexed test.
    for edit in (5, 6):
        for value in (0, 1, 2, 3):
            for sense in (0x20, 0x28):
                guest = bytes.fromhex("fdcb00462818 fdcb01462012 76 "
                                      f"fdcb0046{sense:02x}02 7676 fdcb01462003").ljust(32, b"\x76")
                state = bytearray(52)
                state[:6] = bytes.fromhex("0099 10c2 77ff")
                state[22:24] = bytes.fromhex("0083")
                data = bytearray(512)
                data[256:258] = bytes((value, value >> 1))
                line = (f"{len(cases)} 5 1 {edit} {jit.DEST} 256 32 0 0 "
                        f"{state.hex()} {guest.hex()} {data.hex()}\n")
                cases.append((("fd", 2, value, sense, edit, 256), line))
    # The first taken edge can land on any opcode, including another
    # translated block. Change only the successor after publication
    # to exercise the live fetch and leave the original head intact.
    if "_v2_ready" in Path(symbols).read_text():
        for opcode in ("00", "3c", "06fe", "b7", "210183", "cb07",
                       "1802", "2802", "2002", "c31e99", "ca1e99",
                       "cd1e99", "c41e99", "e9", "fe44", "fdcb0046"):
            for edit in (0, 8):
                for budget in (63, 64, 65, 96, 256):
                    state = bytearray(52)
                    state[:6] = bytes.fromhex("0099 10c2 7fff")
                    state[10:12] = bytes.fromhex("991e")
                    state[22:24] = bytes.fromhex("0083")
                    state[27] = 0xfe
                    data = bytearray(512)
                    data[0x100] = 1
                    guest = bytes.fromhex("fdcb00462012 fdcb0146200c").ljust(24, b"\x76")
                    guest = (guest + bytes.fromhex(opcode)).ljust(32, b"\x76")
                    line = (f"{len(cases)} 5 1 {edit} {jit.DEST} {budget} 32 0 0 "
                            f"{state.hex()} {guest.hex()} {data.hex()}\n")
                    cases.append(((opcode, 2, 0, 1, edit, budget), line))
        if "_v2_fetch" in Path(symbols).read_text():
            for bank in range(4):
                for offset in (0x108, 0x3efc, 0x3ffc, 0x3ffd, 0x3ffe, 0x3fff):
                    target = bank*16384 + offset
                    guest = (bytes.fromhex("fdcb0046c2") + target.to_bytes(2, "little")
                             + bytes.fromhex("fdcb0146200c")).ljust(32, b"\x76")
                    state = bytearray(52)
                    state[:6] = bytes.fromhex("0099 10c2 7fff")
                    state[22:24] = bytes.fromhex("0083")
                    data = bytearray(512)
                    data[0x100] = 1
                    for budget in (63, 64, 257):
                        line = (f"{len(cases)} 5 1 9 {jit.DEST} {budget} 32 0 0 "
                                f"{state.hex()} {guest.hex()} {data.hex()}\n")
                        cases.append(((target, 2, 0, 0, 9, budget), line))
        # A live vector can enter another published slot. Check real
        # SET/RES operations, alias rejection and a changed operand.
        for edit in (10, 11, 12):
            for ops in ("86ce", "c6be", "be86", "fefe"):
                for disp in ("ff", "01", "7f", "80"):
                    guest = bytes.fromhex("fdcb0046200a fdcb01462004 76767676 "
                                          f"fdcb{disp}{ops[:2]} fdcb01{ops[2:]}").ljust(32, b"\x76")
                    state = bytearray(52)
                    state[:6] = bytes.fromhex("0099 10c2 7fff")
                    state[22:24] = bytes.fromhex("0083" if edit == 12 else "00c3")
                    data = bytearray(512)
                    data[256] = 1
                    for budget in (63, 64, 77, 78, 79, 257):
                        line = (f"{len(cases)} 5 16 {edit} {jit.DEST} {budget} 32 0 0 "
                                f"{state.hex()} {guest.hex()} {data.hex()}\n")
                        cases.append(((ops, 2, disp, 0, edit, budget), line))
    def replay(mode):
        proc = subprocess.run([runner, image, symbols, mode], text=True,
                              stdout=subprocess.PIPE, timeout=90, check=True,
                              input="".join(line for _, line in cases))
        return [line.split() for line in proc.stdout.splitlines()]
    hits = 0
    for (key, _), a, b in zip(cases, replay("--plain"), replay("--kernels"), strict=True):
        prefix, length, exit_at, carry, edit, budget = key
        expected = budget >= 120 if edit == 7 else budget >= length*32 and edit in (0, 3, 5, 6, 8, 9)
        if edit in (10, 11, 12):
            expected = int(budget >= 64) + 2*int(edit == 10 and budget >= 78)
        if a[0] != b[0] or a[2] != b[2] or a[4:] != b[4:] or int(b[1]) != int(expected):
            raise ValueError(f"{key}: fixed {a[:4]} {a[4][:104]} vs JIT {b[:4]} {b[4][:104]}")
        if edit == 9 and b[4][12:16] != "1234":
            raise ValueError(f"{key}: branch missed the new bank")
        hits += int(b[1])
    print(f"{len(cases)} indexed BIT cases matched, {hits} native exits and edits")


def run(core, image, symbols, tmp):
    source = (core / "cpu.c").read_text().replace("if (r->PC == watch_pc) sample_guest();", "")
    marker = "/* fetch opcode */"
    if source.count(marker) != 1:
        raise ValueError("CEmu fetch site missing or ambiguous")
    (tmp / "cpu.c").write_text(source.replace(marker, "extern void v2_observe(void);\n"
                                             "            v2_observe();\n            " + marker))
    runner = tmp / "run"
    subprocess.run(["gcc", "-O2", "-I", core, Path(__file__).with_name("jit_v2.c"),
                    tmp / "cpu.c", core / "libcemucore.a", "-lm", "-o", runner], check=True)
    sy = {k: int(v, 16) for k, v in re.findall(r"^(\S+)\s+= ([0-9a-fA-F]+)\s*$",
                                                symbols.read_text(), re.M)}
    if "_v2_pool" in sy:
        device_checks(runner, image, symbols)
        if "v2_sample" in sy:
            kernel_checks(runner, image, symbols)
        if "_v2_ldi" in sy:
            copy_checks(runner, image, symbols)
        if "_v2_bit_exit" in sy:
            bit_checks(runner, image, symbols)
    for bad, n, u in [("8910fd", 1, 1), ("d310fd", 1, 1), ("8110fc", 4, 1), ("1910fd", 8, 1),
                      ("1210fd", 1, 1), ("8110fd", 0, 1), ("8110fd", 7, 8),
                      ("19"*20+"8110e9", 16, 8)]:
        try:
            jit.compile_loop(bytes.fromhex(bad), n, "adl", sy, unroll=u)
        except ValueError:
            continue
        raise ValueError("compiler should reject " + bad)
    if jit.plan_loop(b"\x81\x10\xfd", 0, 16, sy) is not None:
        raise ValueError("plan exceeded deadline")
    cases = list(vectors(sy)) + list(resume_vectors(sy))
    proc = subprocess.run([runner, image, symbols], text=True, stdout=subprocess.PIPE, timeout=90,
                          input="".join(f"{i} {v[1]}" for i, v in enumerate(cases)))
    lines = proc.stdout.splitlines()
    if proc.returncode or len(lines) != len(cases):
        k = min(len(lines), len(cases)-1)
        raise RuntimeError(f"CEmu returned {proc.returncode} near {cases[k][0]} ({len(lines)} rows)")
    groups = {}
    misses = 0
    for i, (v, line) in enumerate(zip(cases, lines)):
        total, body = verify(v, line, i)
        key, _, metrics, _, ticks, size = v
        if key[-1] == "hit":
            groups.setdefault((*key[:5], ticks, size, *metrics[:5]), []).append((total, body))
        elif key[-1] not in ("spare", "warm", "resume"):
            misses += 1
    print(f"{len(cases)} checks passed, including {misses} guard misses")
    return groups


def report(groups, out):
    fixed = {}
    print("256 trips  mode   total    body   full_MHz  body_MHz")
    with out.open("w", newline="") as f:
        writer = csv.writer(f)
        writer.writerow("kernel n mode unroll partial ticks bytes heads starts short_mode sis lil samples "
                        "min_cycles max_cycles cycles body_cycles full_MHz body_MHz vs_fixed".split())
        for key, samples in groups.items():
            name, n, mode, u, partial, ticks = key[:6]
            totals, bodies = zip(*samples)
            total, body = median(totals), median(bodies)
            if mode == "fixed":
                fixed[name, n, partial] = total
            speed = round(48*ticks/total, 3)
            hot = round(48*ticks/body, 3) if body else ""
            writer.writerow((*key, len(samples), min(totals), max(totals), total, body, speed,
                             hot, round(fixed[name, n, partial]/total, 2)))
            if n == 256:
                print(f"{name:9} {mode:5} x{u} {total:7} {body:6} {speed:7} {hot}")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    for arg in ("core", "image", "symbols"):
        p.add_argument(arg, type=Path)
    p.add_argument("--out", type=Path, default=Path("jit-v2.csv"))
    args = p.parse_args()
    with tempfile.TemporaryDirectory() as folder:
        report(run(args.core, args.image, args.symbols, Path(folder)), args.out)
