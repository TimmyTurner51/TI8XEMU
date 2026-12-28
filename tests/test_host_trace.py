import csv
from pathlib import Path
import tempfile
import unittest

import host_trace


class HostTraceTest(unittest.TestCase):
    def test_line_map_and_costs(self):
        with tempfile.TemporaryDirectory() as directory:
            base = Path(directory)
            asm = base / "fast.asm"
            asm.write_text("start:\n\tld a,(ix+4)\n\tdb 0\n")
            marked = host_trace.mark_assembly(asm.read_text())
            self.assertIn("host_line_2:", marked)
            self.assertNotIn("host_line_3:", marked)
            original = base / "original.bin"
            other = base / "marked.bin"
            original.write_bytes(b"abc")
            other.write_bytes(b"abd")
            with self.assertRaises(ValueError):
                host_trace.assembly_lines(asm, original, other)
            other.write_bytes(original.read_bytes())
            other.with_suffix(".map").write_text("host_line_2 = D20000\n")
            lines = host_trace.assembly_lines(asm, original, other)
            symbols = original.with_suffix(".map")
            symbols.write_text("_jit_pool = D05000\n_fast_dispatch = D20000\n_fast_init = D23000\n")
            raw = base / "hist.tsv"
            raw.write_text("D05001 047EDD 1 16 16\nD20000 047EDD 2 32 16\nD65800 000000 1 4 0\n")
            out = base / "trace.csv"
            host_trace.report(symbols, raw, out, lines)
            with out.open() as f:
                rows = list(csv.DictReader(f))
            self.assertEqual([r["ix_access"] for r in rows], ["load", "", ""])
            self.assertEqual(rows[0]["instruction"], "ld a,(ix+4)")
            self.assertEqual(rows[0]["ix_equals_guest_cycles"], "16")
            self.assertEqual(rows[1]["region"], "runtime code")
            self.assertEqual(rows[2]["host_pc"], "")
            self.assertEqual(sum(int(r["ce_cycles"]) for r in rows), 52)

    def test_instrument_once(self):
        sample = "\nvoid cpu_execute(void) {\n/* fetch opcode */\n}"
        with self.assertRaises(ValueError):
            host_trace.instrument(sample + sample)
        self.assertEqual(host_trace.instrument(sample).count("trace_instruction(r->PC"), 1)
