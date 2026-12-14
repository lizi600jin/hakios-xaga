#ifndef HAKIOS_MT6895_IOMMU_M4U_H
#define HAKIOS_MT6895_IOMMU_M4U_H
#include <stdint.h>
#include <stdbool.h>

#define MT6895_IOMMU0_DISP_BASE  0x1E802000ULL
#define MT6895_IOMMU1_INFRA_BASE 0x1E810000ULL
#define MT6895_IOMMU2_VDEC_BASE  0x19010000ULL
#define MT6895_IOMMU3_CAM_BASE   0x19015000ULL
#define MT6895_IOMMU_PA_MASK     ((1ULL << 34) - 1ULL)

#define MT6895_PTE_TYPE_SMALL    0x2U
#define MT6895_PTE_BIT32         (1U << 9)
#define MT6895_PTE_BIT33         (1U << 4)
#define MT6895_PTE_WRITEABLE     (1U << 1)

typedef struct {
    uint32_t larb_id;
    uint32_t port_id;
    uint64_t fault_iova;
    bool is_write;
} mt6895_iommu_fault_t;

int mt6895_iommu_encode_pte4k(uint64_t phys_addr, bool writable, uint32_t *out_pte);
int mt6895_iommu_decode_pte4k(uint32_t pte, uint64_t *out_phys, bool *out_writable);
uint32_t mt6895_iommu_make_port_id(uint32_t larb_id, uint32_t port_id);
void mt6895_iommu_decode_fault(uint32_t reg_fault_id, uint32_t reg_fault_va, uint32_t reg_fault_st, mt6895_iommu_fault_t *out);
#endif
