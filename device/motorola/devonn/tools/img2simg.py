#!/usr/bin/env python3
# Raw image -> Android sparse image (RAW + FILL-0 chunks, 4 KiB blocks). Zero blocks and holes become FILL 0, not
# DONT_CARE: a DONT_CARE leaves whatever the partition held before (24 Nov 2026: old data in dyld's __bss).
import os, struct, sys
BS = 4096
src, dst = sys.argv[1], sys.argv[2]
fd = os.open(src, os.O_RDONLY)
size = os.fstat(fd).st_size
assert size % BS == 0
nblocks = size // BS
ZERO = bytes(BS)
chunks = []          # (kind, start_block, nblocks)
def add(kind, start, n):
    if chunks and chunks[-1][0] == kind and chunks[-1][1] + chunks[-1][2] == start:
        k, s, m = chunks[-1]; chunks[-1] = (k, s, m + n)
    else:
        chunks.append((kind, start, n))
# data ranges via SEEK_DATA/SEEK_HOLE
pos = 0
while pos < size:
    try:
        d = os.lseek(fd, pos, os.SEEK_DATA)
    except OSError:
        break
    h = os.lseek(fd, d, os.SEEK_HOLE)
    d0 = d // BS * BS; h1 = min(size, (h + BS - 1) // BS * BS)
    if d0 > pos: add('skip', pos // BS, (d0 - pos) // BS)
    os.lseek(fd, d0, os.SEEK_SET)
    b = d0
    while b < h1:
        n = min(h1 - b, 64 << 20)
        buf = os.read(fd, n)
        for i in range(0, len(buf), BS):
            blk = buf[i:i + BS]
            add('skip' if blk == ZERO else 'raw', (b + i) // BS, 1)
        b += n
    pos = h1
if pos < size: add('skip', pos // BS, (size - pos) // BS)
# split raw chunks to <= 64 MiB
out = []
for k, s, n in chunks:
    while n:
        m = min(n, 16384) if k == 'raw' else n
        out.append((k, s, m)); s += m; n -= m
with open(dst, 'wb') as o:
    o.write(struct.pack('<IHHHHIIII', 0xed26ff3a, 1, 0, 28, 12, BS, nblocks, len(out), 0))
    for k, s, n in out:
        if k == 'raw':
            o.write(struct.pack('<HHII', 0xCAC1, 0, n, 12 + n * BS))
            os.lseek(fd, s * BS, os.SEEK_SET)
            left = n * BS
            while left:
                buf = os.read(fd, min(left, 64 << 20)); o.write(buf); left -= len(buf)
        else:
            o.write(struct.pack('<HHII', 0xCAC2, 0, n, 16) + struct.pack('<I', 0))   # FILL 0: never leave old data
raw = sum(n for k, s, n in out if k == 'raw')
print(f"{len(out)} chunks, {raw * BS >> 20} MiB data of {size >> 20} MiB")
