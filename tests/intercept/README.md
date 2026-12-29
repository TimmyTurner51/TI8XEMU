# Short-mode interception in CEmu

This is a desktop experiment on the jit-v2 branch. Only the decimal budget fix in tools/portable.py goes into the calculator build. No simulator, ROM, saved image, program, or USB log is included.

## What runs

The builder instruments a temporary copy of CEmu's CPU source and links it into a headless runner. At next_op and linear_next, the hook reads the fixed core's live PC, negative cycle budget, refresh delta and guest registers. CEmu executes eligible original bytes with ADL clear, including branches and stack accesses. MBASE D4 is a virtual window. The hooks resolve accesses through the four current guest slots, including split reads. Writes are buffered and accepted only for direct guest RAM. No physical CE address window is reserved.

Each trial runs one instruction, independently checked against the portable Z80 implementation from this checkout. The checker supplies T-states. Both paths see the same starting memory. Only matching register state and ordered writes can commit. A rejected instruction runs through the original CE path. Scalar IN and OUT probes stop inside CEmu before touching hardware. Their direction and low port byte must match the expected access. The trial result is discarded. The CE still handles I/O, including drawing, with its own code.

This is guarded speculation, not unrestricted execution of an entire ROM. The harness excludes interrupt changes, HALT, ambiguous eZ80 suffix bytes, special ED operations, block I/O, selected accelerated routines and CSE services. The fallback path also covers flash programming. No trial or oracle work adds desktop elapsed time to the simulated CE clock. The host checks the guest budget after each accepted instruction. An actual CE would need translation, safe memory mappings, invalidation, state transfer, interrupt accounting and I/O exits. No hardware fault is assumed for a legal instruction that silently does something different.

## Repeat locally

Use the Linux headless CEmu lab and the existing private replay driver. The base core needs matching headers, libcemucore.a and the watch_pc/sample_guest callback in cpu.c. The local runner and work.h supply the three replay schedules with begin_scope/end_scope callbacks. This is a source patch for that lab, not a plugin for the stock GUI. The builder checks its hook points before compiling. Use Python 3.10+, GCC, Bash and a private empty working directory with sufficient space for snapshots.

Build TI8XEMU with JIT_V2=1 and HOST_PROFILE=1, install that exact build on disposable launch images, and place game.img, se.img, cse.img and TI8XEMU.map together in LAB. Use the local FNAF, graph and CSE inputs. The control selects the Fixed core, mode 2. From the parent of TI8XEMU-v2 in this workspace run

```sh
set -eu
here=$(realpath TI8XEMU-v2/tests/intercept)
export SE_PROGRAM=$(realpath work/axe.8xp)
python3 "$here/build.py" work/core "$LAB/TI8XEMU.map" TI8X-Team/Codex/tests \
  v2runs/d/runner.c v2runs/d/work.h "$LAB"
cd "$LAB"
unset LAB_CONTROL_ONLY LAB_BULK LAB_MAPPED LAB_ENTRY_COST LAB_EACH_COST LAB_STRICT
export LAB_DEBUG=3
LAB_CONTROL_ONLY=1 bash "$here/run.sh" control
bash "$here/run.sh" plain
export LAB_BULK=1
bash "$here/run.sh" bulk
export LAB_MAPPED=1 LAB_ENTRY_COST=96
bash "$here/run.sh" mapped
LAB_EACH_COST=8 bash "$here/run.sh" toll
LAB_STRICT=1 bash "$here/run.sh" strict
python3 "$here/report.py" . summary
```

Each scenario gets a fresh subdirectory. Never reuse a run folder. Keep the images, raw frame dumps and detailed traces private. The report checks identical guest timing boundaries, FNAF state and grayscale histories, graph register/RAM/display samples, the final plot and six CSE state and screen samples. LAB_DEBUG prints a short host PC trail if dispatch continues at zero or positive budget. This caught the 296 T decimal boundary during graph setup.

## Interpreting the measurements

Effective MHz equals 48 times the change in guest T-states divided by simulated CE cycles for each fixed guest interval. This includes surrounding execution, display, waits and other emulated work. Some windows include guest idle time. Results describe these replays only.

- **control** runs the unchanged dispatch path in the instrumented simulator.
- **plain** gives native reads RAM timing, with no entry cost. It keeps CSE device accelerators.
- **bulk** additionally keeps the monochrome bulk routines. This intercepts some whole loops before their scalar port operations.
- **mapped** replays reads through CEmu's memory timing and charges 96 CE cycles per accepted region. The surcharge comes from a measured short-mode versus ADL loop difference. It approximates a mode switch only. Internal cycle costs and bus accesses are charged separately, so bus ordering is approximate.
- **toll** adds an illustrative eight cycles per accepted instruction on top of mapped.
- **strict** uses mapped pricing and falls back on any X/Y flag or WZ shadow discrepancy. Other native runs repair these differences with the checker for free. This can dominate the result. None of these scenarios prices a full hardware implementation.

The mapped event table counts encounters by reason and guest PC, with the first observed opcode at that address. Bank switches or modified RAM may change the opcode later. X/Y and WZ entries are corrections and can overlap. They are not independent exits. The port table counts scalar probes only. The raw .host files bin simulated non-native CE cycles at four-byte intervals. Nearby symbol names are approximate. The checker and the fixed core share project assumptions, so matching them is a regression check, not proof of hardware equivalence.
