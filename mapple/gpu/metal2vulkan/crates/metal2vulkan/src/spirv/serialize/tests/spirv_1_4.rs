//! mapple: SPIR-V 1.4 output (`serialize_for(_, SpirvVersion::V1_4)`): the header, the extensions
//! each capability 1.5 made core is declared with, and `spirv-val --target-env vulkan1.1spv1.4`
//! over every builder family ([`assert_spirv_1_4_valid`], which `assert_spirv_valid` runs).

use std::collections::BTreeSet;

use crate::device::profile::SpirvVersion;
use crate::device::requirements::{Requirements, SpirvCapability, SpirvExtension};
use crate::spirv::error::{BuildError, OperandRule};
use crate::spirv::ir::TypedModule;
use crate::spirv::requirements::{for_spirv_1_4, spirv_extension_name};
use crate::spirv::serialize::{relocate, serialize, serialize_for, SPIRV_VERSION};
use crate::spirv::testing::{spirv_dis, spirv_val_with, TargetEnv, ValOptions};
use crate::spv::{Capability as Cap, Op};

use super::{link_all, simple_kernel};

/// The capabilities and extension names `words` declares, and its memory model's operands.
fn declared(words: &[u32]) -> (BTreeSet<u32>, BTreeSet<String>, (u32, u32)) {
    let (mut caps, mut exts, mut model) = (BTreeSet::new(), BTreeSet::new(), (0, 0));
    let mut at = 5;
    while at < words.len() {
        let count = (words[at] >> 16) as usize;
        let op = words[at] & 0xFFFF;
        let operands = &words[at + 1..at + count];
        if op == Op::Capability as u32 {
            caps.insert(operands[0]);
        } else if op == Op::Extension as u32 {
            let bytes: Vec<u8> = operands.iter().flat_map(|w| w.to_le_bytes()).collect();
            let end = bytes.iter().position(|&b| b == 0).unwrap_or(bytes.len());
            exts.insert(String::from_utf8_lossy(&bytes[..end]).into_owned());
        } else if op == Op::MemoryModel as u32 {
            model = (operands[0], operands[1]);
        }
        at += count;
    }
    (caps, exts, model)
}

fn has(caps: &BTreeSet<u32>, c: Cap) -> bool {
    caps.contains(&(c as u32))
}

/// Serialize `m` as SPIR-V 1.4 and check it: the header says 1.4; it declares exactly its
/// returned requirements' SPIR-V half; no capability SPIR-V 1.5 made core is declared without its
/// extension, and neither `ShaderLayer` nor `ShaderViewportIndex` at all; the memory model's
/// `Vulkan` and `PhysicalStorageBuffer64` have their extensions; and `spirv-val` accepts it for a
/// Vulkan 1.1 device with `VK_KHR_spirv_1_4`. A non-constant quad broadcast index (1.5's own) is
/// the documented refusal.
pub(super) fn assert_spirv_1_4_valid(m: TypedModule) {
    let r = match serialize_for(m, SpirvVersion::V1_4) {
        Ok(r) => r,
        Err(BuildError::Operand {
            op: Op::GroupNonUniformQuadBroadcast,
            rule: OperandRule::NotConstant(1),
        }) => return,
        Err(e) => panic!("serialize as SPIR-V 1.4: {e}"),
    };
    assert_eq!(r.words[1], 0x0001_0400, "the header's version");
    let words = relocate(&r, &link_all(&r)).expect("relocate");
    let (caps, exts, (addressing, memory)) = declared(&words);
    let want_caps: BTreeSet<u32> = r
        .requirements
        .spirv_capabilities
        .iter()
        .map(|c| c.as_raw())
        .collect();
    let want_exts: BTreeSet<String> = r
        .requirements
        .spirv_extensions
        .iter()
        .map(|e| spirv_extension_name(*e).to_owned())
        .collect();
    assert_eq!(caps, want_caps, "declared capabilities");
    assert_eq!(exts, want_exts, "declared extensions");
    assert!(!has(&caps, Cap::ShaderLayer) && !has(&caps, Cap::ShaderViewportIndex));
    let ext = |name: &str| exts.contains(name);
    for (group, name) in [
        (
            &[
                Cap::ShaderNonUniform,
                Cap::RuntimeDescriptorArray,
                Cap::SampledImageArrayNonUniformIndexing,
                Cap::StorageImageArrayNonUniformIndexing,
                Cap::StorageBufferArrayNonUniformIndexing,
                Cap::UniformTexelBufferArrayDynamicIndexing,
                Cap::StorageTexelBufferArrayDynamicIndexing,
            ][..],
            "SPV_EXT_descriptor_indexing",
        ),
        (
            &[Cap::PhysicalStorageBufferAddresses][..],
            "SPV_KHR_physical_storage_buffer",
        ),
        (
            &[Cap::VulkanMemoryModel, Cap::VulkanMemoryModelDeviceScope][..],
            "SPV_KHR_vulkan_memory_model",
        ),
        (
            &[
                Cap::StorageBuffer8BitAccess,
                Cap::UniformAndStorageBuffer8BitAccess,
            ][..],
            "SPV_KHR_8bit_storage",
        ),
        (
            &[Cap::ShaderViewportIndexLayerEXT][..],
            "SPV_EXT_shader_viewport_index_layer",
        ),
    ] {
        if group.iter().any(|&c| has(&caps, c)) {
            assert!(ext(name), "{name} missing beside {group:?}");
        }
    }
    if addressing == crate::spv::AddressingModel::PhysicalStorageBuffer64 as u32 {
        assert!(ext("SPV_KHR_physical_storage_buffer"));
    }
    if memory == crate::spv::MemoryModel::Vulkan as u32 {
        assert!(ext("SPV_KHR_vulkan_memory_model"));
    }
    let opts = ValOptions::for_requirements(&r.requirements);
    if let Err(e) = spirv_val_with(&words, TargetEnv::Vulkan1_1Spv1_4, opts) {
        panic!(
            "spirv-val vulkan1.1spv1.4 rejected the module: {e}\nrequirements: {:?}\n{}",
            r.requirements,
            spirv_dis(&words)
        );
    }
}

