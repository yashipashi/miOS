# GPU Check for devonn

GPU Check is a UIKit app for the MT6855 PowerVR BXM-8-256. It compares all 2,048 pixels of a GPU-drawn triangle against known values before displaying its readback. A second test runs an Apple-compiled Metal compute kernel in the app’s renderer and checks every output word for two different inputs. The app reports an error if either test fails. The command-line entry runs the same tests and prints the process’s effective user ID.

A handset run from the mobile account (UID 501) verified all 2,048 pixels and both 257-word dispatches. The executable and its 59-file bundle were staged together under a fresh directory, with all graphics dependencies resolved from the bundle. [Recorded mobile-user output](../../../../evidence/devonn-gpueb-20261201.log).

## Building an owner-local package

Use an Apple Silicon Mac with an iPhoneOS SDK, the Rust `aarch64-apple-ios` target, the Metal compiler included with a compatible Xcode, and `glslc`. Set `METAL_DEVELOPER_DIR` to the Developer directory of the Xcode that supplies `metal` and `metallib`. Use the owner's original devonn vendor/build.prop and graphics libraries, the working copy's devonn Android system libraries, and the G54 directory produced by [the OEM image verifier](../prepare-oem-userspace.py). The packager verifies the digest of each of the 42 ELF inputs and the devonn properties file. The G54 contributes `libsrv_um.so`; the HAL, shader compiler and board firmware come from devonn.

Run from the root of the working copy. Choose new output paths for the app and archive. For a development installation, supply a signing identity and provisioning profile covering the phone and bundle identifier.

```sh
export METAL_DEVELOPER_DIR=/Applications/Xcode-15.4.app/Contents/Developer
make -C mapple/gpu/android-compat IOS=1 \
    IOS_SDK="$(xcrun --sdk iphoneos --show-sdk-path)" build-ios/q.so build-ios/libvulkan_pvr.dylib
mapple/gpu/powervr/runtime/build-bundle.sh iphoneos /tmp/devonn-renderer
python3 mapple/gpu/powervr/app/package.py \
    --android-root stock/devonn-vendor/gpu-root \
    --vendor-properties /path/to/owner/devonn/vendor/build.prop \
    --verified-g54-root /path/to/verified/g54-gpu-root \
    --runtime /tmp/devonn-renderer --compat-build mapple/gpu/android-compat/build-ios \
    --bundle-id com.example.GPUCheck --identity 'Apple Development: Your Name' \
    --profile /path/to/development.mobileprovision \
    --ipa /tmp/GPUCheck.ipa /tmp/GPUCheck.app
codesign --verify --deep --strict /tmp/GPUCheck.app
```

Install the development-signed `.ipa` with Xcode’s Devices and Simulators window and open **GPU Check**. Omitting both signing options produces an ad-hoc local artifact for inspection or testing on a development system that accepts it. The app requests the ordinary open of `/dev/dri/renderD128` and `/dev/pvr_sync` under its own identity. The port’s driver must already be present. The app contains its own frameworks, Android libraries, verified board properties and compiled test kernel. All library paths are computed relative to its bundle.

The identical binary supports `GPUCheck.app/GPUCheck --check` from a shell in the development OS. The two test routes use the same GPU work and readback comparisons. A successful shell run under the mobile user verifies device access and bundle contents. Launching the installed UIKit application separately tests its application container and visible presentation. [Physical GPU evidence](../../../../evidence/devonn-gpueb-20261201.log).
