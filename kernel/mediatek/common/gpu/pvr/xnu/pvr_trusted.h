/* MT6855 GPUEB GPU wire format, shared between the DDK system layer and
 * the platform driver. Deliberately excludes a host pointer to the FW heap. */
#ifndef PVR_TRUSTED_H
#define PVR_TRUSTED_H
#include <stdint.h>
#include <stddef.h>

#define PXK_TD_PACKED __attribute__((packed, aligned(4)))
enum { PXK_TD_FEATURE_VALUES = 32, PXK_TD_MMU_RANGES = 4 };
struct PXK_TD_PACKED pxk_td_boot {
    uint64_t code_va, data_va, core_code_va;
    uint32_t core_code_fw;
    uint64_t core_code_size, core_data_va;
    uint32_t core_data_fw, threads;
};
struct PXK_TD_PACKED pxk_td_features {
    uint64_t errata, features;
    uint32_t values[PXK_TD_FEATURE_VALUES], max_dust_count;
};
struct PXK_TD_PACKED pxk_td_power {
    uint64_t page_catalog, gpu_registers, boot_remap, code_remap, data_remap, trampoline_remap;
    uint32_t device_pa0_valid;
    uint64_t mmu_ranges[PXK_TD_MMU_RANGES];
    struct pxk_td_features features;
};
struct PXK_TD_PACKED pxk_td_image {
    struct pxk_td_boot boot;
    struct pxk_td_power power;
    uint64_t code_pa, data_pa, core_code_pa, core_data_pa;
    uint32_t image_size;
};
/* CPU maps are created in host pages, including when a requested subrange
 * is smaller. Reject even an adjacent byte within a firmware-owned page. */
static inline int pxk_td_cpu_map_permitted(uint64_t heap, uint64_t heap_size, uint64_t pa, uint64_t size,
                                           unsigned shift)
{
    if (!size || shift > 63 || size - 1 > UINT64_MAX - pa)
        return 0;
    if (!heap_size)
        return 1;
    if (heap_size - 1 > UINT64_MAX - heap)
        return 0;
    return ((pa + size - 1) >> shift) < (heap >> shift) || (pa >> shift) > ((heap + heap_size - 1) >> shift);
}
static inline int pxk_td_contains(uint64_t heap, uint64_t heap_size, uint64_t pa, uint64_t size)
{
    return heap_size && size && heap_size - 1 <= UINT64_MAX - heap && pa >= heap && pa - heap < heap_size &&
           size <= heap_size - (pa - heap);
}
/* The wire image starts immediately after this length. Protect the ABI against
 * host alignment changes: the vendor's MTK structs all have four-byte alignment. */
#ifdef __cplusplus
static_assert(sizeof(pxk_td_boot) == 52 && sizeof(pxk_td_power) == 232 && sizeof(pxk_td_image) == 320,
              "initialization ABI");
extern "C" {
#else
_Static_assert(sizeof(struct pxk_td_boot) == 52 && sizeof(struct pxk_td_power) == 232 &&
                   sizeof(struct pxk_td_image) == 320,
               "initialization ABI");
#endif
int pvrgpu_td_image(const struct pxk_td_image *header, const void *firmware);
int pvrgpu_td_params(const struct pxk_td_power *power);
int pvrgpu_td_start(void);
int pvrgpu_td_stop(void);
#ifdef __cplusplus
}
#endif
#endif
