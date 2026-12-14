#include "hakios.mt6895_deferred_probe.h"
#include <string.h>

#define MT6895_MCUSYS_CPUFREQ_L_PA  0x0c53a000ULL
#define MT6895_MCUSYS_CPUFREQ_B_PA  0x0c53c000ULL
#define MT6895_DISP_C3D_ABSENT_PA   0x14008000ULL
#define HAKIOS_MAX_SAFE_MAP_SIZE    0x10000U

typedef struct { uint64_t base; size_t max_size; } hakios_mmio_range_t;

static const hakios_mmio_range_t kAllowedRanges[] = {
    { MT6895_EFUSE_BASE_PA,       0x1000U },
    { MT6895_LVTS_AP_BASE,        0x1000U },
    { MT6895_LVTS_MCU_BASE,       0x1000U },
    { MT6895_SPMI_PMIF_PA,        0x1000U },
    { MT6895_SPMI_MST_PA,         0x1000U },
    { MT6895_MCUSYS_CPUFREQ_L_PA, 0x1000U },
    { MT6895_MCUSYS_CPUFREQ_B_PA, 0x1000U },
};

bool hakios_mt6895_mmio_pa_allowed(uint64_t pa, size_t size) {
    if (size == 0 || size > HAKIOS_MAX_SAFE_MAP_SIZE) return false;
    if (pa == MT6895_DISP_C3D_ABSENT_PA || (pa & 0xFFFULL) != 0) return false;
    for (size_t i = 0; i < sizeof(kAllowedRanges) / sizeof(kAllowedRanges[0]); i++) {
        if (pa == kAllowedRanges[i].base && size <= kAllowedRanges[i].max_size) return true;
    }
    return false;
}

static hakios_probe_status_t gate_check(hakios_deferred_probe_ctx_t *p,
                                        hakios_subsys_id_t id,
                                        const hakios_mmio_ops_t *ops) {
    if (!p || !ops || !ops->io_map_fn || !ops->mmio_read32_fn) return HAKIOS_PROBE_ERR_BAD_DATA;
    if ((p->opt_in_mask & (1U << id)) == 0U) {
        p->diag[id].status = HAKIOS_PROBE_DISABLED;
        return HAKIOS_PROBE_DISABLED;
    }
    if (p->diag[id].quarantined) {
        p->diag[id].status = HAKIOS_PROBE_QUARANTINED;
        return HAKIOS_PROBE_QUARANTINED;
    }
    if (p->stage < HAKIOS_BOOT_STAGE_IOKIT_READY) {
        p->diag[id].status = HAKIOS_PROBE_DEFERRED;
        return HAKIOS_PROBE_DEFERRED;
    }
    p->diag[id].attempts++;
    return HAKIOS_PROBE_OK;
}

static hakios_probe_status_t quarantine(hakios_deferred_probe_ctx_t *p,
                                        hakios_subsys_id_t id,
                                        hakios_probe_status_t reason,
                                        uint64_t pa) {
    p->diag[id].faults++;
    p->diag[id].quarantined = true;
    p->diag[id].status = reason;
    p->diag[id].last_pa = pa;
    return reason;
}

void hakios_mt6895_deferred_init(hakios_deferred_probe_ctx_t *p, uint32_t opt_in_mask) {
    if (!p) return;
    memset(p, 0, sizeof(*p));
    p->stage = HAKIOS_BOOT_STAGE_EARLY;
    p->opt_in_mask = opt_in_mask;
    p->socinfo.sku = MT6895_SKU_D8100;
    p->socinfo.marketing_name = "MT6895 (Fallback Default)";
    p->socinfo.big_max_mhz = 2850U;
    p->socinfo.little_max_mhz = 2000U;
    p->socinfo.reset_reason = "DEFERRED_FALLBACK";
    mt6895_thermal_state_init(&p->thermal, MT6895_LVTS_GOLDEN_DEFAULT_C);
    p->cpufreq_little_khz = 2000000U;
    p->cpufreq_big_khz = 2850000U;
}

void hakios_mt6895_deferred_set_stage(hakios_deferred_probe_ctx_t *p, hakios_boot_stage_t stage) {
    if (p && stage > p->stage) p->stage = stage;
}

