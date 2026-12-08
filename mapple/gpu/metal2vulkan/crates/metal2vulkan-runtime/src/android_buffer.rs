//! Native Android hardware buffers as optimal images. The concrete format's Vulkan queries
//! decide the image's form; external-format YCbCr images are not this interface.

use crate::counters::Gauge;
use crate::device::Device;
use crate::error::{Error, Limit};
use crate::hazard::HeapId;
use crate::import::ImportHandle;
use crate::memory;
use crate::texture::{Backing, SurfaceImage, Texture, TextureDescriptor};
use ash::vk;
use std::ffi::c_void;
use std::ptr::NonNull;

const HANDLE: vk::ExternalMemoryHandleTypeFlags =
    vk::ExternalMemoryHandleTypeFlags::ANDROID_HARDWARE_BUFFER_ANDROID;

impl Device {
    /// `newTextureWithDescriptor:iosurface:plane:` for a consumer-provided Android hardware
    /// buffer: one concrete-format, single-plane 2D image, one level, layer and sample, with
    /// no pixel copy. `index` is as for [`Device::new_texture`]; `None` makes storage for views.
    ///
    /// The image is optimal and has the descriptor's usage, checked by its concrete format's
    /// queries and the exact external-image query. The Android external-format feature mask
    /// does not describe this concrete image. Its memory is a dedicated native import, sized
    /// and typed by `vkGetAndroidHardwareBufferPropertiesANDROID`; image memory requirements
    /// are not queried before binding an Android hardware-buffer image.
    ///
    /// Every submission using the image acquires it from the foreign queue family before its
    /// work and releases it afterward, in the general layout, counted in
    /// [`Metrics::android_buffer_submissions`](crate::Metrics::android_buffer_submissions).
    /// The import itself makes no submission. Vulkan retains the native buffer on allocation
    /// and releases it when the image's memory is freed, after its last use retires.
    ///
    /// Err: [`Limit::NoImport`] where the native extension, foreign ownership, matching concrete
    /// format or import query is unavailable; what the descriptor or texture index refuses;
    /// [`Limit::MemoryAllocations`], [`Error::Vulkan`] or [`Error::Quiesced`]. External-format
    /// images without an equivalent concrete format are not supported by this call.
    ///
    /// # Safety
    ///
    /// `buffer` is a valid native AHardwareBuffer for this Vulkan implementation, live for this
    /// call. Its dimensions, layer count, mip count, concrete format and usage match the
    /// descriptor and the queried image parameters. The consumer completes external access
    /// before committing work that uses the texture, and waits for that work's completion
    /// before external access resumes. External contents are in the general layout. Import a
    /// payload once and share its texture or views; independent imports of the same memory do
    /// not share the runtime's hazard identity.
    pub unsafe fn import_android_hardware_buffer(
        &self,
        buffer: NonNull<c_void>,
        descriptor: &TextureDescriptor,
        index: Option<u32>,
    ) -> Result<Texture, Error> {
        let core = self.core();
        if core.closed() {
            return Err(Error::Quiesced);
        }
        let handle = ImportHandle::AndroidHardwareBuffer;
        let unavailable = || Error::Limit(Limit::NoImport { handle });
        let Some(android) = core.imports.android_buffer.as_ref() else {
            return Err(unavailable());
        };
        if !core.exports.foreign {
            return Err(unavailable());
        }
        let plan = self.plane_plan(descriptor)?;
        let mut format = vk::AndroidHardwareBufferFormatPropertiesANDROID::default();
        let mut properties =
            vk::AndroidHardwareBufferPropertiesANDROID::default().push_next(&mut format);
        // SAFETY: the caller provides a native buffer valid for this implementation.
        match unsafe {
            android.get_android_hardware_buffer_properties(buffer.as_ptr().cast(), &mut properties)
        } {
            Ok(()) => {}
            Err(vk::Result::ERROR_FORMAT_NOT_SUPPORTED) => return Err(unavailable()),
            Err(error) => {
                return Err(Error::vulkan("vkGetAndroidHardwareBufferPropertiesANDROID")(error))
            }
        }
        let (bytes, bits) = (properties.allocation_size, properties.memory_type_bits);
        if bytes == 0 || bits == 0 || format.format != plan.format {
            return Err(unavailable());
        }
        let format = format.format;
        let device = &core.device;
        let instance = core.instance.vk();
        // A Metal texture permits its implicit sRGB sibling even without
        // PIXEL_FORMAT_VIEW. The plan includes every view the image can expose.
        let list = plan.view_formats.clone();
        let flags = match list.is_empty() {
            true => vk::ImageCreateFlags::empty(),
            // Views take the subset of usage their own format supports. EXTENDED_USAGE
            // makes the image query match that contract, including integer/packed views.
            false => vk::ImageCreateFlags::MUTABLE_FORMAT | vk::ImageCreateFlags::EXTENDED_USAGE,
        };
        let mut external_query =
            vk::PhysicalDeviceExternalImageFormatInfo::default().handle_type(HANDLE);
        let mut listed_query = vk::ImageFormatListCreateInfo::default().view_formats(&list);
        let mut query = vk::PhysicalDeviceImageFormatInfo2::default()
            .format(format)
            .ty(vk::ImageType::TYPE_2D)
            .tiling(vk::ImageTiling::OPTIMAL)
            .usage(plan.usage)
            .flags(flags);
        if !list.is_empty() {
            query = query.push_next(&mut listed_query);
        }
        // Keep the external-memory contract at the head of the chain; the view
        // list qualifies that resource. The owned native repro exercises this order.
        query = query.push_next(&mut external_query);
        let mut external_answer = vk::ExternalImageFormatProperties::default();
        let mut answer = vk::ImageFormatProperties2::default().push_next(&mut external_answer);
        // SAFETY: the physical device belongs to the instance; the native extension is enabled.
        match unsafe {
            instance.get_physical_device_image_format_properties2(
                core.physical,
                &query,
                &mut answer,
            )
        } {
            Ok(()) => {}
            Err(vk::Result::ERROR_FORMAT_NOT_SUPPORTED) => return Err(unavailable()),
            Err(error) => {
                return Err(Error::vulkan("vkGetPhysicalDeviceImageFormatProperties2")(
                    error,
                ))
            }
        }
        let limits = answer.image_format_properties;
        if descriptor.width > limits.max_extent.width
            || descriptor.height > limits.max_extent.height
            || !external_answer
                .external_memory_properties
                .external_memory_features
                .contains(vk::ExternalMemoryFeatureFlags::IMPORTABLE)
        {
            return Err(unavailable());
        }
        let mut external = vk::ExternalMemoryImageCreateInfo::default().handle_types(HANDLE);
        let mut listed = vk::ImageFormatListCreateInfo::default().view_formats(&list);
        let mut create = vk::ImageCreateInfo::default()
            .flags(flags)
            .image_type(vk::ImageType::TYPE_2D)
            .format(format)
            .extent(vk::Extent3D {
                width: descriptor.width,
                height: descriptor.height,
                depth: 1,
            })
            .mip_levels(1)
            .array_layers(1)
            .samples(vk::SampleCountFlags::TYPE_1)
            .tiling(vk::ImageTiling::OPTIMAL)
            .usage(plan.usage)
            .sharing_mode(vk::SharingMode::EXCLUSIVE)
            .initial_layout(vk::ImageLayout::UNDEFINED);
        if !list.is_empty() {
            create = create.push_next(&mut listed);
        }
        create = create.push_next(&mut external);
        // SAFETY: the exact creation parameters passed the native import query.
        let image = unsafe { device.create_image(&create, None) }
            .map_err(Error::vulkan("vkCreateImage"))?;
        let destroy = || {
            // SAFETY: no submitted command uses this image.
            unsafe { device.destroy_image(image, None) };
        };
        let local = bits & core.device_local;
        let memory_type = if local == 0 { bits } else { local }.trailing_zeros();
        let mut import =
            vk::ImportAndroidHardwareBufferInfoANDROID::default().buffer(buffer.as_ptr().cast());
        let mut dedicated = vk::MemoryDedicatedAllocateInfo::default().image(image);
        let allocate = vk::MemoryAllocateInfo::default()
            .allocation_size(bytes)
            .memory_type_index(memory_type)
            .push_next(&mut import)
            .push_next(&mut dedicated);
        // SAFETY: the native properties supply the allocation size and type; the buffer is live.
        let memory = match unsafe {
            memory::allocate(
                device,
                &core.counters,
                core.max_allocations,
                &allocate,
                None,
            )
        } {
            Ok(memory) => memory,
            Err(error) => {
                destroy();
                return Err(error);
            }
        };
        core.counters.surface_imported(bytes);
        // SAFETY: this is the image's dedicated import, with its native allocation parameters.
        if let Err(error) = unsafe { device.bind_image_memory(image, memory, 0) } {
            destroy();
            // SAFETY: the image is destroyed and nothing else uses this allocation.
            unsafe { device.free_memory(memory, None) };
            core.counters.fall(Gauge::Blocks);
            core.counters.surface_import_freed(bytes);
            return Err(Error::vulkan("vkBindImageMemory")(error));
        }
        let made = SurfaceImage {
            image,
            backing: Backing::Import(memory, bytes),
            bytes,
            usage: plan.usage,
            format,
            view_formats: list,
            block: None,
            external_family: Some(vk::QUEUE_FAMILY_FOREIGN_EXT),
            linear_attachment: false,
        };
        self.surface_texture(descriptor, index, made, HeapId::unit(core))
    }
}
