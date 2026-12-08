"""List string references and called functions in the supplied factory ELF function."""
import pathlib, re, struct, subprocess, sys
path, start, end = sys.argv[1:]
objdump = "/Applications/Xcode-15.4.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/llvm-objdump"
data = pathlib.Path(path).read_bytes()
offset, = struct.unpack_from("<Q",data,32)
size, count = struct.unpack_from("<HH",data,54)
regions=[]
for i in range(count):
    typ, flags, fileoff, addr, _, n, _, _ = struct.unpack_from("<IIQQQQQQ",data,offset+i*size)
    if typ == 1: regions.append((addr,addr+n,fileoff))
pages={}
for line in subprocess.check_output([objdump,"-d","--demangle","--start-address="+start,"--stop-address="+end,path],text=True).splitlines():
    ref=re.search(r'adrp\s+(x\d+), (0x[0-9a-f]+)',line)
    if ref: pages[ref[1]]=int(ref[2],16)
    ref=re.search(r'add\s+(x\d+), (x\d+), #(0x[0-9a-f]+|\d+)',line)
    if ref and ref[2] in pages:
        address=pages[ref[2]]+int(ref[3],0)
        for low,high,base in regions:
            if low<=address<high:
                p=base+address-low
                label=data[p:p+250].split(b'\x00',1)[0]
                if label and all(32<=k<127 for k in label):
                    print(line.split(':')[0],label.decode())
    ref=re.search(r'\bbl\s+.*?<(.*?)@plt>',line)
    if ref: print(' call',ref[1])
