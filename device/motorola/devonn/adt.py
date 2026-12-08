# The moto g power 5G - 2023's device tree values, for build/mapple/tools/mkadt.py (with tools/soc/mt6855.py).
import os
import hashlib
from pathlib import Path

# 6 GB of RAM, 0x40000000-0x1c0000000. With mp_mem4g (the default since 7 Dec 2026) the shim (mapple/loader/shim/loader.c, DEVONN)
# gives XNU all of it from the first 32 MiB-aligned base past the shim, minus LK's reservations as holes: 5.7 GB.
# Without it (mp_mem4g=0), this range: XNU gets 2.5 GiB from 0x100000000: the range the phone's own LK memory table
# (mblock v3, decoded from the V5 and V23 captures) left free of every reservation -- TEE, ATF, SSPM, the modem, LK's
# framebuffer and Android's CMA pools all lie below it. 3 GiB from the same base was refused by that table. The shim
# checks the range again against LK's /reserved-memory, its tree, its initrd and the framebuffer at every boot.
RAM = (0x100000000, 0xa0000000)
# The buffer OVL0 scans when LK hands over: layer 1 at 0xfeac6000, the second of LK's three 1080x2400 buffers at
# atag,videolfb 0xfe0d0000 (0x1df0000 bytes), pitch 4320 (V20-V23 register reads; the shim checks it at every boot).
FB = dict(base=0xfeac6000, width=1080, height=2400, stride=1080 * 4)
FB['size'] = (FB['stride'] * FB['height'] + 0x3fff) & ~0x3fff
ECID = 0x4445564f00000001  # 'DEVO' + 1, synthetic
BASEBAND_CHIPSET = 'mt6855'
PRODUCT_NAME = 'moto g power 5G - 2023'
DISPLAY_GAMUT = 'sRGB'    # the panel is shown as 8-bit BGRA
# About: serial-number is a placeholder the shim overwrites at each boot with LK's androidboot.serialno.
ABOUT = dict(serial='MAPPLE0000000000', model='XT2311-3', region='', regulatory='XT2311-3')


SPEAKER_PROFILE_SHA256 = 'b4d0233d769577ca14125fd48298b239ccabc1ea3f7eff605b6937f7b1c7fc43'  # ACF channel 1, Bypass
IMGSENSOR_KO_SHA256 = 'c227d953420996a075128f884cfac36ea3861e1b61e498d5a6000403e867df68'
# (property, file offset, bytes): sensor init and first-mode tables (S5KJN1 2040x1536@60 2x2 binned, HI1634Q
# 2320x1740@30, GC02M1 1600x1200@30; OV02B10's mode is 6 writes in code, devonn_cam.c has them).
CAMERA_TABLES = (
    ('jn1-init', 0x2544c, 120), ('jn1-mode', 0x24fe0, 1108),
    ('hi1634q-init', 0x256c4, 2752), ('hi1634q-mode', 0x25560, 328),
    ('gc02m1-init', 0x26344, 800), ('gc02m1-mode', 0x262c0, 8),
    ('ov02b10-init', 0x2e8e0, 416),
)


def acf_registers(path, channel, scene):
    """The register pairs (184 bytes, little-endian reg/value) of one AW88394 preset in Awinic's ACF container."""
    import struct
    if not path.is_file():
        return None
    acf = path.read_bytes()
    if len(acf) < 80 or struct.unpack_from('<I', acf)[0] != 0x0a15f908:
        raise ValueError('invalid ACF')
    size, count, offset, version = struct.unpack_from('<4I', acf, 52)
    found = []
    for i in range(count):
        typ, name, ch, _bus, _addr, sc, kind, length, pos, _crc = struct.unpack_from('<I16s4H4I', acf, offset + i * 64)
        if (typ, name.rstrip(b'\0'), ch, sc, kind) == (2, b'aw883xx', channel, scene, 7):
            found.append(acf[pos:pos + length])
    if len(found) != 1:
        raise ValueError('expected one ACF preset for channel %d scene %d' % (channel, scene))

    def payload(data):
        checksum, ver, kind, fmt, length = struct.unpack_from('<5I', data)
        if ver != 0x1000000 or fmt != 1 or 60 + length != len(data) or sum(data[4:]) != checksum \
                or data[24:32] != b'AW88394\0':
            raise ValueError('bad Awinic bin')
        return kind, data[60:]

    kind, bundle = payload(found[0])
    n, = struct.unpack_from('<I', bundle)
    for pos, sz in struct.iter_unpack('<II', bundle[4:4 + 8 * n]):
        kind, data = payload(bundle[pos:pos + sz])
        if kind == 0:
            entries, = struct.unpack_from('<I', data)
            if len(data) != 4 + 4 * entries:
                raise ValueError('bad register list')
            return data[4:]
    raise ValueError('no register list in the preset')


