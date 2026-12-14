#include "hakios.mt6895_dvfsrc_smi.h"
#include <stddef.h>

static const uint32_t kOppBwMbps[MT6895_DVFSRC_OPP_COUNT] = {
    1200, 2400, 3600, 5200, 7200, 9600, 12800, 17000, 22000
};
static const uint32_t kOppVcoreUv[MT6895_DVFSRC_OPP_COUNT] = {
    575000, 575000, 600000, 600000, 650000, 650000, 700000, 725000, 750000
};

static void recompute_opp(mt6895_dvfsrc_smi_state_t *st) {
    uint32_t tot = mt6895_dvfsrc_smi_total_mbps(st);
    uint32_t opp = MT6895_DVFSRC_OPP_COUNT - 1U;
    for (uint32_t i = 0; i < MT6895_DVFSRC_OPP_COUNT; i++) {
        if (tot <= kOppBwMbps[i]) {
            opp = i;
            break;
        }
    }
    if (opp < st->min_opp_floor) opp = st->min_opp_floor;
    if (st->client_mbps[MT6895_BW_CLIENT_DISP] > 0 &&
        (st->client_mbps[MT6895_BW_CLIENT_GPU] > 0 || st->client_mbps[MT6895_BW_CLIENT_VDEC] > 0)) {
        /* Never sit at lv=0 when display + GPU/VDEC contend for SMI/EMI */
        if (opp < 4U) opp = 4U;
        st->disp_ultra_en = true;
    }
    if (opp >= MT6895_DVFSRC_OPP_COUNT) opp = MT6895_DVFSRC_OPP_COUNT - 1U;
    st->current_opp = opp;
    st->vcore_uv = kOppVcoreUv[opp];
}

int mt6895_dvfsrc_smi_init(mt6895_dvfsrc_smi_state_t *st) {
    if (!st) return -1;
    st->initialized = true;
    for (int i = 0; i < MT6895_BW_CLIENT_MAX; i++) st->client_mbps[i] = 0;
    st->current_opp = 0;
    st->min_opp_floor = 0;
    st->vcore_uv = kOppVcoreUv[0];
    st->disp_ultra_en = false;
    st->underflow_events = 0;
    return 0;
}

uint32_t mt6895_dvfsrc_smi_total_mbps(const mt6895_dvfsrc_smi_state_t *st) {
    if (!st) return 0;
    uint32_t sum = 0;
    for (int i = 0; i < MT6895_BW_CLIENT_MAX; i++) sum += st->client_mbps[i];
    return sum;
}

int mt6895_dvfsrc_smi_vote_bw(mt6895_dvfsrc_smi_state_t *st, mt6895_bw_client_t client, uint32_t mbps) {
    if (!st || !st->initialized || (uint32_t)client >= MT6895_BW_CLIENT_MAX) return -1;
    st->client_mbps[client] = mbps;
    recompute_opp(st);
    return 0;
}

int mt6895_dvfsrc_smi_audit_disp(mt6895_dvfsrc_smi_state_t *st, uint32_t ovl4_int, uint32_t rdma0_int, uint32_t rdma0_ff) {
    if (!st || !st->initialized) return -1;
    bool underflow = ((ovl4_int & MT6895_OVL_INT_ABNORMAL) != 0U) ||
                     ((rdma0_int & MT6895_RDMA_INT_UNDERFLOW) != 0U) ||
                     (rdma0_ff < MT6895_RDMA_FIFO_LOW_WM);
    if (underflow) {
        st->underflow_events++;
        st->disp_ultra_en = true;
        if (st->min_opp_floor < 6U) st->min_opp_floor = 6U;
        recompute_opp(st);
        return 1;
    }
    return 0;
}

#ifdef KERNEL
#include <sys/types.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <string.h>
#include <vm/vm_kern.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);

static int
dvfsrc_smi_sysctl SYSCTL_HANDLER_ARGS
{
    (void)oidp; (void)arg1; (void)arg2;
    mt6895_dvfsrc_smi_state_t st;
    int r0 = mt6895_dvfsrc_smi_init(&st);
    int r1 = mt6895_dvfsrc_smi_vote_bw(&st, MT6895_BW_CLIENT_DISP, 3200u);
    int r2 = mt6895_dvfsrc_smi_vote_bw(&st, MT6895_BW_CLIENT_GPU, 6000u);
    uint32_t opp_pre = st.current_opp;
    bool ultra_pre = st.disp_ultra_en;
    int r3 = mt6895_dvfsrc_smi_audit_disp(&st, 0x007fc037u, 0x00000177u, 0x4ddu);
    uint32_t opp_post = st.current_opp;
    uint32_t tot_mbps = mt6895_dvfsrc_smi_total_mbps(&st);

    /* Strictly RO live DVFSRC check (0x1c00f000): raw lvl=0x0 is MT6895 OPP 26 (6400MHz MAX). */
    static vm_offset_t dvf_va;
    if (!dvf_va) {
        dvf_va = ml_io_map((vm_offset_t)MT6895_DVFSRC_BASE, 0x1000u);
    }
    uint32_t bc = 0u, req_r = 0u, hrt = 0u, lv = 0u;
    int hw_opp = -1;
    if (dvf_va) {
        bc    = *(const volatile uint32_t *)(dvf_va + 0x000u);
        req_r = *(const volatile uint32_t *)(dvf_va + 0x018u);
        hrt   = *(const volatile uint32_t *)(dvf_va + 0x20cu);
        lv    = *(const volatile uint32_t *)(dvf_va + 0x5f0u);
        uint32_t raw = lv & 0x3fu;
        hw_opp = (raw < 27u) ? (int)(26u - raw) : 0;
    }

    bool ok = (r0 == 0 && r1 == 0 && r2 == 0 && r3 == 1 &&
               ultra_pre && st.disp_ultra_en && opp_post >= 6u &&
               st.underflow_events == 1u && tot_mbps == 9200u);
    char buf[384];
    snprintf(buf, sizeof(buf),
        "dvfsrc_smi: ok=%d model(tot=%uMB/s opp=%u->%u floor=%u vcore=%uuV ultra=%d uev=%u) "
        "hw_ro(bc=0x%x req=0x%x hrt=%u lv=0x%x hw_opp=%d[26=max6400MHz])",
        (int)ok, tot_mbps, opp_pre, opp_post, st.min_opp_floor, st.vcore_uv,
        (int)st.disp_ultra_en, st.underflow_events, bc, req_r, hrt, lv, hw_opp);
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios, OID_AUTO, dvfsrc_smi, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, dvfsrc_smi_sysctl, "A", "MT6895 Wave27 DVFSRC/SMI model self-test + RO live HW OPP");
#endif
