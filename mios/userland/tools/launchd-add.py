#!/usr/bin/env python3
"""Add the miosd LaunchDaemon (tools/miosd) to iOS's launchd job cache.

  launchd-add.py IN.plist OUT.plist [PROGRAM [LABEL]]

IN is /System/Library/xpc/launchd.plist (binary; read by launchd when booted
with launchd_unsecure_cache=1), e.g. fetched from the phone with
  tools/mios-link.py pull /System/Library/xpc/launchd.plist launchd.plist
OUT gets a root job org.mios.miosd (PROGRAM, default /usr/libexec/miosd),
started at boot and restarted when it exits, stderr on the console. Push
both back and reboot:
  tools/mios-link.py push tools/miosd/out/miosd /usr/libexec/miosd 755
  tools/mios-link.py push launchd-miosd.plist /System/Library/xpc/launchd.plist 644

LABEL (default org.mios.miosd) adds another daemon the same way, e.g. the std USB
persona daemon (tools/miosd/mios-usbd.c), on top of a plist that already has miosd:
  tools/launchd-add.py launchd-miosd.plist launchd-usbd.plist \
      /usr/libexec/mios-usbd org.mios.mios-usbd
  tools/mios-link.py push tools/miosd/out/mios-usbd /usr/libexec/mios-usbd 755
  tools/mios-link.py push launchd-usbd.plist /System/Library/xpc/launchd.plist 644
"""
import plistlib, sys

def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    src, dst = sys.argv[1], sys.argv[2]
    program = sys.argv[3] if len(sys.argv) > 3 else '/usr/libexec/miosd'
    LABEL = sys.argv[4] if len(sys.argv) > 4 else 'org.mios.miosd'
    with open(src, 'rb') as f:
        plist = plistlib.load(f)
    daemons = plist['LaunchDaemons']
    for key in [k for k, job in daemons.items() if job.get('Label') == LABEL]:
        del daemons[key]
    daemons['/System/Library/LaunchDaemons/%s.plist' % LABEL] = {
        'Label': LABEL,
        'Program': program,
        'ProgramArguments': [program],
        'RunAtLoad': True,
        'KeepAlive': True,
        'UserName': 'root',
        'StandardErrorPath': '/dev/console',
        'StandardOutPath': '/dev/console',
        # above backboardd (170) and SpringBoard (160) on the D22's jetsam bands: the link's helper outlives the UI
        'JetsamProperties': {'JetsamPriority': 180, 'JetsamMemoryLimit': -1},
        'EnablePressuredExit': False,
    }
    with open(dst, 'wb') as f:
        plistlib.dump(plist, f, fmt=plistlib.FMT_BINARY)
    with open(dst, 'rb') as f:
        assert plistlib.load(f)['LaunchDaemons']['/System/Library/LaunchDaemons/%s.plist' % LABEL]['Label'] == LABEL
    print('%s: %d jobs, %s -> %s' % (dst, len(daemons), LABEL, program))


if __name__ == '__main__':
    main()
