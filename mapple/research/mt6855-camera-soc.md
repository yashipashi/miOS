# MT6855 (devonn) camera, SoC side: raw Bayer from CSI-2 to DRAM without the ISP

Research note, 8 Dec 2026. No phone access was used; nothing here has been tried on hardware.
**V** = verified (source file:line, DT line, or disassembly address). **I** = inferred.

Source shorthands:
- `DT` = `stock/devonn-vendor/dt/stock.dts`
- `K` = `stock/devonn-vendor/scratch-research/web/fukiame_mt6855_cam/`: raw files from fukiame/android_kernel_motorola_mt6855 @417078a
- `P2` = `K/drivers/media/platform/mtk-isp/camsys/isp7_1/cam/mtk_csi_phy_2_0/`. This is MediaTek's V4L2 SENINF driver for **MT6879**, not MT6855. It is used only where its layout matches MT6855 at points we can check.
- `MOD` = `stock/devonn-vendor/modules/`

## 0. Answers

| Question | Answer |
|---|---|
| Does CAMSV exist on MT6855? | **Yes.** Six instances, camsv2..camsv7 at 0x1a092000..0x1a097000 (DT 6430-6481). camsv0/1 ("CAMSV_TOP0") are absent: `IS_CAMSV_TOP0_AVAILABLE` excludes MT6855 (K/drivers/misc/mediatek/cameraisp/src/common/cam_common.h:71-77). **V** |
| ISP generation | ISP6s "v3", 2 RAW pipes. MT6781 is in the same class (cam_common.h:57-65, 89-96). So the CAMSV/SENINF IP matches our MT6781 code; the addresses and power differ. **V** |
| Can CAMSV carry a full sensor stream? | Probably yes for binned modes. MediaTek says the non-TOP0 CAMSVs are "not powerful enough for stagger" (cam_common.h:68-70), which points to a lower pixel mode/throughput. At cam_sel 286-624 MHz in 1-pixel mode, a 12.5 MP binned mode at 30 fps (≈375 Mpix/s) should fit; full 50 MP probably only at a low frame rate. **I** |
| Fallback | CAM_A raw P1 (0x1a030000, IRQ SPI 0x88) with IMGO pure-raw output. It needs the cam_suba domain, larb16 and much more state (CQ, tuning blocks in bypass). Only worth it if CAMSV cannot keep up. **V** for addresses (DT 6370-6380), **I** for effort. |
| Who programs SENINF/CSI on stock? | **Userspace.** The kernel's imgsensor_isp6s.ko only maps registers through `seninf_mmap`, which allows 0x1a004000 up to len 0xa000 and 0x11c80000 up to len 0x10000 (MOD/imgsensor_isp6s.ko `seninf_mmap` @0xbaa0-0xbb64; K/.../isp6s/seninf/seninf_cfg.h:13-19). The PHY/CSI2/mux register writes live in `/vendor/lib64/mt6855/libcam.halsensor.so` (and `libimageio_plat_drv.so` for CAMSV). That library is **not on disk here**: scratch-dl/vx has only dangling symlinks. **V** |
| Optional debayer/scale hardware | DIP (P2) at imgsys 0x15020000 / dip1 0x15021000 (IRQ SPI 0x159; domains isp_main+isp_dip1, DT 4676-4690) can demosaic but needs the full tuning stack. MDP (0x1f000000: rdma0, rsz0 0x1f009000, wrot) can scale or convert formats but cannot demosaic. Recommendation: demosaic on the GPU. **V** for addresses, **I** for capability. |

## 1. Power and clocks

### 1.1 Power domains (SPM = 0x1c001000, INFRACFG_AO = 0x10001000)
Status registers: PWR_STATUS at SPM+0xF34 and PWR_STATUS_2ND at SPM+0xF38 (K/drivers/soc/mediatek/mtk-scpsys-mt6855.c:294-295; K/drivers/clk/mediatek/clkchk-mt6855.c:207-208, 276-277). **V**
Note: PVRGPU.cpp's 0xF3C/0xF40 are *XPU*_PWR_STATUS (clkchk-mt6855.c:226-227), a different register pair.

