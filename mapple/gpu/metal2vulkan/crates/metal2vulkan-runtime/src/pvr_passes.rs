//! mapple (P3): render passes in place of dynamic rendering, for a device without `dynamicRendering` under the lower
//! floor ([`crate::pvr_floor`], `Fallbacks::render_passes`).
//!
//! Each render encoder is one rendering, with attachments, load and store actions known at its start
//! ([`crate::pass::Pass`]). So [`begin`] makes the corresponding single-subpass `VkRenderPass`, through
//! `VK_KHR_create_renderpass2`, and a `VkFramebuffer` of the pass's views, and begins it. [`end`] ends it.
//!
//! Pipelines are created against [`compatible`], a render pass of the same attachment formats and samples. Load and
//! store actions and layouts do not enter render-pass compatibility, and neither do resolve attachments of a
//! single-subpass render pass (Vulkan spec, "Render Pass Compatibility").
//!
//! The subpass has a self-dependency over every graphics stage and memory access, by region, so the barriers the
//! encoder records inside a rendering (Metal's `memoryBarrier`) stay valid inside the render pass.
//!
//! Lifetime: render passes are cached for the device's life. Framebuffers are cached by their views, and the
//! reaper destroys a framebuffer just before it destroys any of its views (texture retirement).

use ash::vk;
use std::collections::HashMap;
use std::sync::Mutex;

use crate::device::Core;
use crate::pass::Pass;

#[derive(Clone, Copy, PartialEq, Eq, Hash)]
struct AttachmentKey {
    format: vk::Format,
    samples: vk::SampleCountFlags,
    load: vk::AttachmentLoadOp,
    store: vk::AttachmentStoreOp,
    stencil_load: vk::AttachmentLoadOp,
    stencil_store: vk::AttachmentStoreOp,
    layout: vk::ImageLayout,
}

#[derive(Clone, PartialEq, Eq, Hash)]
struct PassKey {
    colors: Vec<Option<AttachmentKey>>,
    depth_stencil: Option<AttachmentKey>,
    /// The resolve of each colour attachment, and of the depth/stencil one: format and layout.
    color_resolves: Vec<Option<(vk::Format, vk::ImageLayout)>>,
    ds_resolve: Option<(vk::Format, vk::ImageLayout, vk::ResolveModeFlags, vk::ResolveModeFlags)>,
}

#[derive(Clone, PartialEq, Eq, Hash)]
struct FramebufferKey {
    pass: vk::RenderPass,
    /// The views, in attachment order: a framebuffer goes with the first of its views the reaper destroys
    /// ([`PassCache::forget_view`]), so a later view of the same handle never meets it.
    views: Vec<vk::ImageView>,
    extent: [u32; 2],
    layers: u32,
}

/// The device's render passes and framebuffers for the fallback.
#[derive(Default)]
pub(crate) struct PassCache {
    passes: Mutex<HashMap<PassKey, vk::RenderPass>>,
    framebuffers: Mutex<HashMap<FramebufferKey, vk::Framebuffer>>,
}

impl PassCache {
    /// Destroys every framebuffer that names `view`, which the reaper is about to destroy: the texture retired,
    /// so no work in flight uses those framebuffers either.
    pub(crate) fn forget_view(&self, device: &ash::Device, view: vk::ImageView) {
        let mut fbs = self.framebuffers.lock().unwrap();
        if fbs.is_empty() {
            return;
        }
        fbs.retain(|key, fb| {
            if key.views.contains(&view) {
                // SAFETY: as above; the framebuffer is the device's.
                unsafe { device.destroy_framebuffer(*fb, None) };
                false
            } else {
                true
            }
        });
    }

    /// Destroys every render pass and framebuffer.
    ///
    /// # Safety
    ///
    /// No work in flight uses them; `device` made them.
    pub(crate) unsafe fn destroy(&self, device: &ash::Device) {
        for (_, fb) in self.framebuffers.lock().unwrap().drain() {
            // SAFETY: the caller's contract.
            unsafe { device.destroy_framebuffer(fb, None) };
        }
        for (_, rp) in self.passes.lock().unwrap().drain() {
            // SAFETY: as above.
            unsafe { device.destroy_render_pass(rp, None) };
        }
    }
}

fn is_depth_stencil(format: vk::Format) -> bool {
    matches!(
        format,
        vk::Format::D16_UNORM
            | vk::Format::X8_D24_UNORM_PACK32
            | vk::Format::D32_SFLOAT
            | vk::Format::S8_UINT
            | vk::Format::D16_UNORM_S8_UINT
            | vk::Format::D24_UNORM_S8_UINT
            | vk::Format::D32_SFLOAT_S8_UINT
    )
}

