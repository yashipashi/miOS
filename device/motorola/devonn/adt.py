# The moto g power 5G - 2023's device tree values, for build/mapple/tools/mkadt.py (with tools/soc/mt6855.py).
import os

# 6 GB of RAM, 0x40000000-0x1c0000000. XNU gets 2.5 GiB from 0x100000000: the range the phone's own LK memory table
# (mblock v3, decoded from the V5 and V23 captures) left free of every reservation -- TEE, ATF, SSPM, the modem, LK's
# framebuffer and Android's CMA pools all lie below it. 3 GiB from the same base was refused by that table. The shim
# checks the range again against LK's /reserved-memory, its tree, its initrd and the framebuffer at every boot.
RAM = (0x100000000, 0xa0000000)
# The buffer OVL0 scans when LK hands over: layer 1 at 0xfeac6000, the second of LK's three 1080x2400 buffers at
# atag,videolfb 0xfe0d0000 (0x1df0000 bytes), pitch 4320 (V20-V23 register reads; the shim checks it at every boot).
FB = dict(base=0xfeac6000, width=1080, height=2400, stride=1080 * 4)
FB['size'] = (FB['stride'] * FB['height'] + 0x3fff) & ~0x3fff
ECID = 0x4445564f00000001  # 'DEVO' + 1, synthetic
PRODUCT_NAME = 'moto g power 5G - 2023'
DISPLAY_GAMUT = 'sRGB'    # the panel is shown as 8-bit BGRA
# About: serial-number is a placeholder the shim overwrites at each boot with LK's androidboot.serialno.
ABOUT = dict(serial='MAPPLE0000000000', model='XT2311-3', region='', regulatory='XT2311-3')


def devices(a, ph, phandle, gic_ph, ecid, flags):
    """/arm-io devices. None by default: every driver of the MT6781 kernel line that would match a node here has
    MT6781 register layouts or tables behind it, so nodes are added one bring-up step at a time, each only after its
    registers are checked on this phone. DEVONN_ADT_KEYS=1 (in the environment of `mka adt`): the keypad."""
    node, cstr, u32, spi, io = a.node, a.cstr, a.u32, a.spi, a.io
    out = []
    if os.environ.get('DEVONN_ADT_KEYS') == '1':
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
    return out
