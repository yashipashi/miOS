// SPDX-License-Identifier: GPL-3.0-or-later
use metal2vulkan_runtime as rt;
use std::error::Error;
use std::ffi::{c_char, c_void, CStr, OsStr};
use std::os::unix::ffi::OsStrExt;
use std::path::Path;
use std::sync::mpsc;
use std::time::Duration;

pub type Result<T> = std::result::Result<T, Box<dyn Error>>;

/// Opens the library supplied by the consumer and enumerates only through it.
///
/// # Safety
/// The path must name a trusted implementation of the Vulkan loader ABI.
pub unsafe fn open_driver(path: &Path) -> Result<rt::Instance> {
    Ok(unsafe { rt::Instance::with_drivers(Some(path), &[], &[]) }?)
}

pub struct Renderer {
    queue: rt::CommandQueue,
    device: rt::Device,
}

impl Renderer {
    pub fn new(physical: &rt::PhysicalDevice) -> Result<Self> {
        let device = rt::Device::new(physical, rt::DeviceOptions::default())?;
        let queue = device.new_command_queue(1)?;
        Ok(Self { queue, device })
    }

    /// Renders into a private BGRA8 texture, then calls the consumer with completed
    /// readback bytes. The view and its mapping are valid only during that call.
    pub fn clear_readback(
        &self,
        width: u32,
        height: u32,
        rgba: [u8; 4],
        consume: impl FnOnce(&[u8], usize) -> Result<()>,
    ) -> Result<()> {
        if width == 0 || height == 0 {
            return Err("empty render target".into());
        }
        let pitch = (u64::from(width) * 4).next_multiple_of(256);
        let size = pitch
            .checked_mul(u64::from(height))
            .ok_or("readback size overflow")?;
        let length = usize::try_from(size)?;
        if length > isize::MAX as usize {
            return Err("readback size exceeds address space".into());
        }
        let mut descriptor = rt::TextureDescriptor::new(
            rt::TextureType::Type2D,
            rt::PixelFormat::BGRA8Unorm,
            width,
            height,
        );
        descriptor.usage = rt::TextureUsage::RENDER_TARGET;
        descriptor.storage_mode = rt::StorageMode::Private;
        let texture = self.device.new_texture_for_views(&descriptor)?;
        let block = self.device.take_block(rt::MemoryClass::Shared, size)?;
        let buffer = self.device.new_buffer(block.id, 0, size, Some(0))?;
        let command = self.queue.command_buffer()?;
        let [red, green, blue, alpha] = rgba.map(|byte| f64::from(byte) / 255.0);
        let mut pass = rt::RenderPassDescriptor::default();
        pass.color_attachments[0] = rt::RenderPassColorAttachmentDescriptor {
            texture: Some(texture.clone()),
            load_action: rt::LoadAction::Clear,
            store_action: rt::StoreAction::Store,
            clear_color: rt::ClearColor::new(red, green, blue, alpha),
            ..Default::default()
        };
        command.render_command_encoder(&pass)?.end_encoding();
        let mut blit = command.blit_command_encoder()?;
        blit.copy_from_texture_to_buffer(
            &texture,
            rt::TexturePlace::default(),
            [width, height, 1],
            &buffer,
            rt::BufferLayout {
                offset: 0,
                bytes_per_row: pitch,
                bytes_per_image: 0,
            },
        )?;
        blit.end_encoding();
        finish(&command)?;
        let mapping = buffer
            .contents()
            .ok_or("shared readback buffer has no mapping")?;
        // SAFETY: this block belongs to this call. The command completed; the consumer
        // borrows the mapped slice synchronously while the buffer and block are live.
        let bytes = unsafe { std::slice::from_raw_parts(mapping.as_ptr(), length) };
        consume(bytes, usize::try_from(pitch)?)
    }
}

fn finish(command: &rt::CommandBuffer) -> Result<()> {
    let (finished, wait) = mpsc::sync_channel(1);
    command.add_completed_handler(move |cmd| {
        let _ = finished.send((cmd.status(), cmd.error()));
    })?;
    command.commit()?;
    let (status, error) = wait.recv_timeout(Duration::from_secs(8))?;
    if status != rt::CommandBufferStatus::Completed {
        return Err(format!("render command ended in {status:?}: {error:?}").into());
    }
    Ok(())
}

/// A precompiled Metal function specialised as a one-buffer compute pipeline.
pub struct Compute {
    queue: rt::CommandQueue,
    device: rt::Device,
    pipeline: rt::ComputePipelineState,
}

impl Compute {
    fn new(renderer: &Renderer, bytes: &[u8], name: &str) -> Result<Self> {
        let library = rt::Library::from_metallib(bytes)?;
        let function = rt::FunctionDescriptor::new(library.function(name)?);
        let desc = rt::ComputePipelineDescriptor::new(rt::StageSource::Function(function));
        // No sampler bindings are exposed by this one-buffer interface. The runtime
        // rejects an incorrect sampler count when the supplied kernel requires one.
        let pipeline = renderer
            .device
            .new_compute_pipeline_state(&desc, |_| Ok(Vec::new()))?;
        if !matches!(pipeline.buffer_accesses().as_slice(), [(0, _)])
            || !pipeline.texture_accesses().is_empty()
        {
            return Err(
                "this compute interface requires exactly one buffer at index 0 and no textures"
                    .into(),
            );
        }
        Ok(Self {
            pipeline,
            device: renderer.device.clone(),
            queue: renderer.queue.clone(),
        })
    }

