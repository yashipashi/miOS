# iOS 16.7 ProMotion (120 Hz) on the iPhone X build: what QuartzCore needs

Question: what makes iOS 16 drive the display at 120 Hz, does the iPhone10,3/10,6 build (20H392, A11 cache) contain
that code, and what must our kernel / ADT / MobileGestalt provide.

Tags: **V** = verified in the binary (address in the iOS 16.7 20H392 arm64 shared cache, symbols from its local
symbol table) or at the cited file:line; **I** = inferred, not checked on the phone.

Sources: `out/ipsw/iPhone10,3,iPhone10,6_16.7.16_20H392_Restore.ipsw`; the cache is in the cryptex dmg
`087-86593-047.dmg` (`System/Library/Caches/com.apple.dyld/`), backboardd in the root dmg `087-86698-044.dmg`.
Dylibs extracted with `ipsw dyld extract` (blacktop ipsw, brew) into `out/promo-research/dylibs/` (QuartzCore,
IOMobileFramebuffer, libMobileGestalt.dylib, UIKitCore, BackBoardServices, AppSupport; Apple binaries, not for
commit), disassembly in `out/promo-research/*.dis`. Both dmgs were unmounted and the extracted dmg copies deleted.

## 0. Short answer

- The full ProMotion stack is in the iPhone X cache, compiled in and gated at run time (V, section 2). One
  MobileGestalt bool turns it on: **`SupportsPerseus`** = `GdXjx1ixZYvN9Gg8iSf68A` (V). QuartzCore calls the
  feature "APT" (`CADeviceSupportsAPT`).
- The rate comes from the IOMFB service property **`IOMFBDisplayRefresh`** (dict: `displayMinRefreshInterval`,
  `displayRefreshStepMachTime`), read once when backboardd's render server opens the display (V). There is no IOMFB
  selector for refresh rate or VRR in this build: no refresh/VRR export in IOMobileFramebuffer.framework (V).
- Our kernel already publishes `IOMFBDisplayRefresh` when the panel runs at 120 Hz or auto
  (MiOSFramebuffer.cpp:633-653). Without `SupportsPerseus` that already gives a 120 Hz heartbeat with every frame
  allowed (V, section 1c). With `SupportsPerseus` on, the step it publishes now (8.333 ms) would **cap at 60 fps**
  (heartbeat = step, minimum frame = 2 steps); the step must be 4.167 ms (V, section 1c).

## 1. How QuartzCore picks the refresh rate

### 1a. Gates (all in QuartzCore unless noted)

