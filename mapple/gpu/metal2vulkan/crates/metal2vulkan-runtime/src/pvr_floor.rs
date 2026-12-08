//! mapple: a lower floor for Vulkan 1.1 drivers that carry the 1.2/1.3 features as extensions, such as
//! Imagination's PowerVR B-Series driver (DDK 1.15, `apiVersion` 1.1.170) on the MediaTek MT6855.
//!
//! It is chosen at run time with `METAL2VULKAN_FLOOR=vk11`. Without that, the floor is upstream's, unchanged.
//!
//! On such a device, [`query_promoted`] reads each feature structure of the extensions the device lists. The
//! Vulkan 1.1 core structures and the 1.2/1.3 promoted extensions are folded into the
//! `VkPhysicalDeviceVulkan11/12/13Features` and `VkPhysicalDeviceVulkan12Properties` that [`super::floor::decide`]
//! reads, so the rest of the floor works unchanged.
//!
//! [`fallback_for`] then names the items of the floor this lower floor accepts as missing, and the
//! [`Fallbacks`] the runtime takes for each one:
//! - render passes for dynamic rendering;
//! - pipeline variants for the extended dynamic state;
//! - substituted resources for null descriptors;
//! - host-clock timestamps for calibrated time;
//! - SPIR-V 1.4 for 1.5.
//!
//! Each fallback is a patch of its own (see `MAPPLE.md` at the root of this fork). The ones not yet written
//! show up as `todo` in [`Fallbacks::pending`].

use ash::vk;
use std::ffi::{CStr, CString};

use crate::floor::{Features, Missing};

/// The environment variable that chooses the lower floor, and its value.
pub const FLOOR_ENV: &str = "METAL2VULKAN_FLOOR";
/// `METAL2VULKAN_FLOOR=vk11`.
pub const FLOOR_VK11: &str = "vk11";

/// The lowest `apiVersion` the lower floor accepts.
pub const MIN_VERSION: u32 = vk::API_VERSION_1_1;

/// `METAL2VULKAN_FLOOR=vk11-force`: host testing. Any device (MoltenVK, lavapipe) is read as the PowerVR driver:
/// `apiVersion` 1.1.170 and only the device extensions in [`PVR_DEVICE_EXTENSIONS`], so every fallback path runs on
/// the host.
pub const FLOOR_VK11_FORCE: &str = "vk11-force";
/// `METAL2VULKAN_FLOOR_ALLOW_PENDING=1`: accept a lower-floor device even with fallbacks not implemented yet
/// (host tests of the paths that do not need them, e.g. compute).
pub const ALLOW_PENDING_ENV: &str = "METAL2VULKAN_FLOOR_ALLOW_PENDING";

/// Whether the lower floor is chosen.
pub fn chosen() -> bool {
    std::env::var(FLOOR_ENV).map(|v| v == FLOOR_VK11 || v == FLOOR_VK11_FORCE).unwrap_or(false)
}
/// Whether a dma-buf's memory takes a linear image as the plain `LINEAR` image query answers it, where the device's
/// external image query (`VkPhysicalDeviceExternalImageFormatInfo` with `DMA_BUF_BIT_EXT`) answers
/// `VK_ERROR_FORMAT_NOT_SUPPORTED`. The PowerVR driver (DDK 1.15, devonn) implements that query for Android hardware
/// buffers alone, yet makes linear images for dma-buf memory (`VkExternalMemoryImageCreateInfo`), binds them at
/// offset 0 of an imported IOSurface dma-buf without a dedicated allocation, and renders and clears them in place:
/// `mapple/gpu/powervr/metal/linear-bind-probe.c`, 64x32 and 1088x2400 B8G8R8A8, every pixel and padding byte right.
/// The image's pitch, offset, size, memory type and alignment are still checked as for any in-place image.
/// On the lower floor only, never on a host run (`vk11-force`), whose device answers its own query.
pub fn dma_buf_linear_images() -> bool {
    chosen() && !forced()
}
/// Whether any device is to be read as the PowerVR driver.
pub fn forced() -> bool {
    std::env::var(FLOOR_ENV).map(|v| v == FLOOR_VK11_FORCE).unwrap_or(false)
}
/// Whether pending fallbacks are accepted.
pub fn allow_pending() -> bool {
    std::env::var(ALLOW_PENDING_ENV).map(|v| v == "1").unwrap_or(false)
}

/// The device extensions of the stock PowerVR driver (`vulkan.mtk.so`, DDK 1.15@6133110, devonn), from its
/// strings (android-compat INVENTORY.md §5), plus the swapchain the platform layer provides.
pub const PVR_DEVICE_EXTENSIONS: &[&str] = &[
    "VK_KHR_swapchain", "VK_EXT_4444_formats", "VK_EXT_blend_operation_advanced", "VK_EXT_buffer_device_address",
    "VK_EXT_conditional_rendering", "VK_EXT_custom_border_color", "VK_EXT_debug_marker",
    "VK_EXT_descriptor_indexing", "VK_EXT_device_memory_report", "VK_EXT_external_memory_dma_buf",
    "VK_EXT_host_query_reset", "VK_EXT_image_robustness", "VK_EXT_index_type_uint8", "VK_EXT_line_rasterization",
    "VK_EXT_pipeline_creation_cache_control", "VK_EXT_provoking_vertex", "VK_EXT_queue_family_foreign",
    "VK_EXT_scalar_block_layout", "VK_EXT_separate_stencil_usage", "VK_EXT_shader_subgroup_vote",
    "VK_EXT_texel_buffer_alignment", "VK_EXT_vertex_attribute_divisor", "VK_KHR_16bit_storage",
    "VK_KHR_8bit_storage", "VK_KHR_bind_memory2", "VK_KHR_buffer_device_address", "VK_KHR_copy_commands2",
    "VK_KHR_create_renderpass2", "VK_KHR_dedicated_allocation", "VK_KHR_depth_stencil_resolve",
    "VK_KHR_descriptor_update_template", "VK_KHR_device_group", "VK_KHR_draw_indirect_count",
    "VK_KHR_driver_properties", "VK_KHR_external_fence", "VK_KHR_external_fence_fd", "VK_KHR_external_memory",
    "VK_KHR_external_memory_fd", "VK_KHR_external_semaphore", "VK_KHR_external_semaphore_fd",
    "VK_KHR_get_memory_requirements2", "VK_KHR_image_format_list", "VK_KHR_imageless_framebuffer",
    "VK_KHR_maintenance1", "VK_KHR_maintenance2", "VK_KHR_maintenance3", "VK_KHR_multiview",
    "VK_KHR_push_descriptor", "VK_KHR_relaxed_block_layout", "VK_KHR_sampler_mirror_clamp_to_edge",
    "VK_KHR_sampler_ycbcr_conversion", "VK_KHR_separate_depth_stencil_layouts", "VK_KHR_shader_clock",
    "VK_KHR_shader_draw_parameters", "VK_KHR_shader_float_controls", "VK_KHR_shader_float16_int8",
    "VK_KHR_shader_non_semantic_info", "VK_KHR_shader_subgroup_extended_types", "VK_KHR_spirv_1_4",
    "VK_KHR_storage_buffer_storage_class", "VK_KHR_synchronization2", "VK_KHR_timeline_semaphore",
    "VK_KHR_uniform_buffer_standard_layout", "VK_KHR_variable_pointers", "VK_KHR_vulkan_memory_model",
    // a host device under vk11-force must keep the portability subset Vulkan requires enabled
    "VK_KHR_portability_subset",
];

