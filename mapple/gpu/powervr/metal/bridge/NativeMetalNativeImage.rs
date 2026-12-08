// SPDX-License-Identifier: MIT
//! One native optimal image per retained, single-plane IOSurface import.

use metal2vulkan::metal::{PixelFormat, TextureType, TextureUsage};
use metal2vulkan_runtime as rt;
use std::ffi::c_void;
use std::os::fd::{AsRawFd, OwnedFd};
use std::ptr::NonNull;
use std::sync::Mutex;
use std::sync::atomic::{AtomicU64, Ordering::Relaxed};

#[repr(C)]
struct ImageDesc {
    width: u32, height: u32, layers: u32, format: u32,
    usage: u64, stride: u32, reserved0: u32, reserved1: u64,
}
type FromFd = unsafe extern "C" fn(i32, u64, u32, *const ImageDesc, *mut *mut c_void) -> i32;
type Release = unsafe extern "C" fn(*mut c_void);

#[derive(Clone, Copy, PartialEq, Eq)]
struct Key { width: u32, height: u32, format: u32, stride: u32 }

pub struct NativeSurface {
    fd: OwnedFd,
    bytes: u64,
    // The base owns only its native allocation, never its parent Buffer. Views share
    // its image and hazard identity; there is no second cache or ownership cycle.
    root: Mutex<Option<(Key, Option<rt::Texture>)>>,
}
static IMPORTS: AtomicU64 = AtomicU64::new(0);
static VIEWS: AtomicU64 = AtomicU64::new(0);
static UNAVAILABLE: AtomicU64 = AtomicU64::new(0);
static LAYOUTS: AtomicU64 = AtomicU64::new(0);

pub fn counts() -> [u64; 4] {
    [IMPORTS.load(Relaxed), VIEWS.load(Relaxed), UNAVAILABLE.load(Relaxed), LAYOUTS.load(Relaxed)]
}

impl NativeSurface {
    pub fn new(fd: OwnedFd, bytes: u64) -> Self {
        Self { fd, bytes, root: Mutex::new(None) }
    }

    pub fn texture(&self, device: &rt::Device, descriptor: &rt::TextureDescriptor,
                   offset: u64, row: u64, ostype: u32, width: u64, height: u64,
                   index: Option<u32>) -> Result<Option<rt::Texture>, String> {
        let native_format = match ostype {
            0x52474241 => (1, PixelFormat::RGBA8Unorm),
            0x42475241 => (5, PixelFormat::BGRA8Unorm),
            _ => { LAYOUTS.fetch_add(1, Relaxed); return Ok(None); }
        };
        // A Vulkan view cannot crop a surface or reinterpret a planar, mipmapped,
        // rotated, multisample or storage image without the corresponding layout.
        if offset != 0 || descriptor.texture_type != TextureType::Type2D ||
            descriptor.width as u64 != width || descriptor.height as u64 != height ||
            descriptor.depth != 1 || descriptor.array_length != 1 ||
            descriptor.mipmap_level_count != 1 || descriptor.sample_count != 1 ||
            row % 4 != 0 || row / 4 < width || row / 4 > u32::MAX as u64 {
            LAYOUTS.fetch_add(1, Relaxed); return Ok(None);
        }
        let key = Key { width: descriptor.width, height: descriptor.height,
                        format: native_format.0, stride: (row / 4) as u32 };
        let mut root = self.root.lock().unwrap_or_else(|e| e.into_inner());
        if root.is_none() {
            let image = ImageDesc { width: key.width, height: key.height, layers: 1,
                format: key.format, usage: 3 | (3 << 4) | (1 << 8) | (1 << 9) | (1 << 24),
                stride: 0, reserved0: 0, reserved1: 0 };
            // The compatibility library is already loaded by the Vulkan ICD. These
            // are optional native-import capabilities, never replacement gralloc hooks.
            let from = unsafe { libc::dlsym(libc::RTLD_DEFAULT, c"acompat_native_image_from_fd".as_ptr()) };
            let release = unsafe { libc::dlsym(libc::RTLD_DEFAULT, c"bionic_AHardwareBuffer_release".as_ptr()) };
            let made = if from.is_null() || release.is_null() { None } else {
                let from: FromFd = unsafe { std::mem::transmute(from) };
                let release: Release = unsafe { std::mem::transmute(release) };
                let mut native = std::ptr::null_mut();
                let status = unsafe { from(self.fd.as_raw_fd(), self.bytes, key.stride, &image, &mut native) };
                if status == -12 { return Err("native gralloc image allocation failed: no resources".into()); }
                if status != 0 { None } else {
                    let native = NonNull::new(native).ok_or("native image allocator returned null")?;
                    let mut backing = *descriptor;
                    backing.pixel_format = native_format.1;
                    backing.swizzle = metal2vulkan::metal::TextureSwizzleChannels::DEFAULT;
                    backing.usage = TextureUsage::SHADER_READ | TextureUsage::SHADER_WRITE | TextureUsage::RENDER_TARGET | TextureUsage::PIXEL_FORMAT_VIEW;
                    let imported = unsafe { device.import_android_hardware_buffer(native, &backing, None) };
                    unsafe { release(native.as_ptr()); }
                    match imported {
                        Ok(texture) => { IMPORTS.fetch_add(1, Relaxed); Some(texture) }
                        Err(rt::Error::Limit(rt::Limit::NoImport { .. }) | rt::Error::Unsupported(_)) => None,
                        Err(error) => return Err(format!("native surface image: {error:?}")),
                    }
                }
            };
            if made.is_none() { UNAVAILABLE.fetch_add(1, Relaxed); }
            *root = Some((key, made));
        }
        let (stored, image) = root.as_ref().unwrap();
        if *stored != key { LAYOUTS.fetch_add(1, Relaxed); return Ok(None); }
        let Some(image) = image else { return Ok(None); };
        let view = image.new_texture_view_with_swizzle(descriptor.pixel_format,
            descriptor.texture_type, 0..1, 0..1, descriptor.swizzle, index)
            .map_err(|e| format!("native surface view: {e:?}"))?;
        VIEWS.fetch_add(1, Relaxed);
        Ok(Some(view))
    }
}
