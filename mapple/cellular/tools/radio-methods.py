"""Find fixed IOKit selectors passed by the installed iOS radio libraries."""
from pathlib import Path
import bisect,mmap,struct,sys
p = Path(sys.argv[1]) if len(sys.argv) > 1 else Path('evidence/codex-modem/host-ios/mount/System/Library/Caches/com.apple.dyld')
prefix='dyld_shared_cache_arm64'
def mapped(f):
    with f.open('rb') as src: return mmap.mmap(src.fileno(),0,access=mmap.ACCESS_READ)
files=[mapped(f) for f in sorted(p.glob(prefix+'*')) if f.suffix!='.symbols']
main=files[0]
regions=[]
for f in files:
    table,n=struct.unpack_from('<II',f,16)
    for i in range(n):
        addr,length,off=struct.unpack_from('<QQQ',f,table+i*32)
        regions.append((addr,addr+length,f,off))
def memory(addr,n):
    for lo,hi,f,off in regions:
        if lo<=addr and addr+n<=hi:return f[off+addr-lo:off+addr-lo+n]
    return b''
table,n=struct.unpack_from('<II',main,0x1c0)
images=[]
for i in range(n):
    base=struct.unpack_from('<Q',main,table+32*i)[0]
    path,=struct.unpack_from('<I',main,table+32*i+24)
    images.append((base,Path(main[path:main.find(b'\0',path)].decode()).name))
sym=mapped(p/(prefix+'.symbols'))
lo,ls=struct.unpack_from('<QQ',sym,0x48)
no,nc,so,ss,eo,ec=struct.unpack_from('<6I',sym,lo)
symbols={}
for i in range(ec):
    off,start,count=struct.unpack_from('<QII',sym,lo+eo+i*16)
    symbols[0x180000000+off]=(start,count)
for base,name in images:
    if name not in {'libTelephonyBasebandDynamic.dylib','libTelephonyIOKitDynamic.dylib','libTelephonyUtilDynamic.dylib','libBasebandManager.dylib'}: continue
    idx,count=symbols.get(base,(0,0))
    names=[]
    for k in range(idx,idx+count):
        ix,typ,sec,desc,a=struct.unpack_from('<IBBHQ',sym,lo+no+k*16)
        if not a or typ&0xe0: continue
        s=lo+so+ix;names.append((a,sym[s:sym.find(b'\0',s)].decode(errors='replace')))
    names.sort();cmds=memory(base,32+struct.unpack_from('<I',memory(base,32),20)[0]);pos=32
    while pos<len(cmds):
        cmd,sz=struct.unpack_from('<II',cmds,pos)
        if cmd==25:
            nsects,=struct.unpack_from('<I',cmds,pos+64)
            for i in range(nsects):
                sec=pos+72+i*80
                if cmds[sec:sec+16].rstrip(b'\0')!=b'__text':continue
                a,nbytes=struct.unpack_from('<QQ',cmds,sec+32); code=memory(a,nbytes)
                for i in range(0,len(code)-3,4):
                    w=struct.unpack_from('<I',code,i)[0]
                    if w not in (0x52800401,0xd2800401): continue
                    k=bisect.bisect_right(names,(a+i,chr(0x10ffff)))-1
                    if k<0:continue
                    start,s=names[k]
                    print(name,hex(a+i),hex(a+i-start),s[:170])
        pos+=sz
