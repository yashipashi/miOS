# devonn (moto g power 5G 2023, MT6855) camera sensors: bring-up facts

V = verified (source line, DT node, stock .ko data or disassembly address). I = inferred.
Sources: `M/` = `stock/devonn-vendor/modules/`; `DT` = `stock/devonn-vendor/dt/stock.dts` (base DTB only: its
`kd_camera_hw1` node at line 6287 has no pinctrl, supplies or sensor names, and no dtbo is in the tree);
`OV` = `stock/devonn-vendor/scratch-research/mt6375-ref/mt6855_devonn_camera_overlay.dtsi` (Motorola's devonn
camera overlay from the fukiame mirror, byte-identical to `web/repos/fukiame_mt6855/arch/arm64/boot/dts/mediatek/`);
`S/` = `stock/devonn-vendor/scratch-research/web/fukiame_mt6855_imgsensor/src/` (fetched for this note from
`drivers/misc/mediatek/imgsensor/src/common/v1_1/` on branch android12-5.10. Devonn uses the **v1_1** common code
plus isp6s seninf, not `isp6s/camera_hw`, which only has imgsensor_oc.c). OV facts are V for the source. That they
match the phone's real dtbo is I, but every .ko table checked below matches the same source tree.
`.data` of `M/imgsensor_isp6s.ko` starts at file offset **0x21c48**, `.rodata` at **0x275a0** (V readelf).

## 1. Which sensor is which

| idx (IMGSENSOR_SENSOR_IDX) | DT slot / i2c dev | sensor (`camN_enable_sensor`) | role | chip ID |
|---|---|---|---|---|
| 0 MAIN | cam0, I2C_DEV_0 `mediatek,camera_main` | S5KJN1 50 MP, `mot_devonn_s5kjn1_mipi_raw` | rear wide (V OV; I role) | 0x38E1 |
| 1 SUB | cam1, I2C_DEV_1 `camera_sub` | Hynix HI1634Q 16 MP | front (V OV; I role) | 0x1634 |
| 2 MAIN2 | cam2, I2C_DEV_2 `camera_main_two` | GalaxyCore GC02M1 2 MP | rear macro (I) | 0x02E0 |
| 4 MAIN3 | cam4, I2C_DEV_4 `camera_main_three` | OmniVision OV02B10 2 MP | rear depth/bokeh (I: driver logs "Add for N3D") | 0x002B |

- `gimgsensor_sensor_list` (.data+0x1058, 48-byte entries) holds exactly these 4 entries: 0x38e1, 0x1634, 0x2e0, 0x2b
  (V). There is **no 5th sensor driver**. `cam3_enable_sensor` is commented out in OV (V). idx 3 (SUB2) is unused.
- On the back: 3 cameras (50 MP wide, 2 MP macro, 2 MP depth) and an LED flash. The front has the 16 MP. The 2 MP
  modules have no AF driver (main2af/main3af hold no devonn entry, V), so both are fixed focus. A 4th ring on the back
  would be the flash or a cosmetic ring, not a sensor (I). Which 2 MP is macro and which is depth is I: the tuning
  libs do not tell them apart (both have `_Bokeh_*`).
- The stock `imgsensor_custom_config` (.data+0x4a40, file 0x26688, 13×104 B) equals S/imgsensor_cfg_table.c:233-394
  (`CONFIG_MOT_DEVONN_CAMERA_PROJECT`) entry for entry (V dump). The pin type per sensor is:
  MAIN: MCLK, AVDD=GPIO, AVDD1=GPIO, DOVDD=REG, DVDD=REG, PDN/RST=GPIO. SUB: AVDD/DOVDD/DVDD=REG.
  MAIN2 and MAIN3: AVDD/DOVDD=REG, DVDD=GPIO. The enums are HW_ID 0 MCLK, 1 REG, 2 GPIO, 3 WL2868, and pins
  PDN1 RST2 AVDD3 AVDD1 4 VCAMAFVDD5 AFVDD6 DVDD7 DOVDD8 MCLK11 (V S/imgsensor_cfg_table.h).

