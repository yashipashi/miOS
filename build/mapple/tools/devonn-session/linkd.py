"""Keep the Mapple link open: the phone's log to LOG, phone commands from the FIFO (replies to OUT), and
"shot FILE [STEP]": a screenshot of LK's framebuffer (devonn adt.py FB) read with peek, every STEP-th row and column.
usage: linkd.py LOG FIFO OUT"""
import importlib.util, sys, threading, time, struct, zlib, os

spec = importlib.util.spec_from_file_location('ml', os.path.expanduser('~/open-mapple/build/mapple/tools/mapple-link.py'))
ml = importlib.util.module_from_spec(spec)
sys.argv, args = [sys.argv[0]], sys.argv[1:]
spec.loader.exec_module(ml)
LOG, FIFO, OUT = args
FB, W, H, STRIDE = 0xfeac6000, 1080, 2400, 1080 * 4

link = ml.Link(LOG, show_log=False, reconnect=True, stamps=True)
link.connect()
threading.Thread(target=link.pump, daemon=True).start()
out = open(OUT, 'a', buffering=1)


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


while True:
    with open(FIFO) as f:
        for line in f:
            line = line.strip()
            if not line:
                continue
            try:
                if line.startswith('pushfile '):
                    _, local, remote = line.split()[:3]
                    ml.push(link, local, remote, 0o755)
                    out.write('pushed %s -> %s\n' % (local, remote))
                elif line.startswith('pullfile '):
                    _, remote, local = line.split()[:3]
                    ml.pull(link, remote, local)
                    out.write('pulled %s -> %s\n' % (remote, local))
                elif line.startswith('shot '):
                    p = line.split()
                    shot(p[1], int(p[2]) if len(p) > 2 else 8)
                else:
                    out.write('\n> %s\n%s' % (line, link.command(line, timeout=30)))
            except Exception as e:
                out.write('error: %r\n' % (e,))