| Domain (DT idx) | PWR_CON | Status | SRAM | Bus protection, released last step first (BUS_PROT_IGN: no ack wait) | Parent |
|---|---|---|---|---|---|
| MM_INFRA (13) | 0xE6C | bit 27 | PDN b8 / ack b12 | 5 steps (scpsys-mt6855.c:201-221) | none; already on, display needs it |
| CAM_MAIN (9) | 0xE44 | bit 17 | PDN b8 / ack b12 | step1: IFR clr 0xC28 = BIT9\|BIT10; step0: IFR clr 0xC18 = BIT16\|BIT26 (set regs 0xC24/0xC14, en 0xC20/0xC10, sta 0xC2C/0xC1C) | MM_INFRA |
| CAM_SUBA (10) | 0xE4C | bit 19 | b8/b12 | none | CAM_MAIN (only for CAM_A) |
| CAM_SUBB (11) | 0xE50 | bit 20 | b8/b12 | none | CAM_MAIN (only for CAM_B) |
| CSI_RX (15) | 0xF48 | PWR_CON bits 31:30 (`MTK_SCPD_IS_PWR_CON_ON`) | none | none | none |

Sources: scpsys-mt6855.c:152-183 and 239-244 (domains); :276-285 (parents); K/drivers/soc/mediatek/scpsys.h:209-210 (bus-protection masks); DT 92-125 (disable-unused domains); DT 6274-6278 (`seninf_top` power-domains = cam_main + csi_rx). **V**

PWR_CON bits are the same ones `PVRGPU::mfg1On` uses: RST_B b0, ISO b1, ON b2, ON_2ND b3, CLK_DIS b4, SRAM_PDN b8, SRAM_PDN_ACK b12.

Power-on order, from scpsys_power_on in K/drivers/soc/mediatek/mtk-scpsys.c:561-640 (**V**):
1. Basic clock on: topckgen `cam_sel` (scpsys clock "cam" = topck id 56).
2. Set ON, then ON_2ND.
3. Wait for the status bit in both 0xF34 and 0xF38. For CSI_RX, wait for PWR_CON[31:30] = 3 instead.
4. Wait 100 µs. Clear CLK_DIS, clear ISO, set RST_B.
5. Enable the subsys clocks. For CAM_MAIN these are cam-0/cam-1 = CAMSYS CG ids 0 and 2 (LARB13 bit 0, LARB14 bit 2), and the lp clocks cam_lp-0/-1 = ids 15 and 14 (CAM2MM_GALS bit 19, CCU_GALS bit 18). See the DT 379 scpsys clock list.
6. SRAM: clear SRAM_PDN, wait for SRAM_PDN_ACK = 0.
7. Release bus protection, last step first (step1, then step0).
8. The lp clocks may be gated again afterwards. Keep CAM2MM_GALS on: camera_isp also enables it on MT6855 (`IS_CAM2MM_GALS_CGPDN_NECESSARY`, cam_common.h:136).

**Code to reuse:** our kernel has no shared MT6855 scpsys helper. The only MT6855 SPM power code is the inline `PVRGPU::mfg1On`/`mfg1Off` (kernel/mediatek/common/iokit/Kernel/arm/PVRGPU.cpp:331-395), including `waitBits`. Lift it into a small generic `mt6855_spm_domain_on(ctl_offs, sta_bit, sram, bp[])` and reuse it for CAM_MAIN (with bus protection), CSI_RX (PWR_CON-ack style like MFG1, no SRAM) and later ISP domains. The display path does not power domains itself; it relies on LK.

### 1.2 CAMSYS_MAIN clock gates (0x1a000000; CON +0x0, SET +0x4 gates a clock, CLR +0x8 ungates it; 1 = gated)
From K/drivers/clk/mediatek/clk-mt6855-cam_m.c:19-75 and dt-bindings mt6855-clk.h:455-472. **V**