    fn dispatch(&self, words: &mut [u32]) -> Result<()> {
        let count = u32::try_from(words.len())?;
        if count == 0 {
            return Err("empty compute dispatch".into());
        }
        let length = u64::from(count) * 4;
        let block = self.device.take_block(rt::MemoryClass::Shared, length)?;
        let buffer = self.device.new_buffer(block.id, 0, length, None)?;
        let mapping = buffer
            .contents()
            .ok_or("shared compute buffer has no mapping")?;
        // SAFETY: this new, aligned, Shared buffer is at least length bytes. No commands
        // have been submitted and its allocation is distinct from the caller's words.
        unsafe {
            std::ptr::copy_nonoverlapping(words.as_ptr(), mapping.as_ptr().cast(), words.len());
        }
        let command = self.queue.command_buffer()?;
        let mut encoder = command.compute_command_encoder(rt::DispatchType::Serial)?;
        encoder.set_compute_pipeline_state(&self.pipeline)?;
        encoder.set_buffer(Some(&buffer), 0, 0)?;
        let group = count
            .min(self.pipeline.thread_execution_width())
            .min(self.pipeline.max_total_threads_per_threadgroup());
        if group == 0 {
            return Err("pipeline has no usable threadgroup width".into());
        }
        encoder.dispatch_threads([count, 1, 1], [group, 1, 1])?;
        encoder.end_encoding();
        finish(&command)?;
        // SAFETY: the command completed and these resources remain live through the copy.
        unsafe {
            std::ptr::copy_nonoverlapping(mapping.as_ptr().cast(), words.as_mut_ptr(), words.len());
        }
        Ok(())
    }
}

/// # Safety
/// All arguments must stay live and name a trusted device, readable metallib bytes
/// and a NUL-terminated UTF-8 Metal function name for the duration of this call.
#[no_mangle]
pub unsafe extern "C" fn mpvr_compute_open(
    renderer: *const Renderer,
    data: *const u8,
    len: usize,
    name: *const c_char,
) -> *mut Compute {
    let Some(renderer) = (unsafe { renderer.as_ref() }) else {
        return std::ptr::null_mut();
    };
    if data.is_null() || len == 0 || len > isize::MAX as usize || name.is_null() {
        return std::ptr::null_mut();
    }
    let bytes = unsafe { std::slice::from_raw_parts(data, len) };
    let Ok(name) = unsafe { CStr::from_ptr(name) }.to_str() else {
        return std::ptr::null_mut();
    };
    match Compute::new(renderer, bytes, name) {
        Ok(compute) => Box::into_raw(Box::new(compute)),
        Err(error) => {
            eprintln!("PowerVR compute pipeline: {error}");
            std::ptr::null_mut()
        }
    }
}

/// # Safety
/// The pipeline must be live. The caller grants exclusive access to count aligned words.
#[no_mangle]
pub unsafe extern "C" fn mpvr_compute_words(
    compute: *const Compute,
    data: *mut u32,
    count: usize,
) -> bool {
    let Some(compute) = (unsafe { compute.as_ref() }) else {
        return false;
    };
    if data.is_null() || !data.is_aligned() || count == 0 || count > isize::MAX as usize / 4 {
        return false;
    }
    let words = unsafe { std::slice::from_raw_parts_mut(data, count) };
    if let Err(error) = compute.dispatch(words) {
        eprintln!("PowerVR compute dispatch: {error}");
        return false;
    }
    true
}

/// # Safety
/// This consumes the handle from mpvr_compute_open. All users must have returned.
#[no_mangle]
pub unsafe extern "C" fn mpvr_compute_close(compute: *mut Compute) {
    if !compute.is_null() {
        drop(unsafe { Box::from_raw(compute) });
    }
}

/// # Safety
/// The path is a NUL-terminated native path to a trusted Vulkan implementation.
#[no_mangle]
pub unsafe extern "C" fn mpvr_renderer_open(path: *const c_char, index: u32) -> *mut Renderer {
    if path.is_null() {
        return std::ptr::null_mut();
    }
    let path = Path::new(OsStr::from_bytes(
        unsafe { CStr::from_ptr(path) }.to_bytes(),
    ));
    let result = (|| -> Result<Renderer> {
        let instance = unsafe { open_driver(path) }?;
        let devices = instance.physical_devices()?;
        Renderer::new(
            devices
                .get(index as usize)
                .ok_or("physical device index out of range")?,
        )
    })();
    match result {
        Ok(renderer) => Box::into_raw(Box::new(renderer)),
        Err(error) => {
            eprintln!("PowerVR runtime open: {error}");
            std::ptr::null_mut()
        }
    }
}

/// # Safety
/// This consumes the handle from mpvr_renderer_open. All users must have returned.
#[no_mangle]
pub unsafe extern "C" fn mpvr_renderer_close(renderer: *mut Renderer) {
    if !renderer.is_null() {
        drop(unsafe { Box::from_raw(renderer) });
    }
}

type Readback = unsafe extern "C" fn(*mut c_void, *const u8, usize) -> bool;

/// # Safety
/// The renderer and context must stay live. The callback consumes the read-only rows
/// synchronously and must not unwind, re-enter, or retain the pointer.
#[no_mangle]
pub unsafe extern "C" fn mpvr_clear_readback(
    renderer: *const Renderer,
    width: u32,
    height: u32,
    rgba: u32,
    context: *mut c_void,
    callback: Option<Readback>,
) -> bool {
    let (Some(renderer), Some(callback)) = (unsafe { renderer.as_ref() }, callback) else {
        return false;
    };
    let result = renderer.clear_readback(width, height, rgba.to_be_bytes(), |bytes, stride| {
        if unsafe { callback(context, bytes.as_ptr(), stride) } {
            Ok(())
        } else {
            Err("surface rejected the readback".into())
        }
    });
    if let Err(error) = result {
        eprintln!("PowerVR render/readback: {error}");
        return false;
    }
    true
}