/// Makes (or finds) the render pass for `key`.
fn render_pass(core: &Core, key: &PassKey) -> Result<vk::RenderPass, vk::Result> {
    let mut passes = core.render_passes.passes.lock().unwrap();
    if let Some(&rp) = passes.get(key) {
        return Ok(rp);
    }
    let mut attachments: Vec<vk::AttachmentDescription2> = Vec::new();
    let mut color_refs: Vec<vk::AttachmentReference2> = Vec::new();
    let mut resolve_refs: Vec<vk::AttachmentReference2> = Vec::new();
    let unused = vk::AttachmentReference2::default().attachment(vk::ATTACHMENT_UNUSED);
    let describe = |a: &AttachmentKey| {
        vk::AttachmentDescription2::default()
            .format(a.format)
            .samples(a.samples)
            .load_op(a.load)
            .store_op(a.store)
            .stencil_load_op(a.stencil_load)
            .stencil_store_op(a.stencil_store)
            .initial_layout(a.layout)
            .final_layout(a.layout)
    };
    for (i, c) in key.colors.iter().enumerate() {
        match c {
            Some(a) => {
                color_refs.push(
                    vk::AttachmentReference2::default()
                        .attachment(attachments.len() as u32)
                        .layout(a.layout)
                        .aspect_mask(vk::ImageAspectFlags::COLOR),
                );
                attachments.push(describe(a));
            }
            None => color_refs.push(unused),
        }
        let _ = i;
    }
    let any_color_resolve = key.color_resolves.iter().any(Option::is_some);
    if any_color_resolve {
        for (i, r) in key.color_resolves.iter().enumerate() {
            match (r, key.colors.get(i).copied().flatten()) {
                (Some((format, layout)), Some(_)) => {
                    resolve_refs.push(
                        vk::AttachmentReference2::default()
                            .attachment(attachments.len() as u32)
                            .layout(*layout)
                            .aspect_mask(vk::ImageAspectFlags::COLOR),
                    );
                    attachments.push(
                        vk::AttachmentDescription2::default()
                            .format(*format)
                            .samples(vk::SampleCountFlags::TYPE_1)
                            .load_op(vk::AttachmentLoadOp::DONT_CARE)
                            .store_op(vk::AttachmentStoreOp::STORE)
                            .stencil_load_op(vk::AttachmentLoadOp::DONT_CARE)
                            .stencil_store_op(vk::AttachmentStoreOp::DONT_CARE)
                            .initial_layout(*layout)
                            .final_layout(*layout),
                    );
                }
                _ => resolve_refs.push(unused),
            }
        }
    }
    let ds_ref = key.depth_stencil.map(|a| {
        let r = vk::AttachmentReference2::default()
            .attachment(attachments.len() as u32)
            .layout(a.layout)
            .aspect_mask(vk::ImageAspectFlags::DEPTH | vk::ImageAspectFlags::STENCIL);
        attachments.push(describe(&a));
        r
    });
    let ds_resolve_ref = key.ds_resolve.map(|(format, layout, _, _)| {
        let r = vk::AttachmentReference2::default()
            .attachment(attachments.len() as u32)
            .layout(layout)
            .aspect_mask(vk::ImageAspectFlags::DEPTH | vk::ImageAspectFlags::STENCIL);
        attachments.push(
            vk::AttachmentDescription2::default()
                .format(format)
                .samples(vk::SampleCountFlags::TYPE_1)
                .load_op(vk::AttachmentLoadOp::DONT_CARE)
                .store_op(vk::AttachmentStoreOp::STORE)
                .stencil_load_op(vk::AttachmentLoadOp::DONT_CARE)
                .stencil_store_op(vk::AttachmentStoreOp::STORE)
                .initial_layout(layout)
                .final_layout(layout),
        );
        r
    });
    let mut ds_resolve_info = vk::SubpassDescriptionDepthStencilResolve::default();
    let mut subpass = vk::SubpassDescription2::default()
        .pipeline_bind_point(vk::PipelineBindPoint::GRAPHICS)
        .color_attachments(&color_refs);
    if any_color_resolve {
        subpass = subpass.resolve_attachments(&resolve_refs);
    }
    if let Some(r) = ds_ref.as_ref() {
        subpass = subpass.depth_stencil_attachment(r);
    }
    if let (Some(r), Some((_, _, depth_mode, stencil_mode))) = (ds_resolve_ref.as_ref(), key.ds_resolve) {
        ds_resolve_info = ds_resolve_info
            .depth_resolve_mode(depth_mode)
            .stencil_resolve_mode(stencil_mode)
            .depth_stencil_resolve_attachment(r);
        subpass = subpass.push_next(&mut ds_resolve_info);
    }
    // The self-dependency that lets the encoder's barriers stand inside the render pass.
    let graphics = vk::PipelineStageFlags::ALL_GRAPHICS;
    let memory = vk::AccessFlags::MEMORY_READ | vk::AccessFlags::MEMORY_WRITE;
    let dependencies = [
        vk::SubpassDependency2::default()
            .src_subpass(0)
            .dst_subpass(0)
            .src_stage_mask(graphics)
            .dst_stage_mask(graphics)
            .src_access_mask(memory)
            .dst_access_mask(memory)
            .dependency_flags(vk::DependencyFlags::BY_REGION),
    ];
    let info = vk::RenderPassCreateInfo2::default()
        .attachments(&attachments)
        .subpasses(std::slice::from_ref(&subpass))
        .dependencies(&dependencies);
    // SAFETY: the device enables VK_KHR_create_renderpass2 (the lower floor's REQUIRED_PROMOTED), loaded under
    // the core name by `pvr_floor::load_device`; the references index `attachments`.
    let rp = unsafe { core.device.create_render_pass2(&info, None) }?;
    passes.insert(key.clone(), rp);
    Ok(rp)
}