| bit | clock | needed for the CAMSV path |
|---|---|---|
| 0 | LARB13 | yes (CAMSV DMA) |
| 2 | LARB14 | no: not needed on 6855 (`IS_LARB14_CGPDN_NECESSARY` excludes it, cam_common.h:116-123) |
| 6 | CAM | yes |
| 7 | CAMTG | yes |
| 8 | SENINF | yes |
| 9 / 10 / 11 / 12 / 20 | CAMSV0 / CAMSV1 / CAMSV2 / CAMSV3 / CAMSV4 | bit 10 drives camsv2+3, bit 11 camsv4+5, bit 12 camsv6+7 (camera_isp.c:2302-2325) |
| 18 / 19 | CCU_GALS / CAM2MM_GALS | bit 19 yes |

Clock-enable order in camera_isp.c:2220-2330: domain → LARB13 → SENINF → CAM2MM_GALS → CAM → CAMTG → CAMSVx. (CCU is skipped: `IS_CCU_AVAILABLE` excludes 6855.) **V**
These are the same bits as MT6781's `CAM_CG_SENINF` (bit 8) and `CAM_CG_CAMSV` (bits 10-12) in mt6781_cam.h. **V**

### 1.3 Topckgen muxes (0x10000000)
CLK_CFG_n is at 0x10+0x10·n, with SET at +4 and CLR at +8. CLK_CFG_UPDATE is at 0x004 and UPDATE1 at 0x008: after changing a mux, write `1<<upd_shift` there. Source: K/drivers/clk/mediatek/clk-mt6855.c:32-80, 104-153, 1337-1366, 1447-1466, 1589-1597. **V**

| mux | reg [bits] | pdn bit | update reg/bit | parents (index: name, MHz) |
|---|---|---|---|---|
| camtg (MCLK) | CFG_2 0x30 [2:0] | 7 | UPD 8 | 0 tck_26m **26**, 1 univpll_192m_d8 **24**, 2 univpll_d6_d8 52, 3 192m_d4 48, 4 f26m_d2 13, 5 192m_d10 19.2, 6 192m_d16 12, 7 192m_d32 6 |
| camtg2/3/4 | CFG_2 [10:8] / [18:16] / [26:24] | 15/23/31 | UPD 9/10/11 | same as camtg |
| camtg5/6 | CFG_3 0x40 [2:0] / [10:8] | 7/15 | UPD 12/13 | same as camtg |
| seninf | CFG_7 0x80 [10:8] | 15 | UPD 29 | 0 26M, 1 osc_d2, 2 univpll_d6_d2 (208), 3 imgpll, 4 univpll_d4_d2 (312), 5 mmpll_d7, 6 mmpll_d6, 7 univpll_d5 (499) |
| seninf1 / seninf2 | CFG_7 [18:16] / [26:24] | 23/31 | UPD 30 / UPD1 0 | same as seninf |
| seninf3 | CFG_8 0x90 [2:0] | 7 | UPD1 1 | same as seninf |
| cam_sel | CFG_14 0xF0 [3:0] | 7 | UPD1 25 | 0 26M, 1 mainpll_d4, 2 mmpll_d4, 3 univpll_d4, 4 univpll_d5, 5 mmpll_d7, 6 mmpll_d6, 7 univpll_d6, 8 univpll_d4_d2, 9 imgpll, 10 mainpll_d4_d2, 11 osc_d2 |
| camtm | CFG_14 [9:8] | 15 | UPD1 26 | 0 26M, 1 osc_d2, 2 univpll_d6_d2, 3 univpll_d6_d4 |

- MHz figures assume univpll = 2496 MHz; the factors at clk-mt6855.c:307-345 give 2496/104 = 24 and /13 = 192. **I**
- **24 MHz MCLK: sel 1. 26 MHz MCLK: sel 0.** **V**
- The camera OPP table is 286/392/546/624 MHz at vcore 0.55/0.60/0.65/0.725 V (DT 6128-6150). Keep cam_sel at or below the vcore currently set, or raise vcore first. **V** for the table, **I** for the vcore rule.
- devonn cam0 uses MCLK pin GPIO97 in function CMMCLK0 and RST pin GPIO29 (mt6855_devonn_camera_overlay.dtsi:59-131). **V** That CMMCLK0 is fed by `camtg_sel` is **I**: the seninf_clk.h TG0 → TOP_MUX_CAMTG ordering suggests it.