/// Under [`forced`], the version and extensions a host device is read with.
pub(crate) fn mask_as_pvr(version: &mut u32, extensions: &mut Vec<CString>) {
    *version = vk::make_api_version(0, 1, 1, 170);
    extensions.retain(|e| PVR_DEVICE_EXTENSIONS.iter().any(|p| p.as_bytes() == e.as_bytes()));
}

/// What the runtime does instead of an item of the upstream floor the device lacks. All false on a
/// device at the upstream floor.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Fallbacks {
    /// The device is below Vulkan 1.3. Core 1.3 commands are reached through their KHR/EXT names
    /// (`vkCmdPipelineBarrier2KHR`, `vkQueueSubmit2KHR`, ...), which the floor requires listed.
    pub promoted_commands: bool,
    /// No `dynamicRendering`: each render encoder begins a `VkRenderPass` with an imageless
    /// `VkFramebuffer`, both cached by attachment formats, load and store actions. Pipelines are created
    /// against a render pass compatible with their formats.
    pub render_passes: bool,
    /// No extended dynamic state (`VK_EXT_extended_dynamic_state{,2}` / 1.3 core): the state a render
    /// encoder sets is baked into pipeline variants, chosen at draw time and cached per pipeline.
    pub pipeline_variants: bool,
    /// No `nullDescriptor`: an unbound slot is written with a substitute resource of its type (a 1-texel
    /// image of each view type, a 16-byte buffer, a texel buffer) that reads zero.
    pub null_descriptors: bool,
    /// No `robustImageAccess2`: out-of-range image reads are as robust as `robustImageAccess`
    /// (`VK_EXT_image_robustness`) makes them.
    pub image_robustness1: bool,
    /// No `VK_EXT_calibrated_timestamps`: GPU times are placed on the host clock by pairing a timestamp
    /// query with the host time at submission.
    pub host_timestamps: bool,
    /// The selected queue cannot provide reliable GPU timestamps. Work completes through
    /// its submission semaphores; command-buffer GPU start and end times stay unavailable.
    pub untimed_queue: bool,
    /// No `maintenance4`.
    pub no_maintenance4: bool,
    /// No `subgroupSizeControl` / `computeFullSubgroups`: compute pipelines take the device's subgroup
    /// size, and the translator plans for partial subgroups.
    pub fixed_subgroup_size: bool,
    /// No `shaderDemoteToHelperInvocation`: `discard_fragment` lowers to `OpKill` (the translator's profile
    /// flag `demote_to_helper` = false).
    pub kill_for_demote: bool,
    /// No `shaderTerminateInvocation`: the translator's `terminate_invocation` = false.
    pub no_terminate_invocation: bool,
    /// No `shaderZeroInitializeWorkgroupMemory`: threadgroup memory is zeroed by stores at the start of the
    /// kernel.
    pub zero_workgroup_by_stores: bool,
    /// The device takes SPIR-V 1.4 at most (`VK_KHR_spirv_1_4`), not 1.5.
    pub spirv_1_4: bool,
    /// No `shaderOutputLayer` / `shaderOutputViewportIndex` (no `VK_EXT_shader_viewport_index_layer` on PowerVR): a
    /// vertex function writing `[[render_target_array_index]]` or `[[viewport_array_index]]` is refused by the
    /// translator, whose profile has the features off; everything else runs.
    pub no_output_layer: bool,
    // ---- from the PowerVR's own capability dump (pvr-device-caps.txt, 30 Nov) ----
    /// No `VK_KHR_swapchain` (Android's loader provides WSI; ours is the IOSurface path, M4-WSI-PLUGIN.md): the
    /// runtime presents through IOSurface-backed textures, and a `CAMetalLayer` swapchain path is refused (P8).
    pub no_swapchain: bool,
    /// No `samplerAnisotropy`: anisotropic sampling is the translator's own (its profile has the feature off, and
    /// it filters in the shader as for a constexpr sampler).
    pub shader_anisotropy: bool,
    /// No `shaderImageGatherExtended`: a gather with a non-constant offset is refused per shader by the translator.
    pub no_gather_extended: bool,
    /// No `bresenhamLines`: lines are drawn by the device's default rule (rectangular), as upstream does under alpha
    /// to coverage.
    pub device_lines: bool,
    /// No `multiViewport` (`maxViewports` 1): a draw with more than one viewport is refused.
    pub single_viewport: bool,
    /// No `dualSrcBlend`: a fragment function with an `index(1)` output is refused per shader by the translator.
    pub no_dual_source_blend: bool,
    /// `maxComputeWorkGroupInvocations` below Metal's 1 024 (PowerVR: 512): a threadgroup larger than the device's is
    /// refused, and `maxTotalThreadsPerThreadgroup` reports the device's.
    pub small_threadgroups: bool,
}

impl Fallbacks {
    /// The fallbacks this fork does not implement yet. A device that needs one of them is refused, with
    /// the reason, instead of failing later.
    pub fn pending(&self) -> Vec<&'static str> {
        let mut out = Vec::new();
        let todo: [(bool, &'static str); 13] = [
            (self.render_passes, "render passes for dynamic rendering"),
            (self.pipeline_variants, "pipeline variants for the extended dynamic state"),
            (self.null_descriptors, "substitute resources for null descriptors"),
            (self.host_timestamps, "host-clock GPU timestamps"),
            (self.fixed_subgroup_size, "fixed subgroup size"),
            (self.kill_for_demote, "OpKill for demote"),
            (self.no_terminate_invocation, "no OpTerminateInvocation"),
            (self.zero_workgroup_by_stores, "zeroing threadgroup memory by stores"),
            (self.spirv_1_4, "SPIR-V 1.4 output"),
            (self.no_swapchain, "presentation without VK_KHR_swapchain"),
            (self.device_lines, "lines by the device's rule"),
            (self.single_viewport, "one viewport per draw"),
            (self.small_threadgroups, "threadgroups within the device's limit"),
        ];
        for (needed, name) in todo {
            if needed && !IMPLEMENTED.contains(&name) && !allow_pending() {
                out.push(name);
            }
        }
        out
    }
}

/// The fallbacks this fork implements. A fallback moves here with the patch that implements it.
pub const IMPLEMENTED: &[&str] = &["host-clock GPU timestamps", "substitute resources for null descriptors", "render passes for dynamic rendering", "pipeline variants for the extended dynamic state",
    // the translator's (P6): its profile switches, off where the device lacks the features
    "OpKill for demote", "no OpTerminateInvocation", "zeroing threadgroup memory by stores", "SPIR-V 1.4 output", "fixed subgroup size",
    "lines by the device's rule", "one viewport per draw",
    // P8: the surface instance extension is optional and no swapchain is enabled (instance.rs, floor.rs)
    "presentation without VK_KHR_swapchain",
    // the translator's description carries the device's maxComputeWorkGroupInvocations, which bounds its
    // maxTotalThreadsPerThreadgroup and its refusals (to verify on the phone: lavapipe reports 1 024)
    "threadgroups within the device's limit"];

/// The extensions the lower floor requires in place of Vulkan 1.2/1.3 core: each carries features the
/// upstream floor asks for (`REQUIRED` in `floor.rs`), or commands the runtime calls.
pub const REQUIRED_PROMOTED: &[&CStr] = &[
    ash::khr::synchronization2::NAME,
    ash::khr::timeline_semaphore::NAME,
    ash::khr::buffer_device_address::NAME,
    ash::ext::descriptor_indexing::NAME,
    ash::khr::vulkan_memory_model::NAME,
    ash::ext::scalar_block_layout::NAME,
    ash::ext::host_query_reset::NAME,
    ash::khr::spirv_1_4::NAME,
    ash::khr::shader_float_controls::NAME,
    ash::khr::create_renderpass2::NAME,
    ash::khr::imageless_framebuffer::NAME,
    ash::khr::depth_stencil_resolve::NAME,
    ash::khr::driver_properties::NAME,
];