## 2. Buses (V DT aliases + OV)

| bus | controller (DT) | SCL/SDA pins (I, pinfunc mode 1) | clock | devices (7-bit; the DT `reg` is ignored for sensors) |
|---|---|---|---|---|
| I2C2 | 0x11ed2000 (+DMA 0x11300180), SPI 0x192 | GPIO141/142 | 1 MHz | S5KJN1 **0x56** (write ID 0xAC), DW9800V AF **0x0C**, EEPROM0 0x50 |
| I2C4 | 0x11ed3000 (+DMA 0x11300300), SPI 0x194 | GPIO145/146 | 1 MHz | HI1634Q **0x21** (0x42), EEPROM1 **0x51** (driver 0xA2) |
| I2C8 | 0x11db3000 (+DMA 0x11300600), SPI 0x198 | GPIO153/154 | 400 kHz | GC02M1 **0x37** (0x6E), OV02B10 **0x3C** (0x78), EEPROM 0x50, 0x51 |
| I2C0 | 0x11ed0000 (+DMA 0x11300080), SPI 0x190 | GPIO137/138 | 400 kHz | AW36515 flash **0x63** |

- The write IDs are V in the disassembly: S5KJN1 `mov w9,#0xac` @0x11ff4, HI1634Q `#0x42` @0x1537c, GC02M1 `#0x6e`
  @0x19a1c, OV02B10 `#0x78` @0x174c4. S5KJN1's open() picks 0xA0 or 0xAC by a .bss flag (`csel` @0x12008). 0xA0 is
  `DEVONN_S5KJN1_EEPROM_SLAVE_ADDR` (S/mot_devonn_s5kjn1sq_otp.h:22), i.e. EEPROM0 at 0x50 (V).
- The imgsensor driver reads at 400 kHz (`mov w6,#0x190` before `imgsensor_i2c_read`, V @0x12014). Burst writes use
  `iBurstWriteReg_multi` (S5KJN1 and HI1634Q: 4-byte records, at most 1020 B per transfer).
- **Differs from the realme 8i:** GPIO141 is SCL2 here. It was the JN1's MCLK on MT6781. Do not reuse the realme pin
  constants.

## 3. Power rails: no LDO chip, GPIO-switched fixed regulators (V OV)

| net | how it is enabled | V | used by (sequence pin) |
|---|---|---|---|
| VCAMIO (DOVDD) | `regulator-fixed` gpio10-fixed: **GPIO10** high | 1.8 | all four (`camN_vcamio` → `cam0_vcamio`) |
| VCAMD parent | gpio9-fixed: **GPIO9** high | 1.1 | vin of both VCAMD0 switches below |
| cam0 VCAMD0 (DVDD) | gpio194-fixed: **GPIO194** high (vin = GPIO9 rail, so GPIO9 first) | 1.1 | S5KJN1 DVDD |
| cam1 VCAMD0 (DVDD) | gpio198-fixed: **GPIO198** high (vin = GPIO9 rail) | 1.1 | HI1634Q DVDD |
| VCAMA shared (AVDD) | gpio-fixed `cam1_vcama`: **GPIO195** high | 2.8 | HI1634Q, GC02M1, OV02B10 (`cam1/2/3/4_vcama`) |
| cam0 AVDD | pinctrl `cam0_ldo_vcama_0/1`: **GPIO205** low/high | 2.8 (I) | S5KJN1 AVDD (GPIO type) |
| cam0 AVDD1 | pinctrl `cam0_ldo_vcama1_*`: GPIO203 ("1v1 enable" comment) | ? | **never driven**: no AVDD1 step in any sequence (V) |
| AF VDD | `camera_af_hw_node` pinctrl `camaf_m1_gpio_on/off`: **GPIO199** high | 2.8 (I) | DW9800V (main_lens.c `camaf_power_on`) |