**Differences from MT6781. Do not reuse mt6781_cam.h tables.**
- SPM is at 0x1c001000, not 0x10006000.
- PWR_CON offsets and status bits are all different (CAM_MAIN is 0xE44/bit 17).
- The CSI domain is its own `CSI_RX` (0xF48, PWR_CON ack), not MFG4.
- CLK_CFG_n is at 0x10+0x10n here, versus 0x40+0x10n on MT6781.
- camtg muxes are in CFG_2/3 here, versus CFG_0/1/2.
- camtg index 5 is **19.2 MHz** here, versus 12 on MT6781; MT6855 has 8 parents.
- MT6781's univ2pll CON0 check does not apply: on MT6855, UNIVPLL_CON0 is apmixed 0x1000c000+0x308 (clk-mt6855.c:197).

Same as MT6781: the CAMSYS CG bits, the CAMSV base 0x1a092000, MODULE_EN at 0x10 and TG_SEN_MODE at 0x130.

## 2. SENINF and the CSI-2 receiver

### 2.1 Register map (all inside CAM_MAIN, plus CSI_RX for the analog part)
Checks against MT6855's own binaries and sources (**V**):
- seninf1..8 are at 0x1a004000 + 0x1000·(n-1) (DT 6234-6272).
- The CAM-mux block is at **0x1a004400**: CTRL_0..3 at 0x400-0x40c, MUX0_OPT at 0x420, MUX0_CHK_CTL_0/1 at 0x500/0x504 (K/.../isp6s/seninf/seninf_impl.c:72-86, compiled into the stock module: `_swap_data_cam_mux` @0x1cfe8 in MOD/imgsensor_isp6s.ko). Each output's source is 4 bits in an 8-bit lane (`>> digit*8 & 0xF`, seninf_impl.c:100-115). This matches P2's cammux.h (CTRL_0 +0x00, OPT +0x20, CHK_CTL_0 +0x100, MUX1 src at bit 8).
- The CSI2 IRQ status of seninf *n* is read at seninf_base[n] + **0xAC8** (seninf_impl.c:171). This is P2's `if_base+0xa00` CSI2 block plus `SENINF_CSI2_IRQ_STATUS 0xc8` (P2/mtk_cam-seninf-seninf1-csi2.h:369). P2's comment "1A00 4D04[3:0] select source group" also places MT6879's SENINF at the same 0x1a004000.
- The MIPI RX analog block is at **0x11C80000**, 64 KiB (seninf_cfg.h:14,18; mmap check at 0xbac4/0xbb60 in the .ko). P2's analog layout fits exactly in 64 KiB.

Layout below is taken from P2/mtk_cam-seninf-hw_phy_2_0.c:59-123. **I** for MT6855, except the rows marked V above.