/// Which [`Fallbacks`] member stands in for `item`, or `None` if the lower floor has none for it.
pub fn fallback_for(item: &Missing, fallbacks: &mut Fallbacks) -> bool {
    match item {
        Missing::Version(v) if *v >= MIN_VERSION => fallbacks.promoted_commands = true,
        Missing::Extension(name) if *name == ash::ext::robustness2::NAME => {
            fallbacks.null_descriptors = true;
            fallbacks.image_robustness1 = true;
        }
        Missing::Extension(name) if *name == ash::ext::calibrated_timestamps::NAME => {
            fallbacks.host_timestamps = true
        }
        Missing::TimeDomain(_) => fallbacks.host_timestamps = true,
        Missing::Limit { name: "timestampComputeAndGraphics" | "timestampValidBits", .. } => {
            fallbacks.untimed_queue = true
        }
        Missing::Extension(name) if *name == ash::khr::swapchain::NAME => fallbacks.no_swapchain = true,
        Missing::Limit { name: "maxComputeWorkGroupInvocations", device, .. } if *device >= 256 => {
            fallbacks.small_threadgroups = true
        }
        Missing::Feature { structure, member } => match (*structure, member.as_str()) {
            (_, "dynamicRendering") => fallbacks.render_passes = true,
            (_, "maintenance4") => fallbacks.no_maintenance4 = true,
            (_, "subgroupSizeControl") | (_, "computeFullSubgroups") => {
                fallbacks.fixed_subgroup_size = true
            }
            (_, "shaderDemoteToHelperInvocation") => fallbacks.kill_for_demote = true,
            (_, "shaderTerminateInvocation") => fallbacks.no_terminate_invocation = true,
            (_, "shaderZeroInitializeWorkgroupMemory") => fallbacks.zero_workgroup_by_stores = true,
            (_, "nullDescriptor") => fallbacks.null_descriptors = true,
            (_, "robustImageAccess2") => fallbacks.image_robustness1 = true,
            (_, "shaderOutputLayer") | (_, "shaderOutputViewportIndex") => fallbacks.no_output_layer = true,
            (_, "samplerAnisotropy") => fallbacks.shader_anisotropy = true,
            (_, "shaderImageGatherExtended") => fallbacks.no_gather_extended = true,
            (_, "bresenhamLines") => fallbacks.device_lines = true,
            (_, "multiViewport") => fallbacks.single_viewport = true,
            (_, "dualSrcBlend") => fallbacks.no_dual_source_blend = true,
            (_, "extendedDynamicState") | (_, "extendedDynamicState2") => {
                fallbacks.pipeline_variants = true
            }
            _ => return false,
        },
        _ => return false,
    }
    true
}

/// The device's extensions, listed.
fn listed(extensions: &[CString], name: &CStr) -> bool {
    extensions.iter().any(|e| e.as_c_str() == name)
}

