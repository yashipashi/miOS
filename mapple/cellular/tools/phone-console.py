"""Diagnostic console with the project's verified USB file transfers."""
import os
import runpy
import sys
import threading
import struct
import zlib
import time

tools = runpy.run_path("build/mapple/tools/mapple-link.py")
link = tools["Link"](sys.argv[1], show_log=False, reconnect=False, stamps=True)
link.connect()
threading.Thread(target=link.pump, daemon=True).start()
FB, W, H, STRIDE = 0xfeac6000, 1080, 2400, 4320
out = sys.stdout
def png(path, w, h, rows):
    raw = b''.join(b'\0' + r for r in rows)
    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
                chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))

def shot(path, step):
    rows = []
    t0 = time.time()
    for y in range(0, H, step):
        data = bytearray()
        at = FB + y * STRIDE
        for off in range(0, STRIDE, 256):
            reply = link.command('peek 0x%x %d' % (at + off, 64))
            vals = [w for line in reply.splitlines() if ':' in line for w in line.split(':', 1)[1].split()]
            for v in vals[:64]:
                data += int(v, 16).to_bytes(4, 'little')
        px = bytearray()
        for x in range(0, W, step):
            b, g, r = data[x * 4], data[x * 4 + 1], data[x * 4 + 2]      # BGRA
            px += bytes((r, g, b))
        rows.append(bytes(px))
    png(path, len(rows[0]) // 3, len(rows), rows)
    out.write('shot %s %dx%d in %.0f s\n' % (path, len(rows[0]) // 3, len(rows), time.time() - t0))

for entry in sys.stdin:
    line = entry.strip()
    if not line:
        continue
    try:
        if line.startswith("shot "):
            _, dst, step = line.split()
            shot(dst,int(step))
        elif line.startswith("get "):
            _, src, dst = line.split()
            tools["pull"](link, src, dst)
        elif line.startswith("put "):
            _, src, dst, mode = line.split()
            tools["push"](link, src, dst, int(mode, 8))
        else:
            print(link.command(line, timeout=30), flush=True)
    except (ValueError, OSError, SystemExit) as err:
        print("USB operation failed", err, flush=True)
os._exit(0)
