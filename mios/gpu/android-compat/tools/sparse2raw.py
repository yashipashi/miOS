#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Android sparse image chunks (super.img_sparsechunk.N, each a sparse image of one span) -> one raw image.
# usage: sparse2raw.py out.raw chunk0 chunk1 ...   (chunks in order; each continues where the previous ended)
import struct, sys

RAW, FILL, DONT_CARE, CRC = 0xCAC1, 0xCAC2, 0xCAC3, 0xCAC4

def main():
    out = open(sys.argv[1], 'wb')
    size = 0
    for path in sys.argv[2:]:
        f = open(path, 'rb')
        magic, major, minor, hdr_sz, chunk_hdr_sz, blk_sz, total_blks, total_chunks, _ = \
            struct.unpack('<IHHHHIIII', f.read(28))
        assert magic == 0xED26FF3A, path
        size = max(size, total_blks * blk_sz)
        f.seek(hdr_sz)
        pos = 0
        for _ in range(total_chunks):
            ctype, _, blocks, total = struct.unpack('<HHII', f.read(12))
            f.seek(chunk_hdr_sz - 12, 1)
            n = blocks * blk_sz
            if ctype == RAW:
                out.seek(pos)
                left = n
                while left:
                    b = f.read(min(left, 1 << 22))
                    out.write(b)
                    left -= len(b)
            elif ctype == FILL:
                pattern = f.read(4)
                out.seek(pos)
                out.write(pattern * (n // 4))   # write the fill (zeros included: DONT_CARE is left as a hole)
            elif ctype == DONT_CARE:
                pass
            elif ctype == CRC:
                f.read(4)
            pos += n if ctype != CRC else 0
        # the next chunk file addresses the whole image from block 0 again
    out.truncate(size)
    out.close()

main()