/// Reads a Vulkan 1.1 device's features through its extensions' structures and folds them into the 1.1/1.2/1.3
/// structures of `features`. Properties of 1.2 that the floor's limits read go into `vulkan12`.
///
/// # Safety
///
/// `instance` and `physical` are valid; `extensions` is what the device lists.
pub(crate) unsafe fn query_promoted(
    instance: &ash::Instance,
    physical: vk::PhysicalDevice,
    extensions: &[CString],
    features: &mut Features,
    vulkan12_properties: &mut vk::PhysicalDeviceVulkan12Properties<'static>,
) {
    let has = |name: &CStr| listed(extensions, name);
    let mut storage16 = vk::PhysicalDevice16BitStorageFeatures::default();
    let mut multiview = vk::PhysicalDeviceMultiviewFeatures::default();
    let mut variable_pointers = vk::PhysicalDeviceVariablePointersFeatures::default();
    let mut ycbcr = vk::PhysicalDeviceSamplerYcbcrConversionFeatures::default();
    let mut draw_parameters = vk::PhysicalDeviceShaderDrawParametersFeatures::default();
    let mut storage8 = vk::PhysicalDevice8BitStorageFeatures::default();
    let mut atomic_int64 = vk::PhysicalDeviceShaderAtomicInt64Features::default();
    let mut float16_int8 = vk::PhysicalDeviceShaderFloat16Int8Features::default();
    let mut indexing = vk::PhysicalDeviceDescriptorIndexingFeatures::default();
    let mut scalar = vk::PhysicalDeviceScalarBlockLayoutFeatures::default();
    let mut imageless = vk::PhysicalDeviceImagelessFramebufferFeatures::default();
    let mut ubo_std = vk::PhysicalDeviceUniformBufferStandardLayoutFeatures::default();
    let mut subgroup_ext = vk::PhysicalDeviceShaderSubgroupExtendedTypesFeatures::default();
    let mut separate_ds = vk::PhysicalDeviceSeparateDepthStencilLayoutsFeatures::default();
    let mut query_reset = vk::PhysicalDeviceHostQueryResetFeatures::default();
    let mut timeline = vk::PhysicalDeviceTimelineSemaphoreFeatures::default();
    let mut bda = vk::PhysicalDeviceBufferDeviceAddressFeatures::default();
    let mut memory_model = vk::PhysicalDeviceVulkanMemoryModelFeatures::default();
    let mut sync2 = vk::PhysicalDeviceSynchronization2Features::default();
    let mut image_robustness = vk::PhysicalDeviceImageRobustnessFeatures::default();
    let mut cache_control = vk::PhysicalDevicePipelineCreationCacheControlFeatures::default();

    // SAFETY: each structure is chained only where its extension is listed (the 1.1 core ones always).
    unsafe {
        let mut chain = vk::PhysicalDeviceFeatures2::default()
            .push_next(&mut storage16)
            .push_next(&mut multiview)
            .push_next(&mut variable_pointers)
            .push_next(&mut ycbcr)
            .push_next(&mut draw_parameters);
        if has(ash::khr::_8bit_storage::NAME) {
            chain = chain.push_next(&mut storage8);
        }
        if has(ash::khr::shader_atomic_int64::NAME) {
            chain = chain.push_next(&mut atomic_int64);
        }
        if has(ash::khr::shader_float16_int8::NAME) {
            chain = chain.push_next(&mut float16_int8);
        }
        if has(ash::ext::descriptor_indexing::NAME) {
            chain = chain.push_next(&mut indexing);
        }
        if has(ash::ext::scalar_block_layout::NAME) {
            chain = chain.push_next(&mut scalar);
        }
        if has(ash::khr::imageless_framebuffer::NAME) {
            chain = chain.push_next(&mut imageless);
        }
        if has(ash::khr::uniform_buffer_standard_layout::NAME) {
            chain = chain.push_next(&mut ubo_std);
        }
        if has(ash::khr::shader_subgroup_extended_types::NAME) {
            chain = chain.push_next(&mut subgroup_ext);
        }
        if has(ash::khr::separate_depth_stencil_layouts::NAME) {
            chain = chain.push_next(&mut separate_ds);
        }
        if has(ash::ext::host_query_reset::NAME) {
            chain = chain.push_next(&mut query_reset);
        }
        if has(ash::khr::timeline_semaphore::NAME) {
            chain = chain.push_next(&mut timeline);
        }
        if has(ash::khr::buffer_device_address::NAME) {
            chain = chain.push_next(&mut bda);
        }
        if has(ash::khr::vulkan_memory_model::NAME) {
            chain = chain.push_next(&mut memory_model);
        }
        if has(ash::khr::synchronization2::NAME) {
            chain = chain.push_next(&mut sync2);
        }
        if has(ash::ext::image_robustness::NAME) {
            chain = chain.push_next(&mut image_robustness);
        }
        if has(ash::ext::pipeline_creation_cache_control::NAME) {
            chain = chain.push_next(&mut cache_control);
        }
        instance.get_physical_device_features2(physical, &mut chain);
        features.core = chain.features;
    }

    let v11 = &mut features.vulkan11;
    v11.storage_buffer16_bit_access = storage16.storage_buffer16_bit_access;
    v11.uniform_and_storage_buffer16_bit_access = storage16.uniform_and_storage_buffer16_bit_access;
    v11.storage_push_constant16 = storage16.storage_push_constant16;
    v11.storage_input_output16 = storage16.storage_input_output16;
    v11.multiview = multiview.multiview;
    v11.multiview_geometry_shader = multiview.multiview_geometry_shader;
    v11.multiview_tessellation_shader = multiview.multiview_tessellation_shader;
    v11.variable_pointers_storage_buffer = variable_pointers.variable_pointers_storage_buffer;
    v11.variable_pointers = variable_pointers.variable_pointers;
    v11.sampler_ycbcr_conversion = ycbcr.sampler_ycbcr_conversion;
    v11.shader_draw_parameters = draw_parameters.shader_draw_parameters;

    let v12 = &mut features.vulkan12;
    let ext = |name: &CStr| if has(name) { vk::TRUE } else { vk::FALSE };
    v12.sampler_mirror_clamp_to_edge = ext(ash::khr::sampler_mirror_clamp_to_edge::NAME);
    v12.draw_indirect_count = ext(ash::khr::draw_indirect_count::NAME);
    v12.storage_buffer8_bit_access = storage8.storage_buffer8_bit_access;
    v12.uniform_and_storage_buffer8_bit_access = storage8.uniform_and_storage_buffer8_bit_access;
    v12.storage_push_constant8 = storage8.storage_push_constant8;
    v12.shader_buffer_int64_atomics = atomic_int64.shader_buffer_int64_atomics;
    v12.shader_shared_int64_atomics = atomic_int64.shader_shared_int64_atomics;
    v12.shader_float16 = float16_int8.shader_float16;
    v12.shader_int8 = float16_int8.shader_int8;
    v12.descriptor_indexing = ext(ash::ext::descriptor_indexing::NAME);
    v12.shader_input_attachment_array_dynamic_indexing = indexing.shader_input_attachment_array_dynamic_indexing;
    v12.shader_uniform_texel_buffer_array_dynamic_indexing =
        indexing.shader_uniform_texel_buffer_array_dynamic_indexing;
    v12.shader_storage_texel_buffer_array_dynamic_indexing =
        indexing.shader_storage_texel_buffer_array_dynamic_indexing;
    v12.shader_uniform_buffer_array_non_uniform_indexing = indexing.shader_uniform_buffer_array_non_uniform_indexing;
    v12.shader_sampled_image_array_non_uniform_indexing = indexing.shader_sampled_image_array_non_uniform_indexing;
    v12.shader_storage_buffer_array_non_uniform_indexing = indexing.shader_storage_buffer_array_non_uniform_indexing;
    v12.shader_storage_image_array_non_uniform_indexing = indexing.shader_storage_image_array_non_uniform_indexing;
    v12.shader_input_attachment_array_non_uniform_indexing =
        indexing.shader_input_attachment_array_non_uniform_indexing;
    v12.shader_uniform_texel_buffer_array_non_uniform_indexing =
        indexing.shader_uniform_texel_buffer_array_non_uniform_indexing;
    v12.shader_storage_texel_buffer_array_non_uniform_indexing =
        indexing.shader_storage_texel_buffer_array_non_uniform_indexing;
    v12.descriptor_binding_uniform_buffer_update_after_bind =
        indexing.descriptor_binding_uniform_buffer_update_after_bind;
    v12.descriptor_binding_sampled_image_update_after_bind = indexing.descriptor_binding_sampled_image_update_after_bind;
    v12.descriptor_binding_storage_image_update_after_bind = indexing.descriptor_binding_storage_image_update_after_bind;
    v12.descriptor_binding_storage_buffer_update_after_bind =
        indexing.descriptor_binding_storage_buffer_update_after_bind;
    v12.descriptor_binding_uniform_texel_buffer_update_after_bind =
        indexing.descriptor_binding_uniform_texel_buffer_update_after_bind;
    v12.descriptor_binding_storage_texel_buffer_update_after_bind =
        indexing.descriptor_binding_storage_texel_buffer_update_after_bind;
    v12.descriptor_binding_update_unused_while_pending = indexing.descriptor_binding_update_unused_while_pending;
    v12.descriptor_binding_partially_bound = indexing.descriptor_binding_partially_bound;
    v12.descriptor_binding_variable_descriptor_count = indexing.descriptor_binding_variable_descriptor_count;
    v12.runtime_descriptor_array = indexing.runtime_descriptor_array;
    v12.sampler_filter_minmax = ext(ash::ext::sampler_filter_minmax::NAME);
    v12.scalar_block_layout = scalar.scalar_block_layout;
    v12.imageless_framebuffer = imageless.imageless_framebuffer;
    v12.uniform_buffer_standard_layout = ubo_std.uniform_buffer_standard_layout;
    v12.shader_subgroup_extended_types = subgroup_ext.shader_subgroup_extended_types;
    v12.separate_depth_stencil_layouts = separate_ds.separate_depth_stencil_layouts;
    v12.host_query_reset = query_reset.host_query_reset;
    v12.timeline_semaphore = timeline.timeline_semaphore;
    v12.buffer_device_address = bda.buffer_device_address;
    v12.buffer_device_address_capture_replay = bda.buffer_device_address_capture_replay;
    v12.buffer_device_address_multi_device = bda.buffer_device_address_multi_device;
    v12.vulkan_memory_model = memory_model.vulkan_memory_model;
    v12.vulkan_memory_model_device_scope = memory_model.vulkan_memory_model_device_scope;
    v12.vulkan_memory_model_availability_visibility_chains =
        memory_model.vulkan_memory_model_availability_visibility_chains;
    v12.shader_output_viewport_index = ext(ash::ext::shader_viewport_index_layer::NAME);
    v12.shader_output_layer = ext(ash::ext::shader_viewport_index_layer::NAME);
    v12.subgroup_broadcast_dynamic_id = vk::FALSE;

    let v13 = &mut features.vulkan13;
    v13.robust_image_access = image_robustness.robust_image_access;
    v13.pipeline_creation_cache_control = cache_control.pipeline_creation_cache_control;
    v13.synchronization2 = sync2.synchronization2;
    // dynamicRendering, maintenance4, subgroupSizeControl, computeFullSubgroups, demote, terminate and
    // zero-initialized workgroup memory stay false: their extensions are not on the PowerVR list; the floor
    // names them and fallback_for() takes them.

    // The 1.2 properties the floor's limits read, from VK_EXT_descriptor_indexing.
    let mut indexing_properties = vk::PhysicalDeviceDescriptorIndexingProperties::default();
    if has(ash::ext::descriptor_indexing::NAME) {
        // SAFETY: the extension is listed.
        unsafe {
            let mut properties = vk::PhysicalDeviceProperties2::default().push_next(&mut indexing_properties);
            instance.get_physical_device_properties2(physical, &mut properties);
        }
        let p = &indexing_properties;
        let v = vulkan12_properties;
        v.max_update_after_bind_descriptors_in_all_pools = p.max_update_after_bind_descriptors_in_all_pools;
        v.shader_sampled_image_array_non_uniform_indexing_native =
            p.shader_sampled_image_array_non_uniform_indexing_native;
        v.shader_storage_image_array_non_uniform_indexing_native =
            p.shader_storage_image_array_non_uniform_indexing_native;
        v.robust_buffer_access_update_after_bind = p.robust_buffer_access_update_after_bind;
        v.quad_divergent_implicit_lod = p.quad_divergent_implicit_lod;
        v.max_per_stage_descriptor_update_after_bind_samplers = p.max_per_stage_descriptor_update_after_bind_samplers;
        v.max_per_stage_descriptor_update_after_bind_uniform_buffers =
            p.max_per_stage_descriptor_update_after_bind_uniform_buffers;
        v.max_per_stage_descriptor_update_after_bind_storage_buffers =
            p.max_per_stage_descriptor_update_after_bind_storage_buffers;
        v.max_per_stage_descriptor_update_after_bind_sampled_images =
            p.max_per_stage_descriptor_update_after_bind_sampled_images;
        v.max_per_stage_descriptor_update_after_bind_storage_images =
            p.max_per_stage_descriptor_update_after_bind_storage_images;
        v.max_per_stage_update_after_bind_resources = p.max_per_stage_update_after_bind_resources;
        v.max_descriptor_set_update_after_bind_samplers = p.max_descriptor_set_update_after_bind_samplers;
        v.max_descriptor_set_update_after_bind_uniform_buffers =
            p.max_descriptor_set_update_after_bind_uniform_buffers;
        v.max_descriptor_set_update_after_bind_storage_buffers =
            p.max_descriptor_set_update_after_bind_storage_buffers;
        v.max_descriptor_set_update_after_bind_sampled_images = p.max_descriptor_set_update_after_bind_sampled_images;
        v.max_descriptor_set_update_after_bind_storage_images = p.max_descriptor_set_update_after_bind_storage_images;
        v.p_next = std::ptr::null_mut();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn pvr_missing_items_have_fallbacks() {
        let mut f = Fallbacks::default();
        assert!(fallback_for(&Missing::Version(vk::make_api_version(0, 1, 1, 170)), &mut f));
        assert!(!fallback_for(&Missing::Version(vk::make_api_version(0, 1, 0, 0)), &mut f));
        assert!(fallback_for(&Missing::Extension(ash::ext::robustness2::NAME), &mut f));
        assert!(fallback_for(
            &Missing::Feature { structure: "VkPhysicalDeviceVulkan13Features", member: "dynamicRendering".into() },
            &mut f
        ));
        assert!(!fallback_for(
            &Missing::Feature { structure: "VkPhysicalDeviceFeatures", member: "shaderInt64".into() },
            &mut f
        ));
        assert!(f.render_passes && f.null_descriptors && f.promoted_commands);
        assert!(!f.pending().contains(&"render passes for dynamic rendering"));
    }
}

// ------------------------------------------------------------------------------------------------
// P2: device creation and promoted commands on a Vulkan 1.1 device.

/// The extension feature structures a Vulkan 1.1 device takes at creation in place of
/// `VkPhysicalDeviceVulkan1{1,2,3}Features`: the inverse of [`query_promoted`]'s fold. Kept together so the
/// chain's links stay valid until `vkCreateDevice` returns.
#[derive(Default)]
pub(crate) struct PromotedEnables {
    storage16: vk::PhysicalDevice16BitStorageFeatures<'static>,
    multiview: vk::PhysicalDeviceMultiviewFeatures<'static>,
    variable_pointers: vk::PhysicalDeviceVariablePointersFeatures<'static>,
    ycbcr: vk::PhysicalDeviceSamplerYcbcrConversionFeatures<'static>,
    draw_parameters: vk::PhysicalDeviceShaderDrawParametersFeatures<'static>,
    storage8: vk::PhysicalDevice8BitStorageFeatures<'static>,
    atomic_int64: vk::PhysicalDeviceShaderAtomicInt64Features<'static>,
    float16_int8: vk::PhysicalDeviceShaderFloat16Int8Features<'static>,
    indexing: vk::PhysicalDeviceDescriptorIndexingFeatures<'static>,
    scalar: vk::PhysicalDeviceScalarBlockLayoutFeatures<'static>,
    imageless: vk::PhysicalDeviceImagelessFramebufferFeatures<'static>,
    ubo_std: vk::PhysicalDeviceUniformBufferStandardLayoutFeatures<'static>,
    subgroup_ext: vk::PhysicalDeviceShaderSubgroupExtendedTypesFeatures<'static>,
    separate_ds: vk::PhysicalDeviceSeparateDepthStencilLayoutsFeatures<'static>,
    query_reset: vk::PhysicalDeviceHostQueryResetFeatures<'static>,
    timeline: vk::PhysicalDeviceTimelineSemaphoreFeatures<'static>,
    bda: vk::PhysicalDeviceBufferDeviceAddressFeatures<'static>,
    memory_model: vk::PhysicalDeviceVulkanMemoryModelFeatures<'static>,
    sync2: vk::PhysicalDeviceSynchronization2Features<'static>,
    image_robustness: vk::PhysicalDeviceImageRobustnessFeatures<'static>,
    cache_control: vk::PhysicalDevicePipelineCreationCacheControlFeatures<'static>,
}

impl PromotedEnables {
    /// Fills the structures from the 1.1/1.2/1.3 enables the floor decided.
    pub(crate) fn from_features(f: &Features) -> PromotedEnables {
        let (v11, v12, v13) = (&f.vulkan11, &f.vulkan12, &f.vulkan13);
        let mut p = PromotedEnables::default();
        p.storage16.storage_buffer16_bit_access = v11.storage_buffer16_bit_access;
        p.storage16.uniform_and_storage_buffer16_bit_access = v11.uniform_and_storage_buffer16_bit_access;
        p.storage16.storage_push_constant16 = v11.storage_push_constant16;
        p.storage16.storage_input_output16 = v11.storage_input_output16;
        p.multiview.multiview = v11.multiview;
        p.variable_pointers.variable_pointers_storage_buffer = v11.variable_pointers_storage_buffer;
        p.variable_pointers.variable_pointers = v11.variable_pointers;
        p.ycbcr.sampler_ycbcr_conversion = v11.sampler_ycbcr_conversion;
        p.draw_parameters.shader_draw_parameters = v11.shader_draw_parameters;
        p.storage8.storage_buffer8_bit_access = v12.storage_buffer8_bit_access;
        p.storage8.uniform_and_storage_buffer8_bit_access = v12.uniform_and_storage_buffer8_bit_access;
        p.storage8.storage_push_constant8 = v12.storage_push_constant8;
        p.atomic_int64.shader_buffer_int64_atomics = v12.shader_buffer_int64_atomics;
        p.atomic_int64.shader_shared_int64_atomics = v12.shader_shared_int64_atomics;
        p.float16_int8.shader_float16 = v12.shader_float16;
        p.float16_int8.shader_int8 = v12.shader_int8;
        let i = &mut p.indexing;
        i.shader_sampled_image_array_non_uniform_indexing = v12.shader_sampled_image_array_non_uniform_indexing;
        i.shader_storage_image_array_non_uniform_indexing = v12.shader_storage_image_array_non_uniform_indexing;
        i.shader_uniform_texel_buffer_array_non_uniform_indexing =
            v12.shader_uniform_texel_buffer_array_non_uniform_indexing;
        i.shader_storage_texel_buffer_array_non_uniform_indexing =
            v12.shader_storage_texel_buffer_array_non_uniform_indexing;
        i.shader_storage_buffer_array_non_uniform_indexing = v12.shader_storage_buffer_array_non_uniform_indexing;
        i.shader_uniform_texel_buffer_array_dynamic_indexing = v12.shader_uniform_texel_buffer_array_dynamic_indexing;
        i.shader_storage_texel_buffer_array_dynamic_indexing = v12.shader_storage_texel_buffer_array_dynamic_indexing;
        i.descriptor_binding_sampled_image_update_after_bind = v12.descriptor_binding_sampled_image_update_after_bind;
        i.descriptor_binding_storage_image_update_after_bind = v12.descriptor_binding_storage_image_update_after_bind;
        i.descriptor_binding_uniform_texel_buffer_update_after_bind =
            v12.descriptor_binding_uniform_texel_buffer_update_after_bind;
        i.descriptor_binding_storage_texel_buffer_update_after_bind =
            v12.descriptor_binding_storage_texel_buffer_update_after_bind;
        i.descriptor_binding_storage_buffer_update_after_bind = v12.descriptor_binding_storage_buffer_update_after_bind;
        i.descriptor_binding_update_unused_while_pending = v12.descriptor_binding_update_unused_while_pending;
        i.descriptor_binding_partially_bound = v12.descriptor_binding_partially_bound;
        i.descriptor_binding_variable_descriptor_count = v12.descriptor_binding_variable_descriptor_count;
        i.runtime_descriptor_array = v12.runtime_descriptor_array;
        p.scalar.scalar_block_layout = v12.scalar_block_layout;
        p.imageless.imageless_framebuffer = v12.imageless_framebuffer;
        p.ubo_std.uniform_buffer_standard_layout = v12.uniform_buffer_standard_layout;
        p.subgroup_ext.shader_subgroup_extended_types = v12.shader_subgroup_extended_types;
        p.separate_ds.separate_depth_stencil_layouts = v12.separate_depth_stencil_layouts;
        p.query_reset.host_query_reset = v12.host_query_reset;
        p.timeline.timeline_semaphore = v12.timeline_semaphore;
        p.bda.buffer_device_address = v12.buffer_device_address;
        p.memory_model.vulkan_memory_model = v12.vulkan_memory_model;
        p.memory_model.vulkan_memory_model_device_scope = v12.vulkan_memory_model_device_scope;
        p.sync2.synchronization2 = v13.synchronization2;
        p.image_robustness.robust_image_access = v13.robust_image_access;
        p.cache_control.pipeline_creation_cache_control = v13.pipeline_creation_cache_control;
        p
    }

    /// Links the structures of the extensions in `enabled` (the 1.1 core ones always) in front of `next`, and
    /// returns the new head.
    ///
    /// # Safety
    ///
    /// `self` outlives every use of the returned chain, and is not moved meanwhile.
    pub(crate) unsafe fn chain(
        &mut self,
        enabled: &dyn Fn(&CStr) -> bool,
        next: *mut std::ffi::c_void,
    ) -> *mut std::ffi::c_void {
        macro_rules! link {
            ($head:ident, $field:expr) => {{
                $field.p_next = $head;
                $head = (&mut $field) as *mut _ as *mut std::ffi::c_void;
            }};
        }
        let mut head = next;
        link!(head, self.storage16);
        link!(head, self.multiview);
        link!(head, self.variable_pointers);
        link!(head, self.ycbcr);
        link!(head, self.draw_parameters);
        let pairs: [(&CStr, u8); 16] = [
            (ash::khr::_8bit_storage::NAME, 0),
            (ash::khr::shader_atomic_int64::NAME, 1),
            (ash::khr::shader_float16_int8::NAME, 2),
            (ash::ext::descriptor_indexing::NAME, 3),
            (ash::ext::scalar_block_layout::NAME, 4),
            (ash::khr::imageless_framebuffer::NAME, 5),
            (ash::khr::uniform_buffer_standard_layout::NAME, 6),
            (ash::khr::shader_subgroup_extended_types::NAME, 7),
            (ash::khr::separate_depth_stencil_layouts::NAME, 8),
            (ash::ext::host_query_reset::NAME, 9),
            (ash::khr::timeline_semaphore::NAME, 10),
            (ash::khr::buffer_device_address::NAME, 11),
            (ash::khr::vulkan_memory_model::NAME, 12),
            (ash::khr::synchronization2::NAME, 13),
            (ash::ext::image_robustness::NAME, 14),
            (ash::ext::pipeline_creation_cache_control::NAME, 15),
        ];
        for (name, which) in pairs {
            if !enabled(name) {
                continue;
            }
            match which {
                0 => link!(head, self.storage8),
                1 => link!(head, self.atomic_int64),
                2 => link!(head, self.float16_int8),
                3 => link!(head, self.indexing),
                4 => link!(head, self.scalar),
                5 => link!(head, self.imageless),
                6 => link!(head, self.ubo_std),
                7 => link!(head, self.subgroup_ext),
                8 => link!(head, self.separate_ds),
                9 => link!(head, self.query_reset),
                10 => link!(head, self.timeline),
                11 => link!(head, self.bda),
                12 => link!(head, self.memory_model),
                13 => link!(head, self.sync2),
                14 => link!(head, self.image_robustness),
                _ => link!(head, self.cache_control),
            }
        }
        head
    }
}

/// The optional extensions a lower-floor device enables where listed, beyond the required promoted ones:
/// the structures [`PromotedEnables::chain`] links for them carry features the floor reads as optional.
pub const OPTIONAL_PROMOTED: &[&CStr] = &[
    ash::khr::image_format_list::NAME,
    ash::khr::_8bit_storage::NAME,
    ash::khr::shader_atomic_int64::NAME,
    ash::khr::shader_float16_int8::NAME,
    ash::khr::uniform_buffer_standard_layout::NAME,
    ash::khr::shader_subgroup_extended_types::NAME,
    ash::khr::separate_depth_stencil_layouts::NAME,
    ash::ext::image_robustness::NAME,
    ash::ext::pipeline_creation_cache_control::NAME,
    ash::khr::sampler_mirror_clamp_to_edge::NAME,
    ash::khr::draw_indirect_count::NAME,
    ash::ext::texel_buffer_alignment::NAME,
    ash::ext::shader_viewport_index_layer::NAME,
];

/// The suffixes a promoted command was introduced under, tried in order when the core name does not resolve.
const PROMOTED_SUFFIXES: [&str; 2] = ["KHR", "EXT"];

/// Loads a device's commands, resolving each core 1.2/1.3 command the driver does not export under its core
/// name through the extension name it was promoted from (`vkCmdPipelineBarrier2` → `vkCmdPipelineBarrier2KHR`,
/// `vkQueueSubmit2KHR`, `vkResetQueryPoolEXT`, `vkGetBufferDeviceAddressKHR`, `vkWaitSemaphoresKHR`, ...).
/// Commands of features this floor takes as fallbacks (dynamic rendering, extended dynamic state) stay unresolved,
/// and the runtime does not call them on such a device.
///
/// # Safety
///
/// `device` was just created from `instance`.
pub(crate) unsafe fn load_device(instance: &ash::Instance, device: vk::Device) -> ash::Device {
    let gdpa = instance.fp_v1_0().get_device_proc_addr;
    // SAFETY: the caller's contract; names are NUL-terminated.
    unsafe {
        ash::Device::load_with(
            |name| {
                let f = gdpa(device, name.as_ptr());
                if let Some(f) = f {
                    return f as *const std::ffi::c_void;
                }
                for suffix in PROMOTED_SUFFIXES {
                    let mut alias = name.to_bytes().to_vec();
                    alias.extend_from_slice(suffix.as_bytes());
                    let alias = CString::new(alias).expect("command names have no NUL");
                    if let Some(f) = gdpa(device, alias.as_ptr()) {
                        return f as *const std::ffi::c_void;
                    }
                }
                std::ptr::null()
            },
            device,
        )
    }
}

/// The 1.1/1.2/1.3 properties the runtime reads after device creation, from a Vulkan 1.1 device's own
/// structures and its extensions': `maxMemoryAllocationSize` (maintenance3, core 1.1), the texel buffer
/// alignments (`VK_EXT_texel_buffer_alignment`), the resolve modes (`VK_KHR_depth_stencil_resolve`). Without
/// maintenance4, `maxBufferSize` is taken as `maxMemoryAllocationSize`.
///
/// # Safety
///
/// `instance` and `physical` are valid; `extensions` is what the device lists.
pub(crate) unsafe fn promoted_properties(
    instance: &ash::Instance,
    physical: vk::PhysicalDevice,
    extensions: &[&CStr],
    vulkan11: &mut vk::PhysicalDeviceVulkan11Properties<'static>,
    vulkan12: &mut vk::PhysicalDeviceVulkan12Properties<'static>,
    vulkan13: &mut vk::PhysicalDeviceVulkan13Properties<'static>,
) -> vk::PhysicalDeviceLimits {
    let has = |n: &CStr| extensions.contains(&n);
    let mut subgroup = vk::PhysicalDeviceSubgroupProperties::default();
    let mut maintenance3 = vk::PhysicalDeviceMaintenance3Properties::default();
    let mut texel = vk::PhysicalDeviceTexelBufferAlignmentProperties::default();
    let mut resolve = vk::PhysicalDeviceDepthStencilResolveProperties::default();
    // SAFETY: structures of 1.1 core and of listed extensions only.
    let limits = unsafe {
        let mut p = vk::PhysicalDeviceProperties2::default()
            .push_next(&mut subgroup)
            .push_next(&mut maintenance3);
        if has(ash::ext::texel_buffer_alignment::NAME) {
            p = p.push_next(&mut texel);
        }
        if has(ash::khr::depth_stencil_resolve::NAME) {
            p = p.push_next(&mut resolve);
        }
        instance.get_physical_device_properties2(physical, &mut p);
        p.properties.limits
    };
    vulkan11.subgroup_size = subgroup.subgroup_size;
    vulkan11.subgroup_supported_stages = subgroup.supported_stages;
    vulkan11.subgroup_supported_operations = subgroup.supported_operations;
    vulkan11.subgroup_quad_operations_in_all_stages = subgroup.quad_operations_in_all_stages;
    vulkan11.max_per_set_descriptors = maintenance3.max_per_set_descriptors;
    vulkan11.max_memory_allocation_size = maintenance3.max_memory_allocation_size;
    vulkan12.supported_depth_resolve_modes = resolve.supported_depth_resolve_modes;
    vulkan12.supported_stencil_resolve_modes = resolve.supported_stencil_resolve_modes;
    vulkan12.independent_resolve_none = resolve.independent_resolve_none;
    vulkan12.independent_resolve = resolve.independent_resolve;
    vulkan13.max_buffer_size = maintenance3.max_memory_allocation_size;
    if has(ash::ext::texel_buffer_alignment::NAME) {
        vulkan13.uniform_texel_buffer_offset_alignment_bytes = texel.uniform_texel_buffer_offset_alignment_bytes;
        vulkan13.uniform_texel_buffer_offset_single_texel_alignment =
            texel.uniform_texel_buffer_offset_single_texel_alignment;
        vulkan13.storage_texel_buffer_offset_alignment_bytes = texel.storage_texel_buffer_offset_alignment_bytes;
        vulkan13.storage_texel_buffer_offset_single_texel_alignment =
            texel.storage_texel_buffer_offset_single_texel_alignment;
    } else {
        let a = limits.min_texel_buffer_offset_alignment;
        vulkan13.uniform_texel_buffer_offset_alignment_bytes = a;
        vulkan13.storage_texel_buffer_offset_alignment_bytes = a;
    }
    vulkan13.min_subgroup_size = subgroup.subgroup_size;
    vulkan13.max_subgroup_size = subgroup.subgroup_size;
    limits
}

// ------------------------------------------------------------------------------------------------
// P5: null descriptors without `nullDescriptor`.

/// Set at device creation where the device has no `nullDescriptor` ([`Fallbacks::null_descriptors`]).
pub(crate) static NO_NULL_DESCRIPTORS: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);

