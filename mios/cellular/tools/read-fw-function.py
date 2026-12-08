"""Print a named function from the devonn factory modem using its diagnostic symbol table."""
import json
import lzma
from pathlib import Path
import struct
import subprocess
import sys

image = Path('stock/devonn-vendor/md1img.img')
data = image.read_bytes()
offset = 0
while data[offset:offset+4] == bytes.fromhex('88168858'):
    size = struct.unpack_from('<I', data, offset+4)[0]
    name = data[offset+8:offset+40].split(b'\0')[0]
    header = struct.unpack_from('<I', data, offset+52)[0]
    align = struct.unpack_from('<I', data, offset+68)[0] or 16
    if name == b'md1_dbginfo':
        symbols = lzma.decompress(data[offset+header:offset+header+size])
        break
    offset = (offset+header+size+align-1)//align*align
else:
    sys.exit('Factory image has no diagnostic symbols')
pos = symbols.index(b'INT_Vectors')
functions = []
while pos < len(symbols):
    end = symbols.find(b'\0', pos)
    if end < 0 or end-pos > 500 or end+9 > len(symbols):
        break
    name = symbols[pos:end]
    if not name.isascii() or not name.decode("ascii").isprintable():
        break
    start, stop = struct.unpack_from('<II', symbols, end+1)
    functions.append((start, stop, name.decode()))
    pos = end+9
def lookup(pc):
    return next((name for start, stop, name in functions if start <= pc < stop), '')
requested = sys.argv[1:]
if requested and requested[0] == '--addr':
    for arg in requested[1:]:
        print(arg, lookup(int(arg,16)))
    sys.exit(0)
import re
with subprocess.Popen(['qemu-system-mipsel','-machine','malta','-cpu','I7200','-display','none','-nodefaults','-serial','none','-monitor','none','-S','-qmp','stdio','-device',f'loader,file={image},addr=0,force-raw=on'],stdin=subprocess.PIPE,stdout=subprocess.PIPE,text=True) as q:
    def command(message):
        q.stdin.write(json.dumps(message)+'\n')
        q.stdin.flush()
        while True:
            reply=json.loads(q.stdout.readline())
            if 'return' in reply: return reply['return']
            if 'error' in reply: raise ValueError(reply['error'])
    command({'execute':'qmp_capabilities'})
    for start, stop, name in functions:
        if name not in requested: continue
        print(name,hex(start),hex(stop))
        addr = start-0x90000000+512
        result=command({'execute':'human-monitor-command','arguments':{'command-line':f'xp /{(stop-start)//2}i {addr:#x}'}})
        for line in result.splitlines():
            pc=int(line.split(':')[0],16)
            if pc>=addr+stop-start: break
            line=line.split(':',1)[1]
            match=re.search(r'0x[\da-fA-F]+$',line)
            dest=int(match[0],16)+0x90000000-512 if match else 0
            print(hex(pc+0x90000000-512),line, lookup(dest) if 0x90000000<=dest<0x94000000 else '')
    command({'execute':'quit'})