fn key_of(pass: &Pass, resumed: bool) -> PassKey {
    let target_key = |t: &crate::pass::Target, stencil: Option<&crate::pass::Target>| {
        let (load, store) = t.ops(resumed);
        let (stencil_load, stencil_store) = match stencil {
            Some(s) => s.ops(resumed),
            None => (vk::AttachmentLoadOp::DONT_CARE, vk::AttachmentStoreOp::DONT_CARE),
        };
        AttachmentKey {
            format: t.attachment.format,
            samples: t.attachment.samples,
            load,
            store,
            stencil_load,
            stencil_store,
            layout: t.layout,
        }
    };
    let colors: Vec<Option<AttachmentKey>> =
        pass.colors.iter().map(|c| c.as_ref().map(|t| target_key(t, None))).collect();
    let color_resolves = pass
        .colors
        .iter()
        .map(|c| c.as_ref().and_then(|t| t.resolve.as_ref()).map(|r| (r.attachment.format, r.layout)))
        .collect();
    // Depth and stencil: one attachment. With both, they are one view (`Pass::check`).
    let depth_stencil = match (pass.depth.as_ref(), pass.stencil.as_ref()) {
        (Some(d), s) => Some(target_key(d, s)),
        (None, Some(s)) => {
            let mut k = target_key(s, Some(s));
            // a stencil-only attachment of a depth-stencil format leaves its depth alone
            if is_depth_stencil(k.format) {
                k.load = vk::AttachmentLoadOp::DONT_CARE;
                k.store = vk::AttachmentStoreOp::DONT_CARE;
            }
            Some(k)
        }
        (None, None) => None,
    };
    let ds_resolve = {
        let d = pass.depth.as_ref().and_then(|t| t.resolve.as_ref());
        let s = pass.stencil.as_ref().and_then(|t| t.resolve.as_ref());
        match (d, s) {
            (None, None) => None,
            (d, s) => {
                let any = d.or(s).expect("one of them");
                Some((
                    any.attachment.format,
                    any.layout,
                    d.map_or(vk::ResolveModeFlags::NONE, |r| r.mode),
                    s.map_or(vk::ResolveModeFlags::NONE, |r| r.mode),
                ))
            }
        }
    };
    PassKey { colors, depth_stencil, color_resolves, ds_resolve }
}

/// The views of the pass in render-pass attachment order, with their identities.
fn views_of(pass: &Pass) -> Vec<vk::ImageView> {
    let mut views = Vec::new();
    let mut push = |_t: &crate::texture::Texture, a: &crate::texture::Attachment| views.push(a.view);
    for t in pass.colors.iter().flatten() {
        push(&t.texture, &t.attachment);
    }
    if pass.colors.iter().flatten().any(|t| t.resolve.is_some()) {
        for t in pass.colors.iter().flatten() {
            if let Some(r) = &t.resolve {
                push(&r.texture, &r.attachment);
            }
        }
    }
    if let Some(t) = pass.depth.as_ref().or(pass.stencil.as_ref()) {
        push(&t.texture, &t.attachment);
    }
    let d = pass.depth.as_ref().and_then(|t| t.resolve.as_ref());
    let s = pass.stencil.as_ref().and_then(|t| t.resolve.as_ref());
    if let Some(r) = d.or(s) {
        push(&r.texture, &r.attachment);
    }
    views
}