- The gpio driver maps `ldo_vcamio*` to `cam0_…` for every sensor, and `ldo_vcama*` to `cam1_…` for idx≠0
  (S/gpio.c `CONFIG_MOT_DEVONN_CAMERA_PROJECT` branch; strings `ldo_vcamio`/`ldo_vcama` are in the .ko, V). For
  idx≠0, AVDD is a regulator anyway.
- Regulator voltage quirk (V): the stock `regulator_voltage[]` (.rodata+0x75a0) is
  {0,1.0,1.1,1.2,1.21,1.22,1.5,1.8,1.804,2.5,2.8,2.9 V} with no 2.2 V entry, but the pin-state enum keeps LEVEL_2200.
  So `Vol_2800` (state 11) asks for **2.9 V** and `Vol_1100` (state 2) gets 1.1 V. On a 2.8 V fixed regulator the
  set_voltage fails, only a log line results, and the regulator is enabled anyway (I). For us every rail is just a
  GPIO.
- There is no PMIC LDO (MT6368/MT6375 VCAMx) in the camera path, and no WL2868 node: `imgsensor_hw_wl2868_open` is
  present but configured only for idx 6 (V cfg dump). The realme 8i's WL2864C on I2C2@0x29 has **no counterpart**.
- `PDN` pins: none in the sequences. cam4 has `pnd` pinctrl states on GPIO32, the same pin as its RST (V OV).

## 4. Control pins (V OV) and power-on sequences (V stock `sensor_power_sequence`, .data+0xa58)

| sensor | RST (active low; 0 = in reset) | MCLK pin → function (mode 1) | MCLK |
|---|---|---|---|
| S5KJN1 | GPIO29 | GPIO97 → CMMCLK0 | 24 MHz (V `.mclk = 24`) |
| HI1634Q | GPIO30 | GPIO100 → CMMCLK3 | 24 MHz |
| GC02M1 | GPIO31 | GPIO98 → CMMCLK1 | 24 MHz |
| OV02B10 | GPIO32 | GPIO99 → CMMCLK2 | 24 MHz |

The 24 MHz MCLK comes from topckgen `TOP_MUX_CAMTG{,2..6}` with parent `TOP_UNIVP_192M_D8` (seninf_top clocks in DT
6274, V; S/seninf_clk.c `seninf_clk_set`). The TG index for each CMMCLKn is chosen by the userspace HAL. CMMCLKn ↔
CAMTG(n+1) is I.

Each step is followed by its delay in ms (`mdelay(pin_on_delay)`, S/imgsensor_hw.c:300). Power-off walks the same
list in reverse with state 0 and no delays (V: every off field is 0 in the dump).
Names below: AVDD = the rail of §3, DOVDD = GPIO10, DVDD = GPIO9+194 (JN1) or GPIO9+198 (HI1634Q).

| sensor | sequence (pin, state, delay ms) |
|---|---|
| S5KJN1 | RST low 1 → DOVDD 1.8 V 1 → DVDD 1.1 V **0** → AVDD (GPIO205) high 1 → RST high 1 → MCLK on **9** |
| HI1634Q | MCLK on 1 → RST low 1 → DOVDD 0 → AVDD (GPIO195) 0 → DVDD 1.1 V (GPIO198) 1 → RST high **5** |
| GC02M1 | RST low 1 → MCLK on 2 → DOVDD 1 → AVDD (GPIO195) 1 → RST high 2 |
| OV02B10 | RST low 1 → DOVDD 1 → AVDD (GPIO195) **9** → RST high 2 → MCLK on 0 |

- The source has `DVDD,1100,1` for JN1 under `ENABLE_MOT_MT6855_DEVONN`. The stock build has delay 0 (V dump), so that
  define was off.