| Block | Address |
|---|---|
| SENINF_TOP | 0x1a004000. CTRL +0x00; TOP_MUX_CTRL_0..3 +0x10..0x1c (seninf_mux*k* ← seninf*n*, 4 bits per mux at 8-bit stride); PHY_CTRL_CSI0..3 +0x60..0x6c. On MT6855, N3D_A/B are separate at +0x100/+0x200 (DT 6292-6298), so the TOP block differs from P2 above +0x80. |
| seninf*n* CTRL | 0x1a004200 + 0x1000(n-1): SENINF_CTRL +0 (b0 EN), CSI2_CTRL +0x10 (b0 CSI2_EN), TESTMDL_CTRL +0x20 (b0 EN) |
| seninf*n* TG / test model | +0x600: TM_CTL +0x08 (b0 EN, [8:4] PAT), TM_SIZE +0x0c ([15:0] PXL, [31:16] LINE), TM_CLK +0x10, TM_DUM +0x18 ([15:0] dummy pixels, [31:16] vsync) |
| seninf*n* CSI2 | +0xA00: EN +0 (lane mask), OPT +4 (b0 CPHY_SEL), HDR_MODE_0 +8, RESYNC_MERGE_CTRL +0x10, S0..S7_DI_CTRL +0x20..0x3c (VC [12:8], DT [21:16]), CH0..3_CTRL +0x60.. (b8+s = Ss group enable), IRQ_EN +0xc0, IRQ_STATUS +0xc8 (V) |
| seninf_mux*m* | 0x1a004d00 + 0x1000(m-1): MUX_CTRL_0 +0 (b0 EN, b1-2 reset), CTRL_1 +4 ([3:0] SRC_SEL: 0 = CSI2, 1 = TEST_MODEL; [9:8] pixel mode), OPT +8, IMG_SIZE +0x20, FRAME_SIZE_MON +0xa8.. |
| CAM_MUX | 0x1a004400: CTRL_0..3, EN +0x10 (bit k), CHK_EN +0x18, OPTk +0x20+4k, CHK_CTL k +0x100+0x10k, IRQ_STATUS (write 3<<2k to clear) |
| MIPI RX analog | 0x11C80000: CSI0A +0x0000, CSI0B +0x1000, DPHY_TOP0 +0x2000, CPHY_TOP0 +0x3000, then 0x4000 per port pair (1A, 1B, 2A, 2B, 3A, 3B). Analog CDPHY_RX_ANA_0..9 at +0x00..0x24, ANA_SETTING_0 at +0xF0; DPHY_RX_LANE_EN +0, LANE_SELECT +4, DATA_LANE0..3_HS_PARAMETER +0x20.. |

### 2.2 CSI port → seninf; lanes; settle and termination (P2, **I** for MT6855)
- Port mapping (hw_phy_2_0.c:128-186):
  - CSI0 (4-lane, "4D1C") and CSI0A → seninf1; CSI0B → seninf2.
  - CSI1/1A → seninf3; 1B → seninf4.
  - CSI2/2A → seninf5; 2B → seninf6.
  - CSI3/3A → seninf7; 3B → seninf8.
- 4-lane D-PHY lane wiring (csirx_dphy_setting, :1987-2020):
  - LANE_SELECT: LD3 = 4, LD2 = 0, LD1 = 3, LD0 = 1, LC0 = 2, plus CK_DATA_MUX_EN.
  - LANE_EN: LD0..3 and LC0 on, LC1 off.
  - CSI2_EN = (1<<lanes)-1, CPHY_SEL = 0, HEADER_MODE = 0 (:1511-1550).
  - TOP PHY_CTRL_CSIx: CPHY_MODE = 0 for a 4-lane port, 2 for split A/B.
- Analog init (csirx_phyA_init, :1306-1394):
  - LPRX VTL/VTH = 4; VREF = 8; EQ BW 3, IS 1, LATCH/DG0/DG1 on.
  - **termination: HSRT_CODE = 0x10 on all 6 wires.**
  - ANA_9 RESERVE = 0x3003; CSI_RST_MODE = 2.
  - Optional efuse trim: MT6855 has `csi_efuse0..3` at efuse +0x1b4..0x1c0 (DT 4585-4603, **V**).
- Power-up (csirx_phyA_power_on, :1193-1236): BG_CORE_EN, wait 30 µs, BG_LPF_EN, then the EQ_OS_CAL_EN bits.
- Settle (csirx_dphy_init, :1396-1487):
  - `DATA_LANEx_HS_PARAMETER` settle = dphy_settle_delay_dt; P2 defaults per platform are 0x10-0x2f (mtk_cam-seninf-def.h:21-70).
  - HS_PREPARE = 2; HS_TRAIL = 0x8-0x34 by platform; HS_TRAIL_EN when the lane rate is < 0.8-1.45 Gbps.
  - The MT6855 values are in the HAL. Start at settle 0x15 and sweep it if the ECC/CRC bits in CSI2 IRQ_STATUS fire.
