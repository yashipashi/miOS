"""Inspect or extract the devonn channel-zero Receiver preset from its factory ACF."""
import argparse
import hashlib
import struct
from pathlib import Path


def require(condition, message):
    if not condition:
        raise ValueError(message)


def section(data, offset, size):
    require(0 <= offset <= len(data) and 0 <= size <= len(data) - offset, "section outside file")
    return data[offset:offset + size]


def crc8(data):
    value = 0
    for byte in data:
        value ^= byte
        for _ in range(8):
            value = (value >> 1) ^ (0x8c if value & 1 else 0)
    return value


def bin_payload(data):
    require(len(data) >= 60, "short Awinic bin")
    checksum, version, kind, format_version, length = struct.unpack_from("<5I", data)
    require(version == 0x1000000 and format_version == 1, "unsupported bin version")
    require(60 + length == len(data) and sum(data[4:]) == checksum, "bin length or checksum mismatch")
    require(data[24:32] == b"AW88394\0", "unexpected receiver part")
    return kind, data[60:]


def read_profile(acf):
    require(len(acf) >= 80 and struct.unpack_from("<I", acf)[0] == 0x0a15f908, "invalid ACF")
    size, count, offset, version = struct.unpack_from("<4I", acf, 52)
    require(version == 1 and size == 64 * count and offset >= 80, "unsupported directory")
    directory = section(acf, offset, size)
    matches = []
    for i in range(count):
        typ, name, channel, bus, address, scene, kind, length, pos, crc = struct.unpack_from(
            "<I16s4H4I", directory, i * 64)
        if (typ, name.rstrip(b"\0"), channel, scene, kind) == (2, b"aw883xx", 0, 10, 7):
            require(pos >= offset + size, "overlapping profile")
            data = section(acf, pos, length)
            require(crc8(data) == crc, "receiver profile CRC mismatch")
            matches.append(data)
    require(len(matches) == 1, "expected exactly one channel-zero Receiver preset")
    kind, bundle = bin_payload(matches[0])
    require(kind == 0x2000 and len(bundle) >= 4, "expected a multibin")
    count, = struct.unpack_from("<I", bundle)
    directory = section(bundle, 4, 8 * count)
    end = 4 + len(directory)
    result = {}
    for pos, size in struct.iter_unpack("<II", directory):
        require(pos == end, "noncontiguous sub-bin directory")
        data = section(bundle, pos, size)
        end = pos + size
        kind, payload = bin_payload(data)
        if kind == 0:
            entries, = struct.unpack_from("<I", payload)
            require(len(payload) == 4 + entries * 4, "invalid register pairs")
            label, base, body = "registers", None, payload[4:]
        elif kind == 0x10:
            base, entries, width = struct.unpack_from("<3I", payload)
            require(width == 4 and len(payload) == 12 + entries * width, "invalid DSP configuration")
            label, body = "dsp-config", payload[12:]
        elif kind == 0x21:
            _, base, length = struct.unpack_from("<3I", payload)
            require(len(payload) == 12 + length and length % 2 == 0, "invalid DSP code")
            label, body = "dsp-code", payload[12:]
        elif kind == 0x12:
            continue  # Project metadata is not written to the DSP.
        else:
            raise ValueError(f"unsupported sub-bin type {kind:#x}")
        require(label not in result, "duplicate payload")
        result[label] = (base, body)
    require(end == len(bundle) and len(result) == 3, "incomplete receiver preset")
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("acf", type=Path)
    parser.add_argument("--extract", type=Path)
    args = parser.parse_args()
    parts = read_profile(args.acf.read_bytes())
    if args.extract:
        args.extract.mkdir(parents=True, exist_ok=True)
    for label, (base, data) in parts.items():
        print(label, len(data), f"base={base:#x}" if base is not None else "little-endian pairs",
              hashlib.sha256(data).hexdigest())
        if args.extract:
            (args.extract / (label + ".bin")).write_bytes(data)