- MCLK pinctrl is suspicious (I, from OV): `pinctrl-names` lists 35 names but there are only 33 `pinctrl-N`
  (`cam1_ldo_vcamd_0/1` has no state). From index 13 on, every name is bound to the state two places earlier. So
  "camN_mclk_4mA" (the enable state, S/mclk.c `MCLK_STATE_ENABLE_4MA`) really selects the **8 mA** CMMCLK state, and
  "camN_mclk_off" leaves the pin in CMMCLK mode. Only the gating stops the clock. Harmless: we mux the pins ourselves.

## 5. Sensor data (V source `S/`, constants V in the .ko where an address is given)

| | S5KJN1 | HI1634Q | GC02M1 | OV02B10 |
|---|---|---|---|---|
| chip ID read | 0x0000 (hi), 0x0001 (lo), 16-bit reg addr, 8-bit reads | 0x0716/0x0717, 16-bit addr | 0xF0/0xF1, 8-bit addr | "0x0200"/"0x0300" sent as 2 bytes (see note) |
| reg/data width | 16/16 (tables), 16/8 single writes | 16/16 | 8/8 (stored as u16 pairs) | 8/8, paged via 0xFD |
| PHY / lanes | D-PHY (`MIPI_OPHY_NCSI2`), **4** | D-PHY (`MIPI_OPHY_CSI2`), **4** | D-PHY, **1** | D-PHY, **1** |
| Bayer (first pixel) | 4CELL_Gb (binned modes: Gb, I) | Gr | R (RGGB) | R (RGGB) |
| bits | RAW10 (I) | RAW10 (V: rate comment `828*4/10`) | RAW10 (I) | RAW10 (I) |
| mirror | IMAGE_HV_MIRROR | NORMAL | n/a | IMAGE_HV_MIRROR |
| stream on/off | 0x0100=01/00 (8-bit), then polls 0x0005 until ≠0xFF | 0x0B00=0x0100/0x0000, 10 ms | 0xFE=00, 0x3E=0x90 (end of mode table) | 0xFD=03, 0xC2=01/00 |

OV02B10 ID note: the driver sends {0x02,0x00} and reads 1 byte, then {0x03,0x00} and reads again, expecting 0x00 and
0x2B (`cmp w8,#0x2b` @0x17558, V). For an 8-bit sensor the plain form is page 0 (0xFD=0) and reads of 0x02 and 0x03
(I).

### First bring-up mode for each sensor

| sensor | mode (driver name) | out WxH | line_length | frame_length | pclk | mipi_pixel_rate → lane rate | fps |
|---|---|---|---|---|---|---|---|
| S5KJN1 | custom2 | 2040×1536 (2×2 binned) | 4800 | 2082 | 600 M | 320 Mpx/s → ~800 Mb/s/lane ×4 (I) | 60 |
| HI1634Q | preview (all modes the same) | 2320×1740 | 5840 | 3651 | 640 M | 331.2 Mpx/s → 828 Mb/s/lane ×4 | 30 |
| GC02M1 | preview | 1600×1200 | 2192 | 1276 | 84 M | 67.2 Mpx/s → ~672 Mb/s ×1 (I) | 30 |
| OV02B10 | preview | 1600×1200 | 448 | 1221 | 16.5 M | 66 Mpx/s → ~660 Mb/s ×1 (I) | 30 |

The constants are V in the disassembly: 4800 `#0x12c0` @0x14a8c, 3651 @0x15454, 5840 @0x159ec, 1276 @0x19bfc, 2192
@0x19eec and 1221 @0x17670. The JN1's other modes are 4080×3072@30 (preview/cap/video, 494.4 Mpx/s), 2040×1536@120
(hs_video) and 8160×6144@10 (custom1).

### Register tables in `M/imgsensor_isp6s.ko` (little-endian u16 {addr,data} pairs; V dump against the source)

