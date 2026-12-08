# MT6855 (devonn) display scanout, frame-end flip and resizer: register map vs MT6781

Goal: make `mi_fb_scanout` (direct scanout) and `mi_fb_flip` (double buffer switched at the OVL frame end) work on
devonn (MT6855) as they do on the realme 8i (MT6781). Today `MiOSFramebuffer.cpp` only knows MT6781 addresses, so
devonn boots with `mi_fb_pipe=0` and copies frames into LK's buffer on the CPU (MiOSFramebuffer.cpp:1534-1537).

Tags: **V** = verified at the cited file:line (or DT line); **V-phone** = read on the phone before (the shim's
read-only check, which runs at every boot); **I** = inferred, needs the probe in section 2.

Sources (downloaded 8 Dec 2026 from fukiame/android_kernel_motorola_mt6855, branch android12-5.10, into
`stock/devonn-vendor/scratch-research/web/fukiame_mt6855_disp/`; called `disp/` below): `mtk_disp_ovl.c/.h`,
`mtk_drm_ddp.c/.h`, `mtk_drm_drv.c`, `mtk_drm_crtc.c`, `mtk_disp_rdma.c`, `mtk_dsi.c`, `mtk_disp_ccorr.c`,
`mtk_disp_rsz.c`, `mtk-smi.c` (drivers/memory), `mtk_iommu.c`, `mt6855-larb-port.h`, `mtk-memory-port.h`,
`clk-mt6855-mmsys.c`, `_tree.txt` (the repository's file list). Also used: `stock/devonn-vendor/dt/stock.dts` (`dts:`),
`mios/loader/shim/mt6855.c` (`shim:`) and `device/motorola/devonn/adt.py`.

## 1. What MiOSFramebuffer.cpp touches, and the MT6855 equivalent

### 1a. Block base PAs (`fDispMap[]`/`fDisp[]` index, MiOSFramebuffer.cpp:1383-1430 and 1557)

| idx | MT6781 (V, .cpp) | MT6855 | MT6855 source |
|---|---|---|---|
| 0 OVL0 | 0x14005000 (:1383) | **0x14002000** `disp_ovl0` | V dts:5960-5972, alias dts:180 |
| 1 second OVL | 0x14006000 OVL0_2L (:1384) | **0x14004000 `disp_ovl1_2l`** (OVL1_2L, 2 layers I) | V dts:5974-5986, alias `ovl4` dts:181 |
| 2 SMI larb0 | 0x14003000 (:1385) | **0x14021000** | V dts:5711-5721 |
| 3 SMI larb1 | 0x14004000 (:1386) | **0x14022000** | V dts:5723-5733 |
| 4 DSI0 | 0x14013000 (:1408) | **0x14017000** | V dts:6621-6629 |
| 5 CCORR0 | 0x1400b000 (:1417) | **0x1400a000** (13-bit coefficients, `ccorr_bit = 0xd`) | V dts:6538-6548 |
| 6 MMSYS config | 0x14000000 (:1427) | 0x14000000 `dispsys_config`, "mediatek,mt6855-mmsys" | V dts:5926-5928 |
| 7 MUTEX | 0x14001000 (:1428) | 0x14001000 `disp_mutex0` | V dts:5952-5957 |
| 8 RDMA0 | 0x14007000 (:1429) | **0x14006000** | V dts:6508-6519, alias dts:182 |
| 9 RSZ0 | 0x14008000 (:1430) | **0x14005000** `disp_rsz0` (other place in the pipe, see 1e) | V dts:5988-5994, alias dts:185 |

Every MT6781 address above is another block on MT6855: e.g. MT6781 OVL0 0x14005000 = MT6855 RSZ0, MT6781 larb1
0x14004000 = MT6855 OVL1_2L, MT6781 OVL0_2L 0x14006000 = MT6855 RDMA0 (V, table). 0x14003000 has no node in the
stock DT (V by absence: no `@14003000` in dts); the clock driver still lists an `mm_disp_ovl0_2l` gate (CG1 bit 8,
disp/clk-mt6855-mmsys.c) but the stock MT6855 path never uses an OVL0_2L (disp/mtk_drm_drv.c:2874-2887). Never map it.

### 1b. OVL registers (scanout, flip, vblank, onelayer, "disp regs")

| Register | MT6781 (V .cpp) | MT6855 (V disp/mtk_disp_ovl.c unless noted) |
|---|---|---|
| INTEN | 0x004 (:1403) | 0x004 (:62); bit 0 REG_CMT, bit 1 FME_CPL, bit 2 FME_UND, bit 14 START (:63-76) |
| INTSTA | 0x008, bit 1 frame complete, write 0 to clear (:1404-1405) | 0x008 (:79), same bits; ISR clears by `writel(~val)` (:795), bit 0 "reg commit", bit 1 "frame done" (:797-801) |
| EN | 0x00c, bit 0 enable, bit 22 BYPASS_SHADOW (:1387) | 0x00c (:80); bit 20 READ_WRK_REG, bit 22 BYPASS_SHADOW (:83-84) |
| ROI_SIZE | 0x020 | 0x020 (:88); LK value 0x09600438 (2400<<16 \| 1080) V-phone shim:147 |
| DATAPATH_CON | 0x024 | 0x024 (:89), bit 2 BGCLR_IN_SEL (:90) |
| ROI_BGCLR | 0x028 | 0x028 (:97) |
| SRC_CON | 0x02c, bit n = layer n | 0x02c (:98) |
| L_CON(n) | 0x030+0x20n | same (:102) |
| L_SRC_SIZE(n) | 0x038+0x20n | same (:130) |
| L_OFFSET(n) | 0x03c+0x20n | same (:131) |
| L_PITCH_MSB(n) | 0x040+0x20n | same (:132) |
| L_PITCH(n) | 0x044+0x20n | same (:136) |
| L_ADDR(n) | 0xf40+0x20n (:1395) | same: `DISP_REG_OVL_ADDR_BASE 0x0f40` (disp/mtk_disp_ovl.h:9, :253) |
| **L_ADDR_MSB(n)** | none | **0xf4c+0x20n, bits [3:0] = PA[35:32]** (:255, written at :1432-1435); mt6855 `is_support_34bits = true` (:4749) |
| ADDCON_DBG | 0x244 | 0x244 (:219) |
| DATAPATH_EXT_CON | 0x324 | 0x324 (:237) |
| EL_CON/SRC_SIZE/PITCH_MSB/PITCH(k) | 0x330/0x338/0x340/0x344 +0x20k | same (:238-244) |
| **EL_ADDR(k)** | 0xfb0 + **4k** (:1401) | 0xfb0 + **0x10k** (`el_addr_offset = 0x10`, :242, :4733) |
| **EL_ADDR_MSB(k)** | none | 0xfbc + 0x10k (:256) |

So for regular layers only the ADDR_MSB word is new; extended layers move. The shim reads exactly these offsets on
OVL0 (0x30/0x38/0x3c/0x40/0x44/0x4c/0xc0/0xf40/0xf4c +0x20n, 0x2c, 0x24, 0x324, 0x20) and found LK's layer there
(V-phone shim:146-161).

**Shadow registers.** mt6855 OVL data: `support_shadow = false, need_bypass_shadow = false` (V :4731-4752), so the
stock driver never sets EN bit 22 (V :4084-4087 only sets it when `need_bypass_shadow`). MT6873/6853/6833 have
`need_bypass_shadow = true` (V; the 3 blocks before mt6879 at :4630-4711), as MT6781 behaves (our .cpp:1387 notes
bit 22). Meaning on MT6855 (I, standard MTK shadow semantics, consistent with the "reg commit" status bit 0): layer
writes go to the shadow copy and take effect at the next frame start (mutex0 SOF from DSI0), all together. Whether LK
set bit 22 anyway is unknown: the probe reads it (section 2). RDMA (shadow reg 0x0b8, bit 1 bypass: disp/mtk_disp_rdma.c:108,
:2147-2149), DSI (`need_bypass_shadow = false`, disp/mtk_dsi.c:9936-9937) and CCORR (0x0a0, bit 2 bypass:
disp/mtk_disp_ccorr.c:46-48) are the same story.

### 1c. DSI0 (panel Hz, VM command, DCS 51) and CCORR0

| Register | MT6781 (V .cpp:1409-1419) | MT6855 |
|---|---|---|
| DSI_START 0x000 (bit 16 VM_CMD_START) | same | V disp/mtk_dsi.c:61-64 |
| DSI_INTSTA 0x00c (bit 5 VM_CMD_DONE) | same | V :69-75 (also bit 3 VM_DONE, bit 4 FRAME_DONE) |
| DSI_MODE_CTRL 0x014 | same | V :100 |
| DSI_VFP_NL 0x028 | same | V :135 |
| DSI_VM_CMD_CON 0x200 / DATA0 0x208 | same | V mt6855 data `reg_vm_cmd_con_ofs = 0x200`, `data0 0x208` (:9925-9929) |
| CCORR_CFG 0x020, COEF 0x080+4n | same | V disp/mtk_disp_ccorr.c:39, :56 |

The registers match, but PANEL_VFP_60/120 and the F7 0B sequence (.cpp:1420-1422, :2176-2258) are the realme
ILI7807S panel's. devonn's panels are other parts (devonn-display.dtsi:141-160: `tianma,icnl9922,vdo,120hz`, ...),
so keep the Hz switch and DCS 51 off on MT6855 at first (I).

### 1d. SMI larb (MMU check) and MMSYS clock gates

| | MT6781 (V .cpp) | MT6855 |
|---|---|---|
| NON_SEC_CON(p) | 0x380+4p, bit 0 "M4U" (inferred, :1402) | 0x380+4p, **bit 0 = F_MMU_EN** (V disp/mtk-smi.c:54-55, set at :546-549), BANK_SEL also there (:57) |
| OVL0 ports | larb0 ports 1,2 (:1627-1629) | larb0 ports 1,2: `iommus = <0x16 0x01 0x16 0x02>` (V dts:5968), id = larb<<5 \| port (V disp/mtk-memory-port.h:20-22) |
| second OVL ports | larb1 ports 0,1 | **OVL1_2L: larb1 ports 1,2** (V dts:5982 `0x21 0x22`); RDMA0 larb1 port 0 (V dts:6516 `0x20`) |
| CG status/set/clr | 0x100/0x104/0x108 | CG0 0x100/0x104/0x108, CG1 0x110/0x114/0x118 (V clk-mt6855-mmsys.c:22-32) |
| CG bits | MUTEX0 0, OVL0 2, RDMA0 3, OVL0_2L 4, RSZ0 7, POSTMASK0 14 (:1438-1443) | CG0: MUTEX0 0, OVL0 1, RDMA0 9, RSZ0 17, COLOR0 18, CCORR0 19, POSTMASK0 23, DSI0 29; CG1: TDSHP0 2, OVL1_2L 12 (V clk-mt6855-mmsys.c:69-160) |

### 1e. Mutex, routing, resizer (mi_fb_rsz)

| | MT6781 (V .cpp:1444-1453) | MT6855 (V disp/mtk_drm_ddp.c / .h) |
|---|---|---|
| MUTEX_EN/SOF/MOD(n) | 0x20/0x2c/0x30 +0x20n | same: .h:39, `MUTEX0_SOF 0x2C`, `MOD0 0x30` (:2087-2088) |
| MOD bits | OVL0 0, OVL0_2L 1, RDMA0 2, RSZ0 3 | OVL0 0, **OVL1_2L 2**, RSZ0 3, **RDMA0 4**, TDSHP0 5, COLOR0 7, CCORR0 8, AAL0 11, GAMMA0 12, POSTMASK0 13, DITHER0 14, DSI0 22 (:2090-2105) |
| MUTEX0 SOF value | | SOF = DSI0 (1) \| EOF = DSI0<<6 -> **0x41** (:2109-2111, :3117-3121) |
| MUTEX INTSTA 0x004 | | bit n = mutex n SOF, bit 16+n = mutex n EOF, cleared with `writel(~val)` (:143-145, :14797-14830; .h:17-23) |
| OVL_CON | 0xf04 | **0xF08**: OVL0 GO_BLEND b0, GO_BG b1, OVL0_2L b2/b3, OVL1_2L GO_BLEND b4, GO_BG b5 (:1960-1966) |
| routing | OVL0_MOUT 0xf18, RSZ0_MOUT 0xf1c, RSZ0_SEL 0xf24, RDMA0_SEL 0xf28, DSI0_SEL 0xf30 | all different: OVL0_BLEND_MOUT_EN 0xFCC, MAIN_OVL_DISP_PQ0_SEL 0xF34, PQ0_SEL 0xF38, RDMA0_SEL 0xF3C, RDMA0_POS_SEL 0xF40, RDMA0_SOUT 0xF98, MAIN0_SEL 0xF78, PQ0_SOUT 0xFAC, MAIN0_SOUT 0xFBC, DSI0_SEL 0xF84, RSZ0_SEL 0xF24, OVL1_2L_BLEND_MOUT 0xFD4, RSZ0_MOUT 0xFD8, RSZ0_MAIN_OVL_SOUT 0xF8C, OVL0_UFOD_SEL 0xF0C (:1968-2085) |
| RDMA0 regs | INT_STATUS 0x004, GLOBAL_CON 0x010, SIZE_CON 0x014/0x018 | same offsets (V disp/mtk_disp_rdma.c:45, :52, :57, and SIZE_CON_1 right after) |

**The MT6855 resizer sits elsewhere**: stock adds RSZ0 *between OVL1_2L and OVL0* (V disp/mtk_drm_drv.c:2300-2302:
`{DISP_RSZ, ADDON_BETWEEN, DDP_COMPONENT_OVL1_2L}`; routes OVL1_2L blend -> RSZ0 -> OVL0's UFOD/background input,
disp/mtk_drm_ddp.c:11523-11530, :11575-11586, :11651-11654). It scales OVL1_2L's output, which OVL0 then uses as its
background. MT6781's OVL0 -> RSZ0 -> RDMA0 rewrite (.cpp:1858-1868) does not port. Leave rsz off on MT6855 (I);
a port would put the surface on OVL1_2L L0 and switch OVL1_2L->RSZ0->OVL0 (0xFD4 b0, 0xF24=1, 0xFD8 b0, 0xF8C=2, 0xF0C=0,
mutex MOD b3), all registers above, and RSZ_* offsets still to check in disp/mtk_disp_rsz.c.

## 2. The path LK leaves, and the probe

* V-phone (shim:13-15, :141-143): MMSYS 0xF08 & 0x33 == 0x21 (OVL0 GO_BLEND + OVL1_2L GO_BG), 0xFCC == 0x10 (OVL0 ->
  MAIN_OVL_DISP_PQ0), 0xF34 == 3 (from OVL0 blend), 0xF38 == 1, 0xF84 == 1 (DSI0 from MAIN0_SOUT). So
  OVL1_2L -> (background) OVL0 -> PQ0 ... -> MAIN0 -> DSI0, the stock main path (V disp/mtk_drm_drv.c:2874-2887:
  OVL1_2L, OVL0, MAIN_OVL_DISP_PQ0, PQ0_RDMA0_POS, RDMA0, TDSHP0, COLOR0, CCORR0, AAL0, GAMMA0, POSTMASK0, DITHER0,
  SPR0, PQ0, MAIN0, DSI0). RDMA0 in the path (0xF3C = 1, 0xF98 = 1) is I until the probe.
* LK's framebuffer: **OVL0 layer 1**, 0xfeac6000 (ADDR_MSB 0), pitch 4320, 1080x2400, CON format 2<<12, the second of
  LK's three 1088x2400x4 buffers at atag,videolfb 0xfe0d0000 (0x1df0000 bytes) (V-phone adt.py:13-15, shim:132, :146-161).
* Video mode: every devonn panel entry is `vdo` (V devonn-display.dtsi:141-160; driver file names in disp/_tree.txt
  all `...-dphy-vdo-120hz`); DSI_MODE_CTRL[1:0] != 0 is still to read (I).
* OVL0 has 4 layers, OVL1_2L 2 (I; the shim only rejects SRC_CON bits above 3).

**Probe (read only, link `peek PA WORDS`, usb_link.c:1686-1697).** Read the gates first; skip a gated block.
```
peek 0x14000100 1; peek 0x14000110 1          # CG0 (bits 0,1,9,17,19,29 = 0?), CG1 (bit 12 OVL1_2L)
peek 0x14000f00 64                            # MMSYS 0xF00-0xFFC: all routing selects above
peek 0x14001000 16                            # MUTEX INTEN/INTSTA/CFG, mutex0 EN 0x20, SOF 0x2c (0x41?), MOD 0x30/0x34
peek 0x14002000 32; peek 0x14002080 32        # OVL0 0x000-0x0fc: STA, INTEN, INTSTA, EN (bits 0/20/22), ROI, L0-L3, RDMA_CTRL
peek 0x14002240 2;  peek 0x14002320 16        # ADDCON_DBG (repeat: y moves -> scanning), EXT_CON + EL0-2
peek 0x14002f40 32; peek 0x14002fb0 12        # L0-L3 ADDR/ADDR_MSB, EL ADDR/HDR/MSB (0x10 stride)
peek 0x14004000 32; peek 0x14004f40 16        # OVL1_2L (only if CG1 bit 12 = 0)
peek 0x14006000 8;  peek 0x140060b8 1; peek 0x14006f00 1; peek 0x14006f10 1   # RDMA0 int/global/size, shadow, addr
peek 0x14017000 12                            # DSI0 START, INTEN, INTSTA, CON_CTRL, MODE_CTRL, VBP/VFP/VACT
peek 0x14021380 8;  peek 0x14022380 8         # larb0/larb1 NON_SEC_CON ports 0-7 (bit 0 MMU_EN)
peek 0x1400a000 1;  peek 0x1400a020 1; peek 0x1400a0a0 1      # CCORR0 EN, CFG, SHADOW (if CG0 bit 19 = 0)
```
Expect: OVL0 EN bit 0 set; L1 (0x14002f60) = 0xfeac6000, 0x14002f6c = 0; INTSTA bit 1 set (sticky, nobody clears it);
EN bit 22 tells whether writes are immediate (1) or latched at SOF (0).

## 3. Frame end, and switching the address mid-stream

* Frame-end sources (all "write 0 to clear"): OVL0 INTSTA 0x14002008 bit 1 FME_CPL (the .cpp's choice, same bit V
  1b); OVL0 bit 0 REG_CMT = the shadow was committed (V disp/mtk_disp_ovl.c:797-798); MUTEX INTSTA 0x14001004 bit 0
  mutex0 SOF / bit 16 mutex0 EOF (= DSI0 frame start/end, V 1e); RDMA0 INT_STATUS 0x14006004 bit 1 start, bit 2 end,
  bit 0 reg update (V disp/mtk_disp_rdma.c:45-51); DSI0 INTSTA 0x1401700c bit 3 VM_DONE / bit 4 FRAME_DONE (V 1c).
  Whether a bit sets without its INTEN bit is unproven on MT6855; vblankCalibrate (.cpp:2843-2895) already tries
  with LK's INTEN and then with FME_CPL enabled: keep that (I).
* Stock writes layer registers from CMDQ after waiting for the frame-done event (`disp_mutex0_eof` / `dsi0_eof`,
  disp/mtk_drm_crtc.c:4195-4245, event names :10433-10500), never directly at random times (V).
* With shadow active (EN bit 22 = 0): the address takes effect at the **next frame start**, all words together (I).
  Safe switch: write PITCH_MSB, PITCH, ADDR_MSB, ADDR any time after a frame end; the old buffer is free only after
  the following SOF, i.e. when REG_CMT (bit 0) or the next FME_CPL has been seen. A write sequence that straddles an
  SOF can latch ADDR without ADDR_MSB: write ADDR_MSB before ADDR, and only flip between buffers with the same MSB or
  wait for REG_CMT after the MSB write (I). Do not set EN bit 22 ourselves.
* With bit 22 = 1 (LK bypassed it): immediate, as on MT6781; the existing "write in the blanking right after
  FME_CPL, interrupts off" path (.cpp:2903-2925) is then the right one. Both cases are covered by keeping that path.
* With shadow, a register read returns the shadow (last written) value unless EN bit 20 READ_WRK_REG is set (V name
  :83; I meaning), so the readback check in rszWrite-style helpers does not prove the hardware uses the value.

## 4. IOMMU / SMI

* LK's OVL0 L1 address is the PA of LK's buffer inside atag,videolfb (V-phone shim:132, :160), so OVL0's larb0 ports
  1-2 run with MMU_EN = 0 (I; confirm with `peek 0x14021384 2`: bit 0 = 0). The stock kernel only sets MMU_EN when its
  SMI driver configures the larb (V disp/mtk-smi.c:536-552), which never runs under XNU.
* MT6855 M4U IOVA domains include LK_RESV 0x1_0600_0000-0x1_07FF_FFFF (V disp/mtk_iommu.c:360-385): that is what the
  Linux handover uses, not LK's scanout (LK's register holds 0xfeac6000, not an address in that range).
