# Running arm64e iOS (17+) on an ARMv8.2 CPU without pointer authentication

Goal: iOS 27 (arm64e only since iOS 17; oldest device A13, ARMv8.4 + PAC) on devonn's Cortex-A78 + Cortex-A55
(ARMv8.2-A, RCpc, dotprod, FP16, crypto AES/SHA1/SHA2, LSE; no PAC, no JSCVT, no FCMA, no FlagM, no LRCPC2).
Status: design and measurement (8 Dec 2026). Measurement tool: `mios/research-tools/a64scan`.

## Why it can work

PAC is a security feature only: sign a pointer on store, authenticate before use; nothing depends on the signature's
value as long as signing and authenticating agree. If every PAC operation becomes "leave the pointer as it is",
pointers stay raw and programs behave the same (minus exploit hardening). arm64e = arm64 + PAC + (for iOS 27) the
A13's v8.3/v8.4 instructions, so this is mostly an in-place, same-size rewrite, not a translation.

## Three layers

1. **Static rewrite, ahead of time (the normal path).** At root-image build time, rewrite every executable section of
   the dyld shared cache (all subcaches) and every Mach-O on the root (daemons, apps, frameworks outside the cache,
   dyld itself) in place:
   - hint-space PAC (PACIASP, AUTIASP, PACIBSP, XPACLRI, *1716, *Z/*SP): already NOPs on v8.2, untouched;
   - RETAA/RETAB -> RET; BRAA/BRAB/BRAAZ/BRABZ -> BR Xn; BLRAA/BLRAB/BLRAAZ/BLRABZ -> BLR Xn;
   - PACIA/PACDA/AUTIA/AUTDA/XPACI/XPACD (register forms) -> NOP (the pointer stays raw);
   - PACGA Xd, Xn, Xm -> EOR Xd, Xn, Xm (a deterministic stand-in for the MAC; only equality of results matters);
   - LDRAA/LDRAB without writeback, offset in range -> LDR (unsigned scaled offset) or LDUR (-256..-1);
   - everything else -> a reserved UDF #imm that the kernel emulates (layer 2).
   Code signatures become invalid: the port already runs with code signing enforcement off (AMFI stub). Rewritten
   files are cached by content hash so a rebuild only touches what changed.
2. **Trap and emulate (the backstop).** The kernel's undefined-instruction handler (EL0 sync exception, EC 0)
   recognises the rewriter's UDF markers and any original instruction the CPU lacks (LDRAA writeback / far offsets,
   FJCVTZS, FCMLA/FCADD, CFINV/RMIF/SETF*, AXFLAG/XAFLAG, LDAPUR/STLUR, FRINT32/64, BF16/I8MM, SHA512/SHA3, ...) and
   emulates it on the saved thread state, then resumes at PC+4. Correct but slow (~1 us per trap): fine for rare
   instructions, not for hot loops. Hot sites found at run time can be reported for layer 1 to rewrite better.
3. **Dynamic patching (late code; JIT deferred).** Deferred for JIT (user, 8 Dec 2026: "the least of our concerns";
   until then JavaScriptCore runs without its JIT). Code that appears at run time - JavaScriptCore's JIT (it emits
   arm64e PAC sequences), apps installed later, anything layer 1 missed - is patched when it becomes executable:
   the kernel watches the W->X transitions (mprotect to PROT_EXEC, MAP_JIT pages flipped by
   pthread_jit_write_protect_np) and runs the same rewrite over the page before it can run; non 1:1 cases become
   UDF markers (layer 2). As a last resort an exec of an unrewritten Mach-O is rewritten into the cache on first run
   (Rosetta-style), then mapped from there.

## Kernel side (besides layers 2-3)

- XNU of the iOS 27 generation (the iOS 16 XNU cannot run an iOS 27 userland), built without ptrauth for this CPU,
  with the arm64e process ABI kept: thread state "signed" pc/lr/sp/fp fields pass through unsigned; ptrauth key
  setup per process becomes a no-op; the commpage/sysctl CPU features (hw.optional.arm.FEAT_*) must report exactly
  what devonn has, so runtime-dispatched code (e.g. SME, BF16, I8MM paths) stays off.
- All MediaTek drivers rebased onto that XNU.

## Risks

- Instructions beyond v8.2 that are frequent in hot code (e.g. FJCVTZS in JavaScriptCore, LRCPC2 in atomics) need a
  better-than-trap rewrite: out-of-line thunks (branch to a stub in a new code region and back), which needs code
  space within +/-128 MB per subcache.
- Apple AMX instructions (Accelerate on A13+) are not emulatable at speed; Accelerate must be steered to its
  non-AMX paths (CPU family reported as pre-A13?) or AMX emulated (slow).
- Code that inspects its own instructions or checksums text.
- The A55 cores set the floor (code migrates between clusters).

## Measurement: iOS 27.2.1 (24B156), iPhone SE 2020 (A13), whole shared cache (8 Dec 2026)

`a64scan -i out/ios27/24B156__iPhone12,8/dyld_shared_cache_arm64e` (38 s): 4755 images, 932 M instruction words
(3.73 GB of code).

| Class | Count | Share of code | Handling |
|---|---|---|---|
| PAC, hint space (PACIBSP, AUTIBSP, ...) | 14,316,863 | 1.5 % | none: NOPs on v8.2 |
| PAC, same-size replacement (RETAB 6.95 M, BLRAA/BLRAB 8.41 M, PAC/AUT register forms 17.8 M, BRAA 0.85 M, PACGA 732, LDRAA in range 4) | 34,241,737 | 3.7 % | layer 1, in place |
| PAC needing more (LDRAA writeback / far offset: libc++abi 17, libsystem_m 1) | 18 | - | layer 2 trap |
| Beyond v8.2 | 31,792 | 0.003 % | see below |
| Apple AMX | 761,689 | 0.08 % | steer Accelerate off AMX |

Beyond v8.2, by feature and where:
- **FCMA** (v8.3, FCMLA/FCADD) 25,270: libBLAS (complex BLAS), libSparseBLAS, 4 in ShazamKit. A12+ baseline, so
  probably unconditional in complex BLAS. Trap first; rare outside numeric code.
- **JSCVT** (FJCVTZS) 1,130: JavaScriptCore 991, WebCore 139. Unconditional and hot in JS number conversion: needs an
  out-of-line thunk (a short v8.2 sequence) rather than a trap.
- **SHA512 / SHA3** 712 / 312: corecrypto (3 variants), libMobileGestalt, libwebrtc. A13 has them: assume
  unconditional; trap or thunks (hashing cost).
- **LRCPC2** (LDAPUR/STLUR) 14: libsystem_m 11, libwebrtc 2, AudioCodecs 1: rewrite to LDAPR/STLR + address add,
  or trap.
- A14+ features, expected to be behind run-time checks (A13 lacks them): SME 2,904 (BNNS, BLAS, LAPACK, Vision),
  BF16 1,200 (BNNS), I8MM 200 (AV1 encoder, WebCore), MOPS 18 and HBC 26 (libsystem_m), SB 6. They stay off as long
  as the kernel reports exactly devonn's features (hw.optional.arm.FEAT_*, commpage capabilities).
- **AMX** 761,689 in 17 images (libBLAS 154k, libLAPACK 110k, libBNNS 60k, Vision's Hands 54k, AppleCV3D 47k, ...).
  A13 has AMX, so on an A13 these paths run; we must make Accelerate pick its NEON paths (find what it checks:
  CPU family / commpage capability) or trap-emulate AMX (very slow). Only machine-learning and linear-algebra code.

Verdict: at the instruction level iOS 27 fits. 99.99996 % of PAC instructions are free or a same-size in-place
patch; non-v8.2 instructions are rare and concentrated in a handful of numeric/crypto/JS libraries. The big costs
are elsewhere: the iOS 27 XNU rebase of all drivers, and the Accelerate AMX question.

## Prior art (8 Dec 2026) and decision

- **HakiOS** (github.com/oosexgang/hakios-xnu-kernel, no licence file: read, do not copy): Darwin 27.2 (iPhone12,1 files)
  to the home screen on a Snapdragon 780G (Cortex-A78/A55, no PAC) with xnu-12377 from source + patches 0013-0019 for
  the newer userland interfaces ("there is no XNU source for Darwin 27"). `arch/arm64/tools/pacstrip.c` rewrites the
  shared cache (our layer 1). Lessons: re-sign rewritten code (launchd aborted on lost platform-binary status);
  corecrypto's FIPS self-test HMACs its own code (their fips26.py stores the rewritten code's HMAC). Graphics: software
  rendering on 27 (gpu=0).
- **OneiOS** (github.com/akshaynexus/OneiOS, MIT): iOS 27.2.1 on Galaxy S24/S25/S26 (PAC-capable CPUs, no rewrite),
  XNU 12377 (UniXNU/Droid-VM fork) as a Linux process (`xnuhost`) on One UI's kernel, Apple's iPhone18,2 kexts
  prelinked, Android drivers behind virtio (Adreno via KGSL + Turnip + metal2vulkan-rt, 120 Hz).
- **Decision (user, 8 Dec 2026): stay on iOS 16 for now** ("I don't see what extra benefit we would get from iOS 27").
  The path if revisited: iOS 27 directly on xnu-12377 + interface patches, our own rewriter (+ re-sign, FIPS HMAC,
  FJCVTZS thunks), GPU stack port to iOS 27's Metal interface (OneiOS's MIT plug-in as reference).
