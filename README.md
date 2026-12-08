# miOS

**miOS** (iOS on Motorola) runs iOS 16 on Android phones through a port of Apple's open-source XNU kernel. The
current target is the Motorola moto g power 5G (2023), codename **devonn** (MediaTek MT6855, PowerVR BXM-8-256 GPU).

miOS is a fork of [Open Mapple](https://github.com/open-mapple/manifest), which brought XNU and iOS to the realme 8i
(MT6781). It keeps that project's history: each of Open Mapple's repositories is merged in under its old path,
renamed from `mapple` to `mios`.

## Highlights

1. **Android compatibility layer** (`mios/gpu/android-compat/`): iOS loads and runs the phone's own Android vendor
   libraries, through a bionic-style linker, libhybris, libunwind and stubs for Android's libc. This is what makes the
   port feasible: rather than rewriting closed drivers, miOS runs MediaTek's. It is not tied to one driver or one phone.
   The GPU driver runs through it today. The same path could carry the camera, modem and sensor libraries, and other
   MediaTek phones.
2. **Hardware-accelerated iOS on a non-Apple GPU** (`mios/gpu/`): iOS's Metal and Core Animation run on the PowerVR GPU.
   Metal is translated to Vulkan (`metal2vulkan`) and runs on the vendor Vulkan driver (through the layer above), on
   top of an XNU kernel driver for the GPU. This is what gives the phone a usable, native-feeling interface.
3. **Cellular bridge** (`mios/cellular/`, `kernel/mediatek/common/bsd/dev/mt6855_*`): iOS's own CommCenter, which
   expects a Qualcomm modem, runs on an emulated Qualcomm baseband: the kernel speaks QMI to it and drives MediaTek's
   modem over CCCI and AT commands. Calls both ways with audio, SMS, the carrier name and LTE data work through
   stock iOS. It is specific to MediaTek modems.

## Status on devonn (8 Dec 2026)

### Working

| Area | Notes |
|---|---|
| Boot, home screen, touch | iOS 16 boots to SpringBoard; Chipone ICNL9922 touch screen |
| GPU | Metal on the PowerVR BXM-8-256 through the vendor Vulkan driver: hardware-accelerated UI and video playback |
| Storage and memory | UFS userdata as the root, grown online to ~235 GB; 5.7 GB of the 6 GB RAM usable |
| Cellular | calls both ways with audio, SMS, carrier name, LTE data, through stock CommCenter |
| Wi-Fi | joins networks and streams (YouTube in Safari) |
| Audio | speaker and earpiece outputs (AW88394 amplifiers), call audio |
| Vibration | iOS haptics on the AW8622x motor |
| Battery | level and charging through the MT6375 charger and fuel gauge |
| Sensors | accelerometer and device orientation from the MT6855 sensor hub (SCP) |
| CPU | all 8 cores run |
| Apps | Apple's apps install; unencrypted third-party apps run when registered directly (installd rejects ad-hoc signatures) |
| Volume up | to the iOS volume indicator |

### Buggy or partial

| Area | Problem |
|---|---|
| Rotation | the screen rotates one turn late: iOS gets each orientation within milliseconds, but Safari/SpringBoard act on it only after the next change. Full-screen video does not switch to landscape |
| Stability | the phone can hang without a panic under memory pressure (needs a long press to recover) |
| SpringBoard | can get stuck sending every launched app to the background; restarting SpringBoard clears it |
| Display | the CPU copies each frame into the bootloader's framebuffer, without frame-end sync (costs CPU per frame, can tear): the driver's direct-scanout and vsync path still has only MT6781's display register addresses |
| Power and volume-down buttons | read through the PMIC over SPMI; a real press is not confirmed yet |
| Logs | the unified log store grows without limit; the GPU firmware driver repeats one warning constantly |
| Thermal | no thermal driver and no battery temperature yet: keep heavy use short |
| App Store apps | FairPlay-encrypted, so they cannot run |

### Written, not yet tested on the phone

| Area | State |
|---|---|
| Cameras | four sensors (50 MP main, 2 MP macro, 2 MP depth, 16 MP front): power-up and chip-ID step done (`devonn_cam.c`); streaming, debayering and the iOS camera still to do |
| Flashlight | AW36515 flash driver behind iOS's torch (Control Center and lock screen) |

### Not tried yet

Gyroscope, compass, ambient light (auto-brightness), proximity (screen off in calls), microphone outside calls,
speakerphone during calls, Bluetooth, GPS, 5G, fingerprint reader, joining Wi-Fi from Settings by hand.

## Layout

| Path | What |
|---|---|
| `kernel/mediatek/common/` | XNU (xnu-8796.141.3) with the MediaTek drivers: display, UFS, USB, touch, Wi-Fi, modem, sensor hub, audio, cameras |
| `kernel/mediatek/mt6781/` | the MT6781 SoC layer (also built for MT6855) |
| `device/motorola/devonn/` | devonn: device tree generator (`adt.py`), `device.conf`, flashing tools |
| `device/realme/spaced/` | the realme 8i (Open Mapple's original device) |
| `build/mios/` | the build system (`envsetup.sh`, `lunch`, `mka`), ADT/payload/boot image tools, root image tweaks |
| `mios/loader/` | the shim between the phone's bootloader (LK) and XNU |
| `mios/userland/` | `miosd`, `mios-captured` (camera and torch services), the audio plug-in, tools |
| `mios/gpu/` | the GPU stacks: PowerVR (Metal over the vendor Vulkan driver via `metal2vulkan` and `android-compat`), Mali |
| `mios/cellular/` | the modem (CCCI) bring-up |
| `mios/research/` | notes on the MT6855 hardware (SCP sensor hub, cameras) |
| `vendor/mios/` | shared configuration and credits |
| `manifest/` | Open Mapple's old `repo` manifest, kept for history |

## Building

```
source build/envsetup.sh
lunch mios_devonn-userdebug
OUT=$PWD/out/native-data ANDROID_BOOT=stock/boot.img mka kernel shim adt payload bootimage
```

Local inputs that are not in this repository (see `.gitignore`): `.toolchains/`, `external/` (Mesa), `stock/` (files
from your own phone, such as its boot image and vendor modules), and `build/mios/research/ipsw-x/d22ap.adt`
(`build/mios/tools/extract-dt.py` makes it from your own iOS 16 IPSW for the iPhone X). No Apple or Motorola firmware is
included.

Boot-args are `mi_*` (Open Mapple's `mp_*`). Binary formats keep their original magic bytes (`MAPPLEPL` payloads,
`MAPPLEBR` boot records), so existing installs stay readable.

## Licences

Each directory keeps its own `LICENSE`/`NOTICE`: Apple's XNU is under the APSL 2.0; most miOS and Open Mapple code is
MIT; the Mali driver and `metal2vulkan` are GPL-3.0; libhybris, libunwind and the other third-party code keep their
licences. See `NOTICE`.
