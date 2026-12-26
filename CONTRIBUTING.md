# Help improve TI8XEMU

A useful report starts with the CE model and OS, guest model and OS, emulator version, CPU mode, and the shortest sequence of keys that reproduces the issue. Include what you expected and what happened. For USB, add the host OS, link software version, file type, transfer stage and elapsed time.

**Keep dumps, converted AppVars, saves, third-party software and raw USB logs private.** Submit synthetic examples or a small program you wrote. Crop screenshots to the calculator LCD.

## Build the launcher

Use [CEdev v14.2](https://github.com/CE-Programming/toolchain/releases/tag/v14.2) and Python 3.10 or newer. No ROM is needed to build. On Windows run `./build.ps1` from PowerShell. It looks for CEdev in `C:/CEdev` unless you set `CEDEV`.

On other systems, set `CEDEV` to the toolchain directory and put its `bin` directory on your PATH. Ensure `python` runs Python 3.

```sh
export HOST_PROFILE=1
make regen
make -B
```

The output is `bin/TI8XEMU.8xp`. Keep its matching `.map` for debugging. Regenerate after changing the Python emitters. Generated assembly and build products stay out of Git.

## Test a change

```sh
python -m unittest discover -s tests
```

The tests use synthetic pages. Install Node.js 22 or newer to include the browser packer comparison. It runs the same converter code as the HTML file and checks each ZIP against the Python decoder.

For a calculator smoke test, use a separate [CEmu](https://github.com/CE-Programming/CEmu) instance with your own CE image. Follow the [setup guide](docs/guide.md) inside it. Keep a clean starting snapshot. Check both cores from that snapshot and time the same keys.

1. Boot to a blinking cursor. Press ON on the TI-82 if necessary.
2. Press CLEAR and calculate `2+3`. Verify the result is 5.
3. Open MATH and MODE, then graph `Y₁=X`. Check the pixels as well as elapsed time.
4. Repeat the workload with the same CEmu speed setting. Report guest model, warmup, time to first draw and time to completed draw. Separate idle speed from active throughput.

## Code map

| Area | Start here |
|---|---|
| Instruction semantics and native dispatch | `src/z80.c`, `tools/gen_fast.py` |
| Dynamic translation and invalidation | `src/jit.c`, `tools/resident.py` |
| ROM mapping and flash saves | `src/mem.c` |
| Monochrome and color LCD | `src/lcd84.c`, `src/color.c`, `src/colorloops.h` |
| Guest USB and CE transport | `src/seusb.c`, `src/cewire.c` |
| Converter parity | `ROM-Studio.html`, `tools/romkit.py`, `tests/test_studio.py` |

Prefer optimizations that preserve guest flags, cycles, interrupts, banking and self-modifying code. Include an interpreter comparison where practical. Changes to the pack format should cover both readers and older packs.

Contribute only material you may share under the [project license](LICENSE). Preserve the [required notice](NOTICE). Please keep pull requests focused on one behavior.