# The EINT controller's pin table (the stock DT's apirq@11e60000 mediatek,pins, debounce cell dropped):
# <EINT, register block (0 eint-w 0x11e60000, 1 eint-e 0x11ce0000, 2 eint-s 0x11de0000, 3 eint-c 0x1c01e000), bit>.
EINT_PINS = (
    0,0,0, 1,0,1, 2,0,2, 3,0,3, 4,0,4, 5,0,5, 6,0,6, 7,0,7, 8,0,8, 9,0,9, 10,0,10, 11,0,11, 12,0,12, 13,2,0,
    14,2,1, 15,2,2, 16,2,3, 17,2,4, 18,2,5, 19,2,6, 20,2,7, 21,2,8, 22,2,9, 23,2,10, 24,2,11, 25,2,12, 26,2,13,
    27,2,14, 28,2,15, 29,2,16, 30,2,17, 31,2,18, 32,2,19, 33,2,20, 34,2,21, 35,0,13, 36,0,14, 37,0,15, 38,0,16,
    39,1,0, 40,1,1, 41,1,2, 42,1,3, 43,1,4, 44,1,5, 45,1,6, 46,2,22, 47,2,23, 48,2,24, 49,2,25, 50,2,26, 51,1,7,
    52,1,8, 53,0,17, 54,0,18, 55,0,19, 56,0,20, 57,0,21, 58,0,22, 59,0,23, 60,0,24, 61,0,25, 62,0,26, 63,0,27,
    64,0,28, 65,1,9, 66,1,10, 67,1,11, 68,1,12, 69,1,13, 70,1,14, 71,1,15, 72,1,16, 73,0,29, 74,0,30, 75,0,31,
    76,0,32, 77,0,33, 78,0,34, 79,0,35, 80,0,36, 81,2,27, 82,1,17, 83,1,18, 84,1,19, 85,1,20, 86,1,21, 87,1,22,
    88,2,28, 89,2,29, 90,2,30, 91,2,31, 92,2,32, 93,2,33, 94,2,34, 95,2,35, 96,2,36, 97,1,23, 98,1,24, 99,1,25,
    100,1,26, 101,1,27, 102,1,28, 103,2,37, 104,2,38, 105,2,39, 106,2,40, 107,2,41, 108,2,42, 109,2,43, 110,2,44,
    111,2,45, 112,2,46, 113,2,47, 114,2,48, 115,2,49, 116,2,50, 117,2,51, 118,2,52, 119,2,53, 120,2,54, 121,2,55,
    122,2,56, 123,2,57, 124,2,58, 125,2,59, 126,2,60, 206,3,0, 207,3,1, 208,3,2, 209,3,3, 210,3,4, 211,3,5,
    212,3,6, 213,3,7, 214,3,8, 215,3,9, 216,3,10, 217,3,11, 218,3,12, 219,3,13, 220,3,14, 221,3,15, 222,3,16,
    223,3,17, 224,3,18, 225,3,19
)


