# PowerVR application renderer

An application can load the MapplePVRRenderer framework on iOS or the renderer bundle on macOS through NSBundle and open the Vulkan driver it ships. The principal class implements MPVRRenderProvider. Its clear operation records a render pass and a blit, waits for completion and writes the BGRA8 pixels to a CPU-writable IOSurface with the surface locked. It preserves row padding. Its compute pipeline accepts a precompiled Metal library and runs a one-dimensional kernel with one uint buffer at slot 0. The translator compiles that kernel for the selected Vulkan device. The caller receives the completed words.

The bundle uses a staging copy for IOSurface output. System Metal selection, compositor display, direct IOSurface memory import and cross-process fences require further integration. Applications using this bundle explicitly own their surfaces and driver libraries.

From this directory, build for ARM64 macOS or iOS 16 and later. The build uses Cargo and the selected SDK. Set METAL_DEVELOPER_DIR to an installed Xcode with the Metal compiler to include the shader test.

```sh
METAL_DEVELOPER_DIR=/Applications/Xcode-15.4.app/Contents/Developer \
    ./build-bundle.sh iphoneos /path/to/ios-output
```

With the driver’s normal libraries available, run the independent consumer from the output directory. It links only Apple frameworks and loads the principal class using the bundle URL.

```sh
./surface-check ./Frameworks/MapplePVRRenderer.framework /path/to/libvulkan_pvr.dylib ./word-check.metallib
```

The check compares each pixel of two clears, verifies all padding bytes and rejects an incompatible pixel format. With the optional metallib it also checks two 257-word dispatches against CPU results and rejects a kernel requiring another buffer. The command-line tool can enumerate the driver separately using `mapple-pvr-runtime --enumerate DRIVER`. Use `--check` to check the actual physical device against the runtime requirements before opening a logical device. On the Moto, the project’s runtime selects Vulkan 1.1 using `METAL2VULKAN_FLOOR=vk11`; its compatibility library uses the normal native character devices with `ACOMPAT_DEVICE=xnu`.

The macOS build places its renderer at `./MapplePVRRenderer.bundle`. In an iOS application, embed and sign the framework in the app’s Frameworks directory. For transport to a development system, the following command packages the two tools, the framework and the compiled shader into one gzip archive. It verifies the code signatures before packaging. The driver is supplied separately. An explicit `-` identity seals the development files ad hoc. Running on a device requires signatures authorized by its existing configuration.

```sh
./package-iphoneos.sh /path/to/ios-output ./MapplePVRTest.tgz "$SIGNING_IDENTITY"
```
