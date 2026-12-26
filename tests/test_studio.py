"""Run the unbundled offline converter and compare its output to the Python CLI."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from tools import romkit as kit


def compare(entries, tmp, shared=True):
    script = (ROOT / 'ROM-Studio.html').read_text(encoding='utf-8').split('<script>')[1].split('</script>')[0]
    runner = tmp / 'runner.cjs'
    runner.write_text(script + """
const fs = require('node:fs');
const config = JSON.parse(fs.readFileSync('inputs.json','utf8'));
const rows = config.entries.map(([slot,expected,path])=>{
    const raw = new Uint8Array(fs.readFileSync(path));
    const {model} = detect(raw);
    if (model !== expected) throw Error('Wrong detection for '+expected);
    return {slot,model,raw};
});
pack(rows,config.shared).then(data=>fs.writeFileSync('pack.zip',data));
""", encoding='utf-8')
    (tmp / 'inputs.json').write_text(json.dumps(dict(entries=entries,shared=shared),default=str),encoding='utf-8')
    subprocess.run(['node',runner], cwd=tmp, check=True)
    files, expected, originals = kit.plan(entries,shared)
    folder = tmp / 'export'
    with zipfile.ZipFile(tmp / 'pack.zip') as pack:
        if sorted(pack.namelist()) != sorted([*expected['files'],'manifest.json']):
            raise ValueError('Unexpected ZIP entries')
        pack.extractall(folder)
    if kit.verify(folder, originals) != expected:
        raise ValueError('Reports differ')
    return expected


@unittest.skipUnless(shutil.which('node'), 'Install Node.js 22+ to test ROM Studio')
class StudioTest(unittest.TestCase):
    def test_browser_matches_python(self):
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            entries = []
            for slot,model in zip(kit.SLOTS,kit.DEFAULT):
                pages = kit.models[model][0]
                data = bytearray([255]) * (kit.PAGE * pages)
                for i in range(5):
                    data[i*kit.PAGE] = ord(slot) + i
                data[100:102] = b'1.' if model=='83se' else b'2.'
                path = root / (model+'.rom')
                path.write_bytes(data)
                entries.append((slot,model,path))
            for i,(subset,share) in enumerate([(entries,True),(entries,False),(entries[1:2],True)]):
                folder = root / str(i)
                folder.mkdir()
                compare(subset,folder,share)


if __name__=='__main__':
    unittest.main()
