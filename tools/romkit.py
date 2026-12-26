"""TI-8x ROM Studio. Build and verify local TI8XEMU packs using Python 3.10+."""
import argparse
import hashlib
import io
import json
from pathlib import Path
import struct
import sys
import tarfile
import tempfile
from zlib import crc32
if __package__:
    from .sparse import PAGE, appvar, encode, models, readvar
else:
    from sparse import PAGE, appvar, encode, models, readvar

SLOTS = dict(zip("ABCDEF", "PQSTUV"))
NAMES = {"82":"TI-82", "83p":"TI-83 Plus", "83se":"TI-83 Plus SE",
         "84p":"TI-84 Plus", "84se":"TI-84 Plus SE", "cse":"TI-84 Plus C SE"}
DEFAULT = ("84se", "cse", "82", "83p", "83se", "84p")
TAG = b"RP01"

def require(valid, reason):
    if not valid:
        raise ValueError(reason)

def filename(slot, part=0):
    return f"T4{SLOTS[slot]}{part:02d}"

def load(slot, model, path):
    require(slot in SLOTS and model in models, "Unknown slot or model")
    size = PAGE * models[model][0]
    path = Path(path)
    require(path.is_file() and path.stat().st_size == size,
            f"{path.name} needs a {size//1024} KiB raw dump for {NAMES[model]}")
    rom = path.read_bytes()
    require(len(rom)==size and len(set(rom[:PAGE]))>1,
            f"{path.name} is incomplete or has a blank first page")
    if model=="cse":
        require(not rom.startswith(bytes.fromhex("f3ed7e5bc3")),
                "This looks like an eZ80 CE dump. Use a Z80 C Silver Edition dump.")
    if model in ("83se","84se"):
        stamp=rom[0x64:0x66]
        require(not (model=="83se" and stamp==b"2." or model=="84se" and stamp==b"1."),
                f"The OS version in {path.name} suggests the other Silver Edition. Check the model.")
    return rom

def sha(b):
    return hashlib.sha256(b).hexdigest()