#[test]
fn the_header_says_1_4_and_nothing_else_changes_for_a_plain_module() {
    let v15 = serialize(simple_kernel()).expect("serialize");
    let same = serialize_for(simple_kernel(), SpirvVersion::V1_5).expect("serialize 1.5");
    assert_eq!(v15, same, "1.5 is upstream's serialization");
    assert_eq!(v15.words[1], SPIRV_VERSION);
    let v14 = serialize_for(simple_kernel(), SpirvVersion::V1_4).expect("serialize 1.4");
    assert_eq!(v14.words[1], 0x0001_0400);
    let mut words = v14.words.clone();
    words[1] = SPIRV_VERSION;
    assert_eq!(words, v15.words, "only the version word differs");
    assert_eq!(v14.requirements, v15.requirements);
    assert_spirv_1_4_valid(simple_kernel());
}

#[test]
fn promoted_capabilities_are_declared_with_their_extensions() {
    let caps = |cs: &[Cap]| -> BTreeSet<SpirvCapability> {
        cs.iter().map(|&c| SpirvCapability::of(c)).collect()
    };
    let r = Requirements {
        spirv_capabilities: caps(&[
            Cap::Shader,
            Cap::ShaderNonUniform,
            Cap::RuntimeDescriptorArray,
            Cap::PhysicalStorageBufferAddresses,
            Cap::VulkanMemoryModel,
            Cap::VulkanMemoryModelDeviceScope,
            Cap::ShaderLayer,
            Cap::ShaderViewportIndex,
            Cap::StorageBuffer8BitAccess,
            Cap::StorageBuffer16BitAccess,
        ]),
        ..Requirements::default()
    };
    let d = for_spirv_1_4(&r);
    assert_eq!(
        d.spirv_extensions,
        BTreeSet::from([
            SpirvExtension::ExtDescriptorIndexing,
            SpirvExtension::KhrPhysicalStorageBuffer,
            SpirvExtension::KhrVulkanMemoryModel,
            SpirvExtension::ExtShaderViewportIndexLayer,
            SpirvExtension::Khr8bitStorage,
        ])
    );
    assert_eq!(
        d.spirv_capabilities,
        caps(&[
            Cap::Shader,
            Cap::ShaderNonUniform,
            Cap::RuntimeDescriptorArray,
            Cap::PhysicalStorageBufferAddresses,
            Cap::VulkanMemoryModel,
            Cap::VulkanMemoryModelDeviceScope,
            Cap::ShaderViewportIndexLayerEXT,
            Cap::StorageBuffer8BitAccess,
            Cap::StorageBuffer16BitAccess,
        ])
    );
    // The Vulkan half is untouched, and a module needing none of them gains nothing.
    assert_eq!(d.features, r.features);
    let plain = Requirements {
        spirv_capabilities: caps(&[Cap::Shader, Cap::StorageBuffer16BitAccess]),
        ..Requirements::default()
    };
    assert_eq!(for_spirv_1_4(&plain), plain);
}

/// A description of SPIR-V 1.4 gives a profile of 1.4: validated for `vulkan1.1spv1.4` alone, of
/// a fingerprint of its own, while a 1.5 description keeps upstream's fingerprint.
#[test]
fn a_1_4_description_gives_a_1_4_profile_of_its_own_fingerprint() {
    use crate::device::{Device, DevicePolicy};
    let desc = crate::pipeline::testing::description("runtime-floor").expect("description");
    let v15 = Device::from_queries(desc.clone(), DevicePolicy::RESIDENT_TABLES)
        .expect("device")
        .profile()
        .clone();
    let mut d14 = desc;
    d14.spirv_version = SpirvVersion::V1_4;
    let v14 = Device::from_queries(d14, DevicePolicy::RESIDENT_TABLES)
        .expect("device")
        .profile()
        .clone();
    assert_eq!(v15.spirv_version(), SpirvVersion::V1_5);
    assert_eq!(v14.spirv_version(), SpirvVersion::V1_4);
    assert_ne!(v14.fingerprint(), v15.fingerprint());
    assert_eq!(v14.fields(), v15.fields());
    assert_eq!(v14.spirv_validation().target_envs, vec!["vulkan1.1spv1.4"]);
    assert!(!v15
        .spirv_validation()
        .target_envs
        .contains(&"vulkan1.1spv1.4"));
    // Setting the version back gives the 1.5 profile, fingerprint and all.
    assert_eq!(v14.with_spirv_version(SpirvVersion::V1_5), v15);
}
