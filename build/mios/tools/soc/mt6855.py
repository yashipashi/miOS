# MediaTek MT6855 (Dimensity 930 / 7020), for mkadt.py: its blocks, and the names the MediaTek kernel line matches.
# Addresses from the Motorola devonn stock device tree (U1TOS34.1-157-5-4, PVT merge) and the phone's own read-only
# captures (watchdog, UFS host and GIC qualified on hardware before any XNU write; see the devonn device repository).
#
# The kernel is the common MediaTek kernel built with MACHINE_CONFIG=MT6781: both SoCs are ARMv8.2-A (Cortex-A55 +
# Cortex-A76/A78), without pointer authentication, with a GICv3 at the same addresses and a 13 MHz generic timer. So
# the names below are MT6781's on purpose: they are what that kernel matches.
NAMES = dict(platform='mios,platform', io='mios-io', display='mios,display', fbcon='mios-fbcon',
             ufs='mios-ufs', firmware='mios-shim')
# As mt6781.py: the root's SoC entry and the cores' compatible are what ios-sweet's tree said; nothing reads them.
ROOT_COMPAT = 'qcom,sm7150'
DISPLAY_SOC = 'mt6855'                   # MiOSFramebuffer.cpp's MT6855 display table (mios/research/mt6855-display-scanout.md)
CPU_COMPAT = ('qcom,kryo470', 'ARM,v8')
GICD = (0x0c000000, 0x40000)            # gic500@0c000000 (DT reg 0x400000 covers both); PIDR2 0x3b read on the phone
GICR = (0x0c040000, 0x200000)           # 8 redistributors x 0x20000
TIMEBASE = 13000000                     # DT timer clock-frequency 0xc65d40
VTIMER_INTID = 27                       # DT timer <GIC_PPI 11>, the standard virtual timer
CPU_HZ = (2000000000, 2200000000)       # Cortex-A55 0x77359400, Cortex-A78 0x83215600 (DT cpu clock-frequency)
BIG_FROM = 6                            # cpu@100/cpu@101: MPIDR 0x600 and 0x700 are the two Cortex-A78s
UFS = ('mediatek,mt8183-ufshci', 0x112b0000, 0x4000)   # ufshci@112b0000 (DT size 0x2300, one 16K page); LU2 = userdata
# Optional (mkadt.py writes /chosen/mios-toprgu): the watchdog the kernel resets the phone through. MT6855 moved it
# from MT6781's 0x10007000 to watchdog@1c007000 ("mediatek,mt6855-wdt", mt6589 register layout).
TOPRGU = 0x1c007000
# Optional (mkadt.py writes /chosen/mios-usb, read by the kernel's bsd/dev/usb_link.c): the USB device controller of
# the MiOS link. MT6855's is MediaTek's Mentor MUSB like MT6781's, only elsewhere: usb0@11210000 "mediatek,mt6855-usb20"
# (reg 0x11210000 + 0x10000, SPI 0x180 level high, num_eps 16, multipoint, dr_mode otg, no power domain; there is no
# SSUSB/MTU3 or xHCI node in the stock tree). Its PHY is u2port0 of the "mediatek,generic-tphy-v2" at 0x11e40000
# (size 0x700): a v2 T-PHY puts the u2 PHY registers (U2PHY_COM) at +0x300, as on MT6781's 0x11ca0000. Its four clocks
# (sys/phy/mcu/dma, pericfg_ao gates 0x14/0x13/0x16/0x15) are in pericfg_ao@11036000, whose gate status words the
# kernel's probe prints from these offsets (MT6983-style peri_ao layout assumed: status at 0x10/0x14/0x18; read only).
# Tuple: (MUSB, T-PHY u2 port, clock gate block, (four status offsets in it)).
USB = (0x11210000, 0x11e40000, 0x11036000, (0x10, 0x14, 0x18, 0x1c))
