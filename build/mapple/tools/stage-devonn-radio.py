"""Install the donor IPSW's radio bundle in the iOS preboot filesystem."""
import io
from pathlib import Path
import plistlib
import shutil
import sys
import zipfile

from mkadt import BOOT_MANIFEST_HASH


def stage(ipsw_path, root):
    with zipfile.ZipFile(ipsw_path) as ipsw:
        manifest = plistlib.loads(ipsw.read('BuildManifest.plist'))
        names = {
            identity['Manifest']['BasebandFirmware']['Info']['Path']
            for identity in manifest['BuildIdentities']
            if identity['Info']['DeviceClass'] == 'd22ap'
        }
        if len(names) != 1:
            raise ValueError('Expected one D22AP radio package in the donor IPSW')
        name = names.pop()
        if not name.startswith('Firmware/Mav17-') or not name.endswith('.Release.bbfw'):
            raise ValueError(f'Unexpected D22AP radio package {name}')
        bundle = ipsw.read(name)
    dest = (root / 'private/preboot' / BOOT_MANIFEST_HASH.hex().upper() /
            'usr/local/standalone/firmware/Baseband/Mav17')
    dest.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(io.BytesIO(bundle)) as radio:
        for item in radio.infolist():
            member = Path(item.filename)
            if len(member.parts) != 1 or member.suffix not in ('.mbn', '.plist'):
                raise ValueError(f'Unexpected radio package member {item.filename}')
            with radio.open(item) as src, (dest / member).open('wb') as output:
                shutil.copyfileobj(src, output)
    (dest / Path(name).name).write_bytes(bundle)


if __name__ == '__main__':
    stage(Path(sys.argv[1]), Path(sys.argv[2]))