| What | Code | Tag |
|---|---|---|
| `CADeviceSupportsAPT` = `MGGetBoolAnswer("GdXjx1ixZYvN9Gg8iSf68A")`, cleared by env `CA_DISABLE_APT` != 0 | block 0x1884caf54, cfstring 0x1d5b5f2a0 | V |
| hash -> name: md5("MGCopyAnswer"+"SupportsPerseus") = `GdXjx1ixZYvN9Gg8iSf68A`; libMobileGestalt exports `MobileGestalt_get_supportsPerseus` (0x19c58c550) = `MGGetBoolAnswer` of that key | libMobileGestalt | V |
| `AppleDisplay::AppleDisplay` sets display flag bit 0x10 (word at Display+0x220) when supports_apt | 0x1883ae6fc-0x1883ae718 | V |
| `CADevicePrefers60HzAPT` = supports_apt && `CADeviceIsPhone` | 0x1884cc08c | V |
| `enable_frame_rate_features()` = Prefers60HzAPT && !`os_variant_has_factory_content("com.apple.coreanimation")`; it switches on `CADisplayEnableFrameRateArbitration` and `CADisplayEnableReducedServerVsyncRender` (each also forced by a debug flag) | 0x18834984c, 0x18839bf88, 0x188332cac | V |
| `CADeviceDisableMinimumFrameDuration` = Info.plist `CADisableMinimumFrameDuration` or bundle id prefix `com.apple.`; `...OnPhone` = Info.plist `CADisableMinimumFrameDurationOnPhone` | 0x1884cbbd4, 0x1884cbc94 | V |
| So on a "phone with APT" third-party apps stay at 60 fps unless they set `CADisableMinimumFrameDurationOnPhone`, Apple apps and SpringBoard/backboardd get 120 (Apple's documented iPhone 13 Pro behaviour) | | I |
| `CADeviceUseVBL`: ChipID 0x7000 or in `vbl_chip_ids` {0x7001,0x8000,0x8003,0x8001,0x8002,0x8004,0x8010}, or env `CA_FORCE_TIMER`; sets flag 0x20. A11 (0x8015) is not listed, so the render server paces from its own `CADisplayTimer`, not from IOMFB vsync | 0x18836d0e4, table 0x18856e5c0 | V (table), I (our ChipID is 0x8015) |

Other MG keys QuartzCore reads (decoded, none about refresh): `DeviceSupportsDCP` (IhNb6V2L1pt+hBlZMsm5FQ),
`DeviceSupportsASTC`, `HasExtendedColorDisplay`, `DeviceSupportsAlwaysOnTime`, `ChipID` (V). No "ProMotion",
"120Hz" or "MaximumFramesPerSecond" gestalt key exists: the 612 `MobileGestalt_get/copy_*` exports were hashed and
only `SupportsPerseus` matches the QuartzCore refresh gate (V).

### 1b. Native source of `SupportsPerseus`

The MG table entry at 0x1d7314240 pairs the hash string with answer function 0x19c569fcc (V). That function:
reads `IODeviceTree:/arm-io/disp0` property **`supports-apt`** (int; >= 0 -> true if non-zero); if absent, reads the
**`APTDevice`** CFBoolean from the `AppleCLCD` IOService (V, 0x19c569fd8-0x19c56a064). So either ADT
`/arm-io/disp0 supports-apt = <1>` or a kernel `setProperty("APTDevice", true)` on AppleCLCD answers it natively,
once the gestalt cache is rebuilt; the CacheExtra override answers it without touching either (I, same mechanism as
DeviceSupportsHaptics).

### 1c. Heartbeat, minimum frame duration, refresh rate (AppleCLCDDisplay vtable 0x1d5b38788)

`AppleDisplay::AppleDisplay` (0x1883adf4c-0x1883adfc8, V):
`IOMFBDisplayRefresh` dict -> `displayMinRefreshInterval` (CA_CFIntValue, sign-extended) stored at +0xaf0;
`displayRefreshStepMachTime` (int, mach ticks) -> `CATimeWithHostTime` -> +0xaf8, **zeroed unless supports_apt**.
The CFStrings are at 0x1d5b4d280/2a0/2c0. The property is read once, at display creation (backboardd start).

`heartbeat_rate()` 0x1882dc324 returns a period in seconds (V):
1. cached value; 2. env `CA_HEARTBEAT_RATE` (Hz, returns 1/x); 3. step (+0xaf8) if non-zero;
4. else `displayMinRefreshInterval` x 2^-32 (no APT) or x 2^-33 (APT), i.e. the interval is 32.32 fixed-point
seconds and APT halves it; 5. else 1/60 (constant 0x18855caa0 = 0.016666). Then, if the current Display::Mode word
(+0x230) is not -1: period = 65536 / mode.rate (bits 29..53, Hz in 16.16), halved when APT and mode bit 63 (VRR,
`-[CADisplayMode isVRR]` 0x1883b8904) is set.

`hardware_minimum_frame_duration()` 0x1883ac900: 1 heartbeat; 2 when APT and mode word < 0 (note -1 = "no mode"
is < 0). `minimum_frame_duration()` 0x1882bc4d0: APT and mode < 0 -> 2, or 4 when +0x878 is set (thermal
throttle, below); otherwise the hardware value. Both are clamped by a debug override. `Display::minimum_frame_duration`
base = 1 (0x1883697b0) (all V).

`IOMFBDisplay::refresh_rate` 0x1882bdf08 / `hardware_refresh_rate` 0x188530454: for a mode-type-1 display without a
mode, frame period = min_frame_duration x heartbeat; `dynamic_refresh_rate` 0x1885304e4 uses
`timing_server_frame_interval` / `preferred_frame_duration` x heartbeat when APT and arbitration are on (V).
`preferred_frame_duration` 0x1883766b0 picks 2 or 1 from `CADevicePrefers60HzAPT` (V).

Result for our internal panel (no mode list, mode -1; I that this is our case):

| SupportsPerseus | IOMFBDisplayRefresh | heartbeat | min frame | max fps |
|---|---|---|---|---|
| no | absent | 16.667 ms | 1 | 60 |
| no | minI = 8.333 ms (today's kernel at 120/auto) | 8.333 ms | 1 | 120, no arbitration: every client may tick at 120 (I) |
| yes | minI 8.333 ms, step 8.333 ms (today's kernel) | 8.333 ms (step wins) | 2 | **60** |
| yes | minI 8.333 ms, step 4.167 ms (or step 0) | 4.167 ms | 2 (4 thermal) | 120 with arbitration |

### 1d. Client side

`-[UIScreen maximumFramesPerSecond]` 0x1890029d0: 60 if `_UIVariableFrameDurationEnabled` and the app's SDK < 15.0,
else `_maximumFramesPerSecond` 0x18970e4f8 = round(1 / `_refreshRate`) (60 if <= 0) (V, UIKitCore).
`-[CADisplay refreshRate]` 0x188364940 reads the server's display-timings shared memory (+0x1b8 or +0x1d8) (V).
`CADisplayLink preferredFrameRateRange` -> `DisplayLinkItem::set_preferred_fps_range` ->
`DisplayTimingsControl::fps_range_to_frame_interval_range` -> `register_frame_interval_range` (MIG
`_XRegisterFrameIntervalRange`) -> `IOMFBServer::register_frame_interval_range` -> `FrameRateArbitrator::arbitrate`
(symbols V; call chain I from names). Debug env: `CA_FORCE_120HZ`, `CA_ENABLE_FRAME_RATE_ARBITRATION`,
`CA_ENABLE_ALL_FRAME_RATES`, `CA_FRAME_RATE_POLICY`, `CA_VELOCITY_THRESHOLD_120HZ/80HZ` (strings V; read through
`init_debug`, I; customer builds may ignore them).

## 2. Is the ProMotion code in the iPhone X cache?

Yes, all of it (V, symbols in QuartzCore 0x188284000+0x350000): `CAFrameRateRangeGroup`, `CADynamicFrameRateSource`,
`CA::FrameRateArbitrator`, `CA::Display::DisplayTimingsControl`, `IOMFBServer::register_frame_interval_range/
reasons`, `request_frame_phase_shift`, `post_frame_rate_power_log`, `AppleCLCDDisplay::heartbeat_rate/
minimum_frame_duration/uses_extended_display_timings/tracks_velocity`, `CAWindowServerDisplay minimumVRRVBLDelta/
maximumVRRVBLDelta`, `VRRIdleEnabled` (service property read in AppleDisplay, 0x1883acea8). Not compiled out; gated
by `SupportsPerseus` as above. UIKitCore has `_UIVariableFrameDurationEnabled`, `120HzRotationEnabled` (V).
`SupportsPerseus` is also read by MediaToolbox, SpringBoardUIServices, PowerlogLiteOperators, VectorKit, SceneKit,
PhotosUICore, CMCapture, AVConference (V, `ipsw dyld str`).
IOMobileFramebuffer.framework: no refresh-rate/VRR/timing API exists in this build (full export list checked):
relevant exports are `SwapSetTimestamps`, `EnableVSyncNotifications`, `FrameInfo`/`SupportedFrameInfo`/
`ChangeFrameInfo`, `SetParameter` (V). There is no CoreDisplay.framework in the iOS cache (V). backboardd has no
refresh code; BackBoardServices only says `BKSDisplayServicesSetRefreshRateSettings: feature removed` (V).

## 3. What the IOMFB side must provide

1. `IOMFBDisplayRefresh` on the AppleCLCD service before backboardd starts (V, read in the constructor only).
   - `displayMinRefreshInterval`: shortest panel frame, 32.32 fixed-point seconds (8.333 ms = 0x02222222) (V formula).
   - `displayRefreshStepMachTime`: with APT, this **is** the heartbeat; min frame = 2 steps, so it must be half the
     shortest frame (4.167 ms in mach ticks) or 0/absent (then minI/2 is used) (V).
2. Vsync: on A11 the render server runs from `CADisplayTimer` at the heartbeat (CADeviceUseVBL false) (V for the
   table, I for our ChipID). `IOMFBServer::vsync_callback(fb, a, hostTime, c, refcon)` 0x1882ba1ec takes arg 2 as
   host time (`CATimeWithHostTime`) (V); our kernel sends count, mach time, period (MiOSFramebuffer.cpp:685-700).
   So the kernel tick does not drive CA's frame clock today; it should still run at the panel rate so SwapWait and
   frame-end logic line up (I).
3. Present timing: `IOMFBDisplay::finish_skylight_update` calls `IOMobileFramebufferSwapSetTimestamps` with type 1
   (target presentation, host time) and type 2 per swap (0x18852c4e0-0x18852c528), and
   `CA::IOMobileFramebuffer::swap_set_time(IOMFBTimestampType, double)` 0x18853a528 (V). Honouring type 1 (show
   no earlier than that time) is what lets a 24/30/40 fps stream keep even spacing on a 120 Hz panel (I). Not
   required to reach 120 fps.
4. Thermal: `IOMFBServer::frame_info_callback` 0x1882bc6d4 reads frame-info dict keys `Presentation_time`,
   `Requested_presentation`, `Thermal_throttle` (> 75 -> throttle), `GP0/1_Max/Obs_BW`; with APT it sets +0x878
   (min frame 4 -> 60 fps) and calls `refresh_timer_interval` (V). Optional: no frame info = never throttled (I).
5. Adaptive/VRR: no negotiation call reaches IOMFB in this build; QuartzCore only lowers its own update rate
   (arbitrated frame interval x heartbeat). Panel switching 60/120 stays the kernel's job (our 0189 auto policy,
   MiOSFramebuffer.cpp:83-90) (I from the import list in section 2). `request_frame_phase_shift` exists but no
   IOMFB selector for it was found (I).

## 4. Minimal plan

1. Keep today's kernel path as the baseline: boot with `mi_panel_hz=120` (or auto) so `IOMFBDisplayRefresh` is
   published (MiOSFramebuffer.cpp:633). Measure first without `SupportsPerseus`: per section 1c this already
   gives a 120 Hz heartbeat (`UIScreen.maximumFramesPerSecond` = 120, CADisplayLink at 120, I). Check with an app
   printing `maximumFramesPerSecond` and display-link timestamps.
2. For ProMotion proper (arbitration, 60 Hz default for third-party apps, per-animation frame rates):
   - kernel: publish `displayRefreshStepMachTime` = 4.167 ms (`nanoseconds_to_absolutetime(4166667)`) instead of
     8.333 ms, or drop it; keep `displayMinRefreshInterval` = 8.333 ms.
   - gestalt: CacheExtra `GdXjx1ixZYvN9Gg8iSf68A` = true (SupportsPerseus). Native alternative: mkadt.py
     `/arm-io/disp0` (build/mios/tools/mkadt.py:230) add `('supports-apt', u32(1))`, or kernel
     `setProperty("APTDevice", true)` on AppleCLCD, then rebuild the gestalt cache.
   - kernel tick: follow 120 Hz while CA asks for frames (the 0189 auto policy already does); the CA timer will run
     at 240 Hz heartbeat with 2-tick minimum.
3. Optional later: honour `SwapSetTimestamps` type 1 in SwapEnd; send frame info with `Thermal_throttle` from the
   MT6855 thermal zones.

Risks:
- Step left at 8.333 ms with SupportsPerseus on = silent 60 fps cap (section 1c).
- 240 Hz heartbeat on A11 CPU: more server wakeups; the CPU renderer / GPU path may not sustain 120 fps (I).
- CA's software timer and the kernel's panel-locked tick are not phase-locked (A11 not in vbl_chip_ids): possible
  judder/beat at 120 Hz (I). Faking `ChipID` to a VBL chip would affect far more than CA; not advised.
- SupportsPerseus is read by camera, media, maps, SpringBoardUIServices, powerlog: they may expect A15 display
  features (e.g. AOD-adjacent paths, `VRRIdleEnabled`) and could misbehave (I).
- Third-party apps without `CADisableMinimumFrameDurationOnPhone` stay at 60 once SupportsPerseus is on (V logic).
- The CacheExtra override is lost when MobileGestalt rebuilds its cache (OS update/restore) (I).