def plan(entries, shared=True):
    """entries holds (slot, model, path) triples. No file is changed here."""
    require(1<=len(entries)<=6, "Choose one to six ROMs")
    require(len({s for s,_,_ in entries})==len(entries), "Use a different slot for each ROM")
    shared = shared and len(entries)>1
    output, pages, index, records, inputs = {}, [], {}, [], {}
    for slot,model,path in sorted(entries):
        raw = load(slot, model, path)
        inputs[slot] = raw
        image = [raw[i:i+PAGE] for i in range(0,len(raw),PAGE)]
        unique = len(set(image))
        require(unique<=128, f"Slot {slot} exceeds the 128-page limit")
        start = len(pages)
        for p in image:
            if p not in index:
                index[p]=len(pages)
                pages.append(p)
        if shared:
            require(len(pages)<=128, "Shared set exceeds 128 unique pages. Try independent packs or fewer ROMs.")
            table = bytes(index[p] for p in image)
            header = models[model][1] + struct.pack("<IBB",crc32(raw),0,0)
            output[filename(slot)] = header + table * max(1,128//len(image))
        else:
            for i,payload in enumerate(encode(raw,model)):
                output[filename(slot,i)] = payload
        records.append(dict(slot=slot,model=model,bytes=len(raw),sha256=sha(raw),
                            unique_pages=unique,added_pages=len(pages)-start if shared else unique))
    if shared:
        value = 0
        for p in pages:
            value = crc32(p,value)
        group = TAG + struct.pack("<IBB",value,0,len(pages))
        for k in list(output):
            output[k]+=group
        for i in range(0,len(pages),3):
            output[f"T8D{i//3:02d}"]=group[:8]+bytes([i//3,len(pages)])+b"".join(pages[i:i+3])
    variables={name:appvar(name,data) for name,data in output.items()}
    report=dict(format="TI8XEMU/RP01" if shared else "TI8XEMU/standalone",roms=records,
        raw_bytes=sum(len(v) for v in inputs.values()),
        separate_pages=sum(r["unique_pages"] for r in records),
        stored_pages=sum(r["added_pages"] for r in records),
        variable_bytes=sum(len(v)-74 for v in variables.values()),
        transfer_bytes=sum(map(len,variables.values())),
        files={name+".8xv":sha(data) for name,data in sorted(variables.items())})
    return variables,report,inputs

def verify(folder, originals=None):
    """Read only generated TI files. Reconstruct every guest byte independently."""
    folder=Path(folder)
    report=json.loads((folder/"manifest.json").read_text(encoding="utf-8"))
    shared=report["format"]=="TI8XEMU/RP01"
    require(shared or report["format"]=="TI8XEMU/standalone","Unknown format")
    used=set()
    def get(name):
        path=folder/(name+".8xv")
        require(path.stat().st_size<=65535,"Oversized AppVar")
        kind,version,actual,body=readvar(path)
        require(kind==21 and version==0 and actual==name.encode() and path.read_bytes()[69]==128,
                "Incorrect archived AppVar "+name)
        require(sha(path.read_bytes())==report["files"].get(path.name),"Changed file "+name)
        used.add(path.name)
        return body[2:]
    records=report["roms"]
    require(1<=len(records)<=6 and len({r['slot'] for r in records})==len(records),"Invalid slots")
    if originals is not None:
        require(set(originals)=={r['slot'] for r in records},"Source list differs")
    pool=None
    for record in records:
        slot,model=record['slot'],record['model']
        n,tag=models[model]
        data=get(filename(slot))
        width=max(128,n)
        require(len(data)>=10+width and data[:4]==tag and data[8]==0,"Wrong ROM header")
        mapping=data[10:10+width]
        require(mapping==mapping[:n]*max(1,128//n),"Bad bank mirrors")
        if shared:
            group=data[10+width:]
            require(data[9]==0 and len(group)==10 and group[:4]==TAG and group[8]==0,"Bad pool reference")
            require(pool is None or pool==group,"Mismatched pool")
            pool=group
        else:
            group=data[:10]
        count=group[9]
        require(1<=count<=128 and max(mapping)<count,"Invalid page index")
        parts=[]
        for i in range((count+2)//3):
            p=get(f"T8D{i:02d}" if shared else filename(slot,i))
            skip=10+(width if i==0 and not shared else 0)
            require(len(p)==skip+PAGE*min(3,count-i*3) and p[:8]==group[:8]
                    and p[8:10]==bytes([i,count]),"Wrong part sequence or length")
            parts.append(p[skip:])
        bank=b"".join(parts)
        if shared:
            require(group[4:8]==struct.pack("<I",crc32(bank)),"Page pool CRC mismatch")
        decoded=b"".join(bank[k*PAGE:(k+1)*PAGE] for k in mapping[:n])
        require(data[4:8]==struct.pack("<I",crc32(decoded)) and sha(decoded)==record["sha256"]
                and record["bytes"]==len(decoded),"Reconstruction failed in slot "+slot)
        if originals is not None:
            require(decoded==originals[slot],"Changed ROM bytes in slot "+slot)
    require(used==set(report['files'])=={p.name for p in folder.iterdir() if p.suffix.lower()=='.8xv'},
            "Unexpected or missing pack files")
    return report

def export(entries, folder, shared=True, backup=False):
    folder=Path(folder).absolute()
    require(not folder.exists(),"Choose a new output folder. Existing files are never replaced.")
    files,report,originals=plan(entries,shared)
    folder.parent.mkdir(parents=True,exist_ok=True)
    with tempfile.TemporaryDirectory(dir=folder.parent) as tmp:
        stage=Path(tmp)/"collection"
        stage.mkdir()
        for name,b in files.items():
            (stage/(name+".8xv")).write_bytes(b)
        (stage/"manifest.json").write_text(json.dumps(report,indent=2)+"\n",encoding="utf-8")
        verify(stage,originals)
        if backup:
            # Archive only the verified export, with no personal path metadata.
            archive=stage/"Desktop-backup.tar.xz"
            with tarfile.open(archive,"w:xz",preset=6) as tar:
                for name in sorted([*report["files"],"manifest.json"]):
                    data=(stage/name).read_bytes()
                    info=tarfile.TarInfo(name)
                    info.size=len(data)
                    tar.addfile(info,io.BytesIO(data))
            with tarfile.open(archive,"r:xz") as tar:
                for item in tar:
                    require(tar.extractfile(item).read()==(stage/item.name).read_bytes(),"Backup mismatch")
        require(not folder.exists(),"Destination already exists")
        stage.rename(folder)
    return report

def cli():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("-r","--rom",action="append",metavar="SLOT:MODEL:PATH",
                   help="Slots A-F. Models "+", ".join(NAMES)+". Repeat for multiple ROMs.")
    p.add_argument("-o","--output",type=Path,help="New folder for archived AppVars")
    p.add_argument("--standalone",action="store_true",help="Independent packs with no shared parts")
    p.add_argument("--backup",action="store_true",help="Create an additional desktop .tar.xz archive")
    p.add_argument("--verify",type=Path,help="Read back a converted folder")
    a=p.parse_args()
    try:
        if a.verify:
            require(not (a.rom or a.output or a.backup or a.standalone),"Use --verify on its own")
            report=verify(a.verify)
        else:
            require(a.rom,"Use --rom for each local dump or --verify for a folder")
            entries=[tuple(t.split(":",2)) for t in a.rom]
            require(all(len(e)==3 for e in entries),"Use SLOT:MODEL:PATH")
            require(not a.backup or a.output,"--backup needs --output")
            if a.output:report=export(entries,a.output,not a.standalone,a.backup)
            else:report=plan(entries,not a.standalone)[1]
        print(json.dumps(report,indent=2))
    except (KeyError,OSError,ValueError,TypeError) as e:
        p.error(str(e))

if __name__=="__main__":
    cli()
