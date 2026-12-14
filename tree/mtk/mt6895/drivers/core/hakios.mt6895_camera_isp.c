#include "hakios.mt6895_camera_isp.h"
#include <string.h>

static const hakios_cam_sensor_desc_t kXagaSensors[] = {
    { HAKIOS_CAM_SLOT_MAIN,  "xagas5khm2_mipi_raw",  0x1AD2U, 0x10U, 4U, 0U, 4000U, 3000U },
    { HAKIOS_CAM_SLOT_MAIN,  "xagas5kgw1_mipi_raw",  0x0971U, 0x10U, 4U, 0U, 4624U, 3472U },
    { HAKIOS_CAM_SLOT_FRONT, "xagaov16a1_mipi_raw",  0x5616U, 0x36U, 4U, 1U, 2328U, 1748U },
    { HAKIOS_CAM_SLOT_UW,    "xagas5k4h7_mipi_raw",  0x487BU, 0x10U, 4U, 2U, 3264U, 2448U },
    { HAKIOS_CAM_SLOT_MACRO, "xagagc02m1_mipi_raw",  0x02E0U, 0x37U, 1U, 3U, 1600U, 1200U },
    { HAKIOS_CAM_SLOT_MACRO, "xagaov02b10_mipi_raw", 0x002BU, 0x3CU, 1U, 3U, 1600U, 1200U },
};

const hakios_cam_sensor_desc_t *hakios_mt6895_cam_get_desc(hakios_cam_slot_t slot, uint16_t chip_id) {
    for (size_t i = 0; i < sizeof(kXagaSensors) / sizeof(kXagaSensors[0]); i++) {
        if (kXagaSensors[i].slot == slot && kXagaSensors[i].chip_id == chip_id) {
            return &kXagaSensors[i];
        }
    }
    return NULL;
}

/* MIPI RAW10 packed (4 pixels = 5 bytes), 16-byte DMA aligned */
uint32_t hakios_mt6895_cam_raw10_stride(uint32_t width_px) {
    uint32_t raw_bytes = ((width_px + 3U) / 4U) * 5U;
    return (raw_bytes + 15U) & ~15U;
}

void hakios_mt6895_cam_power_down(hakios_cam_slot_t slot, const hakios_cam_ops_t *ops, hakios_cam_state_t *st) {
    if (!ops || !ops->rail_set_fn || !st) return;
    for (int r = HAKIOS_CAM_RAIL_COUNT - 1; r >= 0; r--) {
        if (st->active_rails_mask & (1U << r)) {
            ops->rail_set_fn(slot, (hakios_cam_rail_t)r, false, ops->ctx);
            st->active_rails_mask &= ~(1U << r);
        }
    }
    st->powered = false;
}

bool hakios_mt6895_cam_probe_slot(hakios_cam_slot_t slot, const hakios_cam_ops_t *ops, hakios_cam_state_t *st) {
    if (!ops || !ops->rail_set_fn || !ops->i2c_read16_fn || !st || slot >= HAKIOS_CAM_SLOT_COUNT) return false;
    memset(st, 0, sizeof(*st));

    /* Strict power-up sequence: AVDD -> DVDD -> DOVDD -> MCLK -> XSHUTDOWN */
    for (int r = 0; r < HAKIOS_CAM_RAIL_COUNT; r++) {
        if (!ops->rail_set_fn(slot, (hakios_cam_rail_t)r, true, ops->ctx)) {
            hakios_mt6895_cam_power_down(slot, ops, st);
            return false;
        }
        st->active_rails_mask |= (1U << r);
    }
    st->powered = true;

    for (size_t i = 0; i < sizeof(kXagaSensors) / sizeof(kXagaSensors[0]); i++) {
        if (kXagaSensors[i].slot != slot) continue;
        uint16_t id = 0;
        if (ops->i2c_read16_fn(slot, kXagaSensors[i].i2c_addr_7b, 0x0000U, &id, ops->ctx) &&
            id == kXagaSensors[i].chip_id) {
            st->detected_chip_id = id;
            st->seninf_mux = kXagaSensors[i].seninf_mux;
            st->csi_lanes = kXagaSensors[i].csi_lanes;
            st->raw10_stride_bytes = hakios_mt6895_cam_raw10_stride(kXagaSensors[i].preview_w);
            return true;
        }
    }
    /* No matching sensor -> reverse power-down so rails never leak */
    hakios_mt6895_cam_power_down(slot, ops, st);
    return false;
}

#if defined(KERNEL) || defined(MACH_KERNEL_PRIVATE)
#include <libkern/libkern.h>
#include <sys/sysctl.h>

struct cam_selftest_ctx {
    int fail_rail;
    bool nack_i2c;
    uint16_t sim_chip_id;
    int on_seq[HAKIOS_CAM_RAIL_COUNT];
    int on_cnt;
    int off_seq[HAKIOS_CAM_RAIL_COUNT];
    int off_cnt;
};

static bool
cam_st_rail_set(hakios_cam_slot_t slot __unused, hakios_cam_rail_t rail, bool on, void *ctx)
{
    struct cam_selftest_ctx *c = (struct cam_selftest_ctx *)ctx;
    if (on) {
        if ((int)rail == c->fail_rail) {
            return false;
        }
        if (c->on_cnt < HAKIOS_CAM_RAIL_COUNT) {
            c->on_seq[c->on_cnt++] = (int)rail;
        }
    } else {
        if (c->off_cnt < HAKIOS_CAM_RAIL_COUNT) {
            c->off_seq[c->off_cnt++] = (int)rail;
        }
    }
    return true;
}