/// `vkUpdateDescriptorSets` for the runtime's arrays, which write a null descriptor where a slot is vacated or
/// never filled. On a device without `nullDescriptor` the null elements are left out: every array binding is
/// `PARTIALLY_BOUND | UPDATE_AFTER_BIND | UPDATE_UNUSED_WHILE_PENDING`, so an element never written, or still
/// naming a destroyed object, is valid as long as no shader uses it dynamically. A Metal program that reads an
/// unbound slot reads undefined values instead of zeros. Writes are split into runs of non-null elements.
///
/// # Safety
///
/// As `vkUpdateDescriptorSets`.
pub(crate) unsafe fn update_descriptor_sets(device: &ash::Device, writes: &[vk::WriteDescriptorSet<'_>]) {
    if !NO_NULL_DESCRIPTORS.load(std::sync::atomic::Ordering::Relaxed) {
        // SAFETY: the caller's contract.
        unsafe { device.update_descriptor_sets(writes, &[]) };
        return;
    }
    let mut out: Vec<vk::WriteDescriptorSet<'_>> = Vec::with_capacity(writes.len());
    for w in writes {
        let n = w.descriptor_count as usize;
        // which elements are null, by descriptor type
        let is_null = |i: usize| -> bool {
            // SAFETY: the write's arrays hold `descriptor_count` elements of the type it names.
            unsafe {
                if !w.p_texel_buffer_view.is_null() {
                    *w.p_texel_buffer_view.add(i) == vk::BufferView::null()
                } else if !w.p_image_info.is_null() {
                    let info = &*w.p_image_info.add(i);
                    match w.descriptor_type {
                        vk::DescriptorType::SAMPLER => info.sampler == vk::Sampler::null(),
                        vk::DescriptorType::COMBINED_IMAGE_SAMPLER => {
                            info.image_view == vk::ImageView::null() || info.sampler == vk::Sampler::null()
                        }
                        _ => info.image_view == vk::ImageView::null(),
                    }
                } else if !w.p_buffer_info.is_null() {
                    (*w.p_buffer_info.add(i)).buffer == vk::Buffer::null()
                } else {
                    false
                }
            }
        };
        let mut i = 0;
        while i < n {
            while i < n && is_null(i) {
                i += 1;
            }
            let start = i;
            while i < n && !is_null(i) {
                i += 1;
            }
            if i > start {
                let mut part = *w;
                part.dst_array_element = w.dst_array_element + start as u32;
                part.descriptor_count = (i - start) as u32;
                // SAFETY: offsets inside the write's own arrays.
                unsafe {
                    if !w.p_texel_buffer_view.is_null() {
                        part.p_texel_buffer_view = w.p_texel_buffer_view.add(start);
                    }
                    if !w.p_image_info.is_null() {
                        part.p_image_info = w.p_image_info.add(start);
                    }
                    if !w.p_buffer_info.is_null() {
                        part.p_buffer_info = w.p_buffer_info.add(start);
                    }
                }
                out.push(part);
            }
        }
    }
    if !out.is_empty() {
        // SAFETY: the caller's contract; each part lies inside one of the caller's writes.
        unsafe { device.update_descriptor_sets(&out, &[]) };
    }
}

// ------------------------------------------------------------------------------------------------
// The PowerVR's real capabilities for host tests (`METAL2VULKAN_FLOOR_CAPS=<pvr-device-caps.txt>` with `vk11-force`).

/// The environment variable naming the capability dump (`mapple/gpu/android-compat/pvr-device-caps.txt`, made by
/// android-compat's `hwvk_probe_km` with `HWVK_CAPS=1`).
pub const CAPS_ENV: &str = "METAL2VULKAN_FLOOR_CAPS";

/// A capability dump: device extensions, and `Struct.member = value` for every feature and property the driver
/// reports. Values are kept by member name alone (`maxSamplerAllocationCount`), as the 1.1 driver reports the
/// 1.2/1.3 fields in per-extension structures whose names differ from the aggregate ones.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Caps {
    /// Device extension names reported by the Vulkan driver.
    pub extensions: Vec<String>,
    /// Feature and property values indexed by their Vulkan structure member names.
    pub values: std::collections::HashMap<String, u64>,
    /// Whether the member came from a features structure (`...Features...`).
    pub features: std::collections::HashSet<String>,
}

