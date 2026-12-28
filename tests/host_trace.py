"""Collect eZ80 PC costs in a disposable build of the local CEmu core.

Use run_jit.py --trace-dir DIR for the CPU suite. A workload runner can
call trace_begin(guest_cpu_address) and trace_end(filename) on instruction
boundaries instead. Use instrument() after inserting its frame callback,
then report() with the matching TI8XEMU link map. Raw histograms include
instruction bytes and should stay in the temporary directory.
"""
from bisect import bisect_right
import csv
from pathlib import Path
import re


def instrument(source):
    start = "\nvoid cpu_execute("
    fetch = "/* fetch opcode */"
    if source.count(start) != 1 or source.count(fetch) != 1:
        raise ValueError("Expected one cpu_execute and one opcode fetch site")
    header = Path(__file__).with_name("host_trace.h").read_text()
    source = source.replace(start, "\n" + header + start)
    return source.replace(fetch, "trace_instruction(r->PC, r->IX);\n            " + fetch)


def classify(code):
    # Only static fast handlers with IX pointing to the guest CPU.
    if code[0] != 0xdd:
        return ""
    op = code[1]
    if op in (0x46, 0x4e, 0x56, 0x5e, 0x66, 0x6e, 0x7e, 7, 0x17, 0x27, 0x37):
        return "load"
    if op in (0x70, 0x71, 0x72, 0x73, 0x74, 0x75, 0x77, 0x36, 15, 0x1f, 0x2f, 0x3f):
        return "store"
    if op in (0xcb, 0x34, 0x35, 0x86, 0x8e, 0x96, 0x9e, 0xa6, 0xae, 0xb6, 0xbe):
        return "bit/ALU"
    return ""


def mark_assembly(source):
    """Add zero-size labels in a disposable fast.asm for a second link."""
    lines = []
    for number, line in enumerate(source.splitlines(keepends=True), 1):
        if line.strip() and line.startswith("\t") and line.split()[0] not in (
                "public", "extern", "section", "assume", "db", "dl", "dw", "rb"):
            lines.append(f"\tprivate host_line_{number}\nhost_line_{number}:\n\tassert host_line_{number} = $\n")
        lines.append(line)
    return "".join(lines)


def assembly_lines(assembly, original, marked):
    """Use only a marked link with exactly the same bytes as the timed link."""
    if original.read_bytes() != marked.read_bytes():
        raise ValueError("Marked assembly changed the linked binary")
    source = assembly.read_text().splitlines()
    pairs = re.findall(r"^host_line_(\d+)\s+= ([0-9A-Fa-f]+)\s*$",
                       marked.with_suffix(".map").read_text(), re.M)
    if not pairs:
        raise ValueError("Missing host_line symbols in marked map")
    return {int(addr, 16): (int(n), source[int(n)-1].strip()) for n, addr in pairs}


def report(symbols, raw, output, lines=None):
    matches = re.findall(r"^(\S+)\s+= ([0-9A-Fa-f]+)\s*$", symbols.read_text(), re.M)
    by_name = {name: int(addr, 16) for name, addr in matches}
    names = {addr: name for name, addr in by_name.items() if 0xd00000 <= addr < 0xd65800}
    addresses = sorted(names)
    begin, end = by_name["_fast_dispatch"], by_name["_fast_init"]
    rows = []
    for line in raw.read_text().splitlines():
        pc, encoding, hits, cycles, ix = line.split()
        pc, hits, cycles, ix = int(pc, 16), int(hits), int(cycles), int(ix)
        index = bisect_right(addresses, pc) - 1
        label, offset, operation = "", "", ""
        if pc >= 0xd65800 or pc < 0xd00000:
            region, address = "outside RAM or boundary", ""
        else:
            region = "native" if begin <= pc < end else "other"
            address = f"{pc:06X}"
            if index >= 0:
                base = addresses[index]
                label, offset = names[base], pc - base
                if label in ("_jit_pool", "_jit_chain", "_guards", "_successor"):
                    region = "runtime code"
            if region == "native" and ix:
                operation = classify(bytes.fromhex(encoding)[::-1])
        location = lines.get(pc, ("", "")) if lines else ("", "")
        rows.append((address, region, label, offset, hits, cycles, ix, operation, *location))
    with output.open("w", newline="") as f:
        writer = csv.writer(f)
        writer.writerow(("host_pc", "region", "nearest_symbol", "byte_offset",
                         "starts", "ce_cycles", "ix_equals_guest_cycles", "ix_access",
                         "fast_asm_line", "instruction"))
        writer.writerows(sorted(rows, key=lambda row: -row[5]))


if __name__ == "__main__":
    import argparse
    parser = argparse.ArgumentParser(description="Mark a disposable copy of fast.asm for a profiling link")
    parser.add_argument("source", type=Path)
    parser.add_argument("destination", type=Path)
    args = parser.parse_args()
    marked = mark_assembly(args.source.read_text())
    with args.destination.open("x") as dest:
        dest.write(marked)
