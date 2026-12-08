#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Stacked-argument check for Vulkan entry points called across the Darwin <-> Android (AAPCS64) boundary.
#
# Apple arm64 and AAPCS64 assign registers identically (x0-x7, v0-v7, x8 indirect result). They differ on the
# stack: AAPCS64 gives every stacked argument an 8-byte slot (16 for 16-byte aligned), while Apple packs stacked
# arguments at their natural size and alignment. A command whose stacked arguments include one smaller than 8 bytes
# followed by another stacked argument therefore has a different layout on the two sides and needs a thunk.
# Same for function-pointer types (PFN_*) that the driver calls back into Darwin code.
#
# usage: vk_abi_check.py vk.xml [--all]   -> lists every command/PFN with stacked arguments and the mismatches
import sys
import xml.etree.ElementTree as ET

GP8 = {'uint64_t', 'int64_t', 'size_t', 'VkDeviceSize', 'VkDeviceAddress', 'VkFlags64', 'uintptr_t', 'void*'}
GP4 = {'uint32_t', 'int32_t', 'VkBool32', 'VkFlags', 'VkSampleMask', 'int', 'unsigned'}
GP2 = {'uint16_t', 'int16_t'}
GP1 = {'uint8_t', 'int8_t', 'char'}
FP4 = {'float'}
FP8 = {'double'}


def load(path):
    reg = ET.parse(path).getroot()
    types = {}
    for t in reg.find('types'):
        cat = t.get('category')
        name = t.get('name') or (t.find('name').text if t.find('name') is not None else None)
        if name is None and t.find('proto/name') is not None:   # funcpointer, vk.xml >= 1.4.3xx format
            name = t.find('proto/name').text
        if name:
            types[name] = t
    return reg, types


def classify(tname, ptr, types, depth=0):
    """-> (kind, size, align) with kind 'gp' | 'fp' | 'agg' (struct by value: (members...))"""
    if ptr:
        return ('gp', 8, 8)
    if tname in GP8:
        return ('gp', 8, 8)
    if tname in GP4:
        return ('gp', 4, 4)
    if tname in GP2:
        return ('gp', 2, 2)
    if tname in GP1:
        return ('gp', 1, 1)
    if tname in FP4:
        return ('fp', 4, 4)
    if tname in FP8:
        return ('fp', 8, 8)
    t = types.get(tname)
    if t is None:
        return ('gp', 8, 8)  # unknown: assume pointer-sized
    cat = t.get('category')
    if t.get('alias'):
        return classify(t.get('alias'), False, types, depth)
    if cat == 'handle':
        return ('gp', 8, 8)  # dispatchable = pointer, non-dispatchable = uint64_t on 64-bit
    if cat in ('enum',):
        return ('gp', 4, 4)
    if cat == 'bitmask':
        ty = t.find('type')
        return ('gp', 8, 8) if ty is not None and ty.text == 'VkFlags64' else ('gp', 4, 4)
    if cat == 'basetype':
        ty = t.find('type')
        return classify(ty.text, False, types, depth + 1) if ty is not None else ('gp', 8, 8)
    if cat == 'funcpointer':
        return ('gp', 8, 8)
    if cat in ('struct', 'union'):
        return ('agg', None, None)
    return ('gp', 8, 8)


def layouts(params, types):
    """stack offsets of stacked arguments under AAPCS64 and Apple; None if an aggregate is passed by value"""
    ngrn = nsrn = 0
    aapcs, apple = [], []
    off_a = off_d = 0
    for (pname, tname, ptr) in params:
        kind, size, align = classify(tname, ptr, types)
        if kind == 'agg':
            return None, None, pname
        if kind == 'gp' and ngrn < 8:
            ngrn += 1
            continue
        if kind == 'fp' and nsrn < 8:
            nsrn += 1
            continue
        if kind == 'gp':
            ngrn = 8
        else:
            nsrn = 8
        # AAPCS64: 8-byte slot (C.16: size rounded up to 8, alignment max(8, natural))
        off_a = (off_a + 7) & ~7
        aapcs.append((pname, off_a, size))
        off_a += 8
        # Apple: natural alignment, natural size
        off_d = (off_d + align - 1) & ~(align - 1)
        apple.append((pname, off_d, size))
        off_d += size
    return aapcs, apple, None


def params_of(node):
    out = []
    for p in node.findall('param'):
        if p.get('api') == 'vulkansc':
            continue
        tname = p.find('type').text
        pname = p.find('name').text
        text = ''.join(p.itertext())
        ptr = '*' in text or '[' in text
        out.append((pname, tname, ptr))
    return out


def main():
    reg, types = load(sys.argv[1])
    show_all = '--all' in sys.argv
    checked = stacked = 0
    bad, aggs = [], []
    seen = set()
    entries = []
    for cmd in reg.find('commands'):
        proto = cmd.find('proto')
        if proto is None or cmd.get('api') == 'vulkansc':
            continue
        name = proto.find('name').text
        if name in seen:
            continue
        seen.add(name)
        entries.append((name, params_of(cmd)))
    for name, t in types.items():
        if t.get('category') == 'funcpointer' and t.get('requires') != 'vulkansc':
            if t.find('param') is not None or t.find('proto') is not None:
                entries.append((name, params_of(t)))
                continue
            # older vk.xml: typedef text with inline <type> elements
            # <type category="funcpointer">typedef void (VKAPI_PTR *<name>PFN_x</name>)(<type>T</type> a, ...)
            ps, txt = [], ''.join(t.itertext())
            args = txt[txt.rfind('(') + 1:txt.rfind(')')]
            for a in [x.strip() for x in args.split(',') if x.strip() and x.strip() != 'void']:
                toks = a.replace('*', ' * ').replace('const', '').split()
                ptr = '*' in toks
                toks = [x for x in toks if x != '*']
                ps.append((toks[-1], toks[-2] if len(toks) > 1 else toks[0], ptr))
            entries.append((name, ps))
    for name, ps in entries:
        checked += 1
        a, d, agg = layouts(ps, types)
        if agg:
            aggs.append((name, agg))
            continue
        if not a:
            continue
        stacked += 1
        mismatch = [(x, y) for x, y in zip(a, d) if x[1] != y[1]]
        if mismatch:
            bad.append((name, a, d))
        if show_all or mismatch:
            print(('MISMATCH ' if mismatch else 'ok       ') + name + ': AAPCS ' +
                  ', '.join('%s@%d' % (x[0], x[1]) for x in a) + ' | Apple ' +
                  ', '.join('%s@%d' % (y[0], y[1]) for y in d))
    for name, p in aggs:
        print('BYVALUE  %s: aggregate parameter %s passed by value (check by hand)' % (name, p))
    print('%d entry points/PFNs checked, %d pass arguments on the stack, %d with different stack layouts, '
          '%d with by-value aggregates' % (checked, stacked, len(bad), len(aggs)))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
