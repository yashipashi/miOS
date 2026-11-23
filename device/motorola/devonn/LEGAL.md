# Legal

This is an independent research project. It is **not affiliated with, endorsed by, or connected to Apple Inc.,
MediaTek Inc. or Motorola Mobility LLC.** iOS and iPhone are trademarks of Apple Inc.; Dimensity and MediaTek are
trademarks of MediaTek Inc.; moto and Motorola are trademarks of their owners. They are named only to say what this
works with.

What this repository does **not** contain, and must never contain:

- **Nothing of Apple's**: no iOS binary, image, cache, library, font, picture or screenshot. The iOS root is built on
  the owner's own Mac from an IPSW downloaded from Apple's public servers (`mka ipsw`).
- **Nothing of the vendor's**: no firmware of the phone, no partition image (the stock boot image the build needs is
  the owner's own copy, given as `ANDROID_BOOT=`), no device tree taken off a phone.
- **Nothing to impersonate an Apple device to Apple's services**: no keys, certificates, activation data or real
  serial numbers. The ECID is synthetic.

Apple's licence for iOS does not allow running it on non-Apple hardware. Unlocking the bootloader and writing the
`boot_b` and `userdata` partitions is done by the owner, on their own phone, at their own risk. None of this is legal
advice.