- VC/DT routing: S0_DI_CTRL = VC 0, DT 0x2B (RAW10) with group 0, then CH0_CTRL bit 8 (S0_GRP_EN) (hw_phy_2_0.c:43-53, 831-909).
- Path: seninf1 (CSI2) → TOP_MUX_CTRL: mux1 src = 0 (seninf1) → mux1 CTRL_1 SRC_SEL = 0 (CSI2), pixel mode → CAM_MUX k src = mux index → CAM_MUX_EN bit k.

**Which CAM_MUX index feeds which CAMSV on MT6855 is unknown.** Kernel code says indices 0..2 are the CAM raw TGs and there are 13 muxes in total (`CAM_TG_NUM 3`, `CAM_MUX_NUM 13`, seninf_impl.c:28-29, **V**). The CAMSVs are therefore somewhere in 3..12 (**I**). Find the mapping empirically with the test model (§4 step 9).

### 2.3 Test pattern generator (no sensor needed)
P2 `mtk_cam_seninf_set_test_model` (hw_phy_2_0.c:1150-1185):
- seninf1 TESTMDL_CTRL.EN = 1, then SENINF_CTRL.EN = 1.
- TM_SIZE LINE/PXL; TM_CLK CNT = 7; TM_DUM VSYNC = 100, DUMMYPXL = 100.
- TM_CTL PAT = 0xC, then TM_CTL.EN = 1.
- mux CTRL_1 SRC_SEL = 1 (TEST_MODEL, def.h:214); then the top mux and the cam mux as for CSI.

No CSI PHY, CSI_RX domain or sensor power is needed. The pattern's output format is unknown; P2 does not program it. Whether the test model exists on every seninf is also open: P2 comments "only a subset of seninf has a testmdl". **I**

## 3. CAMSV: one channel

### 3.1 Instance table (DT 6430-6481, camera_isp.c:2302-2325, cam_qos.c:212-243, DT cam_qos_legacy 6303-6312). **V**
Use **camsv2** (smallest IRQ, first instance).

| CAMSV | base | IRQ (GIC SPI, level-high; INTID = SPI+32) | CG bit | larb13 port (M4U id) |
|---|---|---|---|---|
| camsv2 | 0x1a092000 | 0x8f (143) | 10 | 6 (0x101a6, "l13_cam_camsv4") |
| camsv3 | 0x1a093000 | 0x90 | 10 | 6, shared with camsv2 |
| camsv4 / 5 | 0x1a094000 / 0x1a095000 | 0x91 / 0x92 | 11 | 7 |
| camsv6 / 7 | 0x1a096000 / 0x1a097000 | 0x96 / 0x97 | 12 | 8 |

Port ids are encoded as `(dom<<16)|(larb<<5)|port` (mt6855-larb-port.h:144-158).

### 3.2 Registers (offset from the CAMSV base)

| off | name | status |
|---|---|---|
| 0x010 | MODULE_EN | V (cam_regs.h:798) |
| 0x018 / 0x01C | INT_EN / INT_STATUS. Bits: VS1 b0, TG_ST1 b1, TG_ST2 b2, EXPDON b3, TG_ERR b4, TG_GBERR b5, **SOF b6**, **HW_PASS1_DON b11** (frame written), SW_PASS1_DON b12, SUB_PASS1 b13, IMGO_ERR b16, IMGO_OVERRUN b17. The ISR never writes INT_STATUS (camera_isp.c:9230), so it is read-to-clear. | V for offsets/bits (cam_regs.h:205-220, 799-800); I for read-to-clear |
| 0x020 | SW_CTL. Reset: write 1 (IMGO_RST_TRIG), poll (v&3)==3, write 4 (SW_RST), write 0 | V (camera_isp.c:2871-2884) |
| 0x130 / 0x134 | TG_SEN_MODE (b0 CMOS_EN) / TG_VF_CON (b0 VFDATA_EN) | V offsets (cam_regs.h:805-806); I bits (P2 sv-regs.h:248-287) |
| 0x138 / 0x13C | TG_SEN_GRAB_PXL / GRAB_LIN, `(end<<16)\|start` | I (TG-relative layout from isp7 sv-regs.h:306-309; TG_INTER_ST lands at +0x3C in both generations) |
| 0x16C | TG_INTER_ST ([13:8] state; also used as a frame counter) | V (cam_regs.h:807, camera_isp.c:4262) |
| 0x1A0 | TG_TIME_STAMP | V (cam_regs.h:808) |
| 0x400 | DMA_SOFT_RSTSTAT (b0 IMGO) | V (cam_regs.h:809) |
| 0x420 | IMGO_BASE_ADDR | V (cam_regs.h:804) |
| 0x424 / 0x428 / 0x42C / 0x430 / 0x434 / 0x438 | IMGO OFST / DRS / XSIZE (bytes-1) / YSIZE (lines-1) / STRIDE (bytes) / CON (FIFO) | I: same order as isp6s CAM IMGO, base 0x4820, DRS 0x4828, XSIZE 0x482C, YSIZE 0x4830, CON 0x4838 (cam_regs.h:506-519) |
| 0x014? | FMT_SEL: TG_FMT 1 = RAW10 (def.h:236-245) | I: offset unknown on isp6s |
| 0xA00 / 0xA04 | FBC_IMGO_CTL1 (b15 FBC_EN, b11 MODE, [7:0] NUM) / CTL2 (RCNT) | V (cam_regs.h:802-803, union at :827) |

