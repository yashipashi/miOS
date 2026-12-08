//! The runtime's format queries must read the device's supported property structure: a Vulkan
//! 1.1 driver has the legacy bits even when it knows nothing about FormatProperties3.
use ash::vk::{self, Handle};
use std::cell::Cell;
use std::ffi::{c_char, CStr};

struct Driver {
    chained: Cell<bool>,
}

unsafe extern "system" fn format_properties(
    physical: vk::PhysicalDevice,
    _format: vk::Format,
    properties: *mut vk::FormatProperties2<'_>,
) {
    // SAFETY: the test passes a live Driver as the physical handle and a writable query result.
    let (driver, properties) =
        unsafe { (&*(physical.as_raw() as *const Driver), &mut *properties) };
    driver.chained.set(!properties.p_next.is_null());
    let legacy = vk::FormatFeatureFlags::BLIT_SRC
        | vk::FormatFeatureFlags::BLIT_DST
        | vk::FormatFeatureFlags::SAMPLED_IMAGE_FILTER_LINEAR;
    properties.format_properties.linear_tiling_features = vk::FormatFeatureFlags::SAMPLED_IMAGE;
    properties.format_properties.optimal_tiling_features = legacy;
    if !properties.p_next.is_null() {
        // SAFETY: queried_format_features chains exactly one FormatProperties3 structure.
        let three = unsafe { &mut *properties.p_next.cast::<vk::FormatProperties3<'_>>() };
        three.linear_tiling_features = vk::FormatFeatureFlags2::from_raw(u64::from(
            vk::FormatFeatureFlags::SAMPLED_IMAGE.as_raw(),
        ));
        three.optimal_tiling_features =
            vk::FormatFeatureFlags2::from_raw(u64::from(legacy.as_raw()))
                | vk::FormatFeatureFlags2::STORAGE_WRITE_WITHOUT_FORMAT;
    }
}

unsafe extern "system" fn entry(
    _instance: vk::Instance,
    name: *const c_char,
) -> vk::PFN_vkVoidFunction {
    // SAFETY: ash supplies a terminated entry-point name and casts the returned function to its
    // exact Vulkan signature.
    unsafe {
        if CStr::from_ptr(name) == c"vkGetPhysicalDeviceFormatProperties2" {
            Some(std::mem::transmute::<
                vk::PFN_vkGetPhysicalDeviceFormatProperties2,
                unsafe extern "system" fn(),
            >(format_properties))
        } else {
            None
        }
    }
}

#[test]
fn legacy_format_bits_reach_mipmaps_and_linear_surfaces_without_flags2() {
    check(false);
}

#[test]
fn flags2_preserves_storage_features_above_the_legacy_bits() {
    check(true);
}

fn check(flags2: bool) {
    let driver = Driver {
        chained: Cell::new(false),
    };
    let physical = vk::PhysicalDevice::from_raw(&driver as *const Driver as u64);
    // SAFETY: the fake instance supplies exactly the entry point this query calls; its handle
    // names the live driver above, and flags2 states whether to request its extended structure.
    let (linear, optimal) = unsafe {
        let instance = ash::Instance::load(
            &ash::StaticFn {
                get_instance_proc_addr: entry,
            },
            vk::Instance::from_raw(1),
        );
        crate::device::queried_format_features(
            &instance,
            physical,
            vk::Format::B8G8R8A8_UNORM,
            flags2,
        )
    };
    assert_eq!(driver.chained.get(), flags2);
    assert_eq!(
        linear.as_raw(),
        vk::FormatFeatureFlags2::SAMPLED_IMAGE.as_raw()
    );
    let mipmaps = vk::FormatFeatureFlags2::BLIT_SRC
        | vk::FormatFeatureFlags2::BLIT_DST
        | vk::FormatFeatureFlags2::SAMPLED_IMAGE_FILTER_LINEAR;
    assert!(optimal.contains(mipmaps));
    assert_eq!(
        optimal.contains(vk::FormatFeatureFlags2::STORAGE_WRITE_WITHOUT_FORMAT),
        flags2
    );
}
