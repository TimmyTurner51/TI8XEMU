"""Run the return-cache and writable RAM regressions against a local CEmu launch image.

Usage: python3 tests/run_jit.py CORE SE_IMAGE SYMBOL_MAP

CORE must contain CEmu's cpu.c, headers and a matching libcemucore.a.
Use a CEmu image paused on Start Emulator, with the SE ROM selected and
the launcher matching SYMBOL_MAP. The image is loaded afresh for each
mode. No ROM or CEmu source files are modified.
"""
import argparse
from pathlib import Path
import subprocess
import tempfile


def run(core, image, symbols, tmp):
    source = (core / "cpu.c").read_text()
    marker = "/* fetch opcode */"
    if source.count(marker) != 1:
        raise ValueError("Expected one CEmu opcode fetch site")
    # Some local profiles already call a frame callback. Replace that
    # callback in this temporary translation unit to avoid double sampling.
    source = source.replace("if (r->PC == watch_pc) sample_guest();", "")
    source = source.replace(marker, "extern void observe_jit(unsigned);\n"
                            "            observe_jit(r->PC);\n            " + marker)
    (tmp / "cpu.c").write_text(source)
    runner = tmp / "test"
    subprocess.run(["gcc", "-O2", "-I", core, Path(__file__).with_name("jit_guard.c"),
                    tmp / "cpu.c", core / "libcemucore.a", "-lm", "-o", runner],
                   check=True)
    reference = None
    for mode in range(3):
        state = tmp / f"state{mode}.bin"
        subprocess.run([runner, image, symbols, str(mode), state], check=True)
        data = state.read_bytes()
        if len(data) != 11582 * 50:
            raise ValueError(f"mode {mode} returned {len(data)} bytes")
        if reference is None:
            reference = data
        elif data != reference:
            offset = next(i for i, pair in enumerate(zip(reference, data))
                          if pair[0] != pair[1])
            raise ValueError(f"mode {mode}, case {offset // 50}, byte {offset % 50}")
    print("11,582 CPU and memory records matched across interpreter, JIT and fixed.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("core", "image", "symbols"):
        parser.add_argument(arg, type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as path:
        run(args.core.resolve(), args.image.resolve(), args.symbols.resolve(), Path(path))