impl Caps {
    /// Parses a dump.
    pub fn parse(text: &str) -> Caps {
        let mut caps = Caps::default();
        for line in text.lines() {
            let line = line.trim();
            if let Some(rest) = line.strip_prefix("ext ") {
                if let Some(name) = rest.split_whitespace().next() {
                    caps.extensions.push(name.to_owned());
                }
                continue;
            }
            let Some((key, value)) = line.split_once(" = ") else { continue };
            let Some((structure, member)) = key.split_once('.') else { continue };
            // Vector properties are printed as "512 512 64"; scalar properties
            // have a decimal value followed by its parenthesized hex equivalent.
            let parts: Vec<_> = value.split_whitespace().collect();
            if parts.len() > 1 && parts.iter().all(|n| n.parse::<u64>().is_ok()) {
                for (index, n) in parts.iter().enumerate() {
                    if let Ok(n) = n.parse::<u64>() {
                        caps.values.insert(format!("{member}[{index}]"), n);
                    }
                }
            }
            let value = parts.first().copied().unwrap_or("");
            let Ok(v) = value.parse::<u64>() else { continue };
            // array members (`maxComputeWorkGroupSize[0]`) keep their index
            caps.values.insert(member.to_owned(), v);
            if structure.contains("Features") {
                caps.features.insert(member.to_owned());
            }
        }
        caps
    }