RAW10 packed means XSIZE = ceil(w·10/8) - 1 with stride ≥ XSIZE+1. The 16-byte stride alignment is **I**.
For bring-up, leave FBC disabled (FBC_EN = 0) so every frame lands at IMGO_BASE_ADDR. **I**
The full CAMSV map is in HAL `libimageio_plat_drv.so` / `libcam_*`. Pull `/vendor/lib64/mt6855/*` when stock Android is reachable, or verify the I rows by write/read-back after power-up.

### 3.3 Addressing: IOMMU or physical
- CAMSV DMA path: larb13 (0x1a001000, DT 5794-5803) → smi_cam_sub_comm0 0x1a00d000 → MM IOMMU `disp_iommu` 0x1e802000, whose larbs list includes larb13 (DT 5285-5295). The DT gives a 4 GiB dma-range, so the IOVA is 32-bit (DT 6432). **V**
- Bypass: the larb's per-port `SMI_LARB_NON_SEC_CON(p)` = larb + 0x380 + 4p, bit 0 = MMU enable. CAMSV2 uses **0x1a001398** (port 6).
- With bit 0 clear, the address goes out as PA. Our display already runs this way: MappleFramebuffer.cpp:1402/1627-1631 checks larb ports for bit 0 = 0, and MappleSurface.cpp:1112 allocates physically contiguous buffers below 4 GiB. **V** that this precedent exists; **I** that it carries over to larb13.
- CAM_MAIN is powered off until we turn it on, so larb13 should come up at reset values with MMU off (**I**). Read 0x1a001398 after power-up to confirm.
- **Plan: no M4U page tables.** Use a physically contiguous buffer below 4 GiB (`inTaskWithPhysicalMask(..., 0xffffc000)`). Bits ≥ 32 of the PA are not addressable without the MMU or an MSB field (**I**).

## 4. Minimal bring-up sequence

Read back every write over the USB link (peek/poke). Never touch CAMSYS/SENINF/CAMSV while CAM_MAIN is off or its CG bit is gated (the bus hangs, as on MT6781).

