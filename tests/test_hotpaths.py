import importlib.util
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest


spec = importlib.util.spec_from_file_location(
    "hotpaths", Path(__file__).resolve().parents[1] / "tools" / "hotpaths.py")
pg = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pg)


class ProfileTest(unittest.TestCase):
    def test_weights_ignore_addresses_and_operands(self):
        with TemporaryDirectory() as folder:
            sample = Path(folder) / "trace"
            sample.write_text(
                "PROFILE example builds=4\n"
                "TRACE sample 0123 8 100 193a1234be28070e03b7ed4218e9\n"
                "TRACE sample 4100 9 201 193a7856be28070e04b7ed4218e9\n"
                "TRACE sample 4100 9 201 193a7856be28070e04b7ed5218e9\n"
                "TRACE sample 4100 9 201 193a7856be28070e04b7ed4218\n")
            self.assertEqual(pg.train([sample])["compare_stride"],
                             {"entries": 17, "entry_cycles": 301})

    def test_constant_guards_skip_live_operands(self):
        for name, start, bias in [("compare_stride", 5, 5), ("scale_store", 3, 2)]:
            ins = []
            pg.guard(lambda *args: ins.extend(args), name, start, bias, "miss")
            observed = {}
            for i, op in enumerate(ins):
                if "(iy+" not in op:
                    continue
                off = int(op.split("+")[1][:-1]) + bias
                if op.startswith("ld a,"):
                    observed[off] = int(ins[i+1].split()[1])
                else:
                    value = int(ins[i+1].split(",")[1])
                    observed.update(enumerate(value.to_bytes(3, "little"), off))
            self.assertEqual(observed, {i: op for i, op in enumerate(pg.SHAPES[name])
                                        if i >= start and op is not None})
