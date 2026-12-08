# iOS 16.7 interface rotation path and the "one change late" lag

Source: iOS 16.7 (20H392, iPhone10,3/6) dyld cache + `/usr/libexec/backboardd`, `/usr/libexec/locationd`,
SpringBoard. Addresses are unslid (cache addresses for frameworks, Mach-O vmaddr for daemons).
**V** = read from disassembly (symbol/address given). **I** = inference, not proven.

## 1. Who decides (the whole chain)

```
kernel MiOSSPU orientation IOHIDEvent (type 0xa, usage 0x65..0x69, child 0xff15/2 u64 time)
  -> locationd CLOrientationNotifier::onIohidEvent -> notifyAOO -> CoreMotion clients
  -> backboardd BKOrientationManager (CMDeviceOrientationManager handler)
       -> notify "com.apple.backboardd.rawOrientation" (+ ".orientation", ".unambiguousOrientation")
       -> BKAccelerometerInterface observers -> orientation IOHIDEvent re-posted to the system app
  -> SpringBoard SBTraitsEmbeddedDisplayPipelineManager (BKSAccelerometer delegate)
       -> SBFTraitsArbiter (synchronous arbitration) -> participants/scenes (apps, SB windows)
       -> SBDeviceOrientationUpdateManager -> FBWorkspaceEventQueue -> -[UIDevice setOrientation:animated:]
```

- V backboardd never reads the kernel orientation event. Its only device-orientation inputs are CoreMotion
  (`-[BKOrientationManager _queue_updateDeviceOrientationFromCoreMotion:]` 0x10007b518, changeSource 1;
  handler block 0x10007c540 registered in `_queue_setOrientationEventsEnabled:` 0x10007ae7c via
  `startDeviceOrientationUpdatesToQueue:withHandler:`) and `updateDeviceOrientation:changeSource:` 0x10007a964,
  which is called only from `-[BKHIDSystemInterface hidSystem:receivedUpdatedDeviceOrientation:]` 0x100087b7c
  (source 2). That one is reached only from `-[BKHIDSystem injectGSEvent:]` block (BackBoardHIDEventFoundation
  0x1bef5f71c, the only xref), i.e. injected GSEvents, not HID services.