def devices(a, ph, phandle, gic_ph, ecid, flags):
    """/arm-io devices. None by default: every driver of the MT6781 kernel line that would match a node here has
    MT6781 register layouts or tables behind it, so nodes are added one bring-up step at a time, each only after its
    registers are checked on this phone. DEVONN_ADT_KEYS=1 (in the environment of `mka adt`): the keypad.
    The touch screen (EINT, GPIO, ICNL9922) is in by default since 24 Nov 2026 (works to the home screen);
    DEVONN_ADT_TOUCH=0 leaves it out."""
    node, cstr, u32, spi, io = a.node, a.cstr, a.u32, a.spi, a.io
    # The stock CommCenter job is conditional on a device-tree baseband.
    # Publish the Motorola CCIF hardware that mt6855_ccci actually drives.
    out = [node('baseband-ccif', [
        ph(),
        ('compatible', cstr('mediatek,mt6855-ccif')),
        ('reg', io(0x10209000, 0x1000) + io(0x1020a000, 0x1000)),
        ('interrupt-parent', u32(gic_ph)),
        ('interrupts', spi(228, a.IRQ_LEVEL_HIGH) + spi(229, a.IRQ_LEVEL_HIGH)),
    ])]
    if os.environ.get('DEVONN_ADT_KEYS', '1') == '1':
        # kp@1c00e000 ("mediatek,kp", SPI 110 edge): kpd-hw-init-map[0] = 0x73, KEY_VOLUMEUP, on bit 0 of KP_MEM1.
        # Power (0x74) and volume down (0x72) are the PMIC's (MT6363 on SPMI): not here.
        out.append(node('keypad', [
            ph(),
            ('compatible', cstr('mediatek,mt6781-keypad')),
            ('reg', io(0x1c00e000, 0x1000)),
            ('interrupt-parent', u32(gic_ph)),
            ('interrupts', spi(0x6e, a.IRQ_EDGE_RISING)),
            ('keymap', u32(0, a.HID_CSMR_VOLUME_UP)),
        ]))
    if os.environ.get('DEVONN_ADT_SPMI', '1') == '1':
        # SPMI master (iokit/Kernel/arm/MTKSpmi.cpp; on by default since 25 Nov 2026, the bus read the three PMICs'
        # ids; DEVONN_ADT_SPMI=0 drops the node, mp_spmi=0 stops the driver): stock DT spmi@1c804000
        # "mediatek,mt6855-spmi", reg pmif 0x1c804000 (0x8ff) and spmimst 0x1c801000 (0x100); slaves MT6363 = 4,
        # MT6369 = 5, MT6685 = 9. Its child: the MT6363's keys (MT6363Keys.cpp), stock mt6363keys power = KEY_POWER,
        # home = KEY_VOLUMEDOWN; TOPSTATUS bits 1 (PWRKEY_DEB) and 3 (HOMEKEY_DEB), 1 = released (LK's last read
        # of 0x1e left 0x1e in the PMIF's channel 2), polled every 30 ms.
        out.append(node('spmi', [
            ph(),
            ('compatible', cstr('mediatek,mt6855-spmi')),
            ('reg', io(0x1c804000, 0x1000) + io(0x1c801000, 0x1000)),
        ], [node('mt6363-keys', [
            ('compatible', cstr('mediatek,mt6363-keys')),
            ('keymap', u32(0, a.HID_CSMR_POWER, 1, a.HID_CSMR_VOLUME_DOWN)),
            ('key-bits', u32(1, 3)),
            ('poll-ms', u32(30)),
        ])]))
    if os.environ.get('DEVONN_ADT_PVR', '1') == '1':
        # PowerVR BXM-8-256 (iokit/Kernel/arm/PVRGPU.cpp; does nothing without the boot-arg mp_pvr=1): stock DT
        # rgx@13000000 (SPI 0x10d level high) plus the power blocks gpufreq_mt6855.c uses: SPM 0x1c001000, MFG_RPC
        # 0x13f90000, MFG_PLL 0x13fa0000, MFG_TOP_CONFIG 0x13fbf000, INFRACFG_AO 0x10001000 (bus protection).
        out.append(node('rgx', [
            ph(),
            ('compatible', cstr('mediatek,mt6855-rgx')),
            ('reg', io(0x13000000, 0x100000) + io(0x1c001000, 0x1000) + io(0x13f90000, 0x2000) +
             io(0x13fa0000, 0x1000) + io(0x13fbf000, 0x1000) + io(0x10001000, 0x1000)),
            ('interrupt-parent', u32(gic_ph)),
            ('interrupts', spi(0x10d, a.IRQ_LEVEL_HIGH)),
        ]))
    if os.environ.get('DEVONN_ADT_TOUCH', '1') == '1':
        # EINT (iokit/Kernel/arm/MTKEINT.cpp's multi-block layout): four blocks, one GIC line (SPI 239, level high).
        eint_ph = next(phandle)
        out.append(node('eint', [
            ('AAPL,phandle', u32(eint_ph)),
            ('compatible', cstr('mediatek,mt6781-eint')),
            ('reg', io(0x11e60000, 0x1000) + io(0x11ce0000, 0x1000) + io(0x11de0000, 0x1000) + io(0x1c01e000, 0x1000)),
            ('eint-pins', u32(*EINT_PINS)),
            ('interrupt-controller', b''),
            ('#interrupt-cells', u32(2)),
            ('interrupt-parent', u32(gic_ph)),
            ('interrupts', spi(0xef, a.IRQ_LEVEL_HIGH)),
        ]))
        # GPIO (MTKIO.cpp; the MT6855's GPIO block at 0x10005000 has MT6781's DIR/DOUT/DIN/MODE layout): only the
        # touch screen's SPI3 pins driven by hand (CLK 73, CS 74, MOSI 75; MISO 76 is an input) and its reset (3).
        out.append(node('gpio', [
            ph(),
            ('compatible', cstr('mediatek,mt6781-gpio')),
            ('reg', io(0x10005000, 0x1000)),
            # + the cameras' (bsd/dev/devonn_cam.c, mapple/research/devonn-camera-sensors.md): rails GPIO9/10/194/195/
            # 198/205, AF 199, resets 29-32.
            ('output-pins', u32(3, 12, 73, 74, 75, 162, 182, 9, 10, 29, 30, 31, 32, 194, 195, 198, 199, 205)),
        ]))
        # Chipone ICNL9922 touch (iokit/Kernel/arm/hid/ICNL9922.cpp), devonn-touch.dtsi: SPI3's pins by hand, INT
        # GPIO22 = EINT 22 falling, RST GPIO3; firmware /usr/share/firmware/touch/ICNL9922.bin from the root.
        out.append(node('multi-touch', [
            ph(),
            ('compatible', cstr('chipone,icnl9922')),
            # SpringBoard queries this property to enable its native tap recognizer.
            ('ttw-supported', b''),
            ('spi-gpios', u32(75, 76, 73, 74)),
            ('reset-gpios', u32(3)),
            ('interrupt-parent', u32(eint_ph)),
            ('interrupts', u32(22, a.IRQ_EDGE_FALLING)),
            ('panel-size', u32(FB['width'], FB['height'])),
        ]))
    # The stock devonn overlay assigns the Receiver profile to channel 0,
    # address 0x36. The other amplifier (0x34) is channel 1.
    # The factory Receiver profile is specific to channel zero on devonn.
    # Other sound profiles can program the same silicon with speaker settings.
    factory_receiver = Path(__file__).resolve().parents[3] / 'stock/devonn-vendor/firmware/aw883xx-receiver-regs.bin'
    receiver_properties = []
    if factory_receiver.is_file():
        registers = factory_receiver.read_bytes()
        if hashlib.sha256(registers).hexdigest() != '967be5cf6cdfa07a557047624d4b51db513e24ae38c12ef487878fd91e5289ef':
            raise ValueError('unrecognized devonn Receiver register profile')
        receiver_properties = [('receiver-profile', registers)]
    # The loudspeaker (0x34, channel 1, reset GPIO162) on the same I2S3, in its factory DSP-bypass preset (scene 6
    # "Bypass" of the channel-1 ACF entries: CHSEL right, DSPBY set, not in receiver mode). iOS playback feeds it
    # through memif DL1 from a ring at the start of the audio SRAM (stock DT audio_sram@11052000).
    speaker = acf_registers(factory_receiver.with_name('aw883xx_acf.bin'), channel=1, scene=6)
    if speaker is not None:
        if hashlib.sha256(speaker).hexdigest() != SPEAKER_PROFILE_SHA256:
            raise ValueError('unrecognized devonn loudspeaker register profile')
        receiver_properties += [('speaker-profile', speaker), ('speaker-address', u32(0x34)),
                                ('speaker-reset-pin', u32(162)), ('sram-base', u32(0x11052000))]
    # The AW8622x haptic driver (0x58, reset GPIO12) sits on I2C3 (mt6855-devonn-common-overlay.dtsi haptic_nv@5A;
    # bsd/dev/devonn_haptic.c). Stock DT i2c@11db0000, interrupt 403, clock imp_iic_wrap2 bit 0, 400 kHz.
    out.append(node('i2c3', [
        ph(), ('compatible', cstr('mediatek,mt6983-i2c')),
        ('reg', io(0x11db0000, 0x1000) + io(0x11db5000, 0x1000)),
        ('interrupt-parent', u32(gic_ph)), ('interrupts', spi(403, a.IRQ_LEVEL_HIGH)),
        ('bus-id', u32(3)), ('imp-cg-bit', u32(0)),
        ('source-clock', u32(124800000)), ('clock-div', u32(1)),
        ('clock-frequency', u32(400000)),
    ]))
    # The MT6375 charger / fuel gauge (stock DT i2c@11b20000 mt6375@34; PMU bank 0x34) on I2C5, read by
    # bsd/dev/devonn_battery.c. Interrupt 405, clock imp_iic_wrap3 (0x11b21000) bit 0. Stock runs it at 1 MHz;
    # MTKI2C goes to 400 kHz. MTKI2C leaves the bus alone unless boot-arg mp_bat is non-zero.
    out.append(node('i2c5', [
        ph(), ('compatible', cstr('mediatek,mt6983-i2c')),
        ('reg', io(0x11b20000, 0x1000) + io(0x11b21000, 0x1000)),
        ('interrupt-parent', u32(gic_ph)), ('interrupts', spi(405, a.IRQ_LEVEL_HIGH)),
        ('bus-id', u32(5)), ('imp-cg-bit', u32(0)),
        ('source-clock', u32(124800000)), ('clock-div', u32(1)),
        ('clock-frequency', u32(400000)), ('enable-boot-arg', cstr('mp_bat')),
    ]))
    # devonn-display.dtsi places the panel's LED controller on I2C6.
    out.append(node('i2c6', [
        ph(), ('compatible', cstr('mediatek,mt6983-i2c')),
        ('reg', io(0x11db1000, 0x1000) + io(0x11db5000, 0x1000)),
        ('interrupt-parent', u32(gic_ph)), ('interrupts', spi(406, a.IRQ_LEVEL_HIGH)),
        ('bus-id', u32(6)), ('imp-cg-bit', u32(1)),
        ('source-clock', u32(124800000)), ('clock-div', u32(2)),
        ('clock-frequency', u32(100000)), ('devonn-backlight-address', u32(0x36)),
    ]))
    out.append(node('i2c9', [
        ph(), ('compatible', cstr('mediatek,mt6983-i2c')),
        ('reg', io(0x11ed4000, 0x1000) + io(0x11ed5000, 0x1000)),
        ('interrupt-parent', u32(gic_ph)), ('interrupts', spi(409, a.IRQ_LEVEL_HIGH)),
        ('bus-id', u32(9)), ('imp-cg-bit', u32(4)),
        ('source-clock', u32(124800000)), ('clock-div', u32(1)),
        ('clock-frequency', u32(400000)),
    ], [node('receiver-amp', [
        ph(), ('compatible', cstr('awinic,aw883xx-receiver')),
        ('i2c-address', u32(0x36)), ('reset-pin', u32(182)),
        ('afe-base', u32(0x11050000)), ('pericfg-base', u32(0x11036000)),
        ('gpio-base', u32(0x10005000)), ('topckgen-base', u32(0x10000000)),
    ] + receiver_properties)]))
    # The cameras' buses (bsd/dev/devonn_cam.c), untouched unless mp_cam_steps > 0 (I2C0, the flash's, always: the
    # torch, bsd/dev/mtk_torch.c, uses it whatever the camera steps) (stock DT i2c@11ed2000/11ed3000/
    # 11db3000/11ed0000; gates clk-mt6855-peri.c: wrap1 0x11ed5000 I2C0 bit 0, I2C2 bit 2, I2C4 bit 3; wrap2 0x11db5000
    # I2C8 bit 3). I2C2: S5KJN1 0x56, DW9800V AF 0x0C, EEPROM 0x50. I2C4: HI1634Q 0x21, EEPROM 0x51. I2C8: GC02M1 0x37,
    # OV02B10 0x3C. I2C0: AW36515 flash 0x63. Stock runs I2C2/4 at 1 MHz; 400 kHz is what the sensor driver reads at.
    for bus, base, wrap, irq, bit in ((0, 0x11ed0000, 0x11ed5000, 400, 0), (2, 0x11ed2000, 0x11ed5000, 402, 2),
                                      (4, 0x11ed3000, 0x11ed5000, 404, 3), (8, 0x11db3000, 0x11db5000, 408, 3)):
        out.append(node('i2c%d' % bus, [
            ph(), ('compatible', cstr('mediatek,mt6983-i2c')),
            ('reg', io(base, 0x1000) + io(wrap, 0x1000)),
            ('interrupt-parent', u32(gic_ph)), ('interrupts', spi(irq, a.IRQ_LEVEL_HIGH)),
            ('bus-id', u32(bus)), ('imp-cg-bit', u32(bit)),
            ('source-clock', u32(124800000)), ('clock-div', u32(1)),
            ('clock-frequency', u32(400000)),
        ] + ([] if bus == 0 else [('enable-boot-arg', cstr('mp_cam_steps'))])))
    if flags.get('camera'):
        # --camera: libMobileGestalt's rear-facing-camera and still-camera are /arm-io/isp's camera-rear (any value);
        # the camera itself is mapple-captured's.
        out.append(node('isp', [ph(), ('camera-rear', u32(1))]))
        # The sensors' register tables (bsd/dev/devonn_cam.c), read from the stock imgsensor_isp6s.ko at build time:
        # little-endian u16 {register, value} pairs at the file offsets of mapple/research/devonn-camera-sensors.md
        # section 5 (the GitHub copies of two of them differ from the phone's). Without the module, no tables.
        ko = Path(__file__).resolve().parents[3] / 'stock/devonn-vendor/modules/imgsensor_isp6s.ko'
        if ko.is_file():
            data = ko.read_bytes()
            if hashlib.sha256(data).hexdigest() != IMGSENSOR_KO_SHA256:
                raise ValueError('unrecognized devonn imgsensor_isp6s.ko')
            out.append(node('camera-tables', [ph()] + [(name, data[off:off + size]) for name, off, size in CAMERA_TABLES]))
    if os.environ.get('DEVONN_ADT_WLAN', '1') == '1':
        # CONNSYS Wi-Fi (bsd/dev/mt6631_wifi.c, MT6631WLAN.cpp): the MT6855's is the MT6781's family (CONNAC 1.x soc2_2,
        # legacy WMT, gen4m SOC2_1X1) behind other AP registers and PMICs; connsys = "mt6855" selects that variant.
        # Nothing runs without mp_wifi_steps>0 (link commands) and mp_wlan=1 (en0); launchd starts wifid only with a
        # node named "wlan". DEVONN_ADT_WLAN=0 leaves it out.
        out.append(node('wlan', [
            ph(),
            ('device_type', cstr('wlan')),
            ('compatible', cstr('mediatek,mt6781-wlan')),
            ('connsys', cstr('mt6855')),
            ('local-mac-address', a.wifi_mac(ecid)),
            ('wifi-vendor', cstr('Murata')),
        ]))
    return out
