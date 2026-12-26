"""TI AppVar containers and sparse page encoding."""
from struct import pack
from zlib import crc32

PAGE=16384
def word(n):return pack('<H',n)
def appvar(name,payload):
    data=word(len(payload))+payload
    body=word(13)+word(len(data))+b'\x15'+name.encode().ljust(8,b'\0')+b'\0\x80'+word(len(data))+data
    return b'**TI83F*\x1a\x0a\0'+bytes(42)+word(len(body))+body+word(sum(body)&65535)

def readvar(path):
    f=path.read_bytes()
    if (len(f)<76 or f[:8]!=b'**TI83F*' or f[53:57]!=word(len(f)-57)+word(13)
        or f[-2:]!=word(sum(f[55:-2])&65535) or f[57:59]!=f[70:72]
        or f[70:74]!=word(len(f)-74)+word(len(f)-76) or f[59] not in (5,6,21)):
        raise ValueError(f'Expected a single SE program or AppVar in {path}')
    name=f[60:68].rstrip(b'\0')
    if not name or b'\0' in name:raise ValueError('Invalid variable name')
    return f[59],f[68],name,f[72:-2]

models={'82':(8,b'8201'),'83p':(32,b'8301'),'83se':(128,b'8S01'),
        '84p':(64,b'8401'),'84se':(128,b'SE01'),'cse':(256,b'CS01')}
def encode(rom,model='84se'):
    n,tag=models[model]
    if len(rom)!=n*PAGE:raise ValueError('Wrong ROM size for '+model)

    pages=[bytes(rom[i:i+PAGE]) for i in range(0,len(rom),PAGE)]
    unique=list(dict.fromkeys(pages))
    index=bytes(unique.index(p) for p in pages)
    if len(unique)>128:raise ValueError('More than 128 distinct pages')
    out=[]
    for i in range(0,len(unique),3):
        header=tag+pack('<I',crc32(rom))+bytes([i//3,len(unique)])
        out.append(header+(index*max(1,128//n) if not i else b'')+b''.join(unique[i:i+3]))
    if b''.join(unique[i] for i in index)!=rom:raise ValueError('Verification failed')
    return out
