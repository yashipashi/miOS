# Cellular on devonn (MT6855 / Dimensity 930, integrated MediaTek modem)

## LTE indicator and Safari alert fixed, December 5

The owner confirmed all three on the final boot: LTE appears in the status
bar, Safari works without the cellular activation alert, and calls work
in both directions. The installed image is `out/cellular-fix/radio-identity/boot.img`, SHA256
`5c57329c0c691a2d4240dcdbdeb02716dd21d768b4804a7534c7a9689c5c2725`.

The activation indication encoded ICCID and IMSI with embedded two-byte
lengths. Apple's slot 1 parsers expect fixed arrays of 10 and 8 bytes. The
IMSI prefix became identity digits: stock CoreTelephony reported subscriber
MCC/MNC `080/02` against serving `232/03`, so home-country policy was false.
The corrected encoding carries the real SIM bytes without the extra lengths.
On hardware, both codes now read `232/03`, inHomeCountry is 1, and indicator
is 7 (LTE). No data-roaming preference was written by the diagnostic or fix.

A cellular-only HTTPS request returned 253,406 bytes with HTTP 200 in
0.39 seconds. There were startup configuration retries, then no further
transport reopen in the acceptance window. Incoming RING events and the
owner's call confirmation followed. Native active-context count is still 0:
data continues through MappleCellular; this does not establish native WDS or
an active 5G bearer.

The final kernel also resets VoiceQMUX in its existing storage, avoiding a
9 KiB temporary on the kernel stack. Mode and SIM diagnostic frames are
now 864 bytes. The synthetic BSP activation replay passes ASan/UBSan and
checks fixed-width decoding, missing identities, one-shot delivery and
privacy. The ARM64 build and all boot-image packaging checks passed.

The named-home/container-path experiment was rolled back after it exposed
unsupported PRI/GRI configuration transfers and reset loops. Do not deploy
`radio-home` or reapply that experiment alone. `~/open-mapple` remains read-only.
Details: `evidence/devonn-cellular-identity-20261205.txt`; private handset
trace: `evidence/cellular-20261205-radio-identity.log`.

## Baseband configuration reset loop, December 5 follow-up

The owner reported “Cellular Data Turned Off” and incoming calls going straight
to voicemail after the first configuration-only change below. That image is
superseded. Its successful helper transfers did not establish working native
telephony: CommCenter was repeatedly resetting its baseband connection.

The trace identified repeated carrier configuration pushes followed by
`Soft reset failed: Baseband never started filesystem sync`. The newer QMI
driver rejected disabled BSP settings, including MultiPDN, and the managed
profile's ordered eHRPD fallback list. Claude's reference accepted these
configuration requests. Temporary compatible replies stopped the reset loop
and restored an LTE entry in the public CoreTelephony query.

The permanent driver accepts validated requests to keep its optional BSP
features disabled; enabling them remains unsupported. It retains a bounded
virtual eHRPD fallback list, without activating an eHRPD bearer or changing
the physical LTE attach configuration. Malformed, duplicate and unsupported
fields are rejected. The BSP and WDS protocol replays passed, including an
AddressSanitizer/UndefinedBehaviorSanitizer run, and the ARM64 kernel built.

Installed replacement: `out/cellular-fix/radio-stable/boot.img`, SHA256
`f162cf04792a1a30aa2504b50dc55815971c6611811320744eb2cb307fa64705`.
On its fresh boot, without runtime QMI overrides, the native LTE entry
returned, the radio query reported online, helper-based HTTPS returned
253,406 bytes with HTTP 200 in 0.39 seconds over cellular, and stock Safari
recorded a successful unique-page navigation. No reset loop was observed in
the acceptance window. After the subsequent reboot the owner confirmed
incoming calls and MacRumors loading. They then reported no LTE/5G badge
and a Safari activation alert; those symptoms require separate acceptance.

Evidence: `evidence/devonn-cellular-radio-stable-20261205.txt` and the private
`evidence/cellular-20261205-radio-stable.log`. `~/open-mapple` remains read-only.

## First configuration-only attempt, December 5 (superseded)

The installed `native-ready-bearer` diagnostic image had `mp_mcell=0` and
`mp_ccact=0`. With Wi-Fi off, the modem registered at home, but pdp_ip0
stayed down with zero packets and stock Internet activation reported
`context is not assigned`. Native WDS still does not start a data session.

The replacement image uses the same December 1 kernel, shim and device tree,
with `mp_mcell=1 mp_ccact=1`: the existing MappleCellular service supplies
data and CommCenter retains the compatibility settings used for calls/SMS.
The normal device configuration now explicitly keeps MappleCellular enabled.
`~/open-mapple` was used only as a read-only reference.

On a fresh boot with Wi-Fi off, the service activated the carrier's Internet
APN and published pdp_ip0 and two DNS servers. The standard URLSession test
confirmed HTTP 200 and a cellular network transfer: example.com returned
577 bytes; apple.com returned 253,406 bytes in 0.76 seconds. Stock Safari
recorded a successful load and the expected title for a new unique example.org
URL. These tests use the helper; they do not establish native WDS data.
The modem also enabled stock SMS delivery. A fresh call/SMS exchange still
needs the owner's check.

Installed image: `out/cellular-fix/restored-data/boot.img`, SHA256
`51c742682d45f12dc72acb3dcb06542faf9bb8881cfbb6265fe3ff174df6c414`.
Build inputs, command line, boot-image checks and flash preflight are beside
the image. Measurements: `evidence/devonn-cellular-restored-20261205.txt`;
full diagnostic trace: `evidence/cellular-20261205-restored.log`.

## Native LTE attachment and offline clock, December 1

The physical Moto now returns the carrier-negotiated LTE attachment to Apple's WDS client.
The driver combines the real registration and negotiated attach parameters, so
CommCenter can read the Magenta APN and IPv4v6 family before it opens a data session.
The supported initial-attach request uses Motorola's modem operation and verifies the
APN, protocol and PAP setting against the modem. The separate 3GPP2 update is unsupported.
The full device trace on image `native-network-attach` shows native Get LTE Attach
Parameters returning unavailable before registration and succeeding after registration.

The MT6685 calendar now initializes the system's UTC date over SPMI. A standard iOS
process showed the correct date on a fresh boot with Wi-Fi off. Before this change
the phone booted into 1970 until an external time update.

On this image the stock Internet service still issued no WDS Start. A cellular-only
connection to MacRumors found no route and the modem counted zero packets. The
older helper is disabled. See `evidence/devonn-native-data-20261201.txt` for the
handset measurements.

## Magenta data profile and stock Safari, December 1

On cell24 with the older data service disabled, the owner installed the
removable Magenta data profile using Safari and Settings. On the next boot
stock CommCenter loaded `internet.t-mobile.at` as its Internet APN from
IPCU.100. The preferred data service reported LTE. Internet was marked
configured on the baseband (mask ID 0), while the selected connection
remained unassigned (ID -2). All five pairs of IPv4/IPv6 baseband
communication channels initialized; the modem received no WDS Start.

With Wi-Fi off, Safari reported -1018 on Magenta's Austrian home network.
The owner temporarily enabled Data Roaming. The LTE indicator appeared and
Safari returned -1009 instead. A separate HTTPS request for MacRumors
timed out after 60 seconds with zero bytes. The modem's data counters were
zero in both directions. The original roaming setting was restored.
An active Network.framework TLS connection explicitly requesting cellular
also found no path, for both a numeric address and the MacRumors hostname.

The native driver now answers DSD Get System Status (0x24), handles the
subscription (0x25) and emits indications (0x26) from the physical packet
registration. A separate boot image was built from the Claude-based tree
with cell24's device tree and shim. This test disables the older data service
and the CommCenter in-memory patches. On hardware, stock CommCenter
decoded the initial detached reply followed by a real LTE availability
indication after home registration. The Internet connection still had no
assigned context. Its native network agent was registered but inactive
and associated with no interface. A separate bootstrap agent attached to
pdp_ip0. An ordinary unprivileged query for device activation status was
denied, so its status remains unverified.

The owner connected to Wi-Fi and checked Settings → General → About.
No carrier update was offered. The same Moto fetched 423,238 bytes from
MacRumors with HTTP 200 in 0.32 s over Wi-Fi while a connection requiring
cellular had no usable path. Safari finished loading its main frame on Wi-Fi.
The owner's replacement profile includes both the Internet APN and the
LTE attach APN and protocol mask read from the real Magenta D22 settings
on the device. After Wi-Fi was switched off and the phone restarted, the
native Internet connection still had no assigned context. Safari returned
-1018, and a separate fresh HTTPS request received zero bytes in 61.01 s.
Modem diagnostics showed all PDP contexts inactive and no negotiated PDN.

See `evidence/devonn-native-data-20261201.txt` for timestamped observations
and `tools/magenta-at-data.mobileconfig` for the installed APN profile.

## Native data on the reconnected phone, November 30

The phone resumed its installed cell24 build from fastboot slot B. Its own
launchd log confirms `mp_mcell=0`. Use this explicit cell24 boot option for
native-data testing because the baseline source still has the older default.
No new kernel was flashed. The factory SIM
returned valid EF_IMSI (9 bytes) and EF_AD (4 bytes, two-digit MNC) for 23203.
The radio registered at home on LTE, packet attachment succeeded, and every
reported data context remained inactive. The native transfer to MacRumors
timed out after 61 seconds with zero bytes. The earlier helper-based transfer
does not measure data on this boot. The modem answers its factory 5G-option
query (`+E5GOPT: 5`). The factory default registration reporting mode
returns only `+C5GREG: 0`. Temporarily enabling mode 1 produced `1,1`
(home registration). Mode 2 supplied the location and access technology
7 (LTE), matching +COPS. Mode 0 was restored and re-read. The final
three +CESQ values stayed constant even while LTE measurements were
unavailable. These readings cannot establish an active NR data connection.