hakios_probe_status_t hakios_mt6895_probe_socinfo_safe(hakios_deferred_probe_ctx_t *p,
                                                       const hakios_mmio_ops_t *ops) {
    hakios_probe_status_t g = gate_check(p, HAKIOS_SUBSYS_SOCINFO, ops);
    if (g != HAKIOS_PROBE_OK) return g;
    if (!hakios_mt6895_mmio_pa_allowed(MT6895_EFUSE_BASE_PA, 0x1000U))
        return quarantine(p, HAKIOS_SUBSYS_SOCINFO, HAKIOS_PROBE_ERR_MMIO_DENY, MT6895_EFUSE_BASE_PA);
    void *va = ops->io_map_fn(MT6895_EFUSE_BASE_PA, 0x1000U, ops->ctx);
    if (!va) return quarantine(p, HAKIOS_SUBSYS_SOCINFO, HAKIOS_PROBE_ERR_MAP_FAIL, MT6895_EFUSE_BASE_PA);
    uint32_t seg = 0;
    bool ok = ops->mmio_read32_fn(va, MT6895_EFUSE_SEGMENT_OFF, &seg, ops->ctx);
    if (ops->io_unmap_fn) ops->io_unmap_fn(va, 0x1000U, ops->ctx);
    if (!ok || seg == 0xFFFFFFFFU)
        return quarantine(p, HAKIOS_SUBSYS_SOCINFO, HAKIOS_PROBE_ERR_BUS_FAULT, MT6895_EFUSE_BASE_PA);
    hakios_mt6895_decode_socinfo(seg, MT6363_CHIP_ID, MT6368_CHIP_ID, 0x0001U, &p->socinfo);
    p->diag[HAKIOS_SUBSYS_SOCINFO].status = HAKIOS_PROBE_OK;
    p->diag[HAKIOS_SUBSYS_SOCINFO].last_pa = MT6895_EFUSE_BASE_PA;
    return HAKIOS_PROBE_OK;
}

hakios_probe_status_t hakios_mt6895_probe_thermal_safe(hakios_deferred_probe_ctx_t *p,
                                                       const hakios_mmio_ops_t *ops) {
    hakios_probe_status_t g = gate_check(p, HAKIOS_SUBSYS_THERMAL, ops);
    if (g != HAKIOS_PROBE_OK) return g;
    if (!hakios_mt6895_mmio_pa_allowed(MT6895_LVTS_MCU_BASE, MT6895_LVTS_MMIO_SIZE))
        return quarantine(p, HAKIOS_SUBSYS_THERMAL, HAKIOS_PROBE_ERR_MMIO_DENY, MT6895_LVTS_MCU_BASE);
    void *va = ops->io_map_fn(MT6895_LVTS_MCU_BASE, MT6895_LVTS_MMIO_SIZE, ops->ctx);
    if (!va) return quarantine(p, HAKIOS_SUBSYS_THERMAL, HAKIOS_PROBE_ERR_MAP_FAIL, MT6895_LVTS_MCU_BASE);
    const mt6895_lvts_sensor_desc_t *s0 = mt6895_lvts_get_sensor(0);
    uint32_t raw = 0;
    bool ok = s0 && ops->mmio_read32_fn(va, s0->msr_off, &raw, ops->ctx);
    if (ops->io_unmap_fn) ops->io_unmap_fn(va, MT6895_LVTS_MMIO_SIZE, ops->ctx);
    if (!ok || raw == 0xFFFFFFFFU || raw == 0U)
        return quarantine(p, HAKIOS_SUBSYS_THERMAL, HAKIOS_PROBE_ERR_BUS_FAULT, MT6895_LVTS_MCU_BASE);
    bool valid = false;
    int32_t mc = mt6895_lvts_raw_to_mc(raw, p->thermal.count_r[0], p->thermal.golden_temp_c, &valid);
    if (!valid || mc < -40000 || mc > 140000)
        return quarantine(p, HAKIOS_SUBSYS_THERMAL, HAKIOS_PROBE_ERR_BAD_DATA, MT6895_LVTS_MCU_BASE);
    p->thermal.last_temp_mc[0] = mc;
    p->thermal.max_cpu_mc = mc;
    mt6895_thermal_eval_throttle(&p->thermal, mc);
    p->diag[HAKIOS_SUBSYS_THERMAL].status = HAKIOS_PROBE_OK;
    p->diag[HAKIOS_SUBSYS_THERMAL].last_pa = MT6895_LVTS_MCU_BASE;
    return HAKIOS_PROBE_OK;
}