- V When CoreMotion streaming is off, backboardd fetches once with a temporary manager
  (`_queue_updateDeviceOrientationWithTemporaryManager` 0x10007b400: alloc CMDeviceOrientationManager, start,
  `deviceOrientationBlocking`, stop). It runs at system-app check-in (block 0x10007c58c, "Updating device orientation
  for system app boot") and on `refreshEffectiveDeviceOrientation`. In locationd this is
  `CLOrientationNotifier::orientationBlocking`, which sends LastOrientation ("Got cached orientation %u",
  "No reply for LastOrientation", around 0x100109e38..0x10010a078).
- V `_queue_updateDeviceOrientation:changeSource:` 0x10007b60c: sets raw (ivar +0x48), then sets effective (+0x58)
  unless `_queue_isOrientationLocked`, then calls observers. Both setters return early when the value has not changed
  (0x10007b324 `cmp; b.eq`, 0x10007b244 `cmp; b.eq`).
- V The notify blocks (0x10007c108 raw, 0x10007c20c effective, 0x10007c004 unambiguous) run `notify_set_state` and then
  `notify_post`, so the state is always written before the post.
- V `-[BKSAccelerometer setOrientationEventsEnabled:]` 0x18dccef48 registers with `notify_register_dispatch` on
  `com.apple.backboardd.rawOrientation`. The block (0x18dcef99c) does `performSelector:@selector(_orientationDidChange)
  onThread:<thread that enabled events> waitUntilDone:NO`. `_orientationDidChange` 0x18dcef8c0 calls the delegate with
  `currentDeviceOrientation` (0x18dcd0ad4 = `notify_get_state` on the token for the same name, registered in `init`).
  Your measurement (delegate and currentDeviceOrientation correct within about 2 ms) therefore shows that
  kernel → locationd → CoreMotion → backboardd works.
- V `-[BKAccelerometerInterface orientationManager:deviceOrientationMayHaveChanged:...]` 0x1000445b4 either calls
  the system-app client (`BKAccelerometerClientUIApp handleOrientationEvent:orientationLocked:` 0x10006014c:
  `IOHIDEventCreateDeviceOrientationEventWithUsage(mach_absolute_time, 0x64+o)` and
  `BKSendHIDEventToClientWithDestination`, log "Sending orientation: %@ event to %@") or posts that event into the
  HID system (`postEvent:fromSender:`). The new value is passed as an argument. Nothing in this path is cached or late.
- V SpringBoard on iOS 16 decides with the traits arbiter.
  `-[SBTraitsEmbeddedDisplayPipelineManager accelerometer:didChangeDeviceOrientation:]` 0x1c5ac59ac logs
  "[EmbeddedPipeline][Accelerometer] did change device orientation to: %@", builds new
  `SBFTraitsArbitrationInputs` from the delegate argument (`_orientationInputsForDeviceOrientation:` 0x1c5ac5afc;
  for face up/down it substitutes `_lastNonFlatOrientation` or `BKHIDServicesGetNonFlatDeviceOrientation()`), then
  calls `_noteInputsDidChangeAnimated:_isBacklightOn reason:` → `-[SBFTraitsArbiter setNeedsUpdateArbitrationWithContext:]`
  0x18e610b54 → `_setNeedsUpdateArbitrationWithClientContext:` 0x18e6084d8 → `_updateArbitrationWithClientContext:`
  0x18e608b18. Despite the name, the arbitration is synchronous: `inputs` → `validateInputs:` →
  `updateResolutionWithContext:` → `didChangeSettingsForParticipant:context:`. `updateArbitrationIfNeeded`
  0x18e6142cc is just `ret`.
- V The legacy path, SpringBoard's own HID handler `-[SpringBoard _handleDeviceOrientationChangedHIDEvent:]`
  0x1c5892dc4, requires field 0xA0003 (OrientationType) == 1 (CMUsage), maps usage 0x65..0x6a to 1..6, and calls
  `_deviceOrientationChanged:` → `-[SBDeviceOrientationUpdateManager setLastUpdatedDeviceOrientation:]` 0x1c5cde99c.
  `_enqueueOrientationUpdateToDeviceOrientation:` 0x1c5cdeed0 returns immediately when
  `SBTraitsArbiterOrientationActuationEnabledForRole` is true. So on iOS 16 the HID event only records the value;
  the BKSAccelerometer → arbiter path performs the rotation.
- V After arbitration, `didChangeSettingsForParticipant:context:` 0x1c5ac5bc0 compares the previous and current
  `validatedOrientationInputs.currentDeviceOrientation` and calls
  `_legacy_enqueueOrientationUpdateToDeviceOrientation:source:` 0x1c5cdef44. That wraps
  `-[UIDevice setOrientation:animated:]` in an `FBWorkspaceEvent` and calls
  `[[FBWorkspaceEventQueue sharedInstance] executeOrAppendEvent:]`. If the queue is locked, the event waits.
  Its block vetoes stale changes ("Vetoing device change because another orientation event came in later and
  hasn't run yet.", 0x1c5cdf368) using a change counter.
- Not involved: UIKit `_UIDeviceOrientation*` in apps. Apps rotate from the scene settings SpringBoard sends
  (`_UIWindowSceneDeviceOrientationSettingsDiffAction`).

## 2. Logic that could act on the previous value

- V No debounce or "two identical events" rule exists anywhere in locationd, backboardd or SpringBoard. Every layer
  forwards the value it was given. Equal values are dropped in backboardd (above) and in
  `setLastUpdatedDeviceOrientation:` (0x1c5cde9c4 `cmp; b.eq`).
- V locationd's stale filter: `notifyAOO` (sub 0x10010a384) keeps the last sensor time at `this+0x192`. If
  last >= new (`cmp; b.hs`), it logs "Skipping stale orientation (%u @ %llu)" and drops the event. The sensor time comes
  from `sensorTimeFromHidChildEvent` (0x100eca7cc): child[0] must have page (0x10000) == 0xff15,
  usage (0x10001) == 2, data length (0x10002) == 8; the time is the u64 at the data pointer (0x10003). Our kernel
  child matches this exactly (MiOSSPU.cpp ~604). This would drop the new value, not delay it.
- V `SBTraitsInputsOrientationLockValidator validateInputs:` 0x1c5b7a788: while `_prefersDeferringOrientationUpdates`
  is set, it forwards `_lastForwardedOrientationInputs`, i.e. the old orientation. Deferral is set in
  `_updateOrientationInputsDeferralAnimated:` 0x1c5ac53b4 when `!_isBacklightOn` (`_backlightFactor > 0`,
  0x1c5ac5998) or when the system orientation-lock manager is deferring. `_updateOrientationEventsEnabledState`
  0x1c5ac5918 also turns SpringBoard's BKSAccelerometer off when the backlight is off and AOO is not preferred.
  A stuck `_backlightFactor` of 0 would freeze rotation entirely, not delay it by one (I).
- I So nothing in the decision path explains "exactly one late". A lag of one change, where the next change first
  flashes the previous orientation, fits a **pending actuation or render that is only flushed by the next update**:
  - (a) The rotation is decided, but its CA commit or rotation animation is held, for example on a
    synchronized-drawing / system-animation fence (UIKit `_synchronizeDrawingWithFence:`,
    `_systemAnimationFenceCreatingIfNecessary:`, `_synchronizeSystemAnimationFencesWithSpinCleanUpBlock:`), or the
    main run loop or display link is not woken. The next update then pushes the old frame out and the new one follows.
  - (b) `FBWorkspaceEventQueue` is locked, so `executeOrAppendEvent:` queues the update until the next event unlocks it.
  - (c) SpringBoard's `performSelector:onThread:` delivery to the main thread is not serviced until something else
    wakes the run loop. Less likely: your tool's delegate fired promptly through the same mechanism.

## 3. What a real SPU event carries, and what locationd reads

- V locationd `onIohidEvent` (sub 0x10010a12c) reads: `IOHIDEventGetType` == 0xa (otherwise "Received wrong event
  type"), field 0xA0004 (DeviceOrientationUsage) in 0x64..0x6a (otherwise "Received invalid orientation %ld"),
  the child sensor time (above), and `IOHIDEventGetTimeStamp`. It then calls `notifyAOO(time, usage-0x64, CFAbsTime)`,
  which logs "AOO update: %u" and dispatches twice (0x10066fdec, two notification types).
- V SpringBoard's HID handler also reads 0xA0003 (must be 1). The kernel sets this through
  `orientationEvent(ticks, kIOHIDOrientationTypeCMUsage)` (= 1 in our IOHIDEventTypes.h:712).
- V backboardd reads no fields of the kernel event. No confidence or status field and no raw-accelerometer
  requirement exists on this path (accelerometer events only feed `BKAccelerometerInterface processEvent:`
  0x100043c70 for BKSAccelerometer accel clients).
- Conclusion (V+I): our event already has every field the iOS 16 consumers read. The lag is not caused by missing fields.

## 4. Fixes and tests, ranked

0. **Locate the stuck stage first (one rotation, no code change).** On the phone run
   `log stream --level debug --predicate 'subsystem BEGINSWITH "com.apple.backboard" OR subsystem == "com.apple.SpringBoard"'`
   and rotate once to landscape. Expected lines, in order:
   locationd "AOO update: 3" → backboardd "Updating device orientation from CoreMotion to: LandscapeRight"
   and "Effective device orientation changed to:" → "Sending orientation: … event to …SpringBoard" →
   SpringBoard "[EmbeddedPipeline][Accelerometer] did change device orientation to:" →
   "Setting device orientation for backboardd from: … to: …" (signposts SB_ROTATION_DEVICE_ORIENTATION_UPDATE_ENQUEUE /
   _EXECUTE / _VETO / _DEFERRED / _IGNORE).
   - If ENQUEUE appears but EXECUTE only appears at the next rotation → cause (b), the FBWorkspaceEventQueue lock.
     Dump the queue and its lock reasons with SpringBoard's state dump.
   - If all lines appear immediately and the screen still lags → cause (a), render or fence. Tests: after turning to
     landscape (1) touch the screen without rotating and (2) separately wait 3 s. If a touch or the wait makes it
     rotate, the problem is CA commit/fence/display wake, i.e. our GPU/display stack, not orientation logic.
   - If "[EmbeddedPipeline] … did change" is missing or late → check "Backlight is animating … to factor"
     (`_backlightFactor` 0 ⇒ deferral) and SpringBoard's orientation-lock state.
1. (I, most likely) **Fix the render or fence completion** if test 0 lands on (a). Look at how
   our render-server path (IOMobileFramebuffer swap-complete / vsync interrupt, IOSurface fence ports) signals
   completion. A commit that is retired only when the next one arrives produces exactly this symptom. This is a display
   or GPU fix, not a sensor fix.
2. (I) If (b): find what holds `FBWorkspaceEventQueue` locked, such as a scene transaction waiting on an app's
   commit/fence (this leads back to 1) or a transition that never completes.
3. (I, low) Make sure SpringBoard sees the backlight on (BacklightServices factor > 0). Otherwise SpringBoard defers
   orientation inputs and turns off its BKSAccelerometer.
4. Kernel changes that will **not** help (V): posting the event twice or re-posting the same usage. backboardd drops
   unchanged raw/effective values (0x10007b324/0x10007b244), and locationd drops non-increasing sensor times. Changing
   LastOrientation only affects the one-shot temporary-manager fetch at SpringBoard check-in or refresh. Extra fields
   are not read. No MobileGestalt or defaults key in this path was found that changes the timing
   (`SBTraitsArbiterOrientationActuationEnabledForRole` 0x1c593a9f4 only checks a role set).

## Follow-up hypothesis (main session, 8 Dec 2026)

Our display path matches the "flushed only by the next update" signature: MiOSFramebuffer.cpp shows a queued swap
only once its surfaces have no GPU work pending (K0c), and the render server's in-flight use counts are released in
the command buffer's finish (frontend seed-build14). If the completion of an animation's last command buffer is only
observed when the next one is submitted (metal2vulkan's completion thread, or the in-flight release), the rotated
frame stays queued until the next change. Test on the phone: rotate once and leave the phone untouched; then check
`disp regs`/the framebuffer status for a queued-but-not-shown swap (fNext valid, GPU busy) and the frontend's
in-flight counter; touching the screen should make the rotated frame appear if this is the cause.
