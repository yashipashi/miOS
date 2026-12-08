"""Build a RAM-only report with the unmodified factory Linux kernel and vendor boot."""
import hashlib,struct,subprocess,sys
from pathlib import Path
here=Path(__file__).resolve().parent
root=here.parents[2]
vendor=Path(sys.argv[1])
stock=(root/'stock/boot.img').read_bytes()
assert stock[:8]==b'ANDROID!' and struct.unpack_from('<I',stock,40)[0]==4
kernel_size,oldrd=struct.unpack_from('<II',stock,8)
rdstart=4096+((kernel_size+4095)//4096*4096)
# This is a developer boot image for the unlocked handset. The factory GKI
# certificate describes a different ramdisk and belongs only to the stock image.
vnames=set((here/'vendor-files.txt').read_text().splitlines())
load1=(here/'vendor-modules.load').read_text().splitlines()
deps={}
for path in [here/'vendor-modules.dep',vendor/'modules.dep']:
    for line in path.read_text().splitlines():
        lhs,_,rhs=line.partition(':')
        deps[Path(lhs).name]=[Path(r).name for r in rhs.split()]
entries={}
def add(name,mode,data=b''):entries[name]=(mode,data)
for dir in ('factory','factory/extra'):add(dir,0o40755)
add('init',0o100755,(here/'init').read_bytes())
add('factory/busybox',0o100755,(here/'busybox').read_bytes())
add('factory/reference.sh',0o100755,(here/'reference.sh').read_bytes())
loaded=set(); order=[]
def load(name):
    name=Path(name).name
    if name in loaded:return
    loaded.add(name)
    for dep in deps.get(name,[]):load(dep)
    if 'lib/modules/'+name in vnames:dst='/lib/modules/'+name
    else:
        dst='/factory/extra/'+name
        add(dst[1:],0o100644,(vendor/name).read_bytes())
    order.append(dst)
# Load the factory's first-stage drivers, then the stock radio and sound-card stacks.
for name in load1:
    if any(tag in name for tag in ('pinctrl-mt6855','clk-mt6855','clk-common','scpsys','dvfsrc','spmi','regulator','mt6375','mt6363','phy-mtk','musb','usb','extcon','tcpc','typec','i2c','clkbuf','pmif','pmic','regmap')):
        load(name)
usb_count=len(order)
for name in ['ccci_md_all.ko','ccci_ccif.ko','ccci_dpmaif.ko','ccci_fsm_scp.ko','ccci_md_clk.ko',
             'snd-soc-mt6855-afe.ko','snd-soc-mt6369.ko','aw883xx_k510_dlkm.ko','mt6855-mt6369.ko']:load(name)
add('factory/usb-load',0o100444,('\n'.join(order[:usb_count])+'\n').encode())
add('factory/radio-load',0o100444,('\n'.join(order[usb_count:])+'\n').encode())
add('TRAILER!!!',0)
archive=bytearray()
for ino,(name,(mode,data)) in enumerate(entries.items(),1):
    name=name.encode()+b'\0'
    f=[ino,mode,0,0,1,0,len(data),0,0,0,0,len(name),0]
    archive+=b'070701'+b''.join(f'{v:08x}'.encode() for v in f)+name
    archive+=bytes(-len(archive)%4)+data
    archive+=bytes(-len(archive)%4)
rd=subprocess.run(['lz4','-l','-c'],input=archive,stdout=subprocess.PIPE,check=True).stdout
header=bytearray(stock[:4096]);struct.pack_into('<I',header,12,len(rd));struct.pack_into('<I',header,1580,0)
out=bytes(header)+stock[4096:rdstart]+rd+bytes(-len(rd)%4096)
assert out[4096:4096+kernel_size]==stock[4096:4096+kernel_size]
assert len(out)<=64<<20
assert subprocess.run(['lz4','-dc'],input=rd,stdout=subprocess.PIPE,check=True).stdout==archive
(here/'reference-boot.img').write_bytes(out)
print(f'{len(loaded)} modules in load plan, {len(out)} bytes, factory kernel SHA-256 {hashlib.sha256(stock[4096:4096+kernel_size]).hexdigest()}')
