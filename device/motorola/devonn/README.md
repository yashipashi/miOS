# xnu_device_motorola_devonn

The moto g power 5G - 2023 (`devonn`, XT2311-3: MediaTek MT6855 / Dimensity 930, PowerVR BXM-8-256, 6 GB, UFS 2.2,
1080 x 2400 Tianma ICNL9922) for Open Mapple: its configuration (`device.conf`, `adt.py`, `configs/`) and the one
program that writes to the phone (`tools/devonn-fastboot.sh`). `lunch mapple_devonn-userdebug` selects it.

Checked out at `device/motorola/devonn` (the port's `apply.sh` puts it there).

## How it boots

`boot lk-shim`: the phone's LK loads `boot_b` as usual, but its kernel is the Open Mapple shim with the XNU payload
appended (`build/mapple/tools/lkshim_bootimg.py`); the header, the generic ramdisk and `vendor_boot` stay the phone's.
The shim (`mapple/loader/shim/mt6855.c`) switches off the watchdog LK armed, checks the screen, the payload and the
memory it is about to give XNU, then starts XNU with the root on `userdata` (LUN 2).

There is no dual boot: mtkloader does not know this SoC yet. Android's `userdata` is already gone on this phone.

## Writing to the phone

Only `tools/devonn-fastboot.sh`, from the bootloader's START screen:

```sh
tools/devonn-fastboot.sh preflight                       # reads only
tools/devonn-fastboot.sh boot "$OUT/boot.img" "$OUT/boot.json"
I_KNOW_USERDATA_IS_ERASED=1 tools/devonn-fastboot.sh root "$OUT/root.img"
tools/devonn-fastboot.sh restore-boot /path/to/stock/boot.img
```

It refuses unless the phone says devonn, XT2311-3, flashing_unlocked, slot b, LK's own fastboot and a 64 MiB
`boot_b`, and it writes nothing but `boot_b` and `userdata`. Each run leaves JSON evidence in `evidence/`.

To get back from any test: hold Power + Volume Down until the START screen. This LK has no working `fastboot boot`,
so a test image is always written to `boot_b`, and `restore-boot` puts the stock one back. Never run the firmware's
own flash scripts or `fastboot erase`: they erase `nvdata` (IMEI and calibration).

Licence: MIT (`LICENSE`); sources of the values in `NOTICE`.