    /// The dump named by [`CAPS_ENV`], read once.
    pub fn from_env() -> Option<&'static Caps> {
        static CAPS: std::sync::OnceLock<Option<Caps>> = std::sync::OnceLock::new();
        CAPS.get_or_init(|| {
            let path = std::env::var(CAPS_ENV).ok()?;
            let text = std::fs::read_to_string(&path).ok()?;
            Some(Caps::parse(&text))
        })
        .as_ref()
    }

    /// A limit by its Vulkan member name.
    pub fn value(&self, member: &str) -> Option<u64> {
        self.values.get(member).copied()
    }
}

/// Under `vk11-force` with a dump: the host device's extensions become the dump's, and every feature the floor
/// knows is set to the dump's value (false where the dump does not report it).
pub(crate) fn mask_with_caps(caps: &Caps, extensions: &mut Vec<CString>, features: &mut Features) {
    extensions.retain(|e| {
        caps.extensions.iter().any(|c| c.as_bytes() == e.as_bytes())
            // the host device's portability subset stays enabled where it lists it (MoltenVK)
            || e.as_bytes() == b"VK_KHR_portability_subset"
    });
    use crate::floor::*;
    let tables: [&[crate::floor::Feature]; 14] = [
        REQUIRED, PORTABILITY, OPTIONAL, ATTACHMENT_READS, STEP_RATES, MIN_LOD_CLAMPS, FILL_MODES, ALPHA_TO_ONE,
        QUAD_CONTROL, PIXEL_INTERLOCK, BARYCENTRICS, BORDER_SWIZZLE, LINEAR_ATTACHMENTS, FAULT_REPORTS,
    ];
    for feature in tables.into_iter().flatten() {
        let name = vulkan_name(feature.member);
        // features a 1.1 device has through an extension's presence alone
        let by_extension = match name.as_str() {
            "samplerMirrorClampToEdge" => Some("VK_KHR_sampler_mirror_clamp_to_edge"),
            "drawIndirectCount" => Some("VK_KHR_draw_indirect_count"),
            "samplerFilterMinmax" => Some("VK_EXT_sampler_filter_minmax"),
            "descriptorIndexing" => Some("VK_EXT_descriptor_indexing"),
            "shaderOutputLayer" | "shaderOutputViewportIndex" => Some("VK_EXT_shader_viewport_index_layer"),
            _ => None,
        };
        let reported = match by_extension {
            Some(ext) => caps.extensions.iter().any(|e| e == ext),
            None => caps.features.contains(&name) && caps.value(&name).unwrap_or(0) != 0,
        };
        let field = (feature.field)(features);
        *field = if reported { *field } else { vk::FALSE };
    }
}