| table | symbol (section+off) | file offset | bytes / pairs | source match |
|---|---|---|---|---|
| JN1 pre-init (code) | `sensor_init()`: 0x6028=0x4000, 0x0000=0x0001, 0x0000=0x38E1, 0x001E=0x0005, 0x6028=0x4000, 0x6010=0x0001, **5 ms**, 0x6226=0x0001, **10 ms** | n/a (code) | 8 writes | V source s5kjn1mipiraw_Sensor.c:686; I in the .ko (inlined) |
| JN1 init | `sensor_init_setting_array` .data+0x3804 | 0x2544c | 120 / 30 | = settings/s5kjn1_init.h |
| JN1 2040×1536@60 | `custom2_setting_array` .data+0x3398 | 0x24fe0 | 1108 / 277 | = s5kjn1_2040x1536_60fps.h |
| JN1 4080×3072@30 | `preview_setting_array` .data+0x19a0 | 0x235e8 | 1108 / 277 | GitHub copy has 279 pairs: **use the .ko** |
| JN1 2040×1536@120 | `hs_video_setting_array` .data+0x269c | 0x242e4 | 1108 / 277 | = 2040x1536_120fps.h |
| HI1634Q init | `mot_devonn_hi1634q_init_setting` .data+0x3a7c | 0x256c4 | 2752 / 688 | = sensor_settings.h |
| HI1634Q 2320×1740 | `mot_devonn_2320x1720_30fps_setting` .data+0x3918 | 0x25560 | 328 / 82 | = (starts 0x0B00=0, ends 0x1600=0x0400) |
| GC02M1 init | `addr_data_pair_init_gc02m1` .data+0x46fc | 0x26344 | 800 / 200 | GitHub copy has 199: **use the .ko** |
| GC02M1 preview | `addr_data_pair_preview_gc02m1` .data+0x4678 | 0x262c0 | 8 / 2 | {FE=00, 3E=90} |
| OV02B10 init | `addr_data_pair_global` .rodata+0x7340 | 0x2e8e0 | 416 / 104 | = source |
| OV02B10 preview | code: FD=01, 0E=02, 0F=1A, 14=00, 15=01, FE=02 | n/a (code) | 6 writes | V source ov02b10 Sensor.c:678 |

Use the order of the source's open(): sensor_init, then the mode setting, then shutter/gain, then streaming_control(1).
`.rela` for .data is section 35 (`.rela.data.gimgsensor_mutex`). None of these arrays contain pointers.

## 6. SENINF / CSI (the userspace HAL configures it)

- Blocks (V DT): seninf_top/seninf1..8 at 0x1a004000..0x1a00b000 (0x1000 each); `seninf_n3d_top` (IRQ SPI 0x87). Power
  domains `<0x0b 0x09>` (+`0x0b 0x0f` for seninf_top). Clocks CAMSYS_SENINF_CGPDN, TOP_MUX_SENINF{,1,2,3},
  TOP_MUX_CAMTG1..6. The MIPI RX analog block is at **0x11C80000**, length 0x10000 (V S/seninf_cfg.h). The DT has 4
  CSI efuse words at efuse +0x1b4..0x1c0 (V DT 4585).
- **Which CSI port each sensor uses is not in the kernel.** `imgsensor_isp6s.ko` has no "csi"/port strings (V). The
  seninf registers are mmapped and programmed by `libcam.halsensor`/`libcameracustom.so` (the `SensorCSI` port table
  in camera_custom_imgsensor_cfg). Those libs are only dangling symlinks here (`scratch-dl/vx/lib64/`). A likely
  layout is JN1 on CSI0 (4 lanes), HI1634Q on CSI1 (4 lanes), and the 1-lane 2 MPs on CSI2A/CSI2B or split halves (I,
  unconfirmed).
- `cam1_pin_mipi_switch_*` = "gpio" in OV, but there are no `cam_mipi_switch_*` pinctrl states, and
  `platform_power_sequence` is empty (`{NULL}`, in .bss). So there is no MIPI switch (V).

## 7. AF actuators and EEPROMs

