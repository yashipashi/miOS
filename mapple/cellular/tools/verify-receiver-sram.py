"""Devonn board test: read back the stock Receiver DSP images with the output muted."""
from pathlib import Path
from contextlib import ExitStack
import os
import struct
import hashlib
import re
import runpy
import sys
import threading
import time

here = Path(__file__).resolve().parent
profile = runpy.run_path(str(here / "receiver-profile.py"))["read_profile"](Path(sys.argv[1]).read_bytes())
tools = runpy.run_path("build/mapple/tools/mapple-link.py")
link = tools["Link"](str(here / "receiverid" / "sram-console.log"), show_log=False, reconnect=False, stamps=True)
link.connect()
threading.Thread(target=link.pump, daemon=True).start()


def command(text):
    return link.command(text, timeout=4).strip()


def wr(reg, data):
    args = " ".join(hex(v) for v in data)
    reply = command(f"i2c8w 9 0x36 {reg} {args}")
    if not reply.endswith("bytes: ok"):
        raise OSError(reply)


def rd(reg, size=2):
    reply = command(f"i2c8 9 0x36 {reg} {size}")
    data = re.fullmatch(r"i2c9 0x36 0x[0-9a-fA-F]+: ((?:[0-9a-fA-F]{2} ?)+)", reply)
    if not data or len(bytes.fromhex(data[1])) != size:
        raise OSError(reply)
    return bytes.fromhex(data[1])


def wr16(reg, value):
    wr(reg, value.to_bytes(2, "big"))


def u16(reg):
    return int.from_bytes(rd(reg), "big")


def read_word(addr):
    reply = command(f"peek {addr:#x} 1")
    return int(reply.split(":")[-1], 16)


def write_word(addr, value):
    command(f"poke {addr:#x} {value:#x}")


def clock_test():
    # Drive only idle devonn I2S3 pins. The amplifier remains hard-muted and
    # its power stage stays off throughout. Confirm lock at the receiving chip.
    afe = 0x11050000
    if read_word(afe + 0x40) & 1 or read_word(afe + 0x10) & 1:
        raise RuntimeError("audio interface already running")
    if u16(4) & 0x102 != 0x102:
        raise RuntimeError("amplifier not muted and powered down")
    def field(addr, mask, value):
        now = read_word(addr)
        write_word(addr, (now & ~mask) | (value & mask))
    with ExitStack() as cleanup:
        def change(addr, mask, value):
            old = read_word(addr) & mask
            if old != value:
                cleanup.callback(field, addr, mask, old)
                field(addr, mask, value)
        before = u16(1)
        if read_word(0x10000060) & 0x80800000:
            raise RuntimeError("top audio or internal-bus clock is gated")
        if read_word(0x11036014) & (1 << 30):
            cleanup.callback(write_word, 0x11036030, 1 << 30)
            write_word(0x11036034, 1 << 30)
        change(afe, 4, 0)  # afe_afe gate
        change(afe + 8, 1 << 10, 0)  # I2S_CON3 uses the fourth BCLK gate
        change(0x10005350, 0xf0000000, 0x10000000)
        change(0x10005360, 0xff, 0x11)
        change(afe + 0x10, 1, 1)
        change(afe + 0x40, 0xffffefff, (10 << 8) | 0xb)
        time.sleep(0.1)
        status = u16(1)
        print(f"48 kHz I2S3: AFE monitor={read_word(afe+0x2ec):#x}, receiver status {before:#06x} -> {status:#06x}", flush=True)
        if status & 0x11 != 0x11:
            raise RuntimeError("receiver has no stable bit clock")
        if "--receiver" in sys.argv:
            start_receiver(cleanup)


def start_receiver(cleanup):
    registers = profile["registers"][1]
    if hashlib.sha256(registers).hexdigest() != "967be5cf6cdfa07a557047624d4b51db513e24ae38c12ef487878fd91e5289ef":
        raise RuntimeError("unexpected factory Receiver profile")
    reset_ctrl = u16(4)
    cleanup.callback(wr16, 4, reset_ctrl)
    # Use the factory Receiver mode. Preserve hard mute and power down the
    # analog stage until the register table and serial clock are ready.
    for reg, val in struct.iter_unpack("<HH", registers):
        if reg == 4:
            val |= 0x103
        elif reg == 5:
            val = (val & 63) | 0xf000  # -90 dB
        elif reg == 7:
            val &= ~1  # no outgoing I2S driver on shared wires
        elif reg == 0x13:
            val &= ~0x8000  # vendor start sequence holds dither until ready
        wr16(reg, val)
    ctrl = u16(4)
    if ctrl != 0x43c7 or u16(6) != 0x04e8:
        raise RuntimeError("Receiver mode and format not established")
    wr16(4, ctrl & ~1)
    time.sleep(0.01)
    if u16(1) & 0x11 != 0x11:
        raise RuntimeError("Receiver clock unstable")
    wr16(4, ctrl & ~3)
    time.sleep(0.01)
    status = u16(1)
    print(f"Receiver output stage powered, muted, SYSST={status:#06x}", flush=True)
    # Same required conditions as vendor aw_dev_sysst_check, and explicitly
    # reject UVLO as well. Other bits include ADPS state and zero detection.
    if status & 0x4b3b != 0x311:
        raise RuntimeError("Receiver analog stage not ready")



def voice_sram():
    # Board DT: reset GPIO182, bank 5 bit 22. Never disturb other pins.
    status = command("peek 0x10005150 1")
    if int(status.split(":")[-1], 16) & (1 << 22):
        raise RuntimeError("receiver is in use")
    try:
        command("poke 0x10005154 0x00400000")
        time.sleep(0.01)
        if u16(0) != 0x2049: raise RuntimeError("unexpected amplifier")
        ctrl = (u16(4) | 0x106) & ~1  # mute, amplifier off, DSP bypass, digital core powered
        wr16(4, ctrl)
        if u16(4) != ctrl: raise RuntimeError("mute/power state readback failed")
        wr16(0x13, u16(0x13) & ~8)  # SRAM access uses the chip's oscillator
        wr16(0x40, 0x12c8)
        if u16(0x41) != 0xf7fe: raise RuntimeError("DSP ROM check failed")
        for label in ("dsp-code","dsp-config"):
            base, blob = profile[label]
            # The firmware container is little endian. The I2C DSP port streams
            # big-endian 16-bit words and increments its DSP word address.
            expected = b"".join(blob[i:i+2][::-1] for i in range(0,len(blob),2))
            wr16(0x40, base)
            for pos in range(0,len(expected),6): wr(0x41,expected[pos:pos+6])
            wr16(0x40, base)
            for pos in range(0,len(expected),8):
                wanted = expected[pos:pos+8]
                if rd(0x41,len(wanted)) != wanted: raise RuntimeError(f"{label} mismatch at {pos}")
            print(f"{label}: verified {len(blob)} bytes at {base:#06x}", flush=True)
        if "--clock" in sys.argv:
            clock_test()
        if u16(4) != ctrl: raise RuntimeError("mute changed")
    finally:
        command("poke 0x10005158 0x00400000")
        print("Receiver reset restored", flush=True)


voice_sram()
sys.stdout.flush()
os._exit(0)
