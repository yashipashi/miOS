#!/usr/bin/env python3
"""The boot image for device.conf's `boot lk-shim`: MediaTek LK starts the shim directly, as the kernel of the phone's
own boot image, with the XNU payload appended to it. Nothing else of the stock image changes.

  lkshim_bootimg.py --stock BOOT.img --shim shim.Image --payload xnu.bin --out boot.img
                    [--partition-size 0x4000000] [--stock-sha256 HEX] [--report report.json]

BOOT.img is a copy of the phone's own boot partition (header v3 or v4: the kernel and the generic ramdisk; the DTB
and the vendor ramdisk are in vendor_boot, which is never touched). In the output:
  - the header is the stock header with only kernel_size changed and the v4 signature_size zeroed (the stock boot
    signature no longer applies; an unlocked bootloader boots it, orange state);
  - the kernel is gzip(shim + payload): the shim Image (an arm64 Linux Image header, position independent), padded
    to its image_size, the MAPPLEPL payload right after it, and the Image header's image_size raised to cover both;
  - the generic ramdisk is the stock one, byte for byte (LK still loads it; the shim does not use it).
Every field is read back from the finished image and checked before it is written, and the image must fit the
partition. This program writes only --out (and --report); it never talks to a phone.
"""
import argparse, gzip, hashlib, json, os, struct, sys

PAGE = 4096
ARM64_MAGIC = b'ARM\x64'


def align(n, a=PAGE):
    return (n + a - 1) & ~(a - 1)


def die(msg):
    sys.exit(f'lkshim_bootimg.py: {msg}')


def parse_stock(img):
    if img[:8] != b'ANDROID!':
        die('--stock is not an Android boot image (no ANDROID! magic)')
    kernel_size, ramdisk_size, os_version, header_size = struct.unpack_from('<4I', img, 8)
    version, = struct.unpack_from('<I', img, 40)
    if version not in (3, 4):
        die(f'--stock has boot header version {version}; lk-shim needs 3 or 4 (vendor_boot holds the DTB)')
    want = 1584 if version == 4 else 1580
    if header_size != want:
        die(f'--stock header_size {header_size}, expected {want} for v{version}')
    r_off = PAGE + align(kernel_size)
    if r_off + ramdisk_size > len(img):
        die('--stock is truncated (its ramdisk ends past the file)')
    return dict(version=version, header_size=header_size, kernel_size=kernel_size, ramdisk_size=ramdisk_size,
                os_version=os_version, ramdisk=img[r_off:r_off + ramdisk_size], kernel=img[PAGE:PAGE + kernel_size])


def payload_extent(payload):
    """Bytes the MAPPLEPL payload occupies, from its own header (the shim computes the same)."""
    if payload[:8] != b'MAPPLEPL':
        die('--payload has no MAPPLEPL magic (tools/mkpayload.py makes it)')
    version, nsegs = struct.unpack_from('<II', payload, 8)
    if version != 1 or not 1 <= nsegs <= 16:
        die(f'--payload header: version {version}, {nsegs} segments')
    adt_off, adt_size = struct.unpack_from('<QQ', payload, 0x20)
    end = adt_off + adt_size
    for i in range(nsegs):
        _, _, off, size = struct.unpack_from('<4Q', payload, 0x2a8 + 32 * i)
        end = max(end, off + size)
    if end > len(payload):
        die(f'--payload claims {end} bytes but the file has {len(payload)}')
    return end