* Offsets for the .cpp check (.cpp:1627-1629, :3052-3056): OVL0 -> 0x14021384, 0x14021388; OVL1_2L -> 0x14022384,
  0x14022388; RDMA0 -> 0x14022380. larb1 has no `init-power-on` (V dts:5723-5733), but both larbs share the DISP
  power domain `<0x0b 0x0c>` with OVL0 (V dts:5717, :5728), which is up while the panel scans (I).
* DMA reach: OVL `dma-ranges` 16 GiB (V dts:5966) and 34-bit addresses (V 1b). devonn's XNU RAM runs to 0x1c0000000
  (memory note devonn-full-ram; adt.py:6), so **most CoreAnimation surfaces will be above 4 GiB**: the .cpp refuses
  them today (`pa + allocSize > 1<<32`, .cpp:1667 and the flip buffer check :2736). On MT6855 allow < 1<<34 and
  write ADDR_MSB.

## 5. Code plan: a per-SoC table

**Selection.** Put the SoC on the display node, not in the kernel's Wi-Fi probe: `build/mios/tools/soc/mt6855.py`
gets `DISPLAY_SOC = 'mt6855'` (mt6781.py `'mt6781'`), and mkadt.py writes it as `('display-soc', cstr(...))` on
`/arm-io/disp0` (the node AppleCLCD matches, mkadt.py:226-236). It is a SoC fact, so the soc module is the right
home, not device/motorola/devonn/adt.py (that file holds the phone's FB/RAM); `connsys` on /arm-io/wlan
(bsd/dev/mt6855_scp.c:682, adt.py:284) is a Wi-Fi property and stays a fallback only. In `AppleCLCD::start`
(.cpp:471) read `getProvider()->getProperty("display-soc")`; absent or unknown = the MT6781 table (realme unchanged).

```c
struct mios_disp_soc {
	const char *name;
	uint64_t pa[10];                 /* OVL0, OVL2nd, LARB0, LARB1, DSI0, CCORR0, MMSYS, MUTEX, RDMA0, RSZ0 */
	const char *ovlName[2];          /* "OVL0","OVL0_2L" | "OVL0","OVL1_2L" (log/"disp regs" strings) */
	uint8_t  ovlLayers[2];           /* 4,2 | 4,2 */
	uint8_t  larbPort[2][2];         /* {1,2},{0,1} | {1,2},{1,2} */
	uint16_t elAddrStride;           /* 4 | 0x10 */
	bool     addrMsb;                /* false | true: L 0xf4c+0x20n, EL 0xfbc+0x10k */
	uint64_t dmaLimit;               /* 1<<32 | 1<<34 */
	bool     rsz, dsiPanel, ccorr;   /* true,true,true | false,false,(true after a probe) */
	/* rsz only: CG and route offsets/bits of 1d/1e; NULL rsz table on MT6855 */
};
```

| Constant (.cpp line) | MT6781 | MT6855 |
|---|---|---|
| DISP_OVL0_PA (1383) | 0x14005000 | 0x14002000 |
| DISP_OVL0_2L_PA (1384) | 0x14006000 | 0x14004000 (OVL1_2L) |
| SMI_LARB0_PA / LARB1 (1385-1386) | 0x14003000 / 0x14004000 | 0x14021000 / 0x14022000 |
| larb ports OVL0 / 2nd (1627-1629) | 1,2 / 0,1 | 1,2 / 1,2 |
| OVL_L_* offsets (1387-1400, 1403-1406) | as .cpp | same |
| OVL_EL_ADDR(k) (1401) | 0xfb0+4k | 0xfb0+0x10k |
| OVL_L_ADDR_MSB / EL_ADDR_MSB | - | 0xf4c+0x20n / 0xfbc+0x10k |
| address limit (1667, 2736) | 4 GiB | 16 GiB |
| DISP_DSI0_PA (1408) | 0x14013000 | 0x14017000 (offsets same; panel Hz/DCS off) |
| DISP_CCORR0_PA (1417) | 0x1400b000 | 0x1400a000 (offsets same) |
| DISP_MMSYS_PA / MUTEX (1427-1428) | 0x14000000 / 0x14001000 | same |
| DISP_RDMA0_PA / RSZ0 (1429-1430) | 0x14007000 / 0x14008000 | 0x14006000 / 0x14005000 |
| CG_* (1435-1443) | CON0 0x100: 0,2,3,4,7,14 | CG0 MUTEX0 0, OVL0 1, RDMA0 9, RSZ0 17; CG1 0x110 OVL1_2L 12 |
| MMSYS_OVL_CON (1444) | 0xf04 bit 3 | 0xF08 (OVL1_2L GO_BG bit 5) |
| MMSYS route regs (1445-1450) | 0xf14-0xf30 | see 1e; rsz disabled |
| MUTEX_MOD bits (1453) | OVL0 0, OVL0_2L 1, RDMA0 2, RSZ0 3 | OVL0 0, OVL1_2L 2, RSZ0 3, RDMA0 4 |

Code changes, in order:
1. `dispMap()` (.cpp:1555) maps `soc->pa[]`; the `mi_fb_pipe` default stays 1, and devonn's device.conf drops
   `mi_fb_pipe=0` once the probe matches section 2. Gate checks before any read of OVL1_2L/RSZ0/CCORR0 (CG bits above).
2. `findLKLayer`/`layerReads`/`oneLayer`/"disp regs" (.cpp:1580-1640, 2130-2160, 2795-2835, 3033-3056): loop bounds
   from `ovlLayers`, EL stride from the table, 64-bit address = ADDR | ADDR_MSB<<32 when `addrMsb`; save `fLkAddrMsb`.
3. `Target` (.cpp:353) gets `addrMsb`; `layerWrite` (.cpp:2006-2009) and `mios_fb_panic_show` (.cpp:1526-1529)
   write MSB before ADDR; `scanout()` and `flipSetup()` use `soc->dmaLimit`.
4. Flip back buffer: fPhys is LK's *second* buffer on devonn; `fPhys + size` (size 4320 x 2400 = 0x9e3400) =
   0xff4a9400..0xffe8c800, still inside videolfb's 0xfe0d0000..0xffec0000 (V arithmetic from adt.py:13-15, shim VIDEO_BYTES),
   so the current loop works; better to take LK's buffer list from atag,videolfb (buffer 0 at 0xfe0d0000 is free too) (I).
5. vblank: keep OVL FME_CPL polling; add a REG_CMT check when EN bit 22 = 0 so the old buffer is reused only after
   the commit (section 3). Optional fallback source: mutex0 EOF (0x14001004 bit 16).
6. rsz/Hz/DCS 51: `rsz = dsiPanel = false` in the MT6855 entry; `fRszArg` forced 0 with a log line.
