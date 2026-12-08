#!/usr/bin/env python3
"""Generate tools/pvr_caps_gen.h: printers for Vulkan structs (from vulkan_core.h) used by tools/pvr_caps.c.
usage: gen_caps.py VULKAN_CORE_H OUT"""
import re, sys
src = open(sys.argv[1]).read()
STRUCTS = [
    # (struct, sType or None, extension or None ("core1.1" for core), pnext chain group)
    ('VkPhysicalDeviceLimits', None, None, None),
    ('VkPhysicalDeviceSparseProperties', None, None, None),
    ('VkPhysicalDeviceFeatures', None, None, None),
    ('VkPhysicalDeviceSubgroupProperties', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES', 'core', 'P'),
    ('VkPhysicalDeviceIDProperties', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES', 'core', 'P'),
    ('VkPhysicalDeviceMaintenance3Properties', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES', 'core', 'P'),
    ('VkPhysicalDeviceMultiviewProperties', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_PROPERTIES', 'core', 'P'),
    ('VkPhysicalDevicePointClippingProperties', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_POINT_CLIPPING_PROPERTIES', 'core', 'P'),
    ('VkPhysicalDeviceProtectedMemoryProperties', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_PROPERTIES', 'core', 'P'),
    ('VkPhysicalDeviceDriverProperties', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES', 'VK_KHR_driver_properties', 'P'),
    ('VkPhysicalDeviceFloatControlsProperties', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FLOAT_CONTROLS_PROPERTIES', 'VK_KHR_shader_float_controls', 'P'),
    ('VkPhysicalDeviceDescriptorIndexingProperties', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_PROPERTIES', 'VK_EXT_descriptor_indexing', 'P'),
    ('VkPhysicalDeviceTimelineSemaphoreProperties', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_PROPERTIES', 'VK_KHR_timeline_semaphore', 'P'),
    ('VkPhysicalDeviceDepthStencilResolveProperties', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES', 'VK_KHR_depth_stencil_resolve', 'P'),
    ('VkPhysicalDeviceSamplerFilterMinmaxProperties', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_FILTER_MINMAX_PROPERTIES', 'VK_EXT_sampler_filter_minmax', 'P'),
    ('VkPhysicalDevicePushDescriptorPropertiesKHR', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PUSH_DESCRIPTOR_PROPERTIES_KHR', 'VK_KHR_push_descriptor', 'P'),
    ('VkPhysicalDeviceCustomBorderColorPropertiesEXT', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_PROPERTIES_EXT', 'VK_EXT_custom_border_color', 'P'),
    ('VkPhysicalDeviceLineRasterizationPropertiesEXT', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LINE_RASTERIZATION_PROPERTIES_EXT', 'VK_EXT_line_rasterization', 'P'),
    ('VkPhysicalDeviceSubgroupSizeControlProperties', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES', 'VK_EXT_subgroup_size_control', 'P'),
    ('VkPhysicalDeviceExternalMemoryHostPropertiesEXT', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT', 'VK_EXT_external_memory_host', 'P'),
    ('VkPhysicalDeviceVertexAttributeDivisorPropertiesEXT', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_PROPERTIES_EXT', 'VK_EXT_vertex_attribute_divisor', 'P'),
    ('VkPhysicalDeviceTransformFeedbackPropertiesEXT', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_PROPERTIES_EXT', 'VK_EXT_transform_feedback', 'P'),
    ('VkPhysicalDeviceRobustness2PropertiesEXT', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_PROPERTIES_EXT', 'VK_EXT_robustness2', 'P'),
    ('VkPhysicalDevice16BitStorageFeatures', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES', 'core', 'F'),
    ('VkPhysicalDeviceMultiviewFeatures', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES', 'core', 'F'),
    ('VkPhysicalDeviceVariablePointersFeatures', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VARIABLE_POINTERS_FEATURES', 'core', 'F'),
    ('VkPhysicalDeviceProtectedMemoryFeatures', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_FEATURES', 'core', 'F'),
    ('VkPhysicalDeviceSamplerYcbcrConversionFeatures', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES', 'core', 'F'),
    ('VkPhysicalDeviceShaderDrawParametersFeatures', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES', 'core', 'F'),
    ('VkPhysicalDevice8BitStorageFeatures', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES', 'VK_KHR_8bit_storage', 'F'),
    ('VkPhysicalDeviceShaderAtomicInt64Features', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_INT64_FEATURES', 'VK_KHR_shader_atomic_int64', 'F'),
    ('VkPhysicalDeviceShaderFloat16Int8Features', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES', 'VK_KHR_shader_float16_int8', 'F'),
    ('VkPhysicalDeviceDescriptorIndexingFeatures', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES', 'VK_EXT_descriptor_indexing', 'F'),
    ('VkPhysicalDeviceScalarBlockLayoutFeatures', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SCALAR_BLOCK_LAYOUT_FEATURES', 'VK_EXT_scalar_block_layout', 'F'),
    ('VkPhysicalDeviceVulkanMemoryModelFeatures', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_MEMORY_MODEL_FEATURES', 'VK_KHR_vulkan_memory_model', 'F'),
    ('VkPhysicalDeviceImagelessFramebufferFeatures', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGELESS_FRAMEBUFFER_FEATURES', 'VK_KHR_imageless_framebuffer', 'F'),
    ('VkPhysicalDeviceUniformBufferStandardLayoutFeatures', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFORM_BUFFER_STANDARD_LAYOUT_FEATURES', 'VK_KHR_uniform_buffer_standard_layout', 'F'),
    ('VkPhysicalDeviceShaderSubgroupExtendedTypesFeatures', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_SUBGROUP_EXTENDED_TYPES_FEATURES', 'VK_KHR_shader_subgroup_extended_types', 'F'),
    ('VkPhysicalDeviceSeparateDepthStencilLayoutsFeatures', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SEPARATE_DEPTH_STENCIL_LAYOUTS_FEATURES', 'VK_KHR_separate_depth_stencil_layouts', 'F'),
    ('VkPhysicalDeviceHostQueryResetFeatures', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES', 'VK_EXT_host_query_reset', 'F'),
    ('VkPhysicalDeviceTimelineSemaphoreFeatures', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES', 'VK_KHR_timeline_semaphore', 'F'),
    ('VkPhysicalDeviceBufferDeviceAddressFeatures', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES', 'VK_KHR_buffer_device_address', 'F'),
    ('VkPhysicalDeviceSynchronization2Features', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES', 'VK_KHR_synchronization2', 'F'),
    ('VkPhysicalDevicePipelineCreationCacheControlFeatures', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_CREATION_CACHE_CONTROL_FEATURES', 'VK_EXT_pipeline_creation_cache_control', 'F'),
    ('VkPhysicalDeviceImageRobustnessFeatures', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_ROBUSTNESS_FEATURES', 'VK_EXT_image_robustness', 'F'),
    ('VkPhysicalDeviceCustomBorderColorFeaturesEXT', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT', 'VK_EXT_custom_border_color', 'F'),
    ('VkPhysicalDeviceLineRasterizationFeaturesEXT', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LINE_RASTERIZATION_FEATURES_EXT', 'VK_EXT_line_rasterization', 'F'),
    ('VkPhysicalDeviceSubgroupSizeControlFeatures', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES', 'VK_EXT_subgroup_size_control', 'F'),
    ('VkPhysicalDeviceIndexTypeUint8FeaturesEXT', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INDEX_TYPE_UINT8_FEATURES_EXT', 'VK_EXT_index_type_uint8', 'F'),
    ('VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT', 'VK_EXT_vertex_attribute_divisor', 'F'),
    ('VkPhysicalDeviceTransformFeedbackFeaturesEXT', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT', 'VK_EXT_transform_feedback', 'F'),
    ('VkPhysicalDeviceRobustness2FeaturesEXT', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT', 'VK_EXT_robustness2', 'F'),
    ('VkPhysicalDeviceDynamicRenderingFeatures', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES', 'VK_KHR_dynamic_rendering', 'F'),
    ('VkPhysicalDeviceExtendedDynamicStateFeaturesEXT', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT', 'VK_EXT_extended_dynamic_state', 'F'),
    ('VkPhysicalDeviceShaderDemoteToHelperInvocationFeatures', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DEMOTE_TO_HELPER_INVOCATION_FEATURES', 'VK_EXT_shader_demote_to_helper_invocation', 'F'),
    ('VkPhysicalDeviceMaintenance4Features', 'VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_4_FEATURES', 'VK_KHR_maintenance4', 'F'),
]

def body(name):
    m = re.search(r'typedef struct %s \{(.*?)\} %s;' % (name, name), src, re.S)
    if not m:
        # alias: typedef VkFoo VkFooKHR;
        a = re.search(r'typedef (\w+) %s;' % name, src)
        if a:
            return body(a.group(1))
        raise SystemExit('no struct ' + name)
    return m.group(1)

U32 = {'uint32_t', 'VkBool32', 'VkSampleCountFlags', 'VkShaderStageFlags', 'VkSubgroupFeatureFlags',
       'VkResolveModeFlags', 'VkFlags'}
out = ['/* generated by tools/gen_caps.py from vulkan_core.h: do not edit */']
for name, stype, ext, grp in STRUCTS:
    lines = []
    for ln in body(name).split(';'):
        ln = ' '.join(ln.split())
        if not ln or ln.startswith('VkStructureType') or ln.startswith('void*'):
            continue
        m = re.match(r'(const )?([\w]+)\s+(\w+)(\[(\w+)\])?$', ln)
        if not m:
            continue
        t, f, arr = m.group(2), m.group(3), m.group(5)
        if arr and t == 'char':
            lines.append('\tP("%s.%s = %%s", s->%s);' % (name, f, f))
        elif arr and t == 'uint8_t':
            lines.append('\t{ char b[2 * %s + 1]; for (unsigned i = 0; i < %s; i++) snprintf(b + 2 * i, 3, "%%02x", s->%s[i]); P("%s.%s = %%s", b); }' % (arr, arr, f, name, f))
        elif arr:
            fmt = '%g' if t == 'float' else '%llu'
            cast = '(double)' if t == 'float' else '(unsigned long long)'
            lines.append('\t{ char b[256]; int n = 0; for (unsigned i = 0; i < sizeof(s->%s) / sizeof(s->%s[0]); i++) n += snprintf(b + n, sizeof(b) - n, "%%s" "%s", i ? " " : "", %ss->%s[i]); P("%s.%s = %%s", b); }' % (f, f, fmt, cast, f, name, f))
        elif t == 'float':
            lines.append('\tP("%s.%s = %%g", (double)s->%s);' % (name, f, f))
        elif t in ('VkDeviceSize', 'uint64_t', 'size_t'):
            lines.append('\tP("%s.%s = %%llu", (unsigned long long)s->%s);' % (name, f, f))
        elif t in U32 or t.endswith('Flags'):
            lines.append('\tP("%s.%s = %%u (0x%%x)", (unsigned)s->%s, (unsigned)s->%s);' % (name, f, f, f))
        elif t == 'int32_t':
            lines.append('\tP("%s.%s = %%d", (int)s->%s);' % (name, f, f))
        elif t.startswith('Vk'):          # enums, VkConformanceVersion
            if t == 'VkConformanceVersion':
                lines.append('\tP("%s.%s = %%u.%%u.%%u.%%u", s->%s.major, s->%s.minor, s->%s.subminor, s->%s.patch);' % (name, f, f, f, f, f))
            else:
                lines.append('\tP("%s.%s = %%d", (int)s->%s);' % (name, f, f))
    out.append('static void print_%s(FILE *o, const %s *s)\n{\n%s\n}' % (name, name, '\n'.join(lines)))
tab = []
for name, stype, ext, grp in STRUCTS:
    if stype:
        tab.append('\t{ "%s", %s, %s, \'%s\', sizeof(%s), (void (*)(FILE *, const void *))print_%s },' % (
            name, stype, 'NULL' if ext == 'core' else '"%s"' % ext, grp, name, name))
out.append('static const struct caps_struct { const char *name; VkStructureType stype; const char *ext; char grp; size_t size;\n\tvoid (*print)(FILE *, const void *); } caps_structs[] = {\n' + '\n'.join(tab) + '\n};')
open(sys.argv[2], 'w').write('\n'.join(out) + '\n')
