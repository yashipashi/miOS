#!/usr/bin/env python3
"""Bring the working tree's sources into the miOS monorepo (out/mios), renamed as the miOS rename did.

Usage: build/mios/tools/sync-to-mios.py [--dry-run] [MIOS_DIR]

Every text file under build/mios, device, kernel, mios and vendor/mios (minus build output, session logs and
binaries) is transformed (Open Mapple -> miOS, mapple -> mios, mp_* boot-args -> mi_*, keeping copyright lines,
upstream URLs, Apple's VMAPPLE names, XNU's own mp_* identifiers and the binary magics) and written to its renamed
path in the monorepo when it differs. Nothing is deleted there. Prints the paths it wrote.
"""
import os
import re
import sys

TOP = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..', '..'))
ROOTS = ('build/mios', 'device', 'kernel', 'mios', 'vendor/mios')
SKIP_DIR = re.compile(r'(^|/)(\.git|__pycache__|out|out-sanitized|out-nosan|run|target|build-ios|[^/]*\.dSYM)(/|$)|'
                      r'android-compat/build(/|$)|research/ipsw-x(/|$)')
SKIP_FILE = re.compile(r'\.(o|d|a|dylib|so|bak)$')
APPLE_MP = {'mp_cpus_call_init', 'mp_cpus_call_wait', 'mp_cpus_call1', 'mp_kdp_enter', 'mp_kdp_exit', 'mp_kdp_wait',
            'mp_rendezvous', 'mp_rv_action', 'mp_safe_spin_lock'}
KEEP_URL = re.compile(r'(github\.com/mios/[A-Za-z0-9_./-]*|mios\.pages\.dev[A-Za-z0-9_./-]*|'
                      r'reddit\.com/[A-Za-z0-9_./-]*)')
MAGIC = re.compile(r'(?<![A-Za-z0-9_])MIOS(BR|PL|PC|CL|KB)(?![A-Za-z0-9_])')


def boot_arg_tokens():
    toks = set()
    for root in ROOTS:
        for dp, dn, fn in os.walk(os.path.join(TOP, root)):
            if SKIP_DIR.search(os.path.relpath(dp, TOP)):
                dn[:] = []
                continue
            for f in fn:
                p = os.path.join(dp, f)
                try:
                    s = open(p, encoding='utf-8', errors='ignore').read()
                except OSError:
                    continue
                toks.update(re.findall(r'"(mp_[a-z0-9_]+)', s))
                toks.update(re.findall(r'\b(mp_[a-z0-9_]+)=', s))
    return sorted(toks - APPLE_MP, key=len, reverse=True)


def make_renamer(tokens):
    token_re = re.compile(r'(?<![A-Za-z0-9_])(' + '|'.join(map(re.escape, tokens)) + r')(?![A-Za-z0-9_])')

    def text(s):
        # privacy: no home or session-scratch paths in the public repo
        s = re.sub(r'/private/tmp/claude-[0-9]+/[^/\s]+/[0-9a-f-]+/scratchpad', '${SCRATCH:-/tmp/mios-scratch}', s)
        s = s.replace(os.path.expanduser('~') + '/', '$HOME/')    # only this machine's home, not upstream authors'
        kept = []
        s = KEEP_URL.sub(lambda m: kept.append(m.group(0)) or '\x00%d\x00' % (len(kept) - 1), s)
        s = s.replace('miOS', 'miOS').replace('mios', 'mios').replace('mios', 'mios')
        s = s.replace('MiOS', 'MiOS')
        s = token_re.sub(lambda m: 'mi_' + m.group(1)[3:], s)
        s = re.sub(r'(?<![vV])MiOS', 'MiOS', s)
        s = re.sub(r'(?<![vV])mios', 'mios', s)
        s = re.sub(r'(?<![vV])MIOS', 'MIOS', s)
        s = MAGIC.sub(lambda m: 'MIOS' + m.group(1), s).replace('mapple-saved', 'mapple-saved')
        s = re.sub(r'MIOS000000000000(?!0)', 'MIOS000000000000', s)
        return re.sub('\x00(\\d+)\x00', lambda m: kept[int(m.group(1))], s)

    def line(l):
        if re.search(r'[Cc]opyright', l) and 'miOS' in l:
            return l
        return text(l)

    return text, line


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    dry = '--dry-run' in sys.argv
    mios = os.path.abspath(args[0]) if args else os.path.join(TOP, 'out', 'mios')
    text, line = make_renamer(boot_arg_tokens())
    wrote = 0
    for root in ROOTS:
        for dp, dn, fn in os.walk(os.path.join(TOP, root)):
            rel_dir = os.path.relpath(dp, TOP)
            if SKIP_DIR.search(rel_dir):
                dn[:] = []
                continue
            for f in fn:
                src = os.path.join(dp, f)
                rel = os.path.relpath(src, TOP)
                if SKIP_FILE.search(f) or os.path.islink(src):
                    continue
                data = open(src, 'rb').read()
                if b'\0' in data[:8192]:
                    continue        # binaries (built tools) stay out
                try:
                    s = data.decode('utf-8')
                    enc = 'utf-8'
                except UnicodeDecodeError:
                    s = data.decode('latin-1')
                    enc = 'latin-1'
                out = ''.join(line(l) for l in s.splitlines(keepends=True)).encode(enc)
                dst = os.path.join(mios, text(rel))
                if os.path.exists(dst) and open(dst, 'rb').read() == out:
                    continue
                print(text(rel))
                wrote += 1
                if not dry:
                    os.makedirs(os.path.dirname(dst), exist_ok=True)
                    open(dst, 'wb').write(out)
                    os.chmod(dst, os.stat(src).st_mode & 0o777)
    print('%d file(s) %s' % (wrote, 'would change' if dry else 'written'), file=sys.stderr)


if __name__ == '__main__':
    main()
