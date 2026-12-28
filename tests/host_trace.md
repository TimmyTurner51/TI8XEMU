# Tracing the CE CPU in CEmu

Run from a built checkout with Python 3 and gcc. Use the same SE start image and matching map as the CPU regression suite. The desktop runner links a temporary instrumented copy of CEmu's cpu.c against the local libcemucore.a. The calculator build never includes the profiler.

```sh
python3 tests/run_jit.py "$CORE" "$SE_IMAGE" bin/TI8XEMU.map --trace-dir "$OUT"
```

The three CSVs cover the common 14,366 CPU test cases. They exclude startup and the additional JIT-only helper checks. The suite stresses edge cases, so use separate workload windows for speed measurements.

## Map an instruction to the generated assembly

For a source listing, make a separate copy of the same built project. Preserve the original bin files and src/fast.asm. In the copy, move src/fast.asm to fast.original outside src, then run the following with the same CEdev build settings.

```sh
python3 tests/host_trace.py fast.original src/fast.asm
make -o src/fast.asm -W obj/src/z80.c.src bin/TI8XEMU.bin
```

Back in the original checkout, pass the copied binary to the suite.

```sh
python3 tests/run_jit.py "$CORE" "$SE_IMAGE" bin/TI8XEMU.map --trace-dir "$OUT" --marked-bin "$COPY/bin/TI8XEMU.bin"
```

The mapper compares both uncompressed binaries byte for byte, then uses the extra labels in the copy's adjacent .map to locate lines in the original src/fast.asm. Use the same revision, build options and generated file throughout. Change the Python generator in tools when editing handlers.

## Measure a replay

A custom CEmu runner can bracket guest work with `trace_begin(unsigned guest_cpu_address)` and `trace_end(const char *temporary_path)`. Call these at unprefixed instruction boundaries from the runner's sampling hook. Insert that hook before the fetch marker in a copy of cpu.c, then use `host_trace.instrument(source)` and compile that text instead of the normal CPU object. Convert the temporary file with `host_trace.report(map_path, temporary_path, csv_path, lines)`. Paths are pathlib.Path objects. Omit lines for symbol-only results or obtain it from `assembly_lines(original_asm, original_bin, marked_bin)`. Keep raw traces private and compare the sum of ce_cycles against the runner's uninstrumented interval.

Each row gives instruction starts and elapsed CE cycles up to the next start, including waits and DMA. Prefixes count with the instruction. A repeating LDIR can consume many cycles per start. The outside row groups addresses beyond tracked RAM and any initial time before the first fetch. Nearest symbols give approximate locations, especially around library code. Runtime slots can change contents during the interval. Their offsets count time at an address and cannot identify one compiled guest program.

For labeled static handlers, filter ix_access and sum ix_equals_guest_cycles to estimate the cost of eZ80 instructions accessing guest state via IX. This is whole-instruction cost, including fetch, and overlaps other phase measurements. A high IX count alone cannot tell you how much time an optimization will save.

## Build-time profile selection

The checked-in tools/hotpaths.json holds aggregate weights for two audited emitters shared by both native cores. It is enough for a normal build. The original profile used the mixed-core FNAF, graphing and CSE boot runs at fdbcb66. Each shape needs at least 1,000 candidate entries and one million cycles in its entry handler. These are size-budget heuristics. A profile with no selected shapes omits both extensions.

To retrain, use the guest dispatch log from a workload runner. Feed the unmodified TRACE rows to the importer. The host PC CSV alone cannot tell you what guest opcodes formed a path.

```sh
python3 tools/hotpaths.py game.err os.err cse.err > candidate.json
```

Each row has six whitespace-separated fields, in order, with the following meanings.

- The literal TRACE
- Replay window name
- Guest PC in hex
- Visit count in decimal
- Accumulated entry handler cycles in decimal
- Hex bytes starting at the first observed guest instruction, up to 18 bytes

Use one mode and one record per window and PC. With banked or mutable code, one PC can represent multiple instructions, so these weights estimate candidates. Recheck the generated JSON before replacing tools/hotpaths.json. Keep raw traces private. Rebuild and rerun tests/run_jit.py and the same workload windows. For measured executions, use the exact PC at scale_body or stride_leaf in a HOST_PROFILE=1 build. The stride_body label counts a rejected inline candidate.

The generator matches fixed opcode runs and reads live operands. The compare path additionally checks the actual backward branch, the call target, the six decrements and RET. The store path checks direct, disjoint code and data mappings and reads the word after the first store. Rejections use ordinary handlers or commit the shorter prefix only. Never emit a guest byte as a host instruction.

For another path, add a shape, define its register and flag lifetimes, generate its guards and native body, and add tests for changed operands, aliases, short budgets and both branch outcomes. Time the complete workload including misses. A faster local block can evict or bypass a useful runtime link.