hakios_probe_status_t hakios_mt6895_probe_cpufreq_safe(hakios_deferred_probe_ctx_t *p,
                                                       const hakios_mmio_ops_t *ops) {
    hakios_probe_status_t g = gate_check(p, HAKIOS_SUBSYS_CPUFREQ, ops);
    if (g != HAKIOS_PROBE_OK) return g;
    if (!hakios_mt6895_mmio_pa_allowed(MT6895_MCUSYS_CPUFREQ_B_PA, 0x1000U))
        return quarantine(p, HAKIOS_SUBSYS_CPUFREQ, HAKIOS_PROBE_ERR_MMIO_DENY, MT6895_MCUSYS_CPUFREQ_B_PA);
    void *va = ops->io_map_fn(MT6895_MCUSYS_CPUFREQ_B_PA, 0x1000U, ops->ctx);
    if (!va) return quarantine(p, HAKIOS_SUBSYS_CPUFREQ, HAKIOS_PROBE_ERR_MAP_FAIL, MT6895_MCUSYS_CPUFREQ_B_PA);
    uint32_t pll_word = 0;
    bool ok = ops->mmio_read32_fn(va, 0x008U, &pll_word, ops->ctx);
    if (ops->io_unmap_fn) ops->io_unmap_fn(va, 0x1000U, ops->ctx);
    if (!ok || pll_word == 0xFFFFFFFFU || pll_word == 0U)
        return quarantine(p, HAKIOS_SUBSYS_CPUFREQ, HAKIOS_PROBE_ERR_BUS_FAULT, MT6895_MCUSYS_CPUFREQ_B_PA);
    if (pll_word < 500000U || pll_word > 2850000U)
        return quarantine(p, HAKIOS_SUBSYS_CPUFREQ, HAKIOS_PROBE_ERR_BAD_DATA, MT6895_MCUSYS_CPUFREQ_B_PA);
    p->cpufreq_big_khz = pll_word;
    p->diag[HAKIOS_SUBSYS_CPUFREQ].status = HAKIOS_PROBE_OK;
    p->diag[HAKIOS_SUBSYS_CPUFREQ].last_pa = MT6895_MCUSYS_CPUFREQ_B_PA;
    return HAKIOS_PROBE_OK;
}

#if defined(KERNEL) || defined(MACH_KERNEL_PRIVATE)
#include <libkern/libkern.h>
#include <mach/vm_types.h>
#include <sys/sysctl.h>

extern vm_offset_t ml_io_map(vm_offset_t, vm_size_t);

static void *
deferred_live_io_map(uint64_t pa, size_t size, void *ctx __unused)
{
    static vm_offset_t ef_va, lvts_mcu_va;
    if (size != 0x1000U) {
        return NULL;
    }
    if (pa == MT6895_EFUSE_BASE_PA) {
        if (!ef_va) ef_va = ml_io_map((vm_offset_t)pa, size);
        return (void *)ef_va;
    }
    if (pa == MT6895_LVTS_MCU_BASE) {
        if (!lvts_mcu_va) lvts_mcu_va = ml_io_map((vm_offset_t)pa, size);
        return (void *)lvts_mcu_va;
    }
    /* Strict whitelist: never map unverified MMIO on live silicon. */
    return NULL;
}

static bool
deferred_live_read32(void *va, uint32_t off, uint32_t *val_out, void *ctx __unused)
{
    if (!va || !val_out || (off & 3U) != 0U || off >= 0x1000U) {
        return false;
    }
    *val_out = *(const volatile uint32_t *)((const uint8_t *)va + off);
    return true;
}