Opening MacRumors through the normal system URL service under the mobile
account reached stock Safari. Safari logged its main-frame navigation and
displayed NSURLErrorInternationalRoamingOff (-1018). Wi-Fi had no link
and the cellular interface still had zero transmitted and received packets.
Network.framework reported no usable default or cellular path. CommCenter
startup logs separately show it treating data as roaming and the home country
as unknown to its data policy. The roaming controller records invalid carrier
info and an inconclusive roaming calculation. The SIM and serving PLMN were
both 232-03 and the modem reported home registration. The roaming preference
was left as configured. The public CTCarrier fields in `ctstat` are static
for this SDK and do not diagnose the SIM identity. [Apple's iOS 16.4 release
notes](https://developer.apple.com/documentation/ios-ipados-release-notes/ios-ipados-16_4-release-notes)

CommCenter matched the **serving operator** 232-03 to an operator bundle. It
reported an unknown **SIM carrier** and an unassigned internet context. The
stock 23203 alias and the D22 internet APN are present on the handset. Its
live log shows the operator overlay failing and the mobile helper receiving
a link destination under `/private/var/wireless/Library/Carrier Bundles`.
The donor mobile helper uses the mobile account's carrier directories. Its
own log rejects destinations outside the directories it manages. The native
UIM read requests for EF_IMSI and EF_AD used the same USIM path and lengths
as the successful direct reads. The capture omits the native reply payloads.

`tools/carrier-paths.m` reproduces the directory error under UID 25. The
password database returns `/var/mobile` for mobile. CoreFoundation instead
returns the wireless home for every named account. Process startup installs
`CFFIXED_USER_HOME=/private/var/wireless` even if it is empty or absent
before exec. Clearing it **only inside the diagnostic** restores separate
mobile and wireless homes. The kernel's container-path stand-in reports a
Unix account home regardless of actual container assignment. Changing the
launch job's HOME alone does not correct this. There was no change to
CommCenter, MobileHelper, sandbox settings, or directory permissions during
the test. Both per-process container lookup APIs on this build use the same
account-home stand-in. The on-disk app container index can identify a stored
container, but does not record its assignment to a running process. No
independent source of verified assignments was found in the port. Both local
MediaTek targets use this provider. The staged donor has the container
manager daemons and an A11 kernelcache, but no standalone compatible
container policy module. The next acceptance check is stock MobileHelper
successfully creating the carrier links and stock CommCenter starting WDS.
Native internet and 5G throughput are unverified.

The working source handles WDS Get LTE Attach Parameters (0x0085). It
returns the network's APN and IP family for a confirmed active LTE attach
context. With the inactive
context observed here it reports information unavailable. The host QMUX
test and a replay on arm64 iOS passed. The installed kernel still has the
cell24 handler.

The working WDS driver also propagates BSD interface configuration failures
and resolves the returned IP and APN to the active modem context before
publishing a connection. Stop uses the unique handle from the WDS client
that established the connection, the radio's activation ID, and its normal
deactivation reply. Tests replayed the factory transaction and exercised
client release, stale handles and multiple channels on both the host and
the handset. These were isolated tests without a live internet session.
A confirmed network-initiated disconnect now queues removal of the old
interface address and route. Host tests verified that a replacement session
can reuse the same IP without losing its route.

The working NAS driver preserves the radio's home/roaming state in the
serving-system and system-info replies and notifications. It requests a
detailed 5GS registration report and distinguishes LTE from NR using the
reported access technology. All 15 registration replays passed in an
isolated program on the phone and 28 interface tests passed on the host.
The CCCI and baseband driver sources compiled to ARM64 kernel objects.

The live evidence is in `evidence/usblink-20261130T230536-native-resume.log`.
SIM payloads, long numeric identifiers, and serving-cell location fields
were elided after capture. The temporary diagnostics were removed from the
phone. It was left running the installed cell24 build.

## Loudspeaker, iOS audio route and motor (30 November, images aud1-aud5)

iOS now has a speaker route on devonn. An AVAudioSession probe on aud2 reported Playback with one output,
Speaker. PlayAndRecord reported Receiver plus MicrophoneBuiltIn, and Speaker after the speaker override.
Before the root change the same probe found zero outputs. A stock ringtone (Opening.m4r) played for 6 s
through MappleAudio.driver and /dev/mapple-audio into the kernel. There the bottom AW88394 (I2C9 0x34,
reset GPIO162, right I2S3 slot) came up with SYSST 0x0311, meaning PLL locked, clocks stable, boost done
and switching. The sound reached it through memif DL1 from a 16 KiB ring in the audio SRAM at 0x11052000,
then O0/O1 and I2S3. DL1 ran with zero underruns and zero dropped frames. The amplifier uses its factory
channel-1 Bypass preset (no DSP firmware) 12 dB under that preset's level (`mp_spk_below`, eighths of a
dB), with the speaker guard in front. iOS's Receiver route plays on the earpiece amplifier (0x36) at the
voice route's 18 dB attenuation. Both amplifiers go down after 3 s of silence. A call's voice route always
closes iOS playback first, so the ringtone stops when a call is answered. No one has listened to the
phone yet, so audibility and loudness are unverified.

Root changes, all additive (stock/devonn-root-backup/audio-20261130/MANIFEST.txt): a full copy of the
donor's /Library/Audio/Plug-Ins/HAL.disabled/VirtualAudio.plugin in HAL/ (with its empty .lproj
directories; without them VirtualAudio crashed mediaserverd in CFStringAppend while it named the
built-in microphone port), /System/Library/Audio/Plug-Ins/HAL/MappleAudio.driver, and the test tools
audprobe, audcp and audvib in /private/var/root/mapple-dev. The HAL.disabled copy stays in place.

Motor: the AW86224/5 haptic driver answers on I2C3 0x58 once GPIO12 (its reset) is switched from LK's
JTAG function to GPIO. In CONT mode a 150 ms test buzz entered drive state 0x06 (aud4,
`mp_haptic_test=1`). The ADT now carries /product/haptics (`adt --ufs --haptics`). MobileGestalt still
answers DeviceSupportsClosedLoopHaptics false from its cache, though, so iOS does not open
/dev/mapple-haptic and AudioServices vibration does not reach the motor yet. Regenerating the
MobileGestalt cache would fix this, but it would also change other cached answers (e.g. HasBaseband),
so it has not been done.

Code: iokit/Kernel/arm/MTKDevonnReceiver.inc (DL1, both amplifiers, preemption by the voice route),
bsd/dev/devonn_speaker.c (feeder, boot-args mp_spk, mp_spk_below, mp_spk_gain, mp_spk_tone),
bsd/dev/devonn_haptic.c (mp_haptic, mp_haptic_test), device/motorola/devonn/adt.py (speaker-*
properties from aw883xx_acf.bin, sram-base, i2c3, output pins 12 and 162).

## Native CommCenter over an emulated Qualcomm baseband (29 November, images cell1-cell5)

Approach: the stock CommCenter/ABM stack stays unmodified on disk. The kernel
makes ABM skip BBUpdater and answers CommCenter's QMI from the MediaTek radio.

- Fake baseband boot (bsd/vm/vm_unix.c, `mapple_code_patch_apply`): when
  CommCenter maps the shared cache, the kernel verifies ten instructions of
  `capabilities::bb::abm::shouldBoot()` (libBasebandCapabilities, unslid
  0x1ae1df4a8, 20H392) and writes `mov w0,#0` into a private copy-on-write
  copy of that page (as a debugger would; same patch as redfin 1061). ABM then
  takes "Faking bootup" and waits for the baseband-alive message. Nothing on
  disk changes. Boot-arg `mp_abmfake=0` disables it. Log: `MT6855 abm:`.
- MT6855Baseband.cpp: on manager start (selector 0x16 = 1) the kernel powers
  the modem itself (ABM no longer does on the fake path), reports "in reset"
  until the CCCI handshake HS2, then sends 0xe3ff8001. Unknown AppleBaseband
  selectors succeed (0x10 diag ready = 1). AppleBasebandPCIControl has
  `bootstage` 2; interfaces carry `ABPInterfaceIndex` (pbl 0, diag 2, refs 3,
  qmux1 4, qmux2 5). `refs` and `diag` are accepting null pipes: without
  `refs` ABM resets with "failed establishing transport for filesystem sync".
- MT6855VoiceQMUX.h is now a general QMUX server: CTL (any service gets a
  client), DMS (IDs, capabilities, revision, operating mode get/set via
  CFUN), NAS (serving system, SysInfo/SigInfo with periodic indications from
  CREG/CEREG/COPS/CESQ), UIM (card status, read transparent/record, file
  attributes through +CRSM), VOICE (dial, answer, end, call status, DTMF),
  WMS (raw send through +CMGS, MT messages from +CMT as transfer-route
  indications), Apple BSP 0xe2 (activation 0xb00c with the card's ICCID/IMSI,
  0xb001, 0xa000/0xa001, 0xb004/0xe014 = 0 activated), PDS, MFSE. Unknown
  requests get an empty success; each new (service, message) is logged once
  (`MT6855 qmi: NEW`). `md qmi` lists what was seen; `md qmi set SVC MSG
  ok|drop|err:N|resp:HEX` overrides an answer at run time; `md qmi trace 1`.
- Tools: `tools/cclog.m` prints CommCenter's unified log on the phone
  (`run /private/var/root/mapple-dev/cclog CommCenter SECONDS 'a|b'`), pushed
  with pushfile; build with the iOS SDK and mstat.entitlements.
- Results: cell1 fake boot taken, CommCenter engaged QMI (114 message types).
  cell3 (with `mp_md=2`, required on the build command line) UIM files read,
  radio state Online, resets every 11 s for the missing refs pipe. cell4 refs
  fixed; next reset was an ATCS timeout on NAS 0x34 (answer now result only).
- cell5-cell7: ATCS_TIMEOUT resets on many services were lost replies: the
  interface open was exclusive (IOService::open), so the second QMUX stream
  on a pipe and a restarted CommCenter could not open it. Opens are now
  shared; an undeliverable frame is dropped instead of blocking the queue
  (`MT6855 voice: <pipe> requests N delivered M` every 20 s). cell7 ran
  with zero resets; the user placed and answered calls with the stock Phone
  app (two-way audio). The answered call dropped after 5 s: CommCenter hit
  an assert parsing our NAS Signal Info indication when the call fell back
  to UMTS (GSM/WCDMA TLV ids 0x12/0x13 were swapped). Fixed in cell8.
- cell8/cell9: WDS start network (CommCenter's APN, EAPNACT, pdp_ip0,
  runtime settings), WMS transfer route without the SMSC prefix, DTMF ids
  0x29/0x2a, remote party number TLVs from +CLCC, NR5G sys/sig info TLVs
  (from +C5GREG and the +CESQ ss_* fields), system selection with the NR bit.
  QMI layouts checked against libqmi's service JSON.