/// mapple: semaphore waits by polling on a lower-floor (Vulkan 1.1) device, set at device creation. Its
/// `VK_KHR_timeline_semaphore` is the driver's own: the PowerVR's `vkWaitSemaphoresKHR` spins on a CPU for as
/// long as it waits (devonn, 7 Dec 2026: 50 ms of CPU over 47 ms of waits; a fence wait used half), and the
/// completion thread waits there for every frame. [`wait_semaphores`] reads the counters and sleeps in between,
/// 20 us growing to 100 us, so a wait costs reads instead of a core. Off unless M2V_POLLED_WAITS is set: on devonn
/// the frames' commit-to-completion grew from ~17.5 to ~20.5 ms with it (completions seen late), so the spin stays.
pub(crate) static POLLED_SEMAPHORE_WAITS: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);

/// `vkWaitSemaphores`, by polling where [`POLLED_SEMAPHORE_WAITS`] is set (the same results: `TIMEOUT` at the
/// timeout, the counter read's error at a loss).
///
/// # Safety
///
/// As `vkWaitSemaphores`: the info's semaphores are timeline semaphores of `device`, live for the call.
pub(crate) unsafe fn wait_semaphores(
    device: &ash::Device,
    info: &vk::SemaphoreWaitInfo<'_>,
    timeout: u64,
) -> Result<(), vk::Result> {
    if !POLLED_SEMAPHORE_WAITS.load(std::sync::atomic::Ordering::Relaxed) {
        // SAFETY: the caller's contract.
        return unsafe { device.wait_semaphores(info, timeout) };
    }
    let n = info.semaphore_count as usize;
    let (semaphores, values) = if n == 0 {
        (&[][..], &[][..])
    } else {
        // SAFETY: the info's arrays hold semaphore_count entries (the caller's contract).
        unsafe {
            (
                std::slice::from_raw_parts(info.p_semaphores, n),
                std::slice::from_raw_parts(info.p_values, n),
            )
        }
    };
    let any = info.flags.contains(vk::SemaphoreWaitFlags::ANY);
    let start = std::time::Instant::now();
    let limit = std::time::Duration::from_nanos(timeout);
    let mut nap = std::time::Duration::from_micros(20);
    loop {
        let (mut all, mut one) = (true, false);
        for (&semaphore, &value) in semaphores.iter().zip(values) {
            // SAFETY: the caller's contract.
            let counter = unsafe { device.get_semaphore_counter_value(semaphore) }?;
            if counter >= value {
                one = true;
            } else {
                all = false;
            }
        }
        if (any && one) || (!any && all) {
            return Ok(());
        }
        let spent = start.elapsed();
        if spent >= limit {
            return Err(vk::Result::TIMEOUT);
        }
        std::thread::sleep(nap.min(limit - spent));
        nap = (nap * 2).min(std::time::Duration::from_micros(100));
    }
}
