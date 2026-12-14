#include "hakios.mt6895_cmdq_gce.h"
#include <stddef.h>

static int append_inst(mt6895_cmdq_pkt_t *pkt, uint64_t word) {
    if (!pkt || pkt->finalized || pkt->count >= MT6895_GCE_MAX_INST) return -1;
    pkt->inst[pkt->count++] = word;
    return 0;
}

int mt6895_cmdq_pkt_init(mt6895_cmdq_pkt_t *pkt) {
    if (!pkt) return -1;
    pkt->count = 0;
    pkt->finalized = false;
    return 0;
}

int mt6895_cmdq_pkt_wfe(mt6895_cmdq_pkt_t *pkt, uint16_t event_id, bool clear_ev) {
    uint64_t arg_b = ((uint64_t)1U << 15) | ((uint64_t)(clear_ev ? 1U : 0U) << 31) | ((uint64_t)1U << 16);
    uint64_t hi = ((uint64_t)MT6895_CMDQ_OP_WFE << 56) | ((uint64_t)(event_id & 0x3FFU) << 32);
    return append_inst(pkt, hi | (arg_b & 0xFFFFFFFFULL));
}

int mt6895_cmdq_pkt_write(mt6895_cmdq_pkt_t *pkt, uint8_t subsys, uint16_t offset, uint32_t value, uint32_t mask) {
    if (mask != 0xFFFFFFFFU) {
        uint64_t m_inst = ((uint64_t)MT6895_CMDQ_OP_MASK << 56) | (uint64_t)(~mask);
        if (append_inst(pkt, m_inst) != 0) return -1;
    }
    uint64_t w_inst = ((uint64_t)MT6895_CMDQ_OP_WRITE << 56) |
                      ((uint64_t)(subsys & 0x1FU) << 48) |
                      ((uint64_t)offset << 32) | (uint64_t)value;
    return append_inst(pkt, w_inst);
}

int mt6895_cmdq_pkt_finalize(mt6895_cmdq_pkt_t *pkt) {
    if (!pkt || pkt->finalized || pkt->count + 2U > MT6895_GCE_MAX_INST) return -1;
    /* EOC with IRQ=1 + relative JUMP +8 */
    pkt->inst[pkt->count++] = ((uint64_t)MT6895_CMDQ_OP_EOC << 56) | 1ULL;
    pkt->inst[pkt->count++] = ((uint64_t)MT6895_CMDQ_OP_JUMP << 56) | 8ULL;
    pkt->finalized = true;
    return 0;
}

int mt6895_cmdq_build_dual_ovl_flip(mt6895_cmdq_pkt_t *pkt, uint32_t left_addr, uint32_t right_addr) {
    /* Enforce xaga 540px slice spacing: right_addr == left_addr + 0x870 */
    if (!pkt || right_addr != left_addr + 0x870U) return -2;
    if (mt6895_cmdq_pkt_init(pkt) != 0) return -1;
    if (mt6895_cmdq_pkt_wfe(pkt, MT6895_GCE_EV_DSI0_TE, true) != 0) return -1;
    if (mt6895_cmdq_pkt_write(pkt, MT6895_GCE_SUBSYS_DISP0, 0x4F40U, left_addr, 0xFFFFFFFFU) != 0) return -1;
    if (mt6895_cmdq_pkt_write(pkt, MT6895_GCE_SUBSYS_DISP1, 0x4F40U, right_addr, 0xFFFFFFFFU) != 0) return -1;
    return mt6895_cmdq_pkt_finalize(pkt);
}

#ifdef KERNEL
#include <sys/types.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <string.h>

static int
cmdq_gce_sysctl SYSCTL_HANDLER_ARGS
{
    (void)oidp; (void)arg1; (void)arg2;
    mt6895_cmdq_pkt_t pkt, bad;
    int r_ok = mt6895_cmdq_build_dual_ovl_flip(&pkt, 0xfe14e000u, 0xfe14e870u);
    int r_bad = mt6895_cmdq_build_dual_ovl_flip(&bad, 0xfe14e000u, 0xfe14e000u);
    int r_after = mt6895_cmdq_pkt_wfe(&pkt, MT6895_GCE_EV_DSI0_TE, true);
    bool ops_ok = (r_ok == 0 && pkt.finalized && pkt.count == 5u &&
                   (pkt.inst[0] >> 56) == MT6895_CMDQ_OP_WFE &&
                   (pkt.inst[1] >> 56) == MT6895_CMDQ_OP_WRITE &&
                   (pkt.inst[2] >> 56) == MT6895_CMDQ_OP_WRITE &&
                   (pkt.inst[3] >> 56) == MT6895_CMDQ_OP_EOC &&
                   (pkt.inst[4] >> 56) == MT6895_CMDQ_OP_JUMP);
    bool ok = ops_ok && (r_bad == -2) && (r_after == -1);
    char buf[256];
    snprintf(buf, sizeof(buf),
        "cmdq_gce: ok=%d flip_cnt=%u bad_slice=%d post_fin=%d w0=0x%llx w1=0x%llx w2=0x%llx gce=(0x%llx,0x%llx)",
        (int)ok, pkt.count, r_bad, r_after,
        (unsigned long long)(pkt.count > 0 ? pkt.inst[0] : 0ull),
        (unsigned long long)(pkt.count > 1 ? pkt.inst[1] : 0ull),
        (unsigned long long)(pkt.count > 2 ? pkt.inst[2] : 0ull),
        (unsigned long long)MT6895_GCE0_BASE, (unsigned long long)MT6895_GCE1_BASE);
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios, OID_AUTO, cmdq_gce, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, cmdq_gce_sysctl, "A", "MT6895 Wave28 CMDQ/GCE dual-OVL flip packet self-test");
#endif
