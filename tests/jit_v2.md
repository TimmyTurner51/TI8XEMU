# TI8XEMU - jit-v2 native loop experiment

[General native links and executable size](jit_v2_links.md)

[Linked calls, returns and conditional branches](jit_v2_flow.md)

[Native copies, arithmetic and stack benchmarks](jit_v2_copy.md)

[Indexed BIT translation and CEmu measurements](jit_v2_indexed_bit.md)

[CE-side benchmarks and regression checks for lazy flags, grayscale and polling](jit_v2_results.md)

This first section records the original desktop experiment. See [CE-side backend](#ce-side-backend) below for the on-calculator build.

The desktop compiler emits eZ80 machine code for guarded Z80 loops. The headless CEmu test calls those blocks using the fixed dispatcher's stack convention and measures execution on the simulated CE. The launcher and its default core are unchanged.

## What to use

Start with ADL for ordinary register and mapped memory work. Keep the guest state in registers for the entire run. Use short operands where 16-bit flags matter, then consider switching the CPU to Z80 mode if that removes enough prefixes to pay for the switch. The host-side planner implements this policy for these kernels.

### Eight iterations, no unrolling

Median effective guest MHz from routine entry to return, including all generated guards. The last column is the smallest measured complete trip count that reached 6 MHz in ADL.

| Guest work | Fixed | ADL | ADL with .SIS | Z80 mode | ADL trips to 6 |
|---|---:|---:|---:|---:|---:|
| Eight byte ALU operations | 0.673 | 12.241 | 12.241 | 11.452 | 4 |
| 16-bit sums feeding byte ADC | 1.041 | 12.853 | 13.426 | 13.080 | 4 |
| Pair math, carry unused | 1.128 | 14.512 | 13.500 | 13.500 | 3 |
| Read, XOR, write, advance | 0.999 | 9.995 | 8.970 | 9.439 | 5 |
| Same work across two banks | 0.999 | 9.995 | 9.298 | 9.101 | 5 |
| ADD A,C and DJNZ | 1.024 | 6.605 | 6.605 | 6.000 | 8 |

On the last row the Z80-mode call consumes exactly 1,048 CE cycles for 131 guest T-states. Any extra lookup or scheduler cost would put this example below 6 MHz. The ADL call leaves 96 cycles to spare. The two-bank ADL loop leaves 1,084 cycles for other work at the same target.

### Long runs

256 guest iterations with eight bodies per host backedge, in effective guest MHz. Fixed runs the original guest stream. Unrolling leaves the guest PC, R, flags, final B and T-state cost unchanged.

| Guest work | Fixed | ADL | ADL with .SIS | Z80 mode |
|---|---:|---:|---:|---:|
| Byte arithmetic | 0.700 | 57.336 | 57.336 | 56.771 |
| Carry chain | 1.103 | 95.230 | 70.645 | 95.609 |
| Pair math | 1.191 | 91.861 | 62.539 | 90.534 |
| One bank | 1.057 | 62.964 | 42.110 | 62.252 |
| Two banks | 1.057 | 62.964 | 50.328 | 50.147 |
| ADD and DJNZ | 1.192 | 92.489 | 92.489 | 88.714 |

Rates above 48 are possible because a translated sequence can retire multiple guest T-states per CE clock. These are synthetic hot loops. The desktop generates and places the code before timing. The simulated CE pays for block entry, checks, setup, any mode transitions, execution, writeback and return. It does not pay for compilation, block selection, cache misses, outer scheduling, LCD, USB or interrupt handling here. No ROM workload speedup has been measured for v2.

## Why the modes differ

- The ADL emitter uses 24-bit host addresses. It can retain the low 16 bits of a sum when the extra carry is dead. For the live carry test it shifts the two pairs left by eight at entry so bit 15 produces the host carry. It shifts the result back on exit.
- The .SIS variant stays in ADL and prefixes only width-sensitive operations. Pure byte arithmetic needs no prefixes. In the carry loop two prefixes cost eight CE cycles per trip.
- The Z80 variant saves MB, points it to the code bank and executes JP.SIS. JP.LIL returns to ADL before restoring MB and the host stack. This path adds 96 cycles over the equivalent byte loop. For the carry kernel, .SIS and Z80 tie at 12 trips and Z80 leads from 13 trips. That cutoff is specific to this instruction mix.
- With source and destination in separate 64 KiB host banks, Z80 mode needs long destination accesses. ADL keeps both full pointers. At 256 trips with unrolling this saves 2,144 cycles over Z80. The benchmark uses fixed RAM mappings and never executes untrusted guest code directly.

See the [Zilog eZ80 CPU manual](https://www.zilog.com/docs/UM0077.pdf#page=36) for instruction suffixes and mode transitions.

## Correctness and scope

Two fresh runs produced byte-identical CSV files. Each checked 10,596 calls including 4,800 deliberate guard misses. Seven initial states per timing row exercise register wrapping, different RAM offsets and R bit 7. Both fixed and native runs are checked against an independent Python calculation of guest state, source, destination, adjacent bytes and the alternate destination bank. The harness checks ADL during each body, prefix counts, the return budget, IX, IY, MB and the stack pointer. Guard failures include changed guest bytes, unmapped pages, wrong PC or B, unsafe offsets, and insufficient or expired budgets.

Six resume sequences each execute 37 guest iterations in chunks of 8, 2, 1, 4, 16 and 6. They retain guest state and memory between calls and check every boundary. A partial run leaves PC at the loop head, decrements B and charges all taken branches. The final branch costs five fewer T-states. Host interrupts are masked in this fixture. The deadlines simulate scheduler decisions. Actual interrupt delivery while running in short mode remains untested.

Only a small whitelist of ALU operations, one carry pattern, a bounded read/XOR/write pattern and a terminating DJNZ are supported. The test reserves fixed host addresses for a synthetic guest PC of D900. A production backend still needs relocatable mappings, host interrupt safety, cache allocation and invalidation, and a fallback for unsupported blocks. The next performance test should count eligible instructions and available cycles in FNAF, graphing and CSE traces before integrating the emitter.

## Reproduce

Use the matching fixed-core launcher and map from TI8XEMU base commit `15b2e47`. Save a private CEmu image paused at Start Emulator with the SE selected. Supply a local CEmu core directory with cpu.c, headers and a matching libcemucore.a. Run from the worktree root with Python 3 and GCC on Linux or WSL.

```sh
python3 tests/run_v2.py /path/to/core /path/to/se.img /path/to/TI8XEMU.map --out jit-v2.csv
```

The runner patches a temporary copy of cpu.c at the opcode fetch site and discards the temporary build. The original files and saved image are read-only inputs. The runner checks for a 48 MHz CE clock. No CE hardware or network connection is needed.

- `tools/jit_v2.py` contains the compiler and budget planner. `tests/jit_v2.c` drives CEmu and `tests/run_v2.py` generates, verifies and times the fixtures.
- `cycles` is the median CE cycle count from the prefetched entry instruction to the return sentinel. Both paths use that boundary. The fixed core warms its page mappings before timing. `body_cycles` isolates the native loop from the first body instruction until the first instruction after it. Fixed has no separately timed native body.
- `full_MHz` and `body_MHz` use 48 times guest T-states divided by the respective CE cycle count. `starts` counts body instruction starts excluding separate prefixes, `short_mode` counts starts in Z80 mode, and `sis` and `lil` count body suffixes. `partial` distinguishes early returns from completed loops. `bytes` includes the entire generated block.

## CE-side backend

The opt-in backend lives in `src/jit_v2.c`. On Windows with CEdev and Python installed, build from the project root in PowerShell.

```powershell
$env:JIT_V2 = '1'
$env:HOST_PROFILE = '1'
./build.ps1
```

Start with Fixed as the control. In this build the existing eZ80 + JIT menu choice runs v2. A fresh rebuild without the JIT_V2 environment variable restores the previous backend. Do a full rebuild on every switch. The compiled program has a fixed core and one translator at a time.

### Execution model

The CE samples the guest PC between dispatches and translates selected sequences in its own RAM. Each of 16 slots has 320 bytes, including a five-byte local miss stub. Fourteen slots are shared, with one active entry per opcode. The other two let a straight IY test sequence and a forward JR path coexist. Refreshing the code table removes the previous gate before writing a replacement. PC, mapped fetch, mutable code, data pages and cycle budget are checked as applicable. On a miss the original handler receives the consumed PC and fetch pointer. The normal dispatcher still accounts for the guest R register and elapsed time.

- Counted register loops use ADL for byte operations and 16-bit results with dead carry. For live carry the heuristic uses .SIS through 30 width-sensitive operations and short mode above that. This includes extra margin over the desktop experiment for checking the host interrupt state. The short path checks LD A,I before switching and declines when host interrupts are enabled. It saves MB, runs a bounded body without host calls or stack accesses, then restores ADL and MB.
- A counted read/XOR/store loop can map HL and DE to full host pointers once when the guest pages and ranges are safe. Repeated sprite writes reuse the existing guarded stride kernel. Several additional templates cover RAM flag edits, subtract-and-branch and decrement-and-branch. Selected low-page CALL targets can use the existing leaf stubs.
- B=0 represents 256 iterations. Shorter deadlines can select a prefix of up to 16 taken branches. The partial path keeps the PC on the loop and writes back the remaining B. A later tighter deadline can fall back. The normal scheduler retains control over interrupts, I/O and unsupported instructions.

### Regression checks

Run the Python command in Reproduce with an image and map made from the **same v2 executable**. When the map exports `_v2_pool`, the harness also calls the CE's own jit_reset, jit_sample and fast_dispatch with synthetic guest code. It observes the CPU mode and verifies the state and RAM against the independent reference. The self-modification cases change a byte inside a published block to force the fallback. The original desktop experiment remains a separate test and its CSV describes desktop-generated kernels only.

The hot loops are deliberately restricted. An observed sample is not guaranteed to be a useful translation. Cache lookups, compilation, missed guards, device emulation and the display all compete with the guest for CE cycles. The microbenchmark rates above do not predict end-to-end MHz.
