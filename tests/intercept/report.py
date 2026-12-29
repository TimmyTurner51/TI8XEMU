"""Compare local interception replays. Only write aggregate counters and example PCs."""
import argparse
import csv
import filecmp
from pathlib import Path

FIELDS = ("window regions instructions native_T native_ce_cycles branches reads writes "
          "fetches fixed_xy fixed_wz checks early_exits flash_reads longest io lcd "
          "irq_or_halt ed_special suffix block service mapping write_guard cpu_trap "
          "wrong_pc register flags write_set xy_flags wz refresh unsupported").split()
SCENARIOS = ("control", "plain", "bulk", "mapped", "toll", "strict")
WORK = {
    "game": ["states.csv", "shades.csv"],
    "os": ["os.bin", "parabola.raw"],
    "cse": ["state.log"] + [f"k{i}.raw" for i in range(6)]
}


def load(folder, name):
    with (folder / name).open() as f:
        return list(csv.reader(f))


def compare(root, dest):
    src = root / "control"
    results, events, ports, expected = [], [], [], {}
    for case in SCENARIOS:
        for work, checks in WORK.items():
            d = root / case / work
            ref = src / work
            if b"Overrun guest=" in (d / (work+".err")).read_bytes():
                raise ValueError(f"dispatch past budget in {d}")
            for file in checks:
                if not (d/file).stat().st_size or not filecmp.cmp(ref/file, d/file, shallow=False):
                    raise ValueError(f"state differs at {d/file}")
            counts = {r[0]: r for r in load(d, "native.csv")}
            rows = load(d, work+".csv")[1:]
            if len(rows) != (3 if work == "cse" else 4) or len(counts) != len(rows):
                raise ValueError(f"incomplete timing windows in {d}")
            for name, start, end, cycles, rate in rows:
                if expected.setdefault(name, (start, end)) != (start, end):
                    raise ValueError(f"guest interval changed for {case}/{name}")
                if abs(48*(int(end)-int(start))/int(cycles)-float(rate)) > 0.000001:
                    raise ValueError(f"incorrect MHz for {name}")
                row = counts[name]
                data = dict(zip(FIELDS, row, strict=True))
                if int(data["checks"]) < int(data["instructions"]):
                    raise ValueError("invalid instruction counts")
                results.append([case, name, start, end, cycles, rate, *row[1:]])
            if case == "mapped":
                events.extend(load(d, "events.csv"))
                ports.extend(load(d, "ports.csv"))
    dest.mkdir(exist_ok=True, parents=True)
    with (dest/"benchmarks.csv").open("w", newline="") as out:
        writer = csv.writer(out)
        writer.writerow(["scenario","window","guest_start","guest_end","ce_cycles","guest_MHz",*FIELDS[1:]])
        writer.writerows(results)
    with (dest/"events.csv").open("w", newline="") as out:
        writer = csv.writer(out)
        writer.writerow(["window","reason","guest_pc_hex","example_opcode_hex","count"])
        writer.writerows(sorted(events, key=lambda r: (r[0], r[1], -int(r[4]))))
    if not ports:
        raise ValueError("No intercepted port probes")
    with (dest/"ports.csv").open("w", newline="") as out:
        writer = csv.writer(out)
        writer.writerow(["window","direction","port_hex","count"])
        writer.writerows(ports)
    print(f"{len(results)} windows, all state checks match")
    for name in expected:
        print(f"{name:16}", " ".join(f"{float(r[5]):7.3f}" for r in results if r[1] == name))


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("root", type=Path)
    p.add_argument("dest", type=Path)
    args = p.parse_args()
    compare(args.root, args.dest)