static void *
deferred_fault_map(uint64_t pa __unused, size_t size __unused, void *ctx __unused)
{
    return (void *)(uintptr_t)0x1000U;
}

static bool
deferred_fault_read32(void *va __unused, uint32_t off __unused, uint32_t *val_out, void *ctx __unused)
{
    if (val_out) *val_out = 0xFFFFFFFFU;
    return false;
}

static int
deferred_probe_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    static hakios_deferred_probe_ctx_t ctx;
    static bool initialized;

    bool c3d_blocked = !hakios_mt6895_mmio_pa_allowed(MT6895_DISP_C3D_ABSENT_PA, 0x1000U);
    bool efuse_ok = hakios_mt6895_mmio_pa_allowed(MT6895_EFUSE_BASE_PA, 0x1000U);

    /* Never unmap io_submap KMA_PERMANENT cached mappings (io_unmap_fn = NULL). */
    const hakios_mmio_ops_t live_ops = {
        .io_map_fn = deferred_live_io_map,
        .io_unmap_fn = NULL,
        .mmio_read32_fn = deferred_live_read32,
        .ctx = NULL,
    };

    bool early_def = false;
    if (!initialized) {
        hakios_mt6895_deferred_init(&ctx, HAKIOS_PROBE_MASK_SOCINFO | HAKIOS_PROBE_MASK_THERMAL);
        early_def = (hakios_mt6895_probe_socinfo_safe(&ctx, &live_ops) == HAKIOS_PROBE_DEFERRED);
        hakios_mt6895_deferred_set_stage(&ctx, HAKIOS_BOOT_STAGE_IOKIT_READY);
        initialized = true;
    } else {
        early_def = true;
    }

    hakios_probe_status_t st_soc = hakios_mt6895_probe_socinfo_safe(&ctx, &live_ops);
    hakios_probe_status_t st_thm = hakios_mt6895_probe_thermal_safe(&ctx, &live_ops);
    hakios_probe_status_t st_cpu = hakios_mt6895_probe_cpufreq_safe(&ctx, &live_ops);

    /* Synthetic fault-isolation check on a local stack context (0 MMIO). */
    hakios_deferred_probe_ctx_t iso;
    hakios_mt6895_deferred_init(&iso, HAKIOS_PROBE_MASK_ALL);
    hakios_mt6895_deferred_set_stage(&iso, HAKIOS_BOOT_STAGE_IOKIT_READY);
    const hakios_mmio_ops_t fault_ops = {
        .io_map_fn = deferred_fault_map,
        .io_unmap_fn = NULL,
        .mmio_read32_fn = deferred_fault_read32,
        .ctx = NULL,
    };
    hakios_probe_status_t f1 = hakios_mt6895_probe_thermal_safe(&iso, &fault_ops);
    hakios_probe_status_t f2 = hakios_mt6895_probe_thermal_safe(&iso, &fault_ops);
    bool q_iso = (f1 == HAKIOS_PROBE_ERR_BUS_FAULT && f2 == HAKIOS_PROBE_QUARANTINED &&
                  iso.diag[HAKIOS_SUBSYS_THERMAL].quarantined &&
                  !iso.diag[HAKIOS_SUBSYS_SOCINFO].quarantined);

    char buf[384];
    snprintf(buf, sizeof(buf),
        "deferred_probe: stage=%d c3d_blocked=%d efuse_allow=%d early_def=%d "
        "soc=(st=%d sku=%d name=%s) thm=(st=%d mc=%d thr=%d) cpu=(st=%d optin=0) q_iso=%d",
        (int)ctx.stage, (int)c3d_blocked, (int)efuse_ok, (int)early_def,
        (int)st_soc, (int)ctx.socinfo.sku, ctx.socinfo.marketing_name ? ctx.socinfo.marketing_name : "?",
        (int)st_thm, ctx.thermal.last_temp_mc[0], (int)ctx.thermal.level,
        (int)st_cpu, (int)q_iso);
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios, OID_AUTO, deferred_probe, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, deferred_probe_sysctl, "A", "MT6895 IOKIT_READY deferred probe & quarantine telemetry");
#endif
