#include "hakios.mt6895_iommu_m4u.h"
#include <stddef.h>

int mt6895_iommu_encode_pte4k(uint64_t phys_addr, bool writable, uint32_t *out_pte) {
    if (!out_pte) return -1;
    if ((phys_addr & 0xFFFULL) != 0ULL) return -2;
    if (phys_addr > MT6895_IOMMU_PA_MASK) return -3;
    uint32_t pte = (uint32_t)(phys_addr & 0xFFFFF000ULL) | MT6895_PTE_TYPE_SMALL;
    if ((phys_addr >> 32) & 1ULL) pte |= MT6895_PTE_BIT32;
    if ((phys_addr >> 33) & 1ULL) pte |= MT6895_PTE_BIT33;
    if (!writable) pte |= (1U << 5); /* AP[2]=1 -> read-only */
    *out_pte = pte;
    return 0;
}

int mt6895_iommu_decode_pte4k(uint32_t pte, uint64_t *out_phys, bool *out_writable) {
    if (!out_phys || (pte & 0x3U) != MT6895_PTE_TYPE_SMALL) return -1;
    uint64_t pa = (uint64_t)(pte & 0xFFFFF000U);
    if (pte & MT6895_PTE_BIT32) pa |= (1ULL << 32);
    if (pte & MT6895_PTE_BIT33) pa |= (1ULL << 33);
    *out_phys = pa;
    if (out_writable) *out_writable = ((pte & (1U << 5)) == 0U);
    return 0;
}

uint32_t mt6895_iommu_make_port_id(uint32_t larb_id, uint32_t port_id) {
    return ((larb_id & 0x1FU) << 5) | (port_id & 0x1FU);
}

void mt6895_iommu_decode_fault(uint32_t reg_fault_id, uint32_t reg_fault_va, uint32_t reg_fault_st, mt6895_iommu_fault_t *out) {
    if (!out) return;
    out->larb_id = (reg_fault_id >> 7) & 0x1FU;
    out->port_id = (reg_fault_id >> 2) & 0x1FU;
    uint64_t hi = (uint64_t)(reg_fault_va & 0x3U) << 32;
    out->fault_iova = hi | (uint64_t)(reg_fault_va & 0xFFFFF000U);
    out->is_write = ((reg_fault_st & 0x1U) != 0U);
}

#ifdef KERNEL
#include <sys/types.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <string.h>
#include <vm/vm_kern.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);

static int
iommu_m4u_sysctl SYSCTL_HANDLER_ARGS
{
    (void)oidp; (void)arg1; (void)arg2;
    uint32_t pte_rw = 0u, pte_ro = 0u, pte_bad = 0u;
    uint64_t pa_rw = 0ull, pa_ro = 0ull;
    bool wr_rw = false, wr_ro = true;
    int e1 = mt6895_iommu_encode_pte4k(0x245678000ull, true, &pte_rw);
    int d1 = mt6895_iommu_decode_pte4k(pte_rw, &pa_rw, &wr_rw);
    int e2 = mt6895_iommu_encode_pte4k(0x312345000ull, false, &pte_ro);
    int d2 = mt6895_iommu_decode_pte4k(pte_ro, &pa_ro, &wr_ro);
    int e_unalign = mt6895_iommu_encode_pte4k(0x1000400ull, true, &pte_bad);
    int e_over34  = mt6895_iommu_encode_pte4k(0x400000000ull, true, &pte_bad);
    uint32_t pid = mt6895_iommu_make_port_id(4u, 3u);
    mt6895_iommu_fault_t flt;
    mt6895_iommu_decode_fault((4u << 7) | (3u << 2), 0x50004001u, 1u, &flt);

    /* Strictly RO live PT_BASE check for DISP (0x1e802000) & INFRA/MDP (0x1e810000) after SPM+CG gates. */
    static vm_offset_t spm_va, mmi_va, mmu0_va, mmu1_va;
    if (!spm_va)  spm_va  = ml_io_map(0x1c001000ull, 0x1000u);
    if (!mmi_va)  mmi_va  = ml_io_map(0x1e800000ull, 0x1000u);
    if (!mmu0_va) mmu0_va = ml_io_map((vm_offset_t)MT6895_IOMMU0_DISP_BASE, 0x1000u);
    if (!mmu1_va) mmu1_va = ml_io_map((vm_offset_t)MT6895_IOMMU1_INFRA_BASE, 0x1000u);
    uint32_t pt0 = 0u, pt1 = 0u;
    bool hw_ok = false;
    if (spm_va && mmi_va && mmu0_va && mmu1_va) {
        uint32_t f34 = *(const volatile uint32_t *)(spm_va + 0xf34u);
        uint32_t f38 = *(const volatile uint32_t *)(spm_va + 0xf38u);
        uint32_t cg0 = *(const volatile uint32_t *)(mmi_va + 0x100u);
        if (((f34 & f38) & (1u << 27)) != 0u && (cg0 & (1u << 2)) == 0u) {
            pt0 = *(const volatile uint32_t *)(mmu0_va + 0x000u);
            pt1 = *(const volatile uint32_t *)(mmu1_va + 0x000u);
            hw_ok = true;
        }
    }

    bool ok = (e1 == 0 && d1 == 0 && pa_rw == 0x245678000ull && wr_rw &&
               e2 == 0 && d2 == 0 && pa_ro == 0x312345000ull && !wr_ro &&
               e_unalign == -2 && e_over34 == -3 && pid == ((4u << 5) | 3u) &&
               flt.larb_id == 4u && flt.port_id == 3u && flt.fault_iova == 0x150004000ull && flt.is_write);
    char buf[320];
    snprintf(buf, sizeof(buf),
        "iommu_m4u: ok=%d pte_rt=(0x%llx/rw,0x%llx/ro) err=(%d,%d) pid=0x%x flt=(L%uP%u,0x%llx,w=%d) hw_ro=(ok=%d,pt0=0x%x,pt1=0x%x)",
        (int)ok, (unsigned long long)pa_rw, (unsigned long long)pa_ro,
        e_unalign, e_over34, pid, flt.larb_id, flt.port_id,
        (unsigned long long)flt.fault_iova, (int)flt.is_write, (int)hw_ok, pt0, pt1);
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios, OID_AUTO, iommu_m4u, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, iommu_m4u_sysctl, "A", "MT6895 Wave29 IOMMU/M4U 34-bit PTE codec + RO live PT_BASE");
#endif