1. **Check preconditions.** MM_INFRA is on: SPM 0xF34 and 0xF38 bit 27; it should be, since the display runs. Log cam_sel/seninf/camtg (topck CFG_2/3/7/8/14) and CAM_MAIN PWR_CON 0xE44.
2. **Clocks.** cam_sel to a ≤ 286 MHz-class parent, or keep LK's choice if it is lower. Write the mux field through CLR/SET, clear its pdn bit, then strobe CLK_CFG_UPDATE1 bit 25. Set seninf…seninf3 to sel 2 (208 MHz) the same way (UPDATE bit 29, bit 30, UPDATE1 bits 0, 1).
3. **CSI_RX on** (only needed for a real sensor): 0xF48 ON, ON_2ND, wait [31:30] = 3, 100 µs, clear CLK_DIS, clear ISO, set RST_B.
4. **CAM_MAIN on**, per §1.1: ON/ON_2ND → wait bit 17 in both status registers → 100 µs → CLK_DIS/ISO/RST_B → CAMSYS CG CLR (0x1a000008) bits 0, 19, 18 → SRAM_PDN clear, wait ack low → IFR 0xC28 = 0x600, then IFR 0xC18 = 0x04010000.
5. **CAMSYS CG CLR** bits 8, 6, 7, 10 (SENINF, CAM, CAMTG, CAMSV1). Read CG_CON back.
6. **SMI.** Read larb13 0x1a001398 and make sure bit 0 = 0.
7. **CAMSV2 reset.** SW_CTL sequence (§3.2). Then: INT_EN = SOF\|PASS1_DON\|errors; IMGO base/size/stride; FMT RAW10; GRAB window = test-model size; MODULE_EN (value from the HAL, **unknown**; start with b0 TG + IMGO bit, I); TG_SEN_MODE.CMOS_EN; TG_VF_CON.VFDATA_EN last.
8. **SENINF test model** on seninf1/mux1 (§2.3), small frame (e.g. 1280×720), CAM_MUX k ← mux1.
9. **Find k.** For k = 3..12: set CAM_MUX_EN bit k and poll camsv2 TG_INTER_ST, TG_FRMSIZE and INT_STATUS for SOF. Record the k that works. Afterwards read CAM_MUX CHK result registers to confirm the size received.
10. **Frame done.** Wait for INT_STATUS b11 (or poll it; IRQ SPI 0x8f). Check that the buffer changed (fill it with 0xA5 first) and that EMI MPU did not flag a violation (reuse the PVRGPU session8 decoder).
11. **Real sensor.** Power the sensor (GPIO29 RST; MCLK GPIO97 CMMCLK0 with camtg = sel 1 for 24 MHz; the rail GPIO regulators are in the devonn camera overlay). Run CSI PHY init/setting (§2.2) on the sensor's port; which port the main camera uses is unknown and comes from the HAL or a probe. Configure the CSI2 DI/CH for RAW10, mux SRC_SEL = 0, then stream the sensor over I2C.
12. **Teardown** in reverse: VFDATA off → CAMSV reset → muxes off → CG SET → bus protection set (0xC14 then 0xC24) → SRAM_PDN → ISO → RST_B low → CLK_DIS → ON_2ND/ON off.

### Risks
- **No MT6855 SENINF/CSI register source.** P2 (MT6879) matches at every point we can check, but the analog trims, settle values and the TOP block above 0x80 may differ. Getting `libcam.halsensor.so` from the phone's vendor partition is the best next step.
- **CAMSV register gaps.** The FMT_SEL, IMGO_XSIZE/STRIDE and MODULE_EN bits are inferred, and so is the CAM_MUX→CAMSV index.
- **Vcore.** A cam_sel above the current vcore OPP can hang the system. cam_qos/mmdvfs raise vcore on stock; we do not.
- **DMA.** Larb bypass and EMI MPU permissions for camera writes are unproven, and SMI sub-common may need OSTD/bandwidth settings (mtk-smi is not among the stock modules here).
- **Throughput.** CAMSV (non-TOP0) throughput limits may rule out full-resolution streaming. CAM_A IMGO is the fallback.

## Appendix: files fetched for this note
New directory `stock/devonn-vendor/scratch-research/web/fukiame_mt6855_cam/`:
- tree.json
- scpsys: mtk-scpsys-mt6855.c, mtk-scpsys.c, scpsys.h
- clocks: clk-mt6855*.c, clkchk-mt6855.*, mtk-pd-chk-mt6855.c
- dt-bindings for clocks, power and larb ports
- imgsensor isp6s and common/v1_1 seninf files
- cameraisp isp_6s (camera_isp.c, cam_regs.h, camera_isp.h, cam_qos.c, cam_common.h)
- isp7_1 SENINF phy_2_0 and camsv headers, used only as the P2 reference