def build_kernel(shim, payload):
    if shim[56:60] != ARM64_MAGIC:
        die('--shim is not an arm64 Image (no ARM\\x64 magic at 56)')
    image_size, = struct.unpack_from('<Q', shim, 16)
    if image_size < len(shim) or image_size % PAGE:
        die(f'--shim image_size {image_size:#x}: smaller than the file or not page aligned')
    blob = bytearray(shim) + bytes(image_size - len(shim))     # bss and stacks as zero bytes; payload at image_size
    blob += payload
    blob += bytes(align(len(blob)) - len(blob))
    struct.pack_into('<Q', blob, 16, len(blob))                  # LK and the boot protocol: the whole thing is ours
    return bytes(blob), image_size


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--stock', required=True)
    ap.add_argument('--shim', required=True)
    ap.add_argument('--payload', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--partition-size', type=lambda s: int(s, 0), default=0x4000000)
    ap.add_argument('--stock-sha256', help='refuse a --stock whose SHA-256 differs (device.conf bootimg_stock_sha256)')
    ap.add_argument('--max-kernel', type=lambda s: int(s, 0), default=0x6000000,
                    help='largest uncompressed shim + payload (default 96 MiB: clear of LK\'s DTB at 0x47c80000)')
    ap.add_argument('--report')
    a = ap.parse_args()

    stock = open(a.stock, 'rb').read()
    stock_sum = hashlib.sha256(stock).hexdigest()
    if a.stock_sha256 and stock_sum != a.stock_sha256.lower():
        die(f'--stock SHA-256 {stock_sum} is not the expected {a.stock_sha256} (pass the phone\'s own stock boot)')
    s = parse_stock(stock)
    shim = open(a.shim, 'rb').read()
    payload = open(a.payload, 'rb').read()
    payload = payload[:payload_extent(payload)]
    raw, payload_off = build_kernel(shim, payload)
    if len(raw) > a.max_kernel:
        die(f'shim + payload is {len(raw):#x} bytes, over --max-kernel {a.max_kernel:#x}')
    kernel = gzip.compress(raw, compresslevel=9, mtime=0)

    header = bytearray(stock[:PAGE])
    struct.pack_into('<I', header, 8, len(kernel))
    if s['version'] == 4:
        struct.pack_into('<I', header, 1580, 0)
    out = bytes(header) + kernel + bytes(align(len(kernel)) - len(kernel))
    out += s['ramdisk'] + bytes(align(len(s['ramdisk'])) - len(s['ramdisk']))
    if len(out) > a.partition_size:
        die(f'boot image {len(out):#x} bytes does not fit the {a.partition_size:#x}-byte partition')

    # Read everything back from the finished bytes, not from the variables above.
    k_size, r_size = struct.unpack_from('<II', out, 8)
    r_off = PAGE + align(k_size)
    back = gzip.decompress(out[PAGE:PAGE + k_size])
    expect_header = bytearray(stock[:PAGE])
    struct.pack_into('<I', expect_header, 8, k_size)
    if s['version'] == 4:
        struct.pack_into('<I', expect_header, 1580, 0)
    checks = {
        'header_only_kernel_size_and_signature_changed': out[:PAGE] == bytes(expect_header),
        'ramdisk_is_stock': r_size == s['ramdisk_size'] and out[r_off:r_off + r_size] == s['ramdisk'],
        'kernel_round_trip': back == raw,
        'shim_unchanged_but_image_size': back[:16] == shim[:16] and back[24:len(shim)] == shim[24:],
        'payload_at_image_size': back[payload_off:payload_off + len(payload)] == payload,
        'image_size_covers_payload': struct.unpack_from('<Q', back, 16)[0] >= payload_off + len(payload),
        'fits_partition': len(out) <= a.partition_size,
    }
    bad = [k for k, v in checks.items() if not v]
    if bad:
        die('read-back failed: ' + ', '.join(bad))
    tmp = a.out + '.part'
    with open(tmp, 'wb') as f:
        f.write(out)
    os.replace(tmp, a.out)
    report = {
        'boot_image': os.path.basename(a.out), 'boot_image_sha256': hashlib.sha256(out).hexdigest(),
        'boot_image_bytes': len(out), 'partition_size': a.partition_size,
        'stock_sha256': stock_sum, 'header_version': s['version'],
        'shim_sha256': hashlib.sha256(shim).hexdigest(), 'payload_sha256': hashlib.sha256(payload).hexdigest(),
        'payload_offset_in_kernel': payload_off, 'kernel_uncompressed_bytes': len(raw),
        'kernel_gzip_bytes': len(kernel), 'stock_ramdisk_sha256': hashlib.sha256(s['ramdisk']).hexdigest(),
        'checks': checks, 'avb_signed': False, 'needs_unlocked_bootloader': True,
    }
    if a.report:
        open(a.report, 'w').write(json.dumps(report, indent=2) + '\n')
    print(json.dumps({k: report[k] for k in ('boot_image_sha256', 'boot_image_bytes', 'kernel_uncompressed_bytes')}))


if __name__ == '__main__':
    main()
