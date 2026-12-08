# MT6855 (devonn) thermal: SoC, board and battery temperatures, then throttling

V = verified (file:line, DT line or binary check). I = inferred. Nothing here was run on the phone.
Sources: Motorola MT6855 kernel mirror github.com/fukiame/android_kernel_motorola_mt6855 (android12-5.10). The files were fetched
on 8 Dec 2026 into `stock/devonn-vendor/scratch-research/web/fukiame_mt6855_thermal/` (**T/** below): soc_temp_lvts.{c,h},
thermal_interface.{c,h}, board_temp.c, pmic_temp.c, charger_cooling.c, mtk_battery.c, mtk_battery_table.h, mtk_charger.{c,h},
supply_Kconfig, mt6855-clk.h, clk-mt6855{,-bus}.c and moto-mgk_64_k510-devonn.config. **R/** = `stock/devonn-vendor/scratch-research/mt6375-ref/`.
**DT** = `stock/devonn-vendor/dt/stock.dts`. This is the base DTB only: the devonn overlay (R/mt6855-devonn-common-overlay.dtsi,
R/devonn-charger.dtsi) adds thermal-ntc4..8, the ap_ntc trips and the charger values.

## 0. Answer in short

- LVTS on MT6855 has **two domains and six controllers with 21 sensors**. It is a different block from MT6781's 0x1100b000, with a
  different slope, a different device init and manual RC calibration. MT6781's code can only be reused for its structure.
- **LK probably sets LVTS up already.** The stock driver first checks `LVTSSPARE0 == 0x555` ("LK init LVTS"). If the magic is
  there, it skips all hardware init and only reads the MSR registers (V T/soc_temp_lvts.c:988-1011, 1048-1068; the string
  `"%s, LK init LVTS"` is in stock `modules/soc_temp_lvts.ko`, V). XNU never clears the magic, so step 0 can find out by reading only.
- **The MCUPM firmware publishes temperatures in SRAM.** The firmware-side thermal code (CATM/JATM) posts per-CPU and GPU
  temperatures and its own limits in the "therm_sram" at **0x114000** (DT 1485-1489, T/thermal_interface.h:9-32). This should be
  readable with no setup at all (I: who writes it, and whether it runs without Android's thermal_core, are to be checked).
- **Battery temperature** = the MT6375 BATON pin, read by the MT6375 *auxadc* on I2C address **0x64** (HK2). That is not the
  charger ADC our driver uses at 0x34. Pull-up 24 kOhm to VBIF, a 10 kOhm NTC, a 23-point table (section 3).
- **Board NTCs** ap_ntc/ltepa/nrpa = one 32-bit MMIO read each at **0x1c8050d4/d8/dc** (PMIF "TIA" data), with a 100 kOhm NTC
  table in the DT. thermal-ntc4..7 (eMMC/MD, charger, flash, WLC) need MT6363 AUXADC over SPMI.

## 1. LVTS on MT6855

**Hardware (V DT 2000-2011):** `mediatek,mt6855-lvts`, reg[0] **0x10315000** (+0x1000) = AP domain (domain index 0), reg[1]
**0x10316000** = MCU domain (index 1). The driver maps resource *i* to domain *i* (V T/soc_temp_lvts.c:1283-1309). The IRQs are
GIC SPI 0xda (AP) and 0xdb (MCU). Clock `<&infracfg_ao 0>` = CLK_IFRAO_THERM (V T/mt6855-clk.h:200), an infra_ao gate at
**bit 10** of set 0x10001080 / clr **0x10001084** / sta 0x10001090 (V T/clk-mt6855-bus.c:22-26, 99-100). This is the same bit
as MT6781 (mt6781_cpufreq.c:597). Resets `<&infracfg_rst 0>,<1>`: ti,syscon-reset at infracfg 0x1020e000. Reset 0 (AP) =
assert 0x1020ef50 bit 23, deassert 0x1020ef54 bit 23. Reset 1 (MCU) = 0x1020ef20 / 0x1020ef24 bit 12 (V DT 3680-3689).

**Controllers** (V T/soc_temp_lvts.c:3913-4093). Controller base = domain base + addr_offset (GET_BASE_ADDR,
T/soc_temp_lvts.h:27-29). The zone column is the thermal zone in the DT that reads the sensor (V DT 1492-1635, with
sensor id = 1 + TS index, V T/soc_temp_lvts.c:183-230).

| ctrl | phys base | sensors (MSR0..) | DT zone | tc_speed | dominator |
|---|---|---|---|---|---|
| MCU_CTRL0 | 0x10316000 | TS1_0..1_3 | cpu_big1..4 | 10 us | point 3 |
| MCU_CTRL1 | 0x10316100 | TS2_0..2_3 | cpu_little1..4 | 118 us | point 2 |
| MCU_CTRL2 | 0x10316200 | TS3_0..3_3 | cpu_little5..8 | 118 | point 3 |
| AP_CTRL0 | 0x10315000 | TS4_0, 4_1 | gpu1, gpu2 | 118 | point 1 |
| AP_CTRL1 | 0x10315100 | TS5_0..5_3 | soc1..soc4 | 118 | point 3 |
| AP_CTRL2 | 0x10315200 | TS6_0..6_2 | md1..md3 | 118 | point 2 |

Sensor id 0 = `soc_max` = the maximum of all of them (V :217-230). All six use hw_filter LVTS_FILTER_1, hw_reboot_trip_point
**113500** mC and coefficient a = **-250460**, CALI_NT. The stock .ko has the constant 32 times and 113500 23 times (V, byte
count over the binary). MT6855 has 2 A78 + 6 A55 cores, but the DT names 4 "big" sensors. Which sensor sits over which core
is not given (I: MCU_CTRL0 covers the A78 pair).

**Registers per controller** (V T/soc_temp_lvts.h:292-384). MONCTL0 0x000 (0x200 | mask = sensing on), MONINT 0x00C, MSRCTL1 0x03C,
TSSEL 0x040 (0x13121110), CALSCALE 0x048 (0x300), LVTS_ID 0x04C, LVTS_CONFIG 0x050 (device access: bit 24 busy, bit 25 sensing),
EDATA00..03 0x054-0x060, **MSR0..3 0x090-0x09C (bits 15:0 raw, bit 16 valid)**, RDATA0 0x0B0, PROTCTL 0x0C0, PROTTC 0x0CC,
CLKEN 0x0E4, **SPARE0 0x0F0** (LK magic `0x555` in bits 11:0, V soc_temp_lvts.h:12).

**Raw to temperature** (V T/soc_temp_lvts.c:92-103, lvts_raw_to_temp_v1):
`mC = ((-250460 * raw) >> 14) + golden * 500 + 250460`. The shift is arithmetic on a signed product. raw == 0 means invalid (:157-160).
Inverse (for PROTTC): `raw = ((golden*500 + 250460 - mC) << 14) / 250460` (:105-114).

**Efuse** (V DT 4558-4582, T/soc_temp_lvts.c:1218-1264, 3955-4000). `efuse@11c10000` "mediatek,devinfo", plain MMIO with
**no clocks or power domain in the node**. Cell e_data1 = 0x11c101d0, 16 bytes (words 0-3). Cell e_data2 = 0x11c102f8, 80 bytes
(words 4-23); 24 words in total (num_efuse_addr). Decode: **golden = w0[31:24]** (0.5 C units; all-zero efuse falls back to 60 /
count_r 35000 / count_rc 2750, :1117-1150). count_r(TS1_0..3) = w1[31:16], w1[15:0], w2[31:16], w2[15:0], and in the same way
TS2 = w3,w4, TS3 = w5,w6, TS4 = w7, TS5 = w8,w9, TS6_0/1 = w10 and TS6_2 = w11[31:16]. count_rc per controller =
w13..w18[23:0] (MCU0, MCU1, MCU2, AP0, AP1, AP2).
Reading only needs `golden`. The calibrated count data are already in each controller's EDATA after LK init (the driver reads
them back, :1014-1046). Whether non-secure EL1 can read 0x11c10000 is I. MT6781's port got its devinfo from the LK atag and
boot-args instead; check it in step 0.

**Full init, only needed if the magic is missing** (V :1048-1115). Ungate the clock. Assert and deassert both resets. For each
controller: CLKEN = 1, then device writes through LVTS_CONFIG. A write is `0xC1030000 | reg<<8 | val` (DEVICE_WRITE); wait for
bit 24 to clear. The writes: reset 0xFF=0xFF, read back the ID (LVTS_ID[7:0] must be **0x81 + controller index 0..5**, :332-353),
then the v5 sequence (:1604-1620): 03=00, 04=20, 05=00, 07=A6, 0C=FC, 0A=8C, 09=8D, 08=F1. Then **manual RC calibration v5**
(:1727-1846): per sensor, select it, single mode, kick, read count_rc_now. If it is 0 or more than 6.1 % off the efuse count_rc,
use the efuse value. EDATA[j] = (count_rc_now * count_r) >> 14 (:1849-1869). Then sensing off (MONCTL0 = 0x200), wait idle
(MSRCTL1 bits 10/7/0), init_controller_v4 (:1900-1918: device "low power single mode", TSSEL 0x13121110, CALSCALE 0x300,
polling speed and filter from tc_speed), MONCTL0 = 0x200 | ((1<<n)-1), and arm the HW reboot.

**HW over-temperature reset** (V :884-952). Per controller: PROTCTL selects the dominator, `((d<<2)+2)<<16`. PROTTC = raw(113.5 C),
then the stage-3 interrupt is enabled. Linux arms this **even on the LK-init path** (:1061-1065). In our port nobody does that
unless LK already did (I). Step 0 reads PROTCTL/PROTTC/MONINT to check.

**Firmware-side readings, read only** (V T/thermal_interface.h:9-32, .c:324-334, 655-700, DT 1485-1489, 1897-1899). therm_sram
0x114000 (0x400 bytes): +0x00 + 4*cpu = CPU *n* temperature (s32 mC); +0x60 predicted; +0x100/104/108 TTJ for CPU/GPU/APU
(Linux's defaults are 95000, :1739-1745); +0x180 GPU temperature, +0x184 GPU limit freq, +0x188 GPU current freq; +0x200..0x208
CPU limit freq per cluster; +0x210 current freq; +0x220.. max temperature per cluster; +0x260 limit OPP. eas_info:
csram 0x11bc00 + 0x1208/0x120c/0x1210 = per-cluster thermal limit, in the same CSRAM our cpufreq-hw driver already reads
(0x11bc10). The writer is the CPU/GPU thermal firmware ("MCUPM keeps its own limits", mt6855_cpufreq.c:30) (I). Without Android's
`thermal_core` daemon (vendor bin/thermal_core, init.thermal_core.rc in vendor-files.txt) the TTJ words may never be set (I).

## 2. Compared with our MT6781 LVTS code (kernel/mediatek/mt6781/osfmk/arm64/mt6781_cpufreq.c:595-830)

| | MT6781 (ours) | MT6855 |
|---|---|---|
| base | 0x1100b000, 3 ctrl at +0/+0x100/+0x200 (:596) | 2 domains 0x10315000 / 0x10316000, 3 ctrl each |
| sensors | 9 (4, 2, 3) (:615-617) | 21 (4, 4, 4, 2, 4, 3) plus soc_max |
| clock | INFRA CG clr 0x10001084 bit 10 (:597, 688) | **same bit** (V above) |
| reset | INFRA_RST0 0x10001120/0x10001124 bit 0 (:598-599, 689-692) | infracfg 0x1020ef50/54 bit 23, 0x1020ef20/24 bit 12 |
| device ID | 0x81 + tc (:693) | 0x81 + tc, tc = 0..5 in enum order (MCU0 = 0x81 .. AP2 = 0x86) |
| device init | v4 list plus auto RCK (:701-706) | v5 list (08=F1, 0A=8C, 0C=FC), **manual** RCK with efuse count_rc |
| EDATA | count_r as is (:708-710) | (count_rc_now * count_r) >> 14 |
| slope | -204650 (:641-644) | **-250460** |
| calibration | atag devinfo idx 112 / boot-args (:618-676) | efuse 0x11c101d0 w0[31:24] and 24 words |
| HW reset | PROTTC on dominator 1, TOPRGU 0x10007030 bit 18 (:756-830) | dominator per controller; TOPRGU still 0x10007000 (DT 3333) |

**Reusable:** the device-write helper `0xC1030000 | reg<<8 | val` (the same encoding: DEVICE_WRITE = bits 31, 30, 24, 17, 16,
T/soc_temp_lvts.h:342), MONCTL/TSSEL/CALSCALE/MSR offsets, the MSR read loop and range check, the raw/mC formulas with *a*
as a parameter, therm_hw_arm's TOPRGU check (the RGU address and bit 18 still need checking on MT6855: I), and the policy loop.
**Not reusable unchanged:** the base address, sensor tables, slope, init list (applying MT6781's init list would write
TSFM/TSV2F values meant for another device revision) and the auto-RCK path.

## 3. Battery temperature through the MT6375

**Channel** (V DT 793-807). `mtk_gauge` io-channels "bat_temp" = `<&mt6375_auxadc 1>` and "vref" = `<&mt6375_auxadc 4>`. The
auxadc channel order is BATSNS 0, **BATON 1**, IMP 2, IMIX_R 3, **VREF 4**, BATSNS_DBG 5 (V R/mt6375-auxadc.c:127-134, matching
the DT indices ptim 2 / ptim_r 3 / vref 4).
**Registers** (V R/mt6375-auxadc.c:40-56, 153-198; bank mapping R/mt6375.c:20-25, 66-80). 0x4xx = HK2 = I2C **0x64**, 8-bit
register = the low byte.
1. Write `0x38` (AUXADC_RQST0) = **0x08** (BATON) or **0x10** (VREF).
2. Wait 1 ms, then poll `0x09` (BATON, OUT_CH3+1) or `0x0B` (VREF, OUT_CH11+1) until **bit 7** (ADC_OUT_RDY) is set, up to 11 ms.
3. Read 2 bytes little endian from `0x08` (BATON) or `0x0A` (VREF). The value is `raw & 0xFFF`.
4. `mV = raw * 2760 / 4096` for both (V :278-301).
No other setup is needed: the stock probe only resets HK_TOP (0x30F) and handles IRQs (V :695-699). Our I2C transfer
(`mios_i2c_xfer_bus`) already works for 0x34 and 0x4E, so a different 7-bit address on the same bus should also work (I).
**NTC math** (V T/mtk_battery.c:932-1000; T/mtk_battery_table.h:450-512):
`R_ntc = 24000 * V_baton / (V_bif - V_baton)` with RBAT_PULL_UP_R = 24000 (devonn's DT doesn't override it, V DT 830-850).
V_bif is the measured VREF channel. Use **RBAT_PULL_UP_VOLT = 1840 mV** if VREF can't be read (V DT 845). Then interpolate
linearly in fg_temp_table. devonn does **not** set CONFIG_CANCUNF_BATTERY_NTC (default n, V T/supply_Kconfig:1145-1149; absent
from T/moto-mgk_64_k510-devonn.config), so the table is the generic 10 kOhm one at :494-518: -40 195652, -35 148171, -30 113347,
-25 87559, -20 68237, -15 53650, -10 42506, -5 33892, 0 27219, 5 22021, 10 17926, 15 14674, 20 12081, **25 10000**, 30 8315,
35 6948, 40 5834, 45 4917, 50 4161, 55 3535, 60 3014, 65 2588, 70 2227 (C, Ohm). The result is clamped to -40..70.
Stock also subtracts I_bat x (COM_R_FG_VALUE 0 + COM_FG_METER_RESISTANCE 0x46 = 70 mOhm) from V_baton (V mtk_battery.c:1040-1075,
DT 840-841). That is a few mV, about 0.1 C (I), and can be skipped.
**Sanity at 25 C** (I): R = 10 k with VBIF 1.84 V gives V_baton = 1840 * 10/34 = 541 mV, raw about 803.
`RG_BATON_ANA_MON0` 0x388 (HK1, I2C 0x4A, reg 0x88) bit 1 = AD_BATON_UNDET, i.e. no battery (V R/mt6375-gauge.c:97-98, 3085-3090).

**Charger ADC alternative (I).** Our existing `adc()` (PMU 0x34) has ch 8 TEMPJC (charger die: C = raw - 56), ch 9 VREFTS and
ch 10 TS, 1.25 mV/LSB, with results at 0xB8/0xBA/0xBC (V R/adc.h, R/mt6375-adc.c:22-26, 87-125). The stock charger's io-channels
don't include 9 or 10 (V DT 666). Whether TS is wired to the battery NTC is unknown, so prefer BATON. TEMPJC is still a cheap
charger-hotspot reading.

**Board NTCs** (V DT 1387-1411, overlay R/mt6855-devonn-common-overlay.dtsi:385-1442, 1613-1657; T/board_temp.c:85-138, 164-210, 236-340):
- thermal-ntc1 (**ap_ntc**) = 0x1c8050d4 "TIA DATA T0"; ntc2 (ltepa/pa_therm1) = 0x1c8050d8 (T1); ntc3 (nrpa) = 0x1c8050dc (T2).
  This is one `readl`: bit 15 valid, bits 17:16 pull-up select (0 = 100k, 1 = 30k, 2 = 400k), data bits 14:0.
  `v = data * 184000 >> 15` (units of 10 uV; pull-up voltage 184000 = 1.84 V); `R = v * Rpu / (184000 - v)`. Then interpolate
  the DT table (pairs of mC and Ohm, -40..125 C in 1 C steps, a 100 kOhm NTC: 25000 maps to 100000, V DT 1392). 0 means not
  sampled yet (stock retries 3 x 3 ms). This sits next to the PMIF (spmi@1c804000, V DT 2419-2421). That PMIF hardware polls the
  PMIC AUXADC is I. It needs no SPMI work from us, only the PMIF clocks that our SPMI driver already relies on.
- thermal-ntc4..7 = MT6363 AUXADC VIN2 (MD/"emmc_therm"), VIN3 (charger "chg_ntc"), VIN4 (flash "mtktsflashlight") and
  VIN5 (WLC), with 100k pull-ups (overlay :39-57, 913-1442). That is an IIO read over SPMI through mt6363-auxadc (not fetched).
  It is doable later through our SPMI path (I), but not "simple".
- PMIC die temperatures (mt6363_temp/mt6369_temp, DT 1413-1431) also go through those AUXADCs. They are low priority.

## 4. Stock thermal policy (to set our limits)

- **SoC:** soc_max critical **113.5 C** (V DT 1500-1506). The LVTS HW reboot is also 113.5 C on every controller (V above). The
  firmware's TTJ default is **95 C** for CPU, GPU and APU, min TTJ 63 C (V T/thermal_interface.c:1739-1745). The DT has no
  passive CPU/GPU trips (V: every LVTS zone is polling-delay 0 with no trips). Android's CPU/GPU throttling lives in
  vendor/etc/thermal/thermal_policy_0x.conf, read by thermal_core (V file names in vendor-files.txt). **Those files are not in
  the tree** (scratch-dl/vx/etc/thermal is empty). They have to be pulled from the stock vendor partition.
- **ap_ntc charging cooling** (V R/devonn-charger.dtsi:235-332): polled every 5 s (3 s while passive), trips 40..48 C in 1 C
  steps (2 C hysteresis) mapping to charger_cooler states 1..9 = charge current limit **2.7, 2.2, 2.0, 1.8, 1.6, 1.2, 0.9, 0.6,
  0.3 A** (mmi,thermal-mitigation; CONFIG_MOTO_THERMAL_CHARGER_STATE_NUM=10, V devonn config:100-101).
- **Battery JEITA** (V DT 7080-7101). T4 50 C (47 to leave), T3 45 C (39), T2 10 C (16), T1 0 C (6). CV above T4 / T3-T4 =
  4.24 V, T2-T3 4.34 V (overlay battery_cv 4.48 V, V devonn-charger.dtsi:16), T1-T2 4.24 V, below T1 4.04 V.
  **min_charge_temp 0 C (+6), max_charge_temp 50 C (-3)**.
  Motorola's own zones `mmi,mmi-temp-zones` (V devonn-charger.dtsi:44-48), read as <upper C, CV mV, normal mA, max mA> (I):
  ≤0: 4200/1000/0; 0-10: 4250/3000/1000; 10-15: 3000/3000; 15-45: 4000/4000; 45-60: 4200 mV, 4000/0; above 60: no charge.
- The gauge stops GM3.0 below -50 C (BATTERY_TMP_TO_DISABLE_GM30, V mtk_battery_table.h:201). The thermal power-off algorithm
  is on (CONFIG_MOTO_THERMAL_POWER_OFF_ALGO=y, V). Its battery shutdown temperature is not in what we have (I: typically 60-68 C).

## 5. Step plan

**Step 0: read only, one USB-link command or boot-time printf, no writes.**
1. Read 0x10001090; bit 10 set means the LVTS clock is gated. If it is gated, **don't touch 0x10315000/0x10316000** (a bus
   hang risk), report it and stop.
2. For each of the 6 controllers: SPARE0 (expect 0x555 if LK initialised it), LVTS_ID, MONCTL0 (expect 0x20f / 0x203 / 0x207),
   MSR0..3 (bit 16 valid), EDATA0..3, PROTCTL, PROTTC, MONINT (is the HW reboot armed?).
3. Efuse 0x11c101d0..0x11c101dc and 0x11c102f8..0x11c10344. Print golden = w0>>24 and compute mC per sensor with a = -250460.
   Check it against expectations: idle at 30-50 C, all within about 5 C of each other.
4. CSRAM 0x114000..0x1142ff (CPU temperatures, TTJ, limits) and 0x11ce08..0x11ce10. Compare the CPU temperatures with the LVTS
   numbers. If they agree and update, the firmware path works.
5. TIA 0x1c8050d4/d8/dc, converted with the 100k table.
6. MT6375: BATON + VREF on I2C 0x64 (this needs writing RQST0 = request a conversion, the same class of write as the ADC
   one-shot we already do), TEMPJC on 0x34. Log °C, with the phone at room temperature, then warmed in the hand.

**Step 1: a thermal service** (new `kernel/mediatek/common/.../mt6855_thermal.c` that exports
`mt6855_therm_soc_max_mc()`, `_gpu_mc()` and `mios_battery_temp_decic()`).
- With magic or valid MSRs: read only. Otherwise, behind `mi_therm=2`, run the full v5 init from section 1. Keep `mi_therm=0`
  as the default until step 0 passes.
- Arm the LVTS HW reset (PROTTC at 110-113.5 C, the same as stock) once the readings are sane, as therm_hw_arm does
  (mt6781_cpufreq.c:756-830). Check TOPRGU on MT6855 first.
- Battery: `devonn_battery.c` fills `*temp_decic` and `*temp = true` (devonn_battery.c:248-249) from BATON. Plug in
  `mios_battery_temp_decic()` for mtk_torch.c (it already uses 45 C off / 40 C back on, mtk_torch.c:60-61, the same as JEITA T3).

**Step 2: throttling hooks.**
- CPU (mt6855_cpufreq.c, gCap per domain): on soc_max (or max(cpu_big*)) at **85 C or more**, one row lower per sample; below
  80 C, one row up per second; at **95 C or more** (the firmware TTJ), the floor row of both domains. This is the MT6781 policy
  (mt6781_cpufreq.c:48-50). The MCUPM limits stay in force on top of it (I).
- GPU: use gpu1/gpu2 (or CSRAM 0x180). Lower the GPUEB OPP ceiling at 85 C and go to the lowest OPP at 95 C. The ceiling is set
  through the GPUFREQ mailbox (PVRGPUEB.inc). Which command sets a limit is to be found (I).
- Charging (devonn_battery.c charge_policy): no charging below 0 C or at 50 C and above (back on at 6 C / 47 C); 0-10 C: ICHG
  1000 mA and CV 4.25 V; 45-50 C: CV 4.24 V. Optionally use ap_ntc: 40-48 C steps ICHG down 2.7 A to 0.3 A as stock does.
- Shutdown: soc_max ≥ 110 C, or battery ≥ 60 C for 3 consecutive reads → orderly halt. The LVTS HW reset at 113.5 C is the
  backstop.

**Open items:** pull vendor/etc/thermal/*.conf for the stock CPU/GPU trip tables. Confirm LK's LVTS magic and whether EL1 can
read the efuse. Fetch mt6363-auxadc (drivers/iio/adc/mt635x-auxadc.c) if the eMMC/charger/flash NTCs are needed.