| sensor | actuator | bus / addr | init / move | power |
|---|---|---|---|---|
| S5KJN1 | Dongwoon **DW9800V** (`MOT_DEVONN_DW9800VAF`, the only devonn AF driver in `M/mainaf.ko`) | I2C2 **0x0C** (0x18>>1; V `mov #0xc` in moveAF @mainaf 0x1814) | 02=01, 02=00, wait 1 ms, 02=02, 06=80, 07=62. Position: reg 0x03 + 2 data bytes MSB first (V source; 10-bit range I) | GPIO199 high (no `camaf_m1_pmic` supply in DT) |
| others | none: main2af/main3af/subaf have no devonn entry (V nm) | | | |

EEPROMs (V OV): 0x50 on I2C2 (JN1 OTP: AF/AWB/LSC/PDAF, read by the sensor driver at 0xA0), 0x51 on I2C4 (HI1634Q,
0xA2), 0x50 and 0x51 on I2C8. The OV02B10 also keeps OTP inside the sensor (`mot_devonn_ov02b10mipiraw_otp.c`).

## 8. Flash: AW36515 (V OV, `M/flashlights-aw36515.ko`, mt6375-ref/flashlights-aw36515.c)

- I2C0 (0x11ed0000) at **0x63**, 400 kHz. The DT node `flashlights_aw36515` has channel@1 (type 0, ct 0, part 0). A
  second node, `awinic,aw36518`, has no driver module.
- **No enable or strobe GPIO:** the driver and the .ko have no gpio/pinctrl references (V strings), so HWEN is
  hard-wired and the device is purely I2C. Registers: 0x01 enable (LED1 torch 0x09, flash 0x0D), 0x03/0x04 flash
  level, 0x05/0x06 torch level, 0x07 boost config (bit 7 soft reset), 0x08 timing, 0x0A/0x0B flags.

## 9. Compared with the realme 8i port (`kernel/mediatek/common/bsd/dev/mtk_cam.c`, `mtk_cam_ldo.h`, `mt6781_cam.c`)

| | realme 8i (MT6781) | devonn (MT6855) |
|---|---|---|
| JN1 bus/addr | I2C4 0x2d (0x5a) | **I2C2 0x56 (0xAC)** |
| rails | WL2864C LDO chip I2C2@0x29, LDO7/2/3/5 | **GPIO10 (IO), GPIO9+194 (D), GPIO205 (A), GPIO199 (AF)** |
| RST / MCLK | GPIO20 / GPIO141 | **GPIO29 / GPIO97 (CMMCLK0)** |
| JN1 delay MCLK→ID | 2+10 ms | 9 ms in the sequence (add margin) |
| ID | 0x38E1 at 0x0000 | same (V) |

What carries over: the "step 0 read-only / step 1 power-ID-off" structure, the 24 MHz MCLK source check (now topckgen
CAMTG mux to UNIVP_192M_D8), and reading back every pin. A rail check through an LDO chip is not possible here:
instead read the GPIO data-out bits for pins 9, 10, 194, 195, 198, 205 and 199.

## Open questions that need the phone

1. The live DT: dump `/proc/device-tree/soc/kd_camera_hw1` (or pull `dtbo_b`) to confirm OV is what the phone runs,
   including the shifted mclk pinctrl names.
2. The CSI port and the MCLK TG per sensor. Pull `vendor/lib64/mt6855/libcameracustom.so` (and libcam.halsensor.so)
   from the phone, or read SENINF_TOP mux, SENINF_CSI and CAMTG mux registers while stock Android streams each camera.
3. AVDD of cam0 (GPIO205) and the meaning of GPIO203: measure, or check that the JN1 answers its ID with only GPIO10,
   9, 194, 205, RST and MCLK up.
4. Which 2 MP sensor is macro and which is depth (cover each lens and stream it), and the JN1 output order in binned
   mode (Gb assumed).
5. The default pinmux of the I2C2/4/8 pads (GPIO141/142, 145/146, 153/154) after LK. Are they already mode 1?
6. Whether the JN1's 0x0005 frame counter goes ≠0xFF with our MCLK. The driver spins forever on it.