- cell10-cell13 (30 Nov): WMS service ready (0x5c = 3GPP ready, 0x4a, 0x40),
  CMGF/CNMI retried every 5 s until the modem's SMS stack accepts them
  (it answers ERROR for ~15 s after SIM init), NAS 0x44/0x39 carrier name
  from +COPS. Incoming SMS reached CommCenter on cell12 but
  MessagesBlastDoorService trapped: "BlastDoor cannot run unsandboxed."
  (BlastDoor/Sandbox.swift; `sandbox_check(pid, NULL, 0)` must return 1).
  bsd/kern/amfi_stub.c now answers Sandbox op 2 with "sandboxed" for
  processes named *BlastDoor* only (redfin 1292 equivalent); op 0x41 (state
  flag) already succeeds. 5G: AT+ERAT=? offers (0-8, 10-12, 14), +C5GREG
  gives no state; +EPBSE has GSM, UMTS and 8 LTE words, no NR field.
- cell14-cell20 (30 Nov): user-verified on cell18: calls both ways with audio,
  ringtone (audio helper's loudspeaker route), incoming and outgoing SMS,
  carrier name in Control Center.
  - Carrier name: CommCenter subscribes to NAS Current PLMN Name (register
    indications TLV 0x1e); the kernel sends indication 0x0061 (PLMN, short and
    long name, UCS2) when registration/name are known. 0x44/0x39 use UCS2.
  - Incoming SMS: Sandbox op 2 "sandboxed" for processes named *BlastDoo*
    (p_comm truncates MessagesBlastDoorService).
  - SMS ready: CommCenter parses WMS Get Service Ready Status TLV 0x11 as one
    byte (1 = 3GPP). BSP 0xb00c activation indication deferred until the radio
    has service (redfin 1084); 0xb004/0xe014 answer "not supported".
  - Local CommCenter code patches (kernel, private COW pages, verified words,
    boot-arg mp_ccact=1, now default in device.conf): 0x1007ebca8 baseband
    activation status -> true (SMS sending), 0x1003cb48c data-capable stub
    -> 1 (redfin 1156; clears kDataNotSupported{ActivationStatus failed}).
  - Data via CommCenter (open): pdp_ip0 now exists when ApplePDPHelper opens
    AppleIPAppender, whose other selectors succeed. CommCenter still reports
    kDataNotSupported{context is not assigned} and uses the 'fake' APN
    (carrier bundle overlay write failed, sqlite "disk I/O error" on /var).
    Next: WDS profile list/settings (0x2a/0x2b/0x2c) and the context
    assignment path; then let MappleCellular step aside.
  - 5G: AT+ERAT=? (0-8, 10-12, 14), +C5GREG without state, +EPBSE without NR
    words: no NR mode is offered by this modem configuration.
- cell21-cell24 (30 Nov, data):
  - sqlite "disk I/O error" = EACCES: the Sandbox stand-in's op 4 (container /
    home path) gave every uid but mobile /var/root. It now returns the iOS
    /etc/passwd home (_wireless 25 -> /var/wireless, ...). CellularUsage.db is
    created in /var/wireless/Library/Databases on cell21.
  - MappleCellular is the data path today (DPMAIF counters, pdp_ip0 up via
    EAPNACT + EIF). Fetch timings on it: example.com 0.14 s, macrumors.com
    563 KB TLS in 0.40 s; Safari's slowness is not the network.
  - mp_mcell=0 makes kern.mapple_modem answer ENXIO so MappleCellular idles
    (no root change). Default stays on until CommCenter's data works.
  - CommCenter data (mp_mcell=0): no WDS start; DATA.ServiceController goes
    kDataNotSupported(ActivationStatus failed) -> (context is not assigned)
    and the only APNs are Special.500 'fake' and Special.501 'sos' (no
    carrier-bundle APN). WDS requests seen: 0x0001 0x0003 0x004d 0x0030
    0x003e 0x00cd 0x0085 0x00a2 0x00c8 0x555b; no profile list 0x2a-0x2c.
    WDS 0x555b answered with an error made no difference. cell24 withholds
    the PLMN until 300 ms after the BSP activation indication (redfin
    1087/1094): no change on its own.
  - Next (offline): the carrier bundle match (MCC 232 / MNC 03 bundle, the
    overlay write that failed under /var/root before the home fix), the
    context-assignment code in CommCenter (string "context is not assigned"
    at 0x1012755ea, check at 0x100f2f804 -> 0x100f2fd60 / vtable 0x3e8,
    0x3f0, 0x2d8), and AppleIPAppender method 0xc (3 scalars in, 4096-byte
    struct out; answered zeros).
  - Tools: tools/cclog.m (`cclog live PROC SECS 'a|b'` streams live; store
    mode reads persisted logs; arguments must not contain spaces),
    tools/ctstat.m, tools/fetch.m, tools/sqltest.c.
- Test plan when the phone is back (one devonn-test run each):
  1. cell24 + `cclog live CommCenter 200 bundle|Bundle|APN|context` from boot
     to see the carrier bundle selection and why only 'fake'/'sos' APNs exist.
  2. If the bundle path is fixed: Wi-Fi off, Safari, then `md data` counters
     and "MT6855 qmi: WDS start network" in the kernel log.
  3. 5G: `md at AT+ERAT?`, `md at AT+EPBSE=?`, `md at AT+C5GREG=2` then
     `AT+C5GREG?`; record the answers.
