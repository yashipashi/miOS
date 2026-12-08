//! Metal encoders use a single-subpass render pass with each color also an input attachment.
//! This lets a fragment function read its own pixel directly, including under identity domains.
//! Between such draws a framebuffer-local self-dependency orders earlier color writes.
//! Caches hold at most 128 entries each; command buffers retain instances independently of eviction.
//! Views retire after those command buffers, and evict their framebuffers before being destroyed.

use crate::counters::{Counters, Gauge};
use crate::reaper::{Job, Native, Reaper};
use ash::vk;
use std::collections::VecDeque;
use std::sync::{Arc, Mutex, Weak};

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
    ds_resolve: Option<(
        vk::Format,
        vk::ImageLayout,
        vk::ResolveModeFlags,
        vk::ResolveModeFlags,
    )>,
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

/// Bounded memoization only: command buffers retain their actual framebuffer instances.
#[derive(Default)]
pub(crate) struct PassCache {
    passes: Mutex<VecDeque<(PassKey, Weak<CachedPass>)>>,
    framebuffers: Mutex<VecDeque<(FramebufferKey, Arc<Framebuffer>)>>,
}
const CACHE_CAP: usize = 128;
fn remember<K, V>(entries: &mut VecDeque<(K, V)>, entry: (K, V)) {
    if entries.len() == CACHE_CAP {
        entries.pop_front();
    }
    entries.push_back(entry);
}
pub(crate) struct CachedPass {
    reaper: Reaper,
    pub(crate) raw: vk::RenderPass,
    counters: Counters,
}
impl CachedPass {
    fn new(reaper: &Reaper, raw: vk::RenderPass, counters: &Counters) -> Self {
        counters.rise(Gauge::RenderPasses);
        Self {
            reaper: reaper.clone(),
            raw,
            counters: counters.clone(),
        }
    }
}
impl Drop for CachedPass {
    fn drop(&mut self) {
        self.reaper.give(Job::Native(Native::RenderPass(
            self.raw,
            self.counters.clone(),
        )));
    }
}
/// A command buffer retains each instance until its recorded work has retired.
pub(crate) struct Framebuffer {
    reaper: Reaper,
    raw: vk::Framebuffer,
    pass: Arc<CachedPass>,
    counters: Counters,
}
impl Framebuffer {
    fn new(
        reaper: &Reaper,
        raw: vk::Framebuffer,
        pass: Arc<CachedPass>,
        counters: &Counters,
    ) -> Self {
        counters.rise(Gauge::Framebuffers);
        Self {
            reaper: reaper.clone(),
            raw,
            pass,
            counters: counters.clone(),
        }
    }
}
impl Drop for Framebuffer {
    fn drop(&mut self) {
        self.reaper.give(Job::Native(Native::Framebuffer(
            self.raw,
            self.pass.clone(),
            self.counters.clone(),
        )));
    }
}
impl PassCache {
    /// A view retires only after every command buffer keeping its texture retired.
    pub(crate) fn forget_view(&self, _device: &ash::Device, view: vk::ImageView) {
        self.framebuffers
            .lock()
            .unwrap()
            .retain(|(key, _)| !key.views.contains(&view));
    }
    /// The device is idle and every recorded use has retired.
    pub(crate) fn clear(&self) {
        self.framebuffers.lock().unwrap().clear();
        self.passes.lock().unwrap().clear();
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
fn render_pass(core: &Core, key: &PassKey) -> Result<Arc<CachedPass>, vk::Result> {
    let mut passes = core.render_passes.passes.lock().unwrap();
    if let Some(rp) = passes
        .iter()
        .find(|(k, _)| k == key)
        .and_then(|(_, p)| p.upgrade())
    {
        return Ok(rp);
    }
    passes.retain(|(k, _)| k != key);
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
    // Every color can be read by a later pipeline of the same Metal encoder.
    let input_refs = color_refs.clone();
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
        .color_attachments(&color_refs)
        .input_attachments(&input_refs);
    if any_color_resolve {
        subpass = subpass.resolve_attachments(&resolve_refs);
    }
    if let Some(r) = ds_ref.as_ref() {
        subpass = subpass.depth_stencil_attachment(r);
    }
    if let (Some(r), Some((_, _, depth_mode, stencil_mode))) =
        (ds_resolve_ref.as_ref(), key.ds_resolve)
    {
        ds_resolve_info = ds_resolve_info
            .depth_resolve_mode(depth_mode)
            .stencil_resolve_mode(stencil_mode)
            .depth_stencil_resolve_attachment(r);
        subpass = subpass.push_next(&mut ds_resolve_info);
    }
    // Framebuffer-local ordering between draws, including the attachment's load operation.
    let dependencies = [vk::SubpassDependency2::default()
        .src_subpass(0)
        .dst_subpass(0)
        .src_stage_mask(
            vk::PipelineStageFlags::COLOR_ATTACHMENT_OUTPUT
                | vk::PipelineStageFlags::FRAGMENT_SHADER,
        )
        .dst_stage_mask(
            vk::PipelineStageFlags::COLOR_ATTACHMENT_OUTPUT
                | vk::PipelineStageFlags::FRAGMENT_SHADER,
        )
        .src_access_mask(
            vk::AccessFlags::COLOR_ATTACHMENT_WRITE | vk::AccessFlags::INPUT_ATTACHMENT_READ,
        )
        .dst_access_mask(
            vk::AccessFlags::COLOR_ATTACHMENT_WRITE | vk::AccessFlags::INPUT_ATTACHMENT_READ,
        )
        .dependency_flags(vk::DependencyFlags::BY_REGION)];
    let info = vk::RenderPassCreateInfo2::default()
        .attachments(&attachments)
        .subpasses(std::slice::from_ref(&subpass))
        .dependencies(&dependencies);
    // SAFETY: renderpass2 is provided by the runtime's Vulkan floor; references index attachments.
    let rp = unsafe { core.device.create_render_pass2(&info, None) }?;
    let rp = Arc::new(CachedPass::new(&core.reaper, rp, &core.counters));
    remember(&mut passes, (key.clone(), Arc::downgrade(&rp)));
    Ok(rp)
}

fn key_of(pass: &Pass, resumed: bool) -> PassKey {
    let target_key = |t: &crate::pass::Target, stencil: Option<&crate::pass::Target>| {
        let (load, store) = t.ops(resumed);
        let (stencil_load, stencil_store) = match stencil {
            Some(s) => s.ops(resumed),
            None => (
                vk::AttachmentLoadOp::DONT_CARE,
                vk::AttachmentStoreOp::DONT_CARE,
            ),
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
    let colors: Vec<Option<AttachmentKey>> = pass
        .colors
        .iter()
        .map(|c| c.as_ref().map(|t| target_key(t, None)))
        .collect();
    let color_resolves = pass
        .colors
        .iter()
        .map(|c| {
            c.as_ref()
                .and_then(|t| t.resolve.as_ref())
                .map(|r| (r.attachment.format, r.layout))
        })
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
    PassKey {
        colors,
        depth_stencil,
        color_resolves,
        ds_resolve,
    }
}

/// The views of the pass in render-pass attachment order, with their identities.
fn views_of(pass: &Pass) -> Vec<vk::ImageView> {
    let mut views = Vec::new();
    let mut push =
        |_t: &crate::texture::Texture, a: &crate::texture::Attachment| views.push(a.view);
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
    if pass
        .depth
        .as_ref()
        .and_then(|t| t.resolve.as_ref())
        .is_some()
        || pass
            .stencil
            .as_ref()
            .and_then(|t| t.resolve.as_ref())
            .is_some()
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
pub(crate) unsafe fn begin(
    core: &Core,
    command: vk::CommandBuffer,
    pass: &Pass,
    resumed: bool,
) -> Result<Arc<Framebuffer>, crate::Error> {
    let key = key_of(pass, resumed);
    let rp = render_pass(core, &key).map_err(crate::Error::vulkan("vkCreateRenderPass2"))?;
    let views = views_of(pass);
    let fb_key = FramebufferKey {
        pass: rp.raw,
        views: views.clone(),
        extent: pass.reach,
        layers: pass.layers,
    };
    let fb = {
        let mut fbs = core.render_passes.framebuffers.lock().unwrap();
        match fbs.iter().find(|(key, _)| key == &fb_key) {
            Some((_, fb)) => fb.clone(),
            None => {
                let info = vk::FramebufferCreateInfo::default()
                    .render_pass(rp.raw)
                    .attachments(&views)
                    .width(pass.reach[0])
                    .height(pass.reach[1])
                    .layers(pass.layers);
                // SAFETY: the checked pass and the command buffer retain the views.
                let raw = unsafe { core.device.create_framebuffer(&info, None) }
                    .map_err(crate::Error::vulkan("vkCreateFramebuffer"))?;
                let fb = Arc::new(Framebuffer::new(&core.reaper, raw, rp, &core.counters));
                remember(&mut fbs, (fb_key, fb.clone()));
                fb
            }
        }
    };
    let clears = clears_of(pass);
    let [width, height] = pass.reach;
    let begin = vk::RenderPassBeginInfo::default()
        .render_pass(fb.pass.raw)
        .framebuffer(fb.raw)
        .render_area(vk::Rect2D {
            offset: vk::Offset2D { x: 0, y: 0 },
            extent: vk::Extent2D { width, height },
        })
        .clear_values(&clears);
    let subpass = vk::SubpassBeginInfo::default().contents(vk::SubpassContents::INLINE);
    // SAFETY: the caller's contract; the command is loaded through VK_KHR_create_renderpass2.
    unsafe {
        core.device
            .cmd_begin_render_pass2(command, &begin, &subpass)
    };
    Ok(fb)
}

/// Records the end of the render pass instance [`begin`] began.
///
/// # Safety
///
/// `command` is inside a render pass instance [`begin`] recorded.
pub(crate) unsafe fn end(core: &Core, command: vk::CommandBuffer) {
    // SAFETY: the caller's contract.
    unsafe {
        core.device
            .cmd_end_render_pass2(command, &vk::SubpassEndInfo::default())
    };
}

/// A render pass compatible with every pass of these attachment formats and samples, for pipeline creation. Unused
/// colour locations are `VK_FORMAT_UNDEFINED` (unused references).
pub(crate) fn compatible(
    core: &Core,
    colors: &[vk::Format],
    depth: vk::Format,
    stencil: vk::Format,
    samples: vk::SampleCountFlags,
) -> Result<Arc<CachedPass>, crate::Error> {
    let layout_color = vk::ImageLayout::GENERAL;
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
    let ds_format = if depth != vk::Format::UNDEFINED {
        depth
    } else {
        stencil
    };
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
    let key = PassKey {
        colors,
        depth_stencil,
        color_resolves: vec![None; n],
        ds_resolve: None,
    };
    render_pass(core, &key).map_err(crate::Error::vulkan("vkCreateRenderPass2"))
}

#[cfg(test)]
mod tests {
    use super::*;
    use ash::vk::Handle;
    use std::ffi::c_void;
    use std::sync::atomic::{AtomicUsize, Ordering::SeqCst};
    static FRAMES: AtomicUsize = AtomicUsize::new(0);
    static PASSES: AtomicUsize = AtomicUsize::new(0);
    unsafe extern "system" fn free_frame(
        _: vk::Device,
        _: vk::Framebuffer,
        _: *const vk::AllocationCallbacks<'_>,
    ) {
        FRAMES.fetch_add(1, SeqCst);
    }
    unsafe extern "system" fn free_pass(
        _: vk::Device,
        _: vk::RenderPass,
        _: *const vk::AllocationCallbacks<'_>,
    ) {
        PASSES.fetch_add(1, SeqCst);
    }
    #[test]
    fn eviction_bounds_both_caches_without_destroying_a_recorded_framebuffer() {
        // SAFETY: only the two matching destroy functions are called; every other entry panics.
        let device = unsafe {
            ash::Device::load_with(
                |name| match name.to_bytes() {
                    b"vkDestroyFramebuffer" => free_frame as *const c_void,
                    b"vkDestroyRenderPass" => free_pass as *const c_void,
                    _ => std::ptr::null(),
                },
                vk::Device::from_raw(1),
            )
        };
        let counters = Counters::new();
        let reaper = Reaper::new();
        let mut frames = VecDeque::new();
        let mut passes = VecDeque::new();
        let mut recorded = None;
        for n in 0..CACHE_CAP + 17 {
            let pass = Arc::new(CachedPass::new(
                &reaper,
                vk::RenderPass::from_raw(n as u64 + 1),
                &counters,
            ));
            let frame = Arc::new(Framebuffer::new(
                &reaper,
                vk::Framebuffer::from_raw(n as u64 + 1),
                pass.clone(),
                &counters,
            ));
            if n == 0 {
                recorded = Some(frame.clone());
            }
            remember(&mut passes, (n, Arc::downgrade(&pass)));
            remember(&mut frames, (n, frame));
            assert!(passes.len() <= CACHE_CAP && frames.len() <= CACHE_CAP);
        }
        // Eviction and command-buffer retirement only queue destruction, never call the driver.
        assert_eq!(FRAMES.load(SeqCst), 0);
        assert_eq!(PASSES.load(SeqCst), 0);
        reaper.drain_native(&device);
        assert_eq!(FRAMES.load(SeqCst), 16);
        assert_eq!(PASSES.load(SeqCst), 16);
        assert_eq!(counters.gauges().render_passes, CACHE_CAP as u64 + 1);
        assert_eq!(counters.gauges().framebuffers, CACHE_CAP as u64 + 1);
        frames.clear();
        passes.clear();
        assert_eq!(FRAMES.load(SeqCst), 16);
        reaper.drain_native(&device);
        assert_eq!(FRAMES.load(SeqCst), CACHE_CAP + 16);
        assert_eq!(PASSES.load(SeqCst), CACHE_CAP + 16);
        drop(recorded);
        assert_eq!(FRAMES.load(SeqCst), CACHE_CAP + 16);
        reaper.drain_native(&device);
        assert_eq!(FRAMES.load(SeqCst), CACHE_CAP + 17);
        assert_eq!(PASSES.load(SeqCst), CACHE_CAP + 17);
        assert_eq!(counters.gauges().render_passes, 0);
        assert_eq!(counters.gauges().framebuffers, 0);
    }
}
