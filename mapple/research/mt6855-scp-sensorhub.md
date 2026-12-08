# MT6855 (devonn) SCP sensor hub: port plan

V = verified (source, stock .ko disassembly, DT or device log). I = inferred.
Sources: Motorola MT6855 kernel mirror https://github.com/fukiame/android_kernel_motorola_mt6855 (android12-5.10, the stock modules are 5.10.218, not 5.15), sparse copy at `stock/devonn-vendor/scratch-research/web/repos/fukiame_mt6855/` (shortened to `K/` below); `stock/devonn-vendor/dt/stock.dts` (`scp@1c700000`); `stock/devonn-vendor/modules/{scp,sensorhub}.ko`; `evidence/usblink-20261125T014510Z-wifi5.log` ("lkdt").

## 1. Start-up

- **LK loads the image.** The live LK tree has `mblock-25-SCP-reserved` 0xbf700000+0x500000 (the firmware's DRAM) and `mblock-26-reserve-memory-scp_share` 0x8f000000+0x8a0000. Neither is in stock.dtb, so LK adds them at boot (V, lkdt log). The shim already leaves both out of XNU's RAM, as it does every LK reservation (V, memory note).
- **The kernel releases reset.** `scp.ko` probe ends with `reset_scp(SCP_ALL_ENABLE)` (`K/drivers/misc/mediatek/scp/rv/scp_helper.c:2806`). The DT sets `secure_dump = "enable"`, so instead of `writel(1, R_CORE0_SW_RSTN_CLR)` it calls **SMC 0xC2000528** (`MTK_SIP_TINYSYS_SCP_CONTROL`) with x1 = 3 (`OP_RESET_RELEASE`, scp_helper.h:296). ATF then fills the DRAM_RESV registers and releases the core (V in source; the stock scp.ko loads `#0x528` into w0 ten times). LK probably leaves the core in reset (I). Step 0 checks this.
- Before the release Android only does clock work: `scp_pll_ctrl_set(PLL_ENABLE, CLK_26M)`, then releases the PLL after READY. After READY, `scp_A_notify_ws` writes 0xff to SCP_TO_SPM (cfg+0x94). With DVFS on, it also sends the ULPOSC calibration (`sync_ulposc_cali_data_to_scp`: IPI 5 `IPI_OUT_C_SLEEP_0` on mbox2, waits for a reply) and a frequency request (V source; whether we need these is I).
- **READY** arrives as IPI 22 `IPI_IN_SCP_READY_1` on mbox1. Its payload is a u32 that must equal `scp_sramSize` = **0x100000** (MT6781's was 0xC0000) (V).
- Register blocks (V DT): SRAM 0x1c400000 (1 MiB), cfg 0x1c724000, clk 0x1c721000, **cfg_core0 0x1c730000** (+0 RSTN_CLR, +4 RSTN_SET, +0x44/+0x48 DRAM_RESV addr/size, +0x54 REBOOT GPR, +0x70 STATUS (bit 0 gated, bit 1 halt), +0x80/84/88 PC/LR/SP), cfg_sec 0x1c7a5000. The wake handshake is unchanged from MT6781: INFRA_IRQ_SET/CLR at 0x10001b14/0x10001b18, 0xA0|bit (V `scp_awake.c`, `scp_reg.h:254`).

## 2. IPI transport (mtk_mbox + mtk_tinysys_ipi)

- The DT has 5 mboxes but `mbox_count = 4`, so only mbox0..3 are used. For mbox n: base 0x1c7fb000+n·0x1000 (0x100 B = 64 four-byte slots), set = base+0x100, clr = base+0x10c, init = 0x1c7a5020+4n (inside the secure page: never touch it). IRQs: SPI 0x206..0x209 (ipc0/1 0x204/0x205) (V).
- **Direct mode, no header.** The sender writes msg_size words at `base + offset·4`, then writes `1<<pin` to **set**. The receiver reads pending bits from **clr** (no `mboxN_recv` register exists), copies the slot and writes the bits back to clr. After every receive the AP writes 1 to SCP_TO_SPM (cfg+0x94). Before sending, the AP checks that the pin's bit in **set** is clear (busy otherwise) and takes the wake lock around the send (V `mtk-mbox.c`, `mtk_rpmsg_mbox.c`, `scp_awake.c`).
- **Pin layout** (V `scp_wrapper_ipi.c:mbox_setup_pin_table`, is64d=1): per mbox, sends first, then receives, in DT order. pin += ceil(size/2); **offset = 2·pin** slots. Worked out from the DT `send_table`/`recv_table` with the `scp_rv.h` enum:

| IPI | dir | mbox | pin | slot (byte) | words |
|---|---|---|---|---|---|
| 22 SCP_READY_1 | in | 1 | 12 | 24 (0x60) | 1 |
| 29 SENSOR_CTRL | out | 3 | 7 | 14 (0x38) | 16 |
| 31 SENSOR_NOTIFY | out | 3 | 15 | 30 (0x78) | 7 |
| 30 SENSOR_CTRL (ack) | in | 3 | 26 | 52 (0xd0) | 2 |
| 32 SENSOR_NOTIFY | in | 3 | 27 | 54 (0xd8) | 7 |

The stock sensorhub.ko uses exactly IDs 29/31 out and 30/32 in, and expects a 28-byte notify (V disassembly). The table above is computed, not seen on the device.
- **Compared with MT6781** (`mt6781_scp.c`): there, two 288-byte SRAM slots carried a `{id,len,…}` header and one GIPC doorbell, the core ran with cfg+0 = 1, READY was IPI 12, the sensor channel IPI 8 and nanohub IPI 24. Here every IPI has its own fixed slot and doorbell bit, there is no header, and the start goes through ATF.

## 3. Sensor protocol: MediaTek "sensors-2.0" sensorhub/transceiver (not nanohub)

This is `K/drivers/misc/mediatek/sensor/2.0/sensorhub/` (sensorhub.ko symbols match: `transceiver_*`, `share_mem_*`, `tiny_crc8`) (V). It has no nanohub ConfigCmd and no CRC32.

- **ctrl** (IPI 29): `{u8 seq,type,cmd,len; u8 crc8; pad; data@8}`, padded to whole words. **ack** (IPI 30, 8 B): `{seq,type,cmd,s8 ret,crc8}`. The AP checks seq/type/cmd and ret ≥ 0. **notify** (IPI 31/32, 28 B): `{seq,type,cmd,len,crc8,pad, i32 value[5]@8}`. The CRC-8 is Maxim/1-Wire (reflected poly 0x8C, init 0) over **only the first 4 bytes** (`tiny_crc8.c`) (V).
- ctrl cmds: 0 DISABLE, 1 ENABLE `{i64 delay_ns, i64 latency_ns}` (ENABLE also sets the rate), 2 FLUSH, 8/9 MASK/UNMASK_NOTIFY, 10 TIMESYNC `{i64 host_boottime_ns, i64 CNTVCT}` (every 10 s), 11 SHARE_MEMORY `{u8 n; {u8 type; u32 pa}[4]@4}` (36 B). notify cmds: 0 DATA, 1 FULL, 2/3 SUPER, 4 READY, 5 LIST. Data notify `value` = `{i32 wp; i64 scp_ns; i64 scp_counter}` (packed) (V). The delay is in ns (I, hf_manager convention).
- **Data arrives in shared-DRAM rings, not in IPI payloads.** Each `scp_mem_tbl` region starts with `{u32 rp, wp, buffer_size, item_size}` and the data follows at +16. The host initialises that header. Regions are packed in ID order from 0x8f000000 (I, from `scp_reserve_memory_ioremap` + DT table): SENS 0x8f2ca700 (+1 MiB, 36-B items), SUPER 0x8f763700 (+64 KiB, 76-B items), LIST 0x8f773700 (+4 KiB, 40-B `{type,pad3,u32 gain,name[16],vendor[16]}`), DEBUG 0x8f774700, CUSTOM_W 0x8f776700, CUSTOM_R 0x8f776800.
- **Record** `share_mem_data` (36 B, item_size 0x24 V in stock .ko): `{u8 type (Android type, NOT −1), u8 action (0 data, 1 flush), u8 accuracy, pad, i64 scp_ns@4, i32 value[6]@12}`. The host reads from rp up to the notified wp, then writes rp back. Values are scaled integers; divide by the sensor list's `gain` (I for the units). Time pairs the same way as on MT6781 (scp_ns plus the counter in each notify).
- Linux bring-up order (V `ready.c`, `transceiver.c`): after READY, send notify READY (cmd 4, type 0) and wait for the hub's notify READY (otherwise `scp_wdt_reset` after 5 s). Then SHARE_MEMORY (6 regions in 2 messages of ≤4), TIMESYNC, the LIST notify (the hub fills the LIST ring), and ENABLE per sensor.

## 4. Port plan

0. **Read-only probe** (a link command like `md dt`; touch nothing in 0x1c7a5000):
   - `md dt` the scp_share node.
   - cfg_core0 +0, +4, +0x70, +0x44, +0x48, +0x54, and PC +0x80 read twice (a moving PC means running, DRAM_RESV ≠ 0 means ATF released it).
   - The first SRAM words (non-zero means an image is loaded).
   - Each mbox's set/clr (0x1c7f{b,c,d,e}100/10c). mbox1 clr bit 12 set means READY is already waiting; then read slot 0x1c7fc060 (expect 0x100000).
   - 0x10001b14.
1. `bsd/dev/mt6855_scp.c` (transport): map SRAM/cfg/cfg_core0/mbox0..3, wake lock, `send(pin)`/`poll()` driven by the table above, polled every 2 ms like MT6781. Select it from the ADT (as `mt6631_wifi.c` does with "mt6855").
2. Start: if the core is held, issue the SMC (x0 0xC2000528, x1 3; `MappleCPU.cpp` already does SMCs). Wait for READY (30 s), write 0xff to cfg+0x94.
3. `mtk_scp_hub2.h` (pure, host-testable): crc8, ctrl/notify packing, ring read, record → `struct sh_record` (d[0..5]), so `MappleSPU.cpp` stays as it is. Then the handshake (READY ↔ READY), SHARE_MEMORY, TIMESYNC, LIST (log names/gains), ENABLE accel (1) at 10 ms, then gyro (4), then device orientation (27) or keep our own `sh_orientation`.
4. Keep the `mp_sensor_steps` gating.

**Risks.**
- SCP-side registers may hang the bus if the subsystem is gated. Read cfg first, and SRAM/mbox only if STATUS is sane.
- ATF may refuse the SMC from a non-Linux caller or need state set by `scp.ko` (I).
- The firmware may stall without ULPOSC calibration or a DVFS request (the DT turns it on: `do-ulposc-cali`; `scp_feature_tbl` asks 350 MHz for sensors) (I). Fallback: leave it on the 26 MHz/PLL clock.
- A missing UNMASK_NOTIFY may block data (the MT6781 lesson). Send cmd 9 once after setup.
- The region addresses are derived, not read: check `rp`/`wp`/`item_size` after the hub writes.
- The watchdog: if the hub never sends its READY, Android resets it. Log the PC instead.

Not checked: Motorola's own GitHub (MotorolaMobilityLLC) devonn repo; the mirror above is Motorola's mt6855 tree.
