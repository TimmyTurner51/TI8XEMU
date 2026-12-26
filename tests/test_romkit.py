"""Exercise public conversion with synthetic pages only."""
import sys
import tempfile
import unittest
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from tools import romkit as kit
from tools import sparse

class Conversion(unittest.TestCase):
    def setUp(self):
        self.tmp=tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root=Path(self.tmp.name)
        self.out=self.root/"export"
        self.entries=[]
        for n,(s,m) in enumerate(zip(kit.SLOTS,kit.DEFAULT)):
            path=self.root/f"{m} demo.rom"
            page=bytes([0x40+n,0x60,1])+bytes(kit.PAGE-3)
            path.write_bytes(page+b'\xff'*kit.PAGE*(kit.models[m][0]-1))
            self.entries.append((s,m,path))

    def test_six(self):
        a=kit.export(self.entries,self.out,backup=True)
        self.assertEqual(a["stored_pages"],7)
        self.assertEqual(a["separate_pages"],12)
        self.assertEqual(kit.verify(self.out),a)
        self.assertTrue((self.out/"Desktop-backup.tar.xz").exists())
        self.assertEqual(a,kit.plan(self.entries[::-1])[1])
        with self.assertRaises(ValueError):kit.export(self.entries,self.out)

    def test_one_matches_old_packer(self):
        for s,m,path in self.entries:
            files,r,_=kit.plan([(s,m,path)])
            for i,data in enumerate(sparse.encode(path.read_bytes(),m)):
                key=kit.filename(s,i)
                self.assertEqual(files[key],sparse.appvar(key,data))
        r=kit.export(self.entries,self.out,shared=False)
        self.assertEqual(r["stored_pages"],12)
        self.assertEqual(kit.verify(self.out),r)

    def test_wrong_model(self):
        with self.assertRaises(ValueError):kit.plan([self.entries[0]]*2)
        with self.assertRaises(ValueError):kit.plan([("B","cse",self.entries[0][2])])
        path=self.entries[0][2]
        with path.open("r+b") as f:f.seek(0x64);f.write(b'1.')
        with self.assertRaises(ValueError):kit.plan(self.entries)
        with self.entries[1][2].open("r+b") as f:f.write(bytes.fromhex("f3ed7e5bc3"))
        with self.assertRaises(ValueError):kit.plan([self.entries[1]])

    def test_bad_part(self):
        kit.export(self.entries,self.out)
        f=self.out/"T8D00.8xv"
        b=bytearray(f.read_bytes())
        b[-3]^=1
        f.write_bytes(b)
        with self.assertRaises(ValueError):kit.verify(self.out)
        f.unlink()
        with self.assertRaises(FileNotFoundError):kit.verify(self.out)

    def test_limit(self):
        f=self.entries[1][2]
        f.write_bytes(b"".join(bytes([i,3,5])+bytes(kit.PAGE-3) for i in range(256)))
        with self.assertRaises(ValueError):kit.plan(self.entries)
        f.write_bytes(b"".join(bytes([i%128,3,5])+bytes(kit.PAGE-3) for i in range(256)))
        self.assertEqual(kit.export([self.entries[1]],self.out)["stored_pages"],128)
        with self.assertRaises(ValueError):kit.plan(self.entries)

if __name__=="__main__":unittest.main()
