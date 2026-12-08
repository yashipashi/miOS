#!/usr/bin/env python3
"""Extract the seven matched MT6855 graphics libraries from a Motorola factory image."""

import argparse
import hashlib
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


# Measured on the physical Moto. The G54 vendor membership and the seven file
# digests below were independently verified through Android Verified Boot.
OEM_KEY = 'c2224571c9cd5c89200a7311b1e37aa9cf751e2e19753e8d3702bca00be1d42c'
VENDOR_ROOT = '4c66d311be874c9c5711d72e9b3d91f22da5b0132c345c9a0db9b2bc2970d081'
LIBRARIES = {
    'lib64/hw/mt6855/gralloc.rogue.so': '5c23d69b480f69c5cdadb90a5ede2d8294a64d0bdfc0656f29a83b5918eb5494',
    'lib64/hw/mt6855/vulkan.mtk.so': 'abc0699e6bc868ed68b6b03120311c7d56428f77cf7522ed9a3e78d60df6fd16',
    'lib64/mt6855/libIMGegl.so': 'cdbca32e7a1643cd57927646fa302cb928760d48ed9a5425259ec31286ef5bea',
    'lib64/mt6855/libmpvr.so': '9a7e9ac253a576402aadfd12bfa150886e6a94838e860956edc2755bfd141566',
    'lib64/mt6855/libsrv_um.so': '059f492165fcc5445902e0d3cb65a7564363364c7515b2e2dfa2438a1a27e937',
    'lib64/mt6855/libufwriter.so': '47835d351211000d9d7235f4219a7e14fe93ee24f0832008ab7ebb9c90a573c8',
    'lib64/mt6855/libusc.so': 'da2407b359be2e3918c3b7ee3988f8d2d113d44b5d448150b4153eacdb492de7',
}


def signed_metadata(avb, path):
    image = avb.ImageHandler(str(path), read_only=True)
    parser = avb.Avb()
    _, header, descriptors, _ = parser._parse_image(image)
    blob = parser._load_vbmeta_blob(image)
    if header.flags or not header.algorithm_type or not header.signature_size:
        raise ValueError(f'{path} requires signed metadata with verified boot enabled')
    start = 256 + header.authentication_data_block_size + header.public_key_offset
    key = blob[start:start + header.public_key_size]
    if hashlib.sha256(key).hexdigest() != OEM_KEY:
        raise ValueError(f'{path} has a different AVB public key from the measured Moto')
    if not avb.verify_vbmeta_signature(header, blob):
        raise ValueError(f'{path} has an invalid AVB signature')
    return image, descriptors


def main():
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument('--avbtool', type=Path, required=True, help='official AOSP avbtool.py')
    args.add_argument('--devonn-vbmeta', type=Path, required=True, help='signed metadata from the handset')
    args.add_argument('--donor-vbmeta', type=Path, required=True, help='factory cancunf V1TDS35H.83-20-5-6 vbmeta.img')
    args.add_argument('--vendor', type=Path, required=True, help='complete raw vendor partition from the same package')
    args.add_argument('output', type=Path, help='new private directory for the Android vendor subtree')
    config = args.parse_args()
    spec = importlib.util.spec_from_file_location('avbtool', config.avbtool)
    if spec is None or spec.loader is None:
        raise ValueError('Pass the official avbtool.py source file')
    avb = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(avb)
    signed_metadata(avb, config.devonn_vbmeta)
    image, descriptors = signed_metadata(avb, config.donor_vbmeta)
    matches = [d for d in descriptors if isinstance(d, avb.AvbHashtreeDescriptor) and d.partition_name == 'vendor']
    if len(matches) != 1 or matches[0].flags or matches[0].root_digest.hex() != VENDOR_ROOT:
        raise ValueError('The signed vendor tree differs from the verified MT6855 release')
    vendor = config.vendor.resolve(strict=True)
    prior_mask = os.umask(0o077)
    try:
        with tempfile.TemporaryDirectory(dir=config.output.parent, prefix='.mapple-oem-') as name:
            work = Path(name)
            (work / 'vendor.img').symlink_to(vendor)
            if not matches[0].verify(str(work), '.img', {}, image, False):
                raise ValueError('The supplied vendor image failed its signed hash-tree check')
            vroot = work / 'prepared' / 'vendor'
            for relative, expected in LIBRARIES.items():
                data = subprocess.check_output(['dump.erofs', '--cat', '--path=/' + relative, str(vendor)])
                if hashlib.sha256(data).hexdigest() != expected:
                    raise ValueError(f'Digest mismatch for vendor/{relative}')
                target = vroot / relative
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(data)
                (target.parent.parent / target.name).symlink_to(Path('mt6855') / target.name)
            # mkdir is exclusive. A pre-existing build or unrelated directory is never overwritten.
            config.output.mkdir(mode=0o700)
            try:
                shutil.move(str(vroot), config.output / 'vendor')
            except BaseException:
                config.output.rmdir()
                raise
    finally:
        os.umask(prior_mask)
    print(f'Verified and prepared {len(LIBRARIES)} OEM libraries in {config.output}')


if __name__ == '__main__':
    main()
