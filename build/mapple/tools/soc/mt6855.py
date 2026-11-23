# MediaTek MT6855 (Dimensity 930 / 7020), for mkadt.py: its blocks, and the names the MediaTek kernel line matches.
# Addresses from the Motorola devonn stock device tree (U1TOS34.1-157-5-4, PVT merge) and the phone's own read-only
# captures (watchdog, UFS host and GIC qualified on hardware before any XNU write; see the devonn device repository).
#
# The kernel is the common MediaTek kernel built with MACHINE_CONFIG=MT6781: both SoCs are ARMv8.2-A (Cortex-A55 +
# Cortex-A76/A78), without pointer authentication, with a GICv3 at the same addresses and a 13 MHz generic timer. So
# the names below are MT6781's on purpose: they are what that kernel matches.
NAMES = dict(platform='mapple,platform', io='mapple-io', display='mapple,display', fbcon='mapple-fbcon',
             ufs='mapple-ufs', firmware='mapple-shim')
# As mt6781.py: the root's SoC entry and the cores' compatible are what ios-sweet's tree said; nothing reads them.
ROOT_COMPAT = 'qcom,sm7150'
CPU_COMPAT = ('qcom,kryo470', 'ARM,v8')
GICD = (0x0c000000, 0x40000)            # gic500@0c000000 (DT reg 0x400000 covers both); PIDR2 0x3b read on the phone
GICR = (0x0c040000, 0x200000)           # 8 redistributors x 0x20000
TIMEBASE = 13000000                     # DT timer clock-frequency 0xc65d40
VTIMER_INTID = 27                       # DT timer <GIC_PPI 11>, the standard virtual timer
CPU_HZ = (2000000000, 2200000000)       # Cortex-A55 0x77359400, Cortex-A78 0x83215600 (DT cpu clock-frequency)
BIG_FROM = 6                            # cpu@100/cpu@101: MPIDR 0x600 and 0x700 are the two Cortex-A78s
UFS = ('mediatek,mt8183-ufshci', 0x112b0000, 0x4000)   # ufshci@112b0000 (DT size 0x2300, one 16K page); LU2 = userdata
# Optional (mkadt.py writes /chosen/mapple-toprgu): the watchdog the kernel resets the phone through. MT6855 moved it
# from MT6781's 0x10007000 to watchdog@1c007000 ("mediatek,mt6855-wdt", mt6589 register layout).
TOPRGU = 0x1c007000
