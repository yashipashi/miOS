"""Run the temporary reference boot and verify/restore the iOS image afterwards."""
from pathlib import Path
import os,subprocess,time,select,tty
here=Path(__file__).resolve().parent
root=here.parents[2]
safe=root/'evidence/codex-modem/ipv6attach'
script=root/'device/motorola/devonn/tools/devonn-fastboot.sh'
env=dict(os.environ,EVIDENCE=str(here))
def run(*args,**kw):return subprocess.run(list(map(str,args)),env=env,check=True,**kw)
def bootloader(timeout):
    until=time.monotonic()+timeout
    while time.monotonic()<until:
        devices=subprocess.check_output(['fastboot','devices'],text=True).splitlines()
        if len(devices)==1 and devices[0].split()[-1]=='fastboot':
            try:
                info=subprocess.run(['fastboot','getvar','product'],capture_output=True,timeout=2)
                if info.returncode==0 and b'product: devonn' in info.stderr+info.stdout:return True
            except subprocess.TimeoutExpired:pass
        time.sleep(1)
    return False
assert bootloader(100),'waiting for bootloader before reference boot'
run(script,'preflight')
baseline=set(Path('/dev').glob('cu.usbmodem*'))
run('fastboot','flash','boot_b',here/'reference-boot.img')
run('fastboot','reboot')
time.sleep(4)
assert bootloader(60),'waiting for Motorola START screen'
run('fastboot','continue')
start=time.monotonic()
data=b''
seen=set()
try:
    while time.monotonic()-start<200:
        if time.monotonic()-start>55 and bootloader(0.15):
            print('factory kernel returned to bootloader',flush=True);break
        usb=subprocess.check_output(['ioreg','-p','IOUSB','-w','0'],text=True)
        modes=[m for m in ('Factory kernel reference','MT65xx Preloader','Android@','Mapple link') if m in usb]
        for m in modes:
            if m not in seen:print('USB mode',m,flush=True);seen.add(m)
        ports=set(Path('/dev').glob('cu.usbmodem*'))-baseline
        if len(ports)==1 and ('Factory kernel reference' in usb or 'Linux' in usb):
            fd=os.open(ports.pop(),os.O_RDONLY|os.O_NONBLOCK|os.O_NOCTTY)
            try:
                tty.setraw(fd)
                until=time.monotonic()+15
                while time.monotonic()<until and len(data)<131072:
                    if select.select([fd],[],[],0.5)[0]:
                        part=os.read(fd,4096)
                        if not part:break
                        data+=part
                        if b'END FACTORY REFERENCE' in data:break
            finally:os.close(fd)
            if b'END FACTORY REFERENCE' in data:
                (here/'factory-report.txt').write_bytes(data)
                print('captured factory report',flush=True);break
        time.sleep(0.5)
finally:
    print('waiting to restore iOS',flush=True)
    assert bootloader(145),'handset has not returned to fastboot'
    recovery=here/'restore';recovery.mkdir(exist_ok=True);env['EVIDENCE']=str(recovery)
    run(script,'boot',safe/'boot.img',safe/'boot.json')
    time.sleep(4)
    assert bootloader(60),'waiting for restored START screen'
    run('fastboot','continue')
    print('restored iOS image',flush=True)