static bool
cam_st_i2c_read16(hakios_cam_slot_t slot __unused, uint8_t addr7 __unused, uint16_t reg __unused,
                  uint16_t *val, void *ctx)
{
    struct cam_selftest_ctx *c = (struct cam_selftest_ctx *)ctx;
    if (c->nack_i2c) {
        return false;
    }
    *val = c->sim_chip_id;
    return true;
}

static int
camera_isp_sysctl SYSCTL_HANDLER_ARGS
{
    (void)oidp; (void)arg1; (void)arg2;
    /* 1. RAW10 16B-aligned DMA stride check across all xaga sensor widths */
    uint32_t s_hm2  = hakios_mt6895_cam_raw10_stride(4000U); /* 5008 */
    uint32_t s_gw1  = hakios_mt6895_cam_raw10_stride(4624U); /* 5792 */
    uint32_t s_ov16 = hakios_mt6895_cam_raw10_stride(2328U); /* 2912 */
    uint32_t s_4h7  = hakios_mt6895_cam_raw10_stride(3264U); /* 4080 */
    uint32_t s_gc02 = hakios_mt6895_cam_raw10_stride(1600U); /* 2000 */
    bool stride_ok = (s_hm2 == 5008U && s_gw1 == 5792U && s_ov16 == 2912U &&
                      s_4h7 == 4080U && s_gc02 == 2000U &&
                      (s_hm2 & 15U) == 0U && (s_gw1 & 15U) == 0U);

    /* 2. Probe all 4 xaga camera slots + strict AVDD->XSHUTDOWN & LIFO power-down */
    static const uint16_t kIds[4] = { 0x1AD2U, 0x5616U, 0x487BU, 0x02E0U };
    bool slots_ok = true;
    for (int sl = 0; sl < HAKIOS_CAM_SLOT_COUNT; sl++) {
        struct cam_selftest_ctx sc;
        memset(&sc, 0, sizeof(sc));
        sc.fail_rail = -1;
        sc.sim_chip_id = kIds[sl];
        hakios_cam_ops_t ops = { cam_st_rail_set, cam_st_i2c_read16, &sc };
        hakios_cam_state_t st;
        bool p = hakios_mt6895_cam_probe_slot((hakios_cam_slot_t)sl, &ops, &st);
        hakios_mt6895_cam_power_down((hakios_cam_slot_t)sl, &ops, &st);
        if (!p || st.detected_chip_id != kIds[sl] || st.powered || st.active_rails_mask != 0U ||
            sc.on_cnt != 5 || sc.off_cnt != 5 ||
            sc.on_seq[0] != HAKIOS_CAM_RAIL_AVDD || sc.on_seq[4] != HAKIOS_CAM_RAIL_XSHUTDOWN ||
            sc.off_seq[0] != HAKIOS_CAM_RAIL_XSHUTDOWN || sc.off_seq[4] != HAKIOS_CAM_RAIL_AVDD) {
            slots_ok = false;
        }
    }

    /* 3. Mid-rail fault (MCLK fail -> DOVDD,DVDD,AVDD LIFO rollback) & I2C NACK zero-leak */
    struct cam_selftest_ctx sc_rf, sc_nk;
    memset(&sc_rf, 0, sizeof(sc_rf));
    sc_rf.fail_rail = HAKIOS_CAM_RAIL_MCLK;
    hakios_cam_ops_t ops_rf = { cam_st_rail_set, cam_st_i2c_read16, &sc_rf };
    hakios_cam_state_t st_rf;
    bool p_rf = hakios_mt6895_cam_probe_slot(HAKIOS_CAM_SLOT_MAIN, &ops_rf, &st_rf);
    bool rf_ok = (!p_rf && !st_rf.powered && st_rf.active_rails_mask == 0U &&
                  sc_rf.on_cnt == 3 && sc_rf.off_cnt == 3 &&
                  sc_rf.off_seq[0] == HAKIOS_CAM_RAIL_DOVDD &&
                  sc_rf.off_seq[2] == HAKIOS_CAM_RAIL_AVDD);

    memset(&sc_nk, 0, sizeof(sc_nk));
    sc_nk.fail_rail = -1;
    sc_nk.nack_i2c = true;
    hakios_cam_ops_t ops_nk = { cam_st_rail_set, cam_st_i2c_read16, &sc_nk };
    hakios_cam_state_t st_nk;
    bool p_nk = hakios_mt6895_cam_probe_slot(HAKIOS_CAM_SLOT_FRONT, &ops_nk, &st_nk);
    bool nk_ok = (!p_nk && !st_nk.powered && st_nk.active_rails_mask == 0U &&
                  sc_nk.on_cnt == 5 && sc_nk.off_cnt == 5);

    bool all_ok = stride_ok && slots_ok && rf_ok && nk_ok;
    char buf[384];
    snprintf(buf, sizeof(buf),
        "camera_isp: ok=%d stride_ok=%d (%u,%u,%u,%u,%u) slots_ok=%d "
        "rail_fault_rb=%d nack_rb=%d seninf=0x%llx csi=0x%llx",
        (int)all_ok, (int)stride_ok, s_hm2, s_gw1, s_ov16, s_4h7, s_gc02,
        (int)slots_ok, (int)rf_ok, (int)nk_ok,
        (unsigned long long)MT6895_SENINF_TOP_PA,
        (unsigned long long)MT6895_CSI_RX_PA);
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios, OID_AUTO, camera_isp, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, camera_isp_sysctl, "A", "MT6895 SENINF/CSI-RX 4-slot camera power/RAW10 self-test");
#endif