- No root file was changed on the phone for the cellular work (the audio
  helper's additive changes are listed in its own section).


## Stock Phone dialing on 28 November, devonn

The USB screen capture and the Apple service logs from the operator's 2200
voicemail test are under `evidence/codex-modem/stock-keypad-route/`. At
15:46:13 in the handset log, the stock calling UI considered the request valid
and calling available. The call reached callservicesd and CommCenter's built-in
carrier provider. CommCenter attempted a normal dial on slot `kUnknown`, then
its call module logged “Radio is not on and call is not emergency. Cannot
dial.” The physical modem log showed no outgoing ATD for the test, and the
native screen displayed Call Failed. The positive prompt and keypad paths have
different activity IDs and both reached the same radio check.

At this point the physical modem returned CFUN 1 (full functionality), ready
USIM, and circuit and packet service on Magenta. The stock provider existed
but returned zero sender identities. The restart log on this build records
the user's airplane-mode preference as false, requested operation online,
and reported radio operation offline with the baseband in reset. An empty
line list alone does not explain the keypad rejection. The stock call module
logged the radio check as the reason. The preexisting data-service identifier
also does not establish a working carrier line.

## Current handset image, native-carrier-reports

The radio transport now implements the DMS operating-mode query and subscribed
mode-change reports used by the donor radio driver. It reads the actual modem
with AT+CFUN?. The UIM service implements the single-slot card-status event
expected by the donor SIM driver. It samples the physical card, returns its
actual application state, and retains the last known state across read errors.
The outgoing voice channel also preserves call-end notifications per client.

An independent client on the flashed Moto received online mode through both
the query and the registered event. It received USIM ready (7) through the
card query and event. The physical modem was registered for circuit and packet
service. These checks exercised the production protocol handlers in an
isolated session. The physical SIM stayed inserted throughout the handset
test. The host tests cover removal, reinsertion, PIN state and report queues.

The cold boot and the CommCenter restart after Magenta registration each
recorded sixteen Qualcomm PCI boot-register 4 reads, zero native QMI channel
opens, and zero stock DMS/UIM requests on those channels. Stock Phone's
provider still returned zero line identities. The restart log records
BBUpdater error 98, the radio offline and in reset, and a skipped SIM query.


An ordinary client also sent a read-only operating-mode query through Apple's
baseband manager. The stock radio driver logged “Getting operating mode”.
The diagnostic received no mode within 90 seconds, and the kernel trace
recorded no stock radio-mode request. The QMI transport service had created
its software channels, then remained disengaged through the modem boot failure.
The query and its trace are in `mode-query-long.txt` and
`mode-query-long-console.log` alongside the other handset evidence.

The boot image hash starts with b54c20c55d503a3c. The image report, measured
results and Apple logs are in `evidence/codex-modem/native-carrier-reports/`.

## Previous handset image, native-radio-interest

The devonn driver now reports the MediaTek firmware-ready transition after
the modem completes its second handshake and the power controller shows the
modem powered and out of reset. It also reports an observed hardware reset.
These notifications use the general-interest messages expected by the donor's
baseband reset observer. A late subscriber can read the physical reset bit.

On three boots of this image the kernel recorded the firmware-ready message.
On the 23:33 boot, CommCenter subscribed at 23:33:17 and 23:33:18 Vienna time.
The modem completed its handshake at 23:33:38.808. The kernel sent its
notification one millisecond later. CommCenter requested Qualcomm PCI boot
register 4 again at 23:33:39.763. The aggregate IOKit result does not identify
which subscriber handled the message. The stock log service was not available
at the instant of that handshake.

A separate test restarted CommCenter with no call in progress and the modem
already registered on Magenta. The physical SIM and radio queries reported
a ready USIM and both circuit and packet service. The restarted CommCenter
recorded 16 first-stage chip-information failures (BBUpdater error 98), reported
the SIM absent to its call provider, and published BasebandBootStateDead.
The native radio-access count was zero. The donor's normal boot path sets up
its recovered-modem action after successful updater completion. No native
incoming or outgoing carrier call has been verified on this image.

Boot and handset evidence is under
`evidence/codex-modem/native-radio-interest/`. The cold-boot kernel trace
is `abm-confirmation-console.log`. The registered-radio test records both the
kernel trace (`registered-restart-console.log`) and the system service's log
(`registered-restart.txt`).

## Previous handset image, native-voice-profile

This image includes the local devonn vendor SpeechGeneral Common parameters
in the 128-byte modem speech-start message. It preserves the board's 32 kHz
modem and 48 kHz handset rates. The short 48 kHz local-tone test passed with
mean-square quiet 579952 and tone 32440874. With both serial clocks active,
digital mute produced zero data edges and the local tone produced 714.

Two outbound modem-console calls to the SIM's Magenta mailbox reached the
connected state on 27 November. The first call's three adjacent receiver
samples were silent. On the second call, seven measurements spaced across
the connected interval gave data-transition counts 389, 530, 0, 0, 302, 0
and 201, each in 2048 pin reads. Both calls released. This distinguishes
actual serial activity from a permanently silent link. These measurements
do not establish intelligibility or end-to-end microphone audio. Stock
CoreTelephony and CallKit still saw no carrier call during the first test.

After release the handset registered on Magenta and an iOS HTTP client fetched
604717 bytes from www.macrumors.com via cellular. Logs and the boot image
report are under `evidence/codex-modem/native-voice-profile/`.

## Stock carrier startup and devonn voice clocks

The installed D22AP donor uses Maverick/QMI. The restore image also contains
an Intel ICE/ARI backend for D221AP. The installed command-driver factory
names the M and K libraries directly. Both modem managers enter a firmware
updater during normal startup. On D22AP the kernel sees a request for PCI
boot register 4 and the stock transport reports a failed 96-byte read. The
available trace does not show that the register itself is a 96-byte record.

The factory devonn audio options enable both a 48 kHz handset path and
hardware speech sample-rate conversion. The factory speech controller
defaults the modem PCM rate to 32 kHz. The driver now uses SRC1 between the
microphone and PCM2, and SRC3 between PCM2 and the receiver. On the first
converter build, the physical modem acknowledged speech-on and speech-off
at the new rate. During a controlled local tone, the receiver serial data
pin changed 705 times in 2048 samples. Muting that source at the generator
produced no data transitions while both serial clocks remained active.

The local acoustic test used the AW88394's factory receiver gain only for
its bounded test tone. Live call volume retains its existing attenuation.
Two tests on the calibration image measured tone-to-background
mean-square ratios of 30.9 and 9.9. The microphone ADC reported tune 21
without needing a reset. The handset logs are under
`evidence/codex-modem/native-receiver-calibration/` and
`evidence/codex-modem/native-voice-converters/`.

On the native-voice-codec image Magenta voicemail connected on a real
modem-originated call. PCM2 read back 0x57 (32 kHz) and the SRC control
registers read back 0x00a8008a and 0x05. The modem reported wideband and
then narrowband. The driver acknowledged both 194-byte codec indications.
Three 2048-sample checks of the serial data pin at the receiver measured
544, 526, and 484 transitions. The same calibrated probe had recorded
zero transitions with the generator digitally muted and both clocks active.
These counts establish data at the amplifier during a carrier call. They
do not identify words or establish that the remote party hears speech.

While that same call was active, stock CoreTelephony reported zero radio
access entries and the CallKit observer reported zero calls. On release the
modem reported no calls. The logged image and handset trace are under
`evidence/codex-modem/native-voice-codec/`.

## Earlier handset image, native-call-events

A foreground CallKit registration test used a locally installed UIKit app with
its own identifier, `local.devonn.callcheck`, and the VoIP background mode.
On 27 November the handset operator opened the app from the Home Screen.
At 10:06:22 handset time, callservicesd declined the connection because it
could not create a CXXPCCallSource. The app received providerDidBegin and
then providerDidReset, and the USB screenshot showed “Call provider reset”.
The log alone gives no more specific cause. Inspection of the donor CallKit
implementation subsequently showed that the call source requires the signing
application identifier before it checks the VoIP background mode. The local
test bundle had no signing entitlements, and this Mac had zero valid signing
identities on 27 November. This test therefore did not evaluate a normally
provisioned third-party calling app. No call was reported by the app. The test app was removed through the same installer. Its trace is in
`evidence/codex-modem/native-provider/app-log.txt`.

A later USB check on the same boot found zero native radio-access entries.
The cellular HTTP client received 605116 bytes from www.macrumors.com in
0.49 seconds. The local receiver/microphone test measured mean-square levels
of 1689718 with the receiver muted and 2459138 with the tone enabled. This
was below its twofold threshold and does not verify either direction of a
carrier conversation.

On 27 November a real outgoing test call to Magenta's 2200 voicemail number
reached connected state on the handset. The call was placed through the modem
console. The native command interface saw one call. While CLCC still reported
the outgoing call active, stock CoreTelephony reported zero radio access
entries and the CallKit observer saw zero calls. Hang-up released the call,
and the command interface returned to zero. Neither test call used DTMF.

The driver now serves UIM Get Card Status from the physical SIM. It reads the
EF.DIR file descriptor before reading the records. This card has two 22-byte
records and one USIM application. On a fresh boot the command interface
reported present and application ready (7). The modem separately reported
registered on Magenta LTE with circuit and packet service attached.

With the previous five-second polling, a short call could connect and end
before speech started. The driver now wakes a worker on modem call events,
queries the current call list, and enables or releases the receiver and
microphone route accordingly. It retries a call-list read when the modem
changes call state during the query. During the repeat voicemail call the
modem reported connected at 18:54:50.205, acknowledged speech-on at
18:54:50.327 and acknowledged speech-off 21 ms after release. These are
hardware and modem acknowledgments. Audible downlink and intelligible
uplink still lack end-to-end verification. The earlier local acoustic test
did not meet its tone-to-background criterion.

After a restart with the SIM ready and the modem registered, stock CommCenter
read the existing manager state (1), cleared it to 0, then set it back to 1.
It retried the Qualcomm boot interface and returned BBUpdater error 98. The
trace contains zero opens of either native command channel. The new SIM and
call functions are exercised by an independent client in the driver. Stock
Phone remains blocked before those functions. The handset and restart traces
are in `evidence/codex-modem/native-call-events/`.

## Earlier handset image, native-wake

Settings shows Cellular with the status Error. On this boot the physical SIM
reported READY. Its application directory returned a USIM application, and the
radio reported Magenta LTE with circuit and packet service registered. An iOS
HTTP client retrieved 590549 bytes from www.macrumors.com over cellular in
0.46 seconds. That timing is for one page response.

The native-wake CommCenter and kernel logs show the same failure on this
image. The legacy Maverick manager opens the PCI boot interface and requests
register 4. The updater returns error 98 during its first-stage chip query and
publishes BasebandBootStateDead. CoreTelephony reports zero radio access
entries. The donor's baseband manager always requests a modem boot on this
build. The Motorola startup already runs the factory firmware, but this
iOS manager has no identified MediaTek boot adapter. The native voice
transport therefore never receives the call. The UI capture and corresponding
logs are in evidence/codex-modem/native-wake/.

## Handset checks on the native-serving and native-speech-ack images

The command transport now answers NAS Get Serving System from CREG, CEREG
and CGATT on the physical modem. On Magenta it returned registered, circuit
and packet service attached, 3GPP and LTE. Network and voice clients can use
the same client number independently. An iOS HTTP client fetched the full
MacRumors homepage on cellular (595914 bytes, HTTP 200). After a restart of
stock CommCenter with the modem already registered, CoreTelephony still had
zero radio access entries. Its log records the chip-information error and the
baseband manager declaring the modem dead. The Apple call channel stayed
closed. The restart log is in evidence/codex-modem/native-serving/.

On the handset the factory speech processor acknowledged both SpeechOn
(0xaf20) and SpeechOff (0xaf21). The USB speech check verifies both responses
and releases the handset route with the modem idle. The audio route also now
includes outgoing alerting for early media. The native call channel reconciles
the inventory every two seconds while subscribed in case a progress event is
lost. A conversation with audio in both directions is still unverified.

## Native Phone on the Moto, 27 November 2026

The native-pbl image exposes the QMUX channels requested by the donor iOS 16
libraries. A VOICE Get All Call Info request on the handset completed against
the actual modem with an empty call list. Host tests cover ringing and release
messages and the dispatch of dial and answer requests. Stock Phone has not
completed a call through this driver.

The old hardware inventory predated the baseband device-tree entry. After iOS
rebuilt the inventory it reported HasBaseband, the MT6855 chipset, and cellular
data capability. CoreTelephony returned a cellular service ID. The root image
builder now installs the D22AP donor's radio files in the preboot firmware
directory. The boot code starts the actual MediaTek modem on CommCenter's power
request and checks the hardware power and reset signals.

On this build CommCenter finds the PCI controller, opens the primary bootloader
channel and requests boot register 4. The MediaTek CCIF driver has no equivalent
for that Qualcomm boot-key query. Apple's updater logged error 98 while querying
first-stage chip information and never opened a QMUX voice channel. iOS therefore
still reported zero radio-access entries. Separately, the factory modem registered
on Magenta LTE and transferred the MacRumors homepage over the mobile interface.
The startup trace and stock updater log are under
`evidence/codex-modem/native-pbl/`.

## Hardware status on 26 November 2026

### Safari and native voice, evening hardware tests

MobileSafari fetched uncached Cloudflare payloads and timed their complete
bodies with the browser's performance clock. A single 8 MiB request took
3.429 seconds (19.57 Mbps). During a four-request 16 MiB transfer the
physical-channel query listed LTE B3 and NR n78 (100 MHz). Safari measured
15.90 Mbps. That query supplies no per-radio byte counts. Standalone-only
selection found an n78 cell without packet registration. With LTE B20 as the
only allowed anchor, COPS reported access technology 13, the physical-channel
query listed only B20 during a 2.46 Mbps transfer, and a repeat on automatic
bands measured 4.90 Mbps. The modem's original band masks, automatic operator
selection and 5G preferences were restored. Receipts and modem timings are in
the development copy under evidence/codex-modem/{voice-nr-console.log,callstate/}.

The driver tracks modem call IDs across RING and ECPI in either order, outgoing
ID assignment, hold, connection and per-ID release. After a bare NO CARRIER,
CLCC can distinguish the end of one leg from the end of every call. On the voiceinventory build the hardware completed the CLCC query with
no calls present after boot. The driver published the cellular bearer without
manual setup. Safari fetched 8 MiB in 12.996 seconds (5.16 Mbps). The
CoreTelephony probe saw zero radio access entries and no data service ID. AVAudioSession
still exposed zero playback outputs and could not activate PlayAndRecord.
The donor's BasebandVoice audio plug-in declares IOAppleConvergedIPCBBUserClient.
Motorola's factory SpeechOn sends command 0x2f20 with a 128-byte speech
configuration, and SpeechOff sends 0x2f21. The existing CCCI alive exchange
does not configure a call. The PMIF driver read MT6369 hardware ID 0x6921.
The devonn root also disables VirtualAudio, and the existing MappleAudio
hardware implementation drives the MT6781/MT6366 board. Enabling a plug-in
alone would not connect the Motorola receiver or microphone.

On the XT2311-3 with its factory firmware and a Magenta Austria SIM, the
modem reaches HS2, recognizes the SIM, and registers on LTE. Incoming calls
generate real ring indications. On the dma2 build the modem accepted Answer
from a temporary system alert and reported an active incoming voice call
(`+CLCC` state 0). The handset operator confirmed silence in both directions.
The iOS audio route probe found zero inputs and zero outputs on native1.
The MT6781 audio driver in this tree targets a different audio codec.

The donor's stock CommCenter launch job runs on devonn. USB captured the
stock Phone keypad and tab bar after restoring it. Before that, samples of
the blank Phone screen showed its main thread waiting in VisualVoicemail
while the voicemail service was processing a CoreTelephony request.

Two startup failures were reproduced and fixed. CommCenter first aborted in
DesenseController when it could not open a baseband driver, then failed
during the packet-framing setup. The MT6855 CCIF driver implements the power
and reset queries from the hardware, and its packet interface reports the raw
IP framing used by pdp_ip0. The native4 trace shows the unmodified daemon
opening both providers. On native3 CommCenter kept its process ID across
six real incoming rings. CoreTelephony still returned zero radio services.
The temporary call alert has been removed. Stock incoming calls require a
working path from the MediaTek AT call events into CommCenter.

The native5 device tree describes the integrated modem at /baseband, the
MT6855 CCIF controller at /arm-io/baseband-ccif and the actual modem
chipset in /product. The two driver opens still succeed. MobileGestalt
reports telephony capability but HasBaseband and cellular-data are false.
An on-device probe of the transport queries imported by CommCenter returns
PCIe and unified QMUX v2. The Motorola controller uses CCIF and AT.
The current driver has no adapter for these command protocols. Restarting
stock CommCenter after LTE registration and bearer configuration on native5
still yielded zero CoreTelephony radio services. A USB capture of Settings
showed Cellular Issue Detected and the Cellular Issue detail page.

On the speechpdn build, the service discovers the APN from the modem,
subscribes to NetAgent events, and provisions the context definition if CID 1
is unused. It activates the default bearer with EAPNACT. On a clean boot the
modem activated CID 0 and reported transport 100. On reconnection it also
assigned transports 201 and 300. The service matches the assigned IPv4 address
and APN against the active contexts, installs the interface, acknowledges the
address before the link, and publishes the two carrier DNS servers to configd.
This clean boot succeeded without entering credentials or setting the APN by hand.

The device now allocates the factory receive queues (8192 normal buffers,
8192 fragments and 16384 completion entries) and four independent 2048-entry
transmit queues. Only the tables require contiguous memory. The packet buffers
occupy wired pages. A single contiguous allocation for all buffers had failed
on this handset. With the factory interrupt masks and all queues initialized,
the modem's transmit read index caught up with all 294 packets in one sample.
The receive queue and buffer read indices stayed at zero. A DNS query bound to
pdp_ip0 timed out. A separate IPv6 test installed the modem-supplied link-local
address and sent three router solicitations. No advertisement arrived. Safari
opened https://example.com/ and displayed its offline error. On speechpdn the
queue signalled transmit completions and occasional power waits, without any
modem-not-ready events in that sample. The modem accepted its factory
data-enabled setting and packet attach command, but the DNS test still failed.
On the repeat boot, a test echo packet read back from the DMA buffer had the
correct destination and valid IPv4 and ICMP checksums. The carrier's published
Android default-data profile also activated. DNS timed out on LTE and on
Magenta EDGE, including after opening a fresh data connection on EDGE.
The phone was returned to automatic selection and verified registered on LTE.

The speechpdn kernel handles the speech processor's startup notification on
CCCI channel 4. It sends the same control acknowledgment on channel 5 as the
factory audio HAL. The handset trace contains the notification and transmitted
acknowledgment. This exchange does not establish a voice stream. The native
audio probe still returned zero inputs and zero outputs, and CoreTelephony
returned zero radio services. A separate probe activated a playback session and still found zero outputs.
Activating a voice-chat session returned an audio-session error. The remaining
voice work includes the native
telephony transport and the MT6855 speech path through the MT6369 codec.

### Repeated cold-boot and packet-path tests

On a cold registration on Magenta's EDGE network the modem returned no APN
profile. The service now reads the internet APN from the iOS home carrier
bundle and its hardware-model override. Three physical cold boots acquired
an IPv4 address, an IPv6 address and carrier DNS without user input. The
carrier's alternative IPv4 APN also activated on a different logical
interface. Neither APN received a DNS reply. A carrier-assigned global IPv6
address bound successfully after registering the cellular IPv6 protocol with
XNU. A DNS query sent directly from that address also timed out. In one run
DPMAIF consumed the transmit descriptors for 387 packets and reported zero
received packets. These results do not establish a usable throughput.

The factory driver starts the packet engine before releasing the modem CPU.
The port now uses that order. A separate experiment with a different DMA
buffer location restarted the handset during modem startup. That experiment
was reverted. The RAM-only factory-kernel diagnostic returned to the
bootloader twice without a USB report, so it supplies no reference speed
or audio measurement.

The lhif build implements IPC_RPC_CCCI_LHIF_MAPPING (0x400d). A real
activation asked to map CCMNI0 to LHIF queue ID 2. The driver accepted the
mapping, selected hardware transmit queue 0, and returned both required
status words. Each transmit ring has its own storage and producer index.
Previous builds answered this request with FS_NO_OP. The same image also
registers both IP protocol families with XNU. The previously observed
zero-downlink failure did not recur on this boot. The modem counted 309
received packets in the first sample. The iOS URL loading system identified
the path as cellular and downloaded a fresh Example Domain page over HTTP/3
and a second HTTPS resource over HTTP/2. A 1 MiB transfer completed in
62.72 seconds on Magenta EDGE (0.13 Mbit/s including setup). After a bearer
change with a new IPv4 address, a repeat page request succeeded. These are
application measurements. The on-screen Safari test and the faster radio
modes require independent verification.

In a subsequent LTE test, the modem reported a missing CID 0 while
camping on EDGE. The earlier factory-profile LTE traces had CID 0 defined
as IPV4V6 for the home carrier APN. The modem accepted that definition and
registered on Magenta LTE after a network reselection. Several settings
changed during the test, so this sequence alone does not isolate the cause
of LTE registration. With the original 5G-capable preference and automatic
operator selection restored, two fresh 8 MiB HTTPS responses averaged
23.89 and 14.42 Mbit/s including connection setup. The preceding LTE
page check returned HTTP 200 with the expected HTML. The physical-channel
query during transfer showed one LTE channel. No 5G bearer was verified.
The service provisions an absent initial LTE context only when the
registered home network's iOS carrier APN matches the chosen internet APN.
It preserves existing profile definitions.

The lteattach image and updated service were installed for a cold-boot
check. Without a host-issued network-selection command after boot, the modem
reported the retained carrier CID 0, attached on Magenta LTE in automatic
mode and published the data interface. A fresh 8 MiB HTTPS transfer took
5.10 seconds (13.17 Mbit/s including setup). Stock Safari's history also
contained a successful visit to the test site with the expected Example
Domain title, timestamped during the earlier EDGE run. This provides
separate browser evidence from the URLSession measurements above.

On the voice side, the stock audio HAL ignores speech notification 0xaf70.
The already implemented response to its modem-alive notification is visible
on the handset. The donor's baseband selector 0x20 clears a frequency list.
Neither identifies a path for placing or answering calls. The factory board
uses an MT6369 codec and AW883xx receiver-amplifier routing. The stock iOS
playback session reports zero outputs, and its recording session cannot
activate. Native Phone still needs the MediaTek call events and the actual
receiver and microphone routes.

This firmware uses the AT port. The experimental MIPC SIM request asserted
the modem on this handset. Use `md at AT+CPIN?`, `md at AT+CEREG?` and
`md data status` for hardware bring-up.

The test image uses `mp_md=2` and the existing staged factory calibration and
modem vendor files. Build the service with `mapple/cellular/service/build.sh
out/MappleCellular` from the checkout. With mappled installed, push the
result to `/private/var/root/mapple-dev/autorun/90-cellular` as mode 0755
and sync before reboot. Its startup, network and call messages are available
on the device console (call indications come from the modem driver). The notes below record earlier bring-up stages.

## 1. Facts

Sources (reference only, GPL; our code is written from scratch):
- Motorola's own kernel for this phone: github.com/MotorolaMobilityLLC/kernel-mtk branch
  `android-14-release-u1tos34.1-157-5-13`, `drivers/misc/mediatek/eccci` and `ccci_util` (copy in the session
  scratchpad `ccci-moto/`). Key files: `eccci/platform/md_sys1_platform.c` (power on/off, let_md_go),
  `eccci/platform/modem_secure_base.h` (SMC ids), `eccci/hif/ccif_hif_reg.h` + `ccci_hif_ccif.c` (CCIF),
  `eccci/hif/ccci_hif_dpmaif_v3.c` (data), `eccci/port/port_cfg.c` (port table), `eccci/inc/ccci_modem.h`
  (handshake structs), `ccci_util/ccci_util_lib_fo.c` (LK tag list).
- The stock modules (`stock/devonn-vendor/modules/ccci_*.ko`, disassembled: `md_cd_let_md_go` = one SMC,
  `md_start_platform` = SMC polls) and LK (`lk.img` strings: `app_load_modem`, `ccci_main_img_parsing`,
  `apply_md_mpu_region_setting`, `ccci_apply_md_bank0_1_hw_remap`, `ccci_md_power_on`, `ccci_let_md_go`,
  "Trigger MD run").
- The stock DT (`/soc/mddriver`, `ccifdriver`, `dpmaif`) and LK's live tree on the phone (read by the driver).

### Who does what at boot
- **LK** loads `md1img` (container of MTK partition headers, magic 0x58881688: `md1rom` 34.7 MB with a v6
  `CHECK_HEADER` "MT6855_S00" at its end, `md1drdi` 5.6 MB, `md1dsp` 5.9 MB, each followed by `cert1md`/`cert2`
  signatures, plus filters/debug DBs that only Android's logging uses) into memory it reserves, sets the EMI MPU
  regions and the MD bank remaps (SMC `MD_BANK0/1/4_HW_REMAP`, then `MD_HW_REMAP_LOCKED`), powers the MD1 MTCMOS,
  and runs the MD boot ROM, which verifies the image ("BROM PASS"). LK publishes all of this in the kernel's tree:
  `/reserved-memory/mblock-*-md_mem_usage`, `ap_md_c_smem`, `ap_md_nc_smem`, `ccci_tag_mem`, and
  `/soc/mddriver/ccci,modem_info_v2` = {u64 tag area, u32 size, err, version, tag count, ld_flag, errno[]}.
  Because LK does not know it is booting XNU, **all of this is already done when our kernel starts.**
- **Linux** (eccci, md_gen 6297, power_flow_config 2) at first boot: `md_start_platform` polls SMC
  `MD_CHECK_DONE` until 0 (BROM pass), reads flags, then powers the MD *off*. When `ccci_mdinit` (userland) asks
  for the boot: `md_cd_power_on` = PMIC voltages (vmodem/VBUCK6 825 mV, vsram/VSRAM_MODEM 825 mV, vdigrf/MT6369
  VDIGRF 700 mV), topckgen+0 bits 8-9 cleared (md1_clk_mod), SPM(0x1c001000)+0 = 0x0B160001 and +8 |= 0x4000
  (srclken_o1), SMC `MD_FLIGHT_MODE_SET`(0), MTCMOS on (pm_runtime -> mt6855-scpsys domain 0); then
  `md_cd_let_md_go` = SMC `MD_POWER_CONFIG`/`MD_KERNEL_BOOT_UP`. Everything privileged (boot vector, remaps, MPU)
  is in ATF behind `MTK_SIP_KERNEL_CCCI_CONTROL` = 0xC2000505:
  x1 = 0 DBGSYS_REG_DUMP, 1/2/3 BANK0/1/4 remap, 4 SIB remap, 5 CLOCK_REQUEST, 6 POWER_CONFIG
  (x2: 0 KERNEL_BOOT_UP, 1 LK_BOOT_UP, 2 CHECK_FLAG, 3 CHECK_DONE, 4 BOOT_STATUS, 8 LK_BOOT_PLAT), 7 FLIGHT_MODE_SET,
  8 HW_REMAP_LOCKED, 9 DEBUG_DUMP.

### Interfaces (stock DT)
- CCIF (control): AP_CCIF0 0x10209000, MD_CCIF0 0x1020a000, IRQs SPI 228/229 (DT 0xe4/0xe5, level), SRAM 0x200 bytes
  at +0x100. Registers: CON 0x00, BUSY 0x04, START 0x08, TCHNUM 0x0c (AP->MD: write channel number), RCHNUM 0x10
  (MD->AP pending bits), ACK 0x14 (write bits to ack), IRQ0/1_MASK 0x20/0x24. Channels 0-7 ring queues in shared
  memory, 15 = SRAM channel (handshake 1), 16-23 exception/peer-wakeup/seq-error/data-notify.
- MD WDT IRQ SPI 111 (DT 0x6f, edge).
- DPMAIF v3 (data path, `ccmni*` net devices): 0x10014000 + infra_dpmaif 0x1022c000-0x1022f000, IRQs SPI 238/259.
- CLDMA blocks exist (0x1021c000, ...), mdhif_type 6 = CCIF + DPMAIF: CLDMA is not used on this phone.
- Shared memory (LK, read on the phone): ap_md_c_smem 0x8a000000 (0x3560000), ap_md_nc_smem 0x8e000000 (0x120000),
  MD image/RW 0xd0000000-.., 0xd3000000, 0xd4000000, 0xeb880000; tag list 0xbffef000.

### Handshake ("modem is up")
1. MD boots, writes `ccif_sram_layout` at the end of the CCIF SRAM: `ccci_header` dl_header (16 bytes) +
   `md_query_ap_feature` (head 0x49434343 "CCCI", feature_set[], tail) and raises channel 15 (D2H_SRAM) = HS1.
2. AP answers with `up_header` + `ap_query_md_feature` (head 0x43434349, features, share_memory_support,
   runtime data addresses, MPU range, tail) through H2D_SRAM (TCHNUM = 15) — `md_cd_send_runtime_data_v2`.
3. MD sends HS2 on CCCI_CONTROL_RX (channel 0) through the CCIF ring queues in shared memory
   (`ccci_ringbuf`, SMEM_USER_CCISM_MCU); state becomes READY. ccci_fsm times out after ~20 s otherwise
   (`fsm_md_bootup_timeout_handler`) and the MD asserts.
4. Then the MD reads its NVRAM through **ccci_fs** (CCCI_FS_RX/TX 14/15, Android's `ccci_fsd` serves files from
   /mnt/vendor/nvdata/md, /vendor/etc/mdota...). Without a working FS server the MD does not finish init
   (stock behaviour; we can copy nvdata from the phone's own partition: the phone is disposable).

### Control channels the RIL uses
- `ttyC0` = CCCI_UART2 (RX 10 / TX 12): AT commands, used by `gsm0710muxd` (27.010 mux) for mtk-ril's AT channels.
- `ttyCMIPC0..9` = CCCI_MIPC0.. (RX 214 / TX 215, ...): MIPC (MediaTek IPC; 16-byte header magic 0x24541984,
  TLV payload) used by `libmipc` / `mtkfusionrild`. A public codec exists in MT6895-Mainline/modemmanager-mtk-soc.
- Others: ccci_fs (14/15), ccci_rpc (32), md log, IMS (`ccci_imsv/c/a/dc/em`), ccmni data ports.
- Android services involved: ccci_mdinit (owns boot + env), ccci_fsd, ccci_rpcd, gsm0710muxd, mtkfusionrild,
  volte_* (IMS UA in userland; the IMS stack is partly in the modem).

### Prior art
- Qualcomm ports (DenialOfGravity/ios-redfin, Pixel 5): calls, SMS, LTE data in ~3 weeks / ~10k lines. Real
  CommCenter fed through fake Apple-baseband IOKit classes (AppleBaseband, AppleBasebandPCIInterface qmux pipes,
  AppleIPAppender) + 2 code patches (ABM `shouldBoot()` -> 0, "data-capable" stub -> 1); QMUX from CommCenter
  routed to the modem's QRTR QMI services, Apple-only QMI services (0xe1-0xea) emulated. Possible only because
  Qualcomm iPhones speak QMI too.
- HakiOS / Jesvi-iOS (Exynos): replace CommCenter with their own `com.apple.commcenter.*` XPC server + CallKit
  provider.
- On 27 November the Open Mapple maintainer demonstrated answering and ending an incoming
  call on the Realme 8i (MT6781) running iOS 18.7.10 and reported native data, calls and SMS.
  This establishes a MediaTek reference for the user-visible result. The post does not describe
  the CommCenter interface or demonstrate outgoing dialing or two-way speech.
  [Maintainer’s demonstration](https://www.reddit.com/r/hackios/comments/1y6uffi/open_mapple_almost_everything_fixed_on_mediatek/).
  On 19 November the same maintainer described using a separate data service and planning
  an app for voice on MediaTek. The later demonstration updates the feature status, but
  does not say whether the implementation still follows that earlier design.
  [Maintainer’s earlier technical discussion](https://www.reddit.com/r/hackios/comments/1xzmj80/release_introducing_open_mapple_a_stabilityfirst/).
  The public release list still contains only `spaced-1.0`, and the public Realme device
  configuration at `24708959` still lists cellular as missing. No Release 2 implementation
  was found in the publicly advertised kernel, device or userland branches checked on that date.
  [Release list](https://github.com/open-mapple/mapple_releases/releases).
- The [Moto G05 update](https://www.reddit.com/r/hackios/comments/1y6psrt/update_ios_16_on_motorola_moto_g05_lamu/)
  shows an iOS 16 lock screen. It gives no calling test or implementation details.

## 2. Observed on the phone (mp_md=1, image boot-md1)

```
md: LK's tree at pa 0x47c80000, 299808 bytes
/soc/mddriver:ccci,modem_info_v2 = base 0xbffef000 size 0x1898 err 0 version 3 tags 28 ld_flag 1 errno 0
reserved: ap_md_c_smem 0x8a000000+0x3560000, ap_md_nc_smem 0x8e000000+0x120000, md_mem_usage 0xd0000000+0x20c0000,
          0xd3000000+0xf0000, 0xd4000000+0x7560000, 0xeb880000+0x1a80000, ccci_tag_mem 0xbffef000+0x10000
sip MD_CHECK_DONE: 0 (BROM pass) | MD_CHECK_FLAG: 1 1 1 1 | MD_BOOT_STATUS: ret 0 status0 5443000c status1 53320000
spm e00=4000000d f40=000ffe03; infracfg_ao CG sta all 0 (CCIF clocked: CCIF reads did not hang)
ap_ccif/md_ccif: all 0, IRQ masks 0000ffff/00ff0000; SRAM: uninitialised (random)
```
So LK loaded and verified the modem and left it powered; nothing has talked to it yet.

LK's tag list (`md tags`, 28 tags at 0xbffef000): udc_en 0, consys_size 0xd80000, nv_cache_shm_size 0x700000,
drdi_version 3, md_platform "MT6855_S00", md_capability 0xe, md1_chk (512-byte check header), md1img, md_mem_layout,
md_bank0_base 0xd0000000, product_data, nc_smem_layout (17 entries), nc_smem_info_ext (6), smem_layout,
c_smem_layout (5), ccb_gear_id 4, md1_bank4_cache_info/layout, md1_smem_cahce_offset 0x8000000,
ccb_info 0x8b500000+0x2000000, hdr_count 1, hdr_tbl_inf, err_trace.

First start attempt (`md boot`, image boot-md2, 25 Nov 01:58): flight mode off SMC = 0, topckgen CLK_MODE already 0,
SPM+8 already had 0x4000, `MD_KERNEL_BOOT_UP` returned ret 0, boot_slave 1 — but in 20 s the MD raised no CCIF
channel (RCHNUM 0) and MD_BOOT_STATUS stayed 0x5443000c/0x53320000. Without an MTCMOS off/on the MD core does not
restart from the new boot vector: next is `md boot cycle` (Linux's scpsys off/on around let_md_go).

**Second attempt, `md boot cycle` (boot-md2, 25 Nov 02:44): the modem boots and sends handshake 1.**
```
off: bus protect infrasys1 ok, emisys0 ok; e00 00000008 f34 bit0 clear, f2c 3, flight mode on 0, clk_mode 300
flight mode off (SMC 7,0): 0;  topckgen+0 300 -> 0;  spm+8 003f7820 (srclken_o1 bit already set)
on: ok, e00 4000000d f34 bit0 set, f2c 0, bus protection released
let md go (SMC 6,0): ret 0 boot_status_0 0 boot_status_1 0 boot_slave 1
t=0 ms    rchnum 00000000 status0 00000000 status1 00000000
t=100 ms  rchnum 00000000 status0 5443000c status1 53320000
t=300 ms  rchnum 00008000   <- channel 15 (D2H_SRAM) = HS1
sram +000: ffffffff 00000000 00000000 5555ffff | 49434343 03030302 03030303 ... 03030103 03030303 00000003 | 49434343
```
CCIF SRAM layout (offsets in the 0x200-byte SRAM at 0x10209100): dl_header 0x00 (data[0] 0xffffffff = CCCI_MAGIC,
reserved 0x5555ffff), md_query_ap_feature 0x10 (head "CCCI" 0x49434343, 64 one-byte features: support_mask:4 version:4,
tail 0x49434343 at 0x54, 152 reserved bytes), up_header 0xf0, ap_query_md_feature 0x100 (head 0x43434349, 64 features,
share_memory_support, ap/md runtime data addr+size, MD MPU start/size, tail, 120 reserved). The MD then waits for our
answer (no further channel in 20 s). Step A is done; the next work is step B.



### Step B in detail (what answering HS1 takes; eccci `ccci_modem.c` ccci_md_prepare_runtime_data,
`modem_sys1.c` md_cd_send_runtime_data_v2, `hif/ccci_hif_ccif.c`)
- Build `ap_query_md_feature` at SRAM+0x100 and the AP runtime data (a list of per-feature records written to the
  shared memory address given in ap_runtime_data_addr): for each of the MD's 64 feature bits answer supported or not,
  and for the supported ones give the record: BOOT_INFO (boot mode NORMAL_BOOT_ID 0), EXCEPTION/CCIF/CCISM share memory
  (base+size from LK's `nc_smem_layout` / `c_smem_layout` tags), CCB, DHL raw, MD_DATA_SMEM_INF, MULTI_MD_MPU,
  MISC_INFO_* (random seed, CLIB time, SBP id, CCCI version), MD_IMAGE_START_MEMORY, AP_CCMNI_MTU, NVRAM cache, MD
  consys/USIP/POS/WiFi-proxy memory, MD_MEM_AP_VIEW_INF, SECURITY_SHARE_MEMORY, WAKE_SRC_HIF_*; features we do not
  provide are answered "not supported" (the MD tolerates that for optional ones; must-support ones are 0x03 in its
  query). Then up_header (CCCI_MAGIC, channel CCCI_CONTROL_TX) and TCHNUM = 15.
- Set up the CCIF ring queues in the CCISM share memory (`ccci_ringbuf`: per queue rx/tx buffers, sizes in
  `rx/tx_queue_buffer_size_up_95/98`), enable CCIF IRQs (SPI 228/229) and ack RCHNUM bits through ACK.
- Receive HS2 on CCCI_CONTROL_RX (channel 0) through queue 0, answer, and the MD is READY; from then on the MD asks for
  NVRAM files on ccci_fs and for RPC (ccci_rpc) before it registers on the network.

## 2b. Step B on the phone (25 Nov, 07:00-07:30, image boot-md2, `md boot cycle`)

What the driver now does (mt6855_ccci.c, mp_md=2): reads LK's `nc_smem_layout` (17 regions at 0x8e000000, MD view
0x40000000 + offset) and `md1_bank4_cache_info/_layout` (cacheable users at 0x8a000000, MD view 0x48000000 + offset);
before MD_KERNEL_BOOT_UP clears the CCIF SRAM, builds the 16 CCIF ring queues in CCISM_MCU (0x8e039000, gen 95-97
sizes) and the exception rings in CCISM_MCU_EXP, clears the runtime-data area (0x8e01e800); on HS1 it writes the AP
runtime data (64 feature records, 808 bytes: BOOT_INFO, exception/CCIF/CCISM/CCB/DHL/NETD/USB/AUDIO/CCISM_EXP/
MD_CONSYS/USIP/WIFI_PROXY/NVRAM_CACHE/DRDI share memory, misc info, MTU, MULTI_MD_MPU) and `ap_query_md_feature_v2_1`
(MPU ranges 0x40000000+0x120000, 0x48000000+0x3560000) and raises channel 15; then it polls the rings, answers the
MD's kernel RPCs (channel 32: product data 0x5000 from LK's `product_data` tag, everything else FS_NO_OP like Linux's
default) and probes ccci_fs (channel 14) with "no such file" answers plus a GetDiskInfo answer. Log lines:

```
07:24:09.631 MD: HS1: runtime data 808 bytes, 1 must + 27 optional features answered
07:24:09.632 MD: HS1 answered (TCHNUM 15)
07:24:09.733 MD: RPC request op 0x5000 (product data, 140 bytes from LK) ... 26 x op 0x4002 GPIO_SIM*_*, 0x4005 *_EINT
07:24:12.385 MD: RPC request op 0x5010 (Motorola CID data)
07:24:12.589 MD: FS #1 Open "X:\md_nv_config.txt" mode 0x700 -> -9
07:24:12.691 MD: FS #2 GetDiskInfo "Z:\" -> 0
07:24:12.792 MD: FS #3 GetAttributes "Z:\FAT82E1B8AB.log" -> -9
07:24:12.894 MD: FS #4 Open "Z:\NVRAM" mode 0x900 -> -9
07:24:12.995 MD: FS #5 Restore? (0x1021) "Z:\NVRAM\NVD_IMEI\NV01A000" -> -18
   ... GetAttributes/CreateDir Z:\NVRAM, \BACKUP, Y:\, X:\, \NVD_IMEI, \CALIBRAT, \NVD_CORE, \NVD_DATA
07:24:14.933 MD: FS #24 FindFirst "Z:\NVRAM\BACKUP\*" -> -9
07:24:17.972 MD: EE: [EX Early Stage] Assert fail: ccci_fs.c 1323 0x3 0x1 0x10 (mcu/service/hif/ncccisrv/ccci_fs)
```
Earlier runs: with GetDiskInfo answered -18 the MD asserted at the same line right after it; with ccci_fs not answered
at all it asserted ~40 s later. The MD's exception record is readable in MDSS_DBG (0x8e010800): label
MT6855_TC2.SP.V44.P24.05.103R, "NR15.R3.TC2.SP LENOVO_S0MP1_K6855V1_64_DEVON".

So: HS1 answered and accepted, the ring queues work both ways (RPC request/response, FS request/response), the MD runs
its NVRAM init. HS2 (CCCI_CONTROL_RX, data[1] 0, reserved != 0x5555FFFF) is expected after NVRAM init (Linux's fsm
keeps waiting while FS traffic flows). **Decision point**: the MD needs a real file server for its NVRAM:
- where it runs: in the kernel (simple, but a file system server in XNU) or a userland daemon behind a `/dev/ccci_fs`
  char device (Android's design; the port layer of step C first);
- what it serves: Z: = /mnt/vendor/nvdata/md, X: = protect_f/md, Y: = protect_s/md, S: = nvcfg, T:/R: = /vendor/etc/
  mdota and md (drive table from the public reverse-engineered server MT6895-Mainline/mtk-ccci-userspace, GPL,
  reference only). The phone's own nvdata/protect1/protect2/nvcfg partitions (on its UFS, readable by our root later)
  hold the calibration (CALIBRAT), IMEI (NVD_IMEI) and core NV: copy them, never invent them;
- FindFirst/FindNext/Read/Write/CMPT_Read/Restore reply shapes (the reference decodes them from the stock binary).

## 2c. Step D: the ccci_fs server, in the kernel (25 Nov; image boot-mdfs2 supersedes boot-mdfs1; not yet run on the phone)

Decision (user): the file server runs in the kernel; the phone's own nvdata/protect1/protect2/nvcfg are its data.
Code: `kernel/mediatek/common/bsd/dev/mt6855_ccci_fs.c` (server), transport in `mt6855_ccci.c`, partition cache in
`mtk_ufs.c` (`mtk_ufs_read_part` keeps 8 partitions' bounds).

- **Base data**: a read-only ext4 reader over `mtk_ufs_read_part()` (raw UFS reads of the GPT partition, no
  extraction step, no mount): superblock/group descriptors (32/64-bit), inodes, extent trees (any depth) and old block
  maps, linear directory scan (works for htree directories too). **jbd2 replay in memory**: when Android left the
  journal dirty, the committed transactions are found (3 passes as fs/jbd2/recovery.c: scan, revokes, replay; tag
  formats v2/v3/64-bit, escaped blocks) and reads of those blocks come from their newest journal copy; the partition is
  not written. Logged as `vol nvdata: journal replayed in memory: transactions a..b, N blocks`.
  Drives: Z nvdata/md, X protect1/md, Y protect2/md, V nvdata/md_cmn, S nvcfg (/), W U T R Q empty.
- **Writes**: an overlay in kernel memory (copy-up on first write, whiteouts for Delete/RemoveDir/XDelete, opaque
  re-created directories, Rename/Move as copy + whiteout); 16 MiB per file, 96 MiB total. The partitions are never
  written. **Persisted**: saved to `/private/var/mobile/Library/mdfs/overlay.bin` (write .new, fsync, rename; FNV
  checked) 3 s after the MD's last change (at most every 15 s, and on ShutDown, or `md fs save`), loaded at the next
  MD boot. Boot-arg `mp_mdfsp=0` neither loads nor saves (start from the partitions).
- **R:/T:** (/vendor/etc/md, /vendor/etc/mdota): `mapple/cellular/stage-md-etc.sh` packs them from the stock vendor
  tree into `stock/devonn-md-etc/vendor-md.tar` (40 CA certificates; this vendor has no mdota), pushed once to
  `/private/var/mobile/Library/mdfs/vendor-md.tar`; loaded at MD boot as read-only "seed" entries (not saved unless
  the MD changes them).
- **Protocol**: all 37 ops answered with stock reply shapes. Checked against the devonn stock `ccci_fsd` (ARM32,
  disassembled): Open flags (READ_ONLY 0x100 -> O_RDONLY, CREATE 0x10000 -> O_CREAT, CREATE_ALWAYS 0x20000 ->
  O_CREAT|O_TRUNC; directories open read only), handles start at 1 (max 128), FindFirst skips "." and "..", uses a
  plain glob ('*', '?', case-sensitive, "*.*" needs a dot), matches (attr & Attr) == Attr && (attr & AttrMask) == 0,
  replies [handle|-6][52-byte FS_DOSDirEntry: attr +11, name-fits +12, DOS times +14/+22, size +28][UTF-16 name];
  GetDiskInfo: +48 512, +52 bs/512, +56 blocks, +64 512 (stock hardcodes FreeClusters 512). CMPT_Read/CMPT_Write
  descriptors as mtk-ccci-userspace found them. Restore (0x1021, stock: libnvram's bin region in the raw `nvram`
  partition) answers -16; OTP ops -2.
- **Transport**: requests longer than a packet are reassembled (data[0] bit 31 on all but the last piece, each piece
  repeats [header][op]); replies are cut at CCCI_MTU 3456 bytes after [header][op], same marker; the sender waits for
  ring room / the doorbell (3 s max). The watch thread polls every 1 ms while traffic flows (20 ms otherwise) and runs
  until 10 min without traffic (was 120 s at 100 ms: far too slow for an NVRAM init of ~1000 synchronous requests).
- **Logging**: one line per path op (`MD: FS #n Op "Z:\..." -> res`), data ops (Read/Write/Seek/Close/FindNext) only
  on error; boot-arg `mp_mdfs=2` logs everything, `0` errors only; a summary line every 15 s.
- **Link**: `md fs vol` (partitions, drive roots, journal blocks), `md fs ls|stat|cat PATH` (read only, works without
  starting the MD; the saved overlay and R:/T: appear only after `md boot`), `md fs save`. Paths may use `/`.
- Host tests (scratchpad `fstest/t.c`, `t2.c`; mke2fs images: 4 KiB/1 KiB blocks, extents/block maps, 64bit,
  metadata_csum, 600-entry directory, overlay semantics; synthetic jbd2 transactions with a revoke, an escaped block
  and an uncommitted tail, in v2 and csum-v3/64-bit tag formats; overlay saved and reloaded across two runs; R: from
  the real staged tar) pass under ASan/UBSan.

## 2d. After NVRAM: AT commands and the data path (25 Nov, boot-mdfs2, not yet run)

Goal: network registration and mobile data without CommCenter, driven from the USB link.

- **AT**: Android's `ttyC0` = CCCI_UART2 (TX 12 / RX 10) on CCIF ring queue 5 (eccci `port_cfg.c`: DATA_AT_CMD_Q; the
  same queue carries MIPC0..9 = channels 215/214..). A char port: ccci_header + raw text. `md at CMD` sends `CMD\r`
  once HS2 was seen and returns what arrived within 1 s; every line the MD sends there is logged (`MD: AT< ...`,
  URCs included), so slow answers (AT+COPS=?) are read from the log. Ring packets may now have any byte length
  (ccci_ringbuf_write pads to 8) and the ring is locked (watch thread and link both send). The watch thread keeps
  running as long as the MD does (it used to stop after 120 s).
- **Data = DPMAIF v3, not CCCI**: CCMNI packets travel through DPMAIF's own rings in DRAM (`mt6855_ccmni.c`,
  compiled into mt6855_ccci.c): DL = BAT (our 3584-byte buffers, plus a fragment BAT of 128-byte buffers) + PIT (the
  MD's packet reports: a msg entry with the CCMNI channel, then pd entries with buffer id/address/length); UL = DRB
  ring of queue 0 (msg + pd entry per packet, ADD_DESC += 4 words). Registers AO 0x10014000, PD 0x1022c000..0x1022efff
  (PD_UL +0x1000, AO_DL/UL/MISC SRAM +0x1c00/+0x1d00/+0x1e00); clocks infracfg_ao CG clear 0xa8 bit 3, 0xc4 bit 26,
  0xe4 bit 17. Init transcribed from dpmaif_start/dpmaif_drv_v3/dpmaif_bat_v3 (offsets and masks printed by compiling
  dpmaif_reg_v3.h on the host); polled from the watch thread (1 ms while data flows), interrupts masked. Linux starts
  DPMAIF right after MD_KERNEL_BOOT_UP (BOOT_WAITING_FOR_HS1): `md boot cycle data` does the same; `md data start`
  starts it later.
- **pdp_ip0**: IFT_CELLULAR / IFNET_FAMILY_CELLULAR, point-to-point raw IP (demux on the IP version, like if_ipsec),
  BPF DLT_NULL, MTU 1500; CCMNI channel 0 only (other PDNs, e.g. IMS, are counted and dropped).
  `md data up ADDR [route]` = DPMAIF start + attach + SIOCAIFADDR (+ RTM_ADD default via pdp_ip0);
  `md data ping ADDR [N]` = ICMP echoes injected straight into DPMAIF (tests the path without the IP stack; replies
  are logged as `MD: DPMAIF rx ... IPv4 proto 1 ...`); `md data status` = ring indices, counters, ISR/debug words.
- **Bearer**: on LTE the default EPS bearer comes with attach (AT+CFUN=1, AT+CEREG? 1/5, AT+CGPADDR shows its
  address on cid 1 or the attach cid). Which AT command binds a cid to CCMNI0 on this firmware is open: ask
  `AT+CGDATA=?` (MTK RILs used L2P "M-CCMNI"/"M-PSD"; MIPC is the modern route). If the modem needs MIPC for that,
  next is a minimal MIPC encoder (codec in MT6895-Mainline/modemmanager-mtk-soc).

## 2d'. MIPC fallback (25 Nov, boot-mdfs3, not yet run)

If no AT command binds the bearer to CCMNI0, the vendor path is MIPC (what mtkfusionrild uses): ttyCMIPC0 = CCCI
TX 215 / RX 214 (ttyCMIPC1 = 217/216), ring queue 5. Frame = 16-byte header {magic 0x24541984, 0, ps (SIM slot 1/2,
0xff global), 0, u16 msg, u16 txid, u16 len} + TLVs {u16 id, u16 len, value} padded to 8; every CNF has result TLV
0x0000; CNF id = REQ id + 1.
- Message ids: from the stock libmipc.so `mipcIdToString` switch, executed for every 16-bit id by a small aarch64
  interpreter on the host (scratchpad `mipc/idmap.py` -> `mipc/ids.txt`, 926 names; it reproduces the known ones).
  Used: TEST 0x0305, OPEN 0x0301, DATA_ACT_CALL 0x0201, DATA_DEACT_CALL 0x0203, DATA_GET_MD_DATA_CALL_LIST 0x020f,
  NW_GET/SET_RADIO_STATE 0x0401/0x0403, NW_GET_PS 0x040d, NW_GET_CS 0x042f, NW_GET_SIGNAL 0x0411, SIM_STATUS 0x050f,
  SIM_IMSI 0x0513.
- TLV ids: what libmtkmipc-ril.so's handlers write/read (scratchpad `mipc/fnscan.py`, `fnstr.py`): SIM_STATUS req
  0x0100=1, cnf 0x0100/0x010f/0x0111 state, 0x0103-0x0109 PIN/app, 0x810a ATR, 0x810b ICCID, 0x810c EID; NW_GET_PS cnf
  0x0104 = the PS registration struct; NW_GET_SIGNAL cnf 0x010a type, 0x010d LTE, 0x010e NR (raw structs, dumped).
  PDP type IP 1, IPV6 2, IPV4V6 3 (RmmDcUtility::getMipcProtocolType).
- DATA_ACT request/CNF layout (URSP descriptor, TLV order, CNF: call id 0x0100, ccmni interface 0x0125, IPv4 0x8104,
  prefix 0x0128, DNS 0x810e/0x810f, gateway 0x8121, MTU 0x0123): MT6895-Mainline/modemmanager-mtk-soc (device-
  validated there). Host test (scratchpad `mipc/tmipc.c`): OPEN, TEST, DATA_ACT (800 bytes) and DATA_DEACT frames are
  byte-identical to that codec, CNF parsing agrees, the stream reassembler handles noise and split frames.
- Code: `mt6855_ccmni.c` (codec between MIPC_CODEC_BEGIN/END, transport, link). Every MIPC frame both ways is logged
  `MD: MIPC< / MIPC>` with all TLVs. Link: `md mipc sim | imsi | reg | cs | sig | radio [0|1] | calls | down [ID] |
  slot N | ch 0|1 | raw MSGID` (TEST+OPEN once, then one request, CNF printed), and `md mipc data APN [ip|ipv6|ipv4v6]
  [route]` (in a thread: DATA_ACT, up to 20 s; on success DPMAIF start + pdp_ip0 up with the returned address, MTU, a
  default route if asked; the DNS servers are logged for userland). Result 0x001416D7 = a call for that profile is
  already up (`md mipc down` first). Open: a bearer on ccmniN != 0 is logged but pdp_ip0 carries channel 0 only.

## 2e. Checking a current devonn build

With the cellular service installed, wait for `MD: HS2` and the service's
network publication message after boot. Read the SIM and registration with
`md at AT+CPIN?` and `md at AT+CEREG?`. Inspect the active context with
`md at AT+CGACT?`. Compare `md data status` before and after a handset
request to an HTTPS site. Check that the hardware receive index advances and
that the application receives an HTTP response. Test incoming calls separately
by observing the screen and verifying answer, audio and hang-up on both ends.

## 3. Original estimates from before the hardware tests

| # | Step | Estimate |
|---|------|----------|
| A | ~~MD reaches HS1~~ DONE 25 Nov (`md boot cycle`: MTCMOS off/on + MD_KERNEL_BOOT_UP; PMIC rails left as LK set them) | done |
| B | ~~HS1 reply, ring queues, RPC~~ done 25 Nov; HS2 waits for the FS server (D) | (D) |
| C | CCCI port layer in XNU: channel demux, char devices `/dev/ccci_fs`, `/dev/ttyC0`, `/dev/ttyCMIPC0`, `/dev/ccci_rpc` (devfs, like usb_link) | 2-3 days |
| D | FS server for the MD's NVRAM: written (2c: ext4 + journal replay, persisted overlay, R:/T: seed; boot-mdfs2), first phone run pending (2e). RPC responder: minimal (GPIO/EINT queries answered NO_OP; answer them from the DT later) | phone run |
| E | (`md at` and `md mipc` written, 2d/2d') AT over ttyC0 directly (AT+CFUN, +CPIN, +COPS, +CREG, +ECSQ, +CMGS): first visible proof (operator name, SMS on 2G/3G/LTE w/ SMS-over-SGs) | 1-2 days |
| F | iOS side: either (1) fake Qualcomm baseband for the real CommCenter (redfin's IOKit stand-ins + a QMI *server* translating NAS/UIM/DMS/WMS/VOICE/WDS to AT/MIPC — the big one) or (2) replace CommCenter with our own XPC server + CallKit provider (HakiOS/Jesvi way). (1) gives stock UI, (2) is faster to first bars/SMS | (2): 1-2 weeks; (1): 4-8 weeks |
| G | Data: DPMAIF v3 driver + `pdp_ip0` ifnet (IFT_CELLULAR): first cut written (2d, `md data`), untested; bearer-to-CCMNI binding command open | debug on phone: days |
| H | Voice: VoLTE needs IMS (modem + userland UA volte_*): on LTE/NR-only networks calls and SMS need IMS; audio path through the MD's PCM / ADSP (MT6855 audio DSP) | weeks; highest risk |

Realistic: modem READY + AT commands in ~1-2 weeks; SMS/signal in iOS UI ~1 month; data ~6 weeks; calls with audio
uncertain (IMS + audio DSP), 2-3 months.

Risks: the MD may refuse to boot without the full Linux power cycle or without NVRAM (FS server) — check what the MD
asks for on ccci_fs first; MPU/remap are locked by LK/ATF (good: we do not need to redo them); a SIM is not guaranteed.
