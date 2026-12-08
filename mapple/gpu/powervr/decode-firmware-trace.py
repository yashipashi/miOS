#!/usr/bin/env python3
"""Decode the DDK's FW trace dumps using its matching Imagination format IDs."""
import argparse
from pathlib import Path
import re


def formats(header):
    source = header.read_text()
    groups = re.findall(r'X\(RGXFW_GROUP_(\w+),\s*\w+\)', source)
    entries = {}
    for index, group, name, message, count in re.findall(
        r'X\(\s*(\d+),\s*RGXFW_GROUP_(\w+),\s*(\w+),\s*"([^"]*)",\s*(\d+)\s*\)', source
    ):
        args = int(count)
        code = 0x70000000 | (args << 16) | (groups.index(group) << 12) | int(index)
        entries[code] = (group, name, message, args)
    return entries


def events(dump, entries):
    words = {}
    # The serial console can truncate a row before the next row begins. Use
    # each row's byte offset so missing values never become another event.
    for address, raw in re.findall(r'FWT\[([a-fA-F0-9]{8})\]:((?: [0-9a-fA-F]{8})+)', dump):
        start = int(address, 16) // 4
        words.update((start + i, int(word, 16)) for i, word in enumerate(raw.split()))
    pointer = re.search(r'FWT\[traceptr\]: ([0-9A-Fa-f]+)', dump)
    first = int(pointer[1], 16) if pointer else 0
    size_field = re.search(r'FWT\[tracebufsize\]: ([0-9A-Fa-f]+)', dump)
    if not size_field:
        return
    size = int(size_field[1], 16)
    if not size or first >= size:
        return
    offsets = sorted(words, key=lambda offset: (offset < first, offset))
    next_record = 0
    for offset in offsets:
        position = (offset - first) % size
        if position < next_record:
            continue
        entry = entries.get(words[offset])
        if entry is None:
            continue
        group, name, message, count = entry
        next_record = position + 3 + count  # ID, two timestamp words, arguments
        args = tuple(words.get((offset + 3 + i) % size) for i in range(count))
        try:
            detail = message % args
        except (ValueError, TypeError):
            detail = name + '(' + ', '.join('missing' if x is None else hex(x) for x in args) + ')'
        yield offset, group, detail


def main():
    repo = Path(__file__).resolve().parents[3]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('capture', type=Path)
    parser.add_argument('--header', type=Path, default=repo/'kernel/mediatek/common/gpu/pvr/ddk/include/rgx_fwif_sf.h')
    options = parser.parse_args()
    entries = formats(options.header)
    capture = options.capture.read_bytes().decode(errors='replace')
    found = False
    for thread, dump in re.findall(r'RGX FW thread (\d+) trace START \]------(.*?)RGX FW thread \1 trace END', capture, re.S):
        print(f'Firmware thread {thread}')
        for offset, group, detail in events(dump, entries):
            print(f'  {offset:04x}  {group:8} {detail}')
            found = True
    if not found:
        parser.exit(1, 'No recognized firmware records in this capture\n')


if __name__ == '__main__':
    main()