/// The clear values in render-pass attachment order.
fn clears_of(pass: &Pass) -> Vec<vk::ClearValue> {
    let mut out = Vec::new();
    for t in pass.colors.iter().flatten() {
        out.push(t.clear_value());
    }
    if pass.colors.iter().flatten().any(|t| t.resolve.is_some()) {
        for t in pass.colors.iter().flatten() {
            if t.resolve.is_some() {
                out.push(vk::ClearValue::default());
            }
        }
    }
    match (pass.depth.as_ref(), pass.stencil.as_ref()) {
        (Some(d), Some(s)) => {
            // one attachment: the depth target's depth with the stencil target's stencil
            let mut v = d.clear_value();
            // SAFETY: both are depth-stencil clear values.
            unsafe { v.depth_stencil.stencil = s.clear_value().depth_stencil.stencil };
            out.push(v);
        }
        (Some(t), None) | (None, Some(t)) => out.push(t.clear_value()),
        (None, None) => {}
    }
    if pass.depth.as_ref().and_then(|t| t.resolve.as_ref()).is_some()
        || pass.stencil.as_ref().and_then(|t| t.resolve.as_ref()).is_some()
    {
        out.push(vk::ClearValue::default());
    }
    out
}

/// Records the beginning of `pass` as a render pass instance into `command`; `resumed` as `Pass::begin`.
///
/// # Safety
///
/// As `Pass::begin`.
pub(crate) unsafe fn begin(core: &Core, command: vk::CommandBuffer, pass: &Pass, resumed: bool) {
    let key = key_of(pass, resumed);
    let rp = render_pass(core, &key).expect("vkCreateRenderPass2 of a checked pass");
    let views = views_of(pass);
    let fb_key = FramebufferKey { pass: rp, views: views.clone(), extent: pass.reach, layers: pass.layers };
    let fb = {
        let mut fbs = core.render_passes.framebuffers.lock().unwrap();
        match fbs.get(&fb_key) {
            Some(&fb) => fb,
            None => {
                let info = vk::FramebufferCreateInfo::default()
                    .render_pass(rp)
                    .attachments(&views)
                    .width(pass.reach[0])
                    .height(pass.reach[1])
                    .layers(pass.layers);
                // SAFETY: the views are the pass's, live while the pass records; the render pass is compatible.
                let fb = unsafe { core.device.create_framebuffer(&info, None) }
                    .expect("vkCreateFramebuffer of a checked pass");
                fbs.insert(fb_key, fb);
                fb
            }
        }
    };
    let clears = clears_of(pass);
    let [width, height] = pass.reach;
    let begin = vk::RenderPassBeginInfo::default()
        .render_pass(rp)
        .framebuffer(fb)
        .render_area(vk::Rect2D { offset: vk::Offset2D { x: 0, y: 0 }, extent: vk::Extent2D { width, height } })
        .clear_values(&clears);
    let subpass = vk::SubpassBeginInfo::default().contents(vk::SubpassContents::INLINE);
    // SAFETY: the caller's contract; the command is loaded through VK_KHR_create_renderpass2.
    unsafe { core.device.cmd_begin_render_pass2(command, &begin, &subpass) };
}

/// Records the end of the render pass instance [`begin`] began.
///
/// # Safety
///
/// `command` is inside a render pass instance [`begin`] recorded.
pub(crate) unsafe fn end(core: &Core, command: vk::CommandBuffer) {
    // SAFETY: the caller's contract.
    unsafe { core.device.cmd_end_render_pass2(command, &vk::SubpassEndInfo::default()) };
}

/// A render pass compatible with every pass of these attachment formats and samples, for pipeline creation. Unused
/// colour locations are `VK_FORMAT_UNDEFINED` (unused references).
pub(crate) fn compatible(
    core: &Core,
    colors: &[vk::Format],
    depth: vk::Format,
    stencil: vk::Format,
    samples: vk::SampleCountFlags,
) -> vk::RenderPass {
    let layout_color = vk::ImageLayout::COLOR_ATTACHMENT_OPTIMAL;
    let layout_ds = vk::ImageLayout::DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    let dont = vk::AttachmentLoadOp::DONT_CARE;
    let dont_store = vk::AttachmentStoreOp::DONT_CARE;
    let colors = colors
        .iter()
        .map(|&f| {
            (f != vk::Format::UNDEFINED).then_some(AttachmentKey {
                format: f,
                samples,
                load: dont,
                store: dont_store,
                stencil_load: dont,
                stencil_store: dont_store,
                layout: layout_color,
            })
        })
        .collect::<Vec<_>>();
    let ds_format = if depth != vk::Format::UNDEFINED { depth } else { stencil };
    let depth_stencil = (ds_format != vk::Format::UNDEFINED).then_some(AttachmentKey {
        format: ds_format,
        samples,
        load: dont,
        store: dont_store,
        stencil_load: dont,
        stencil_store: dont_store,
        layout: layout_ds,
    });
    let n = colors.len();
    let key = PassKey { colors, depth_stencil, color_resolves: vec![None; n], ds_resolve: None };
    render_pass(core, &key).expect("vkCreateRenderPass2 for a pipeline")
}
