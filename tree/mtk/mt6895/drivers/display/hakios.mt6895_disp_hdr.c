#include "hakios.mt6895_disp_hdr.h"

static const int16_t k_mat_identity[9] = { 2048,0,0, 0,2048,0, 0,0,2048 };
static const int16_t k_mat_bt2020_to_p3[9] = { 2751,-606,-97, -155,2248,-45, -38,-148,2234 };
static const int16_t k_mat_srgb_to_p3[9] = { 1684,364,0, 67,1981,0, 35,149,1864 };

static uint32_t pack_pair_13b(int16_t a, int16_t b) {
    return (((uint32_t)(a & 0x1FFF)) << 16) | ((uint32_t)(b & 0x1FFF));
}

void hakios_disp_hdr_build_plan(hakios_hdr_mode_t mode, uint32_t sdr_nits,
                                uint8_t wp_x, uint8_t wp_y, uint8_t maxlum_code,
                                hakios_disp_hdr_plan_t *out) {
    if (!out) return;
    const int16_t *m = k_mat_identity;
    bool hdr = false;
    out->needs_metal_rpu = false;
    switch (mode) {
        case HAKIOS_HDR_SDR_SRGB: m = k_mat_srgb_to_p3; break;
        case HAKIOS_HDR_SDR_P3:   m = k_mat_identity;   break;
        case HAKIOS_HDR_HDR10_PQ:
        case HAKIOS_HDR_HLG:
        case HAKIOS_HDR_DV_P81:   m = k_mat_bt2020_to_p3; hdr = true; break;
        case HAKIOS_HDR_DV_P5:    m = k_mat_identity;     hdr = true; out->needs_metal_rpu = true; break;
    }
    int32_t g_r = 2048 + ((int32_t)wp_x - 0x7a) * 2;
    int32_t g_b = 2048 + ((int32_t)wp_y - 0x76) * 2;
    if (g_r < 1986) g_r = 1986; else if (g_r > 2110) g_r = 2110;
    if (g_b < 1986) g_b = 1986; else if (g_b > 2110) g_b = 2110;
    int16_t adj[9];
    for (int r = 0; r < 3; r++) {
        int32_t scale = (r == 0) ? g_r : (r == 2 ? g_b : 2048);
        for (int c = 0; c < 3; c++)
            adj[r * 3 + c] = (int16_t)(((int32_t)m[r * 3 + c] * scale) / 2048);
    }
    out->coef_reg[0] = pack_pair_13b(adj[0], adj[1]);
    out->coef_reg[1] = pack_pair_13b(adj[2], adj[3]);
    out->coef_reg[2] = pack_pair_13b(adj[4], adj[5]);
    out->coef_reg[3] = pack_pair_13b(adj[6], adj[7]);
    out->coef_reg[4] = pack_pair_13b(adj[8], 0);
    out->ccorr_cfg   = CCORR_ENGINE_EN;
    out->dither_cfg  = DITHER_ENGINE_EN;
    out->tone_map_active = hdr;
    uint32_t peak = XAGA_PANEL_PEAK_NITS + ((maxlum_code > 0x30U) ? (uint32_t)(maxlum_code - 0x30U) * 2U : 0U);
    if (peak > 750U) peak = 750U;
    uint32_t ref = (sdr_nits >= 80U && sdr_nits <= peak) ? sdr_nits : XAGA_PANEL_SDR_REF_NITS;
    uint32_t hr_q8 = hdr ? ((peak * 256U) / ref) : 256U;
    if (hr_q8 < 256U) hr_q8 = 256U;
    if (hr_q8 > 640U) hr_q8 = 640U;
    out->edr_headroom_q8 = hr_q8;
}

uint16_t hakios_hdr10_bt2390_tonemap_u10(uint16_t pq_code_10bit, uint32_t content_max_nits,
                                         uint32_t panel_peak_nits) {
    if (pq_code_10bit > 1023U) pq_code_10bit = 1023U;
    if (panel_peak_nits == 0U || content_max_nits <= panel_peak_nits) return pq_code_10bit;
    uint32_t max_e = (panel_peak_nits <= 650U) ? 722U : 769U;
    uint32_t knee  = (max_e * 3U) / 4U;
    if ((uint32_t)pq_code_10bit <= knee) return pq_code_10bit;
    uint32_t src_max = (content_max_nits >= 4000U) ? 924U : 769U;
    if (src_max <= knee) return (uint16_t)max_e;
    uint32_t num = (uint32_t)pq_code_10bit - knee;
    uint32_t den = src_max - knee;
    if (num > den) num = den;
    uint32_t t_q10 = (num * 1024U) / den;
    uint32_t ease_q10 = (2048U * t_q10 - t_q10 * t_q10) / 1024U;
    uint32_t out = knee + (((max_e - knee) * ease_q10) / 1024U);
    return (out > max_e) ? (uint16_t)max_e : (uint16_t)out;
}

#if defined(KERNEL) || defined(MACH_KERNEL_PRIVATE)
#include <libkern/libkern.h>
#include <mach/vm_types.h>
#include <pexpert/device_tree.h>
#include <sys/sysctl.h>
#include <string.h>

extern vm_offset_t ml_io_map(vm_offset_t, vm_size_t);

static void
read_dt_gamut(char *out, size_t out_sz)
{
    DTEntry entry;
    const void *val = NULL;
    unsigned int len = 0;
    strlcpy(out, "missing", out_sz);
    if ((SecureDTLookupEntry(NULL, "/product", &entry) == kSuccess &&
         SecureDTGetProperty(entry, "artwork-display-gamut", &val, &len) == kSuccess &&
         val != NULL && len > 0) ||
        (SecureDTLookupEntry(NULL, "/", &entry) == kSuccess &&
         SecureDTGetProperty(entry, "artwork-display-gamut", &val, &len) == kSuccess &&
         val != NULL && len > 0)) {
        size_t n = (len < out_sz - 1) ? len : (out_sz - 1);
        memcpy(out, val, n);
        out[n] = '\0';
    }
}

static int
disp_hdr_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    /* Strictly read-only inspection of DISP_CCORR0 (0x1400a000) & DISP_DITHER0 (0x14010000).
     * NEVER touch 0x14008000 (disp_c3d0 absent in live xaga DTB). */
    static vm_offset_t ccorr0_va, dither0_va;
    if (!ccorr0_va) {
        ccorr0_va = ml_io_map((vm_offset_t)MT6895_DISP_CCORR0_PA, 0x1000u);
    }
    if (!dither0_va) {
        dither0_va = ml_io_map((vm_offset_t)MT6895_DISP_DITHER0_PA, 0x1000u);
    }
    uint32_t cc_en = 0, cc_cfg = 0, cc_sz = 0, cc_c0 = 0;
    uint32_t dt_en = 0, dt_cfg = 0, dt_sz = 0;
    if (ccorr0_va) {
        cc_en  = *(const volatile uint32_t *)(ccorr0_va + DISP_CCORR_EN);
        cc_cfg = *(const volatile uint32_t *)(ccorr0_va + DISP_CCORR_CFG);
        cc_sz  = *(const volatile uint32_t *)(ccorr0_va + DISP_CCORR_SIZE);
        cc_c0  = *(const volatile uint32_t *)(ccorr0_va + DISP_CCORR_COEF_0);
    }
    if (dither0_va) {
        dt_en  = *(const volatile uint32_t *)(dither0_va + DISP_DITHER_EN);
        dt_cfg = *(const volatile uint32_t *)(dither0_va + DISP_DITHER_CFG);
        dt_sz  = *(const volatile uint32_t *)(dither0_va + DISP_DITHER_SIZE);
    }
    hakios_disp_hdr_plan_t plan;
    hakios_disp_hdr_build_plan(HAKIOS_HDR_HDR10_PQ, XAGA_PANEL_SDR_REF_NITS, 0x7au, 0x76u, 0x30u, &plan);
    uint16_t tm800 = hakios_hdr10_bt2390_tonemap_u10(800u, 4000u, XAGA_PANEL_PEAK_NITS);
    char gamut[32];
    read_dt_gamut(gamut, sizeof(gamut));
    char buf[384];
    snprintf(buf, sizeof(buf),
        "disp-hdr: dt_gamut=%s ccorr0(en=0x%x cfg=0x%x sz=0x%x c0=0x%x) dither0(en=0x%x cfg=0x%x sz=0x%x) plan(edr_q8=%u c0=0x%08x tm800=%u)",
        gamut, cc_en, cc_cfg, cc_sz, cc_c0, dt_en, dt_cfg, dt_sz,
        plan.edr_headroom_q8, plan.coef_reg[0], (unsigned)tm800);
    printf("%s\n", buf);
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios, OID_AUTO, disp_hdr, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, disp_hdr_sysctl, "A", "MT6895 DISP_CCORR0/DISP_DITHER0 RO telemetry & HDR10 plan");

extern size_t hakios_fb_diag_format(char *buf, size_t sz);
extern void hakios_mali_drawn_stats(uint64_t out[8]);

static int
fb_diag_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    static vm_offset_t ovl4_va, ovl6_va, rdma0_va, rdma2_va, dvfsrc_va;
    if (!ovl4_va)   ovl4_va   = ml_io_map(0x14004000ull, 0x1000u);
    if (!ovl6_va)   ovl6_va   = ml_io_map(0x14404000ull, 0x1000u);
    if (!rdma0_va)  rdma0_va  = ml_io_map(0x14006000ull, 0x1000u);
    if (!rdma2_va)  rdma2_va  = ml_io_map(0x14406000ull, 0x1000u);
    if (!dvfsrc_va) dvfsrc_va = ml_io_map(0x1c00f000ull, 0x1000u);

    uint64_t ms[8] = {0};
    hakios_mali_drawn_stats(ms);
    char buf[2048];
    size_t off = hakios_fb_diag_format(buf, sizeof(buf) - 320);
    if (off >= sizeof(buf) - 320) off = sizeof(buf) - 321;
    uint32_t o4_st = ovl4_va ? *(const volatile uint32_t *)(ovl4_va + 0x008u) : 0;
    uint32_t o6_st = ovl6_va ? *(const volatile uint32_t *)(ovl6_va + 0x008u) : 0;
    uint32_t r0_st = rdma0_va ? *(const volatile uint32_t *)(rdma0_va + 0x004u) : 0;
    uint32_t r0_ff = rdma0_va ? *(const volatile uint32_t *)(rdma0_va + 0x044u) : 0;
    uint32_t r0_ln = rdma0_va ? *(const volatile uint32_t *)(rdma0_va + 0x12cu) : 0;
    uint32_t r2_st = rdma2_va ? *(const volatile uint32_t *)(rdma2_va + 0x004u) : 0;
    uint32_t r2_ff = rdma2_va ? *(const volatile uint32_t *)(rdma2_va + 0x044u) : 0;
    uint32_t r2_ln = rdma2_va ? *(const volatile uint32_t *)(rdma2_va + 0x12cu) : 0;
    uint32_t df_bc = dvfsrc_va ? *(const volatile uint32_t *)(dvfsrc_va + 0x000u) : 0;
    uint32_t df_lv = dvfsrc_va ? *(const volatile uint32_t *)(dvfsrc_va + 0x5f0u) : 0;
    snprintf(buf + off, sizeof(buf) - off,
        "mali_drawn: calls=%llu retries=%llu long=%llu max=%lluus last(sid=%llu us=%llu snaps=%llu loops=%llu)\n"
        "hw_disp: ovl4_int=0x%x ovl6_int=0x%x rdma0=(0x%x,ff=0x%x,y=%u) rdma2=(0x%x,ff=0x%x,y=%u) dvfsrc=(bc=0x%x,lv=0x%x)",
        (unsigned long long)ms[0], (unsigned long long)ms[1], (unsigned long long)ms[2], (unsigned long long)ms[3],
        (unsigned long long)ms[4], (unsigned long long)ms[5], (unsigned long long)ms[6], (unsigned long long)ms[7],
        o4_st, o6_st, r0_st, r0_ff, r0_ln, r2_st, r2_ff, r2_ln, df_bc, df_lv);
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_PROC(_kern_hakios, OID_AUTO, fb_diag, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, fb_diag_sysctl, "A", "MiniIOMobileFramebuffer flicker/queue/Mali/OVL4/RDMA0 RO diagnostics");

extern void delay(int usec);
extern size_t hakios_mali_prof_format(char *buf, size_t sz);
extern uint32_t hakios_mali_get_fast_flush(void);
extern void hakios_mali_set_fast_flush(uint32_t mode);

static inline uint32_t
ro_rd32(vm_offset_t va, uint32_t off)
{
    return va ? *(const volatile uint32_t *)(va + off) : 0u;
}

static int
disp_pipe_ro_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    static vm_offset_t spm_va, mm0_va, mm1_va, mmi_va;
    static vm_offset_t ovl0_va, ovl1_va, ovl4_va, ovl6_va;
    static vm_offset_t rdma0_va, rdma2_va, dsi0_va;
    static vm_offset_t dcomm_va, mcomm_va, sub0_va, sub1_va, larb0_va, larb20_va, dvf_va;
    if (!spm_va)    spm_va    = ml_io_map(0x1c001000ull, 0x1000u);
    if (!mm0_va)    mm0_va    = ml_io_map(0x14000000ull, 0x1000u);
    if (!mm1_va)    mm1_va    = ml_io_map(0x14400000ull, 0x1000u);
    if (!mmi_va)    mmi_va    = ml_io_map(0x1e800000ull, 0x1000u);
    if (!dvf_va)    dvf_va    = ml_io_map(0x1c00f000ull, 0x1000u);

    uint32_t f34 = ro_rd32(spm_va, 0xf34u);
    uint32_t f38 = ro_rd32(spm_va, 0xf38u);
    if ((f34 & 0x0e000000u) != 0x0e000000u || (f38 & 0x0e000000u) != 0x0e000000u) {
        char ebuf[128];
        snprintf(ebuf, sizeof(ebuf), "disp_pipe_ro: spm_not_ready f34=0x%x f38=0x%x", f34, f38);
        return SYSCTL_OUT(req, ebuf, strlen(ebuf) + 1);
    }
    uint32_t cg0_0 = ro_rd32(mm0_va, 0x100u), cg1_0 = ro_rd32(mm0_va, 0x110u);
    uint32_t cg0_1 = ro_rd32(mm1_va, 0x100u), cg1_1 = ro_rd32(mm1_va, 0x110u);
    uint32_t cg_mmi = ro_rd32(mmi_va, 0x100u);
    bool smi_clk_ok = ((cg1_0 & (1u << 20)) == 0u && (cg1_1 & (1u << 20)) == 0u &&
                       (cg_mmi & (1u << 2)) == 0u);

    if (!ovl0_va)  ovl0_va  = ml_io_map(0x14002000ull, 0x1000u);
    if (!ovl1_va)  ovl1_va  = ml_io_map(0x14402000ull, 0x1000u);
    if (!ovl4_va)  ovl4_va  = ml_io_map(0x14004000ull, 0x1000u);
    if (!ovl6_va)  ovl6_va  = ml_io_map(0x14404000ull, 0x1000u);
    if (!rdma0_va) rdma0_va = ml_io_map(0x14006000ull, 0x1000u);
    if (!rdma2_va) rdma2_va = ml_io_map(0x14406000ull, 0x1000u);
    if (!dsi0_va)  dsi0_va  = ml_io_map(0x14017000ull, 0x1000u);
    if (smi_clk_ok) {
        if (!dcomm_va)  dcomm_va  = ml_io_map(0x1e801000ull, 0x1000u);
        if (!mcomm_va)  mcomm_va  = ml_io_map(0x1e80f000ull, 0x1000u);
        if (!sub0_va)   sub0_va   = ml_io_map(0x14023000ull, 0x1000u);
        if (!sub1_va)   sub1_va   = ml_io_map(0x14423000ull, 0x1000u);
        if (!larb0_va)  larb0_va  = ml_io_map(0x14021000ull, 0x1000u);
        if (!larb20_va) larb20_va = ml_io_map(0x14421000ull, 0x1000u);
    }

    static char buf[3584];
    size_t off = 0;
    size_t cap = sizeof(buf);
    uint32_t lv = ro_rd32(dvf_va, 0x5f0u);
    uint32_t hw_opp = ((lv & 0x3fu) < 27u) ? (26u - (lv & 0x3fu)) : 0u;
    off += (size_t)snprintf(buf + off, cap - off,
        "disp_pipe_ro: spm=(%x,%x) mm_cg=(%x/%x,%x/%x,mmi=%x,smi=%d)\n"
        "  dvfsrc: bc=%x req=%x bw=%x pbw=%x hrt=%u lv=%x(hw_opp=%u/26)\n"
        "  mmsys0: f0=%x f4=%x f8=%x 400=%x | mmsys1: f0=%x f4=%x f8=%x 400=%x\n",
        f34, f38, cg0_0, cg1_0, cg0_1, cg1_1, cg_mmi, (int)smi_clk_ok,
        ro_rd32(dvf_va, 0x000u), ro_rd32(dvf_va, 0x018u), ro_rd32(dvf_va, 0x1e8u),
        ro_rd32(dvf_va, 0x1f4u), ro_rd32(dvf_va, 0x20cu), lv, hw_opp,
        ro_rd32(mm0_va, 0x0f0u), ro_rd32(mm0_va, 0x0f4u), ro_rd32(mm0_va, 0x0f8u), ro_rd32(mm0_va, 0x400u),
        ro_rd32(mm1_va, 0x0f0u), ro_rd32(mm1_va, 0x0f4u), ro_rd32(mm1_va, 0x0f8u), ro_rd32(mm1_va, 0x400u));

    if (off + 512 < cap) {
        off += (size_t)snprintf(buf + off, cap - off,
            "  ovl0/1: int=%x/%x src=%x/%x e0=%x/%x flw=%x/%x\n"
            "  ovl4: st=%x int=%x en=%x dp=%x src=%x c0=%x c8=%x d0=%x 1e0=%x 1f8=%x 1fc=%x 208=%x 20c=%x 220=%x 240=%x 24c=%x\n"
            "  ovl6: st=%x int=%x en=%x dp=%x src=%x c0=%x c8=%x d0=%x 1e0=%x 1f8=%x 1fc=%x 208=%x 20c=%x 220=%x 240=%x 24c=%x\n",
            ro_rd32(ovl0_va, 0x008u), ro_rd32(ovl1_va, 0x008u),
            ro_rd32(ovl0_va, 0x02cu), ro_rd32(ovl1_va, 0x02cu),
            ro_rd32(ovl0_va, 0x0e0u), ro_rd32(ovl1_va, 0x0e0u),
            ro_rd32(ovl0_va, 0x240u), ro_rd32(ovl1_va, 0x240u),
            ro_rd32(ovl4_va, 0x000u), ro_rd32(ovl4_va, 0x008u), ro_rd32(ovl4_va, 0x00cu), ro_rd32(ovl4_va, 0x024u),
            ro_rd32(ovl4_va, 0x02cu), ro_rd32(ovl4_va, 0x0c0u), ro_rd32(ovl4_va, 0x0c8u), ro_rd32(ovl4_va, 0x0d0u),
            ro_rd32(ovl4_va, 0x1e0u), ro_rd32(ovl4_va, 0x1f8u), ro_rd32(ovl4_va, 0x1fcu), ro_rd32(ovl4_va, 0x208u),
            ro_rd32(ovl4_va, 0x20cu), ro_rd32(ovl4_va, 0x220u), ro_rd32(ovl4_va, 0x240u), ro_rd32(ovl4_va, 0x24cu),
            ro_rd32(ovl6_va, 0x000u), ro_rd32(ovl6_va, 0x008u), ro_rd32(ovl6_va, 0x00cu), ro_rd32(ovl6_va, 0x024u),
            ro_rd32(ovl6_va, 0x02cu), ro_rd32(ovl6_va, 0x0c0u), ro_rd32(ovl6_va, 0x0c8u), ro_rd32(ovl6_va, 0x0d0u),
            ro_rd32(ovl6_va, 0x1e0u), ro_rd32(ovl6_va, 0x1f8u), ro_rd32(ovl6_va, 0x1fcu), ro_rd32(ovl6_va, 0x208u),
            ro_rd32(ovl6_va, 0x20cu), ro_rd32(ovl6_va, 0x220u), ro_rd32(ovl6_va, 0x240u), ro_rd32(ovl6_va, 0x24cu));
    }

    if (off + 512 < cap) {
        off += (size_t)snprintf(buf + off, cap - off,
            "  rdma0: int=%x con=%x sz=(%x,%x) 1c=%x gmc=(%x,%x,%x,%x) ff_con=%x ff=%x sodi=%x dvfs=%x sram=%x d0..dc=(%x,%x,%x,%x) ec=%x 1a8=%x\n"
            "  rdma2: int=%x con=%x sz=(%x,%x) 1c=%x gmc=(%x,%x,%x,%x) ff_con=%x ff=%x sodi=%x dvfs=%x sram=%x d0..dc=(%x,%x,%x,%x) ec=%x 1a8=%x\n"
            "  dsi0: st=%x int=%x mode=%x ps=%x vfp=%x vact=%x sz=%x dbg=(%x,%x,%x)\n",
            ro_rd32(rdma0_va, 0x004u), ro_rd32(rdma0_va, 0x010u), ro_rd32(rdma0_va, 0x014u), ro_rd32(rdma0_va, 0x018u),
            ro_rd32(rdma0_va, 0x01cu), ro_rd32(rdma0_va, 0x030u), ro_rd32(rdma0_va, 0x034u), ro_rd32(rdma0_va, 0x03cu),
            ro_rd32(rdma0_va, 0x0e8u), ro_rd32(rdma0_va, 0x040u), ro_rd32(rdma0_va, 0x044u), ro_rd32(rdma0_va, 0x0a8u),
            ro_rd32(rdma0_va, 0x0acu), ro_rd32(rdma0_va, 0x0b0u), ro_rd32(rdma0_va, 0x0d0u), ro_rd32(rdma0_va, 0x0d4u),
            ro_rd32(rdma0_va, 0x0d8u), ro_rd32(rdma0_va, 0x0dcu), ro_rd32(rdma0_va, 0x0ecu), ro_rd32(rdma0_va, 0x1a8u),
            ro_rd32(rdma2_va, 0x004u), ro_rd32(rdma2_va, 0x010u), ro_rd32(rdma2_va, 0x014u), ro_rd32(rdma2_va, 0x018u),
            ro_rd32(rdma2_va, 0x01cu), ro_rd32(rdma2_va, 0x030u), ro_rd32(rdma2_va, 0x034u), ro_rd32(rdma2_va, 0x03cu),
            ro_rd32(rdma2_va, 0x0e8u), ro_rd32(rdma2_va, 0x040u), ro_rd32(rdma2_va, 0x044u), ro_rd32(rdma2_va, 0x0a8u),
            ro_rd32(rdma2_va, 0x0acu), ro_rd32(rdma2_va, 0x0b0u), ro_rd32(rdma2_va, 0x0d0u), ro_rd32(rdma2_va, 0x0d4u),
            ro_rd32(rdma2_va, 0x0d8u), ro_rd32(rdma2_va, 0x0dcu), ro_rd32(rdma2_va, 0x0ecu), ro_rd32(rdma2_va, 0x1a8u),
            ro_rd32(dsi0_va, 0x000u), ro_rd32(dsi0_va, 0x00cu), ro_rd32(dsi0_va, 0x014u), ro_rd32(dsi0_va, 0x01cu),
            ro_rd32(dsi0_va, 0x028u), ro_rd32(dsi0_va, 0x02cu), ro_rd32(dsi0_va, 0x038u),
            ro_rd32(dsi0_va, 0x160u), ro_rd32(dsi0_va, 0x164u), ro_rd32(dsi0_va, 0x168u));
    }

    if (smi_clk_ok && off + 512 < cap) {
        off += (size_t)snprintf(buf + off, cap - off,
            "  dcomm: 100=%x 104=%x 108=%x 220=%x 234=%x 238=%x 300=%x 400=%x 420=%x 428=%x 440=%x\n"
            "  mcomm: 100=%x 104=%x 108=%x 220=%x 234=%x 238=%x 300=%x 400=%x 420=%x 428=%x 440=%x\n"
            "  sub0/1: 100=%x/%x 220=%x/%x 244=%x/%x 300=%x/%x\n"
            "  larb0/20: 000=%x/%x 024=%x/%x 040=%x/%x 060=%x/%x 070=%x/%x 074=%x/%x p7=%x/%x p9=%x/%x 524=%x/%x\n",
            ro_rd32(dcomm_va, 0x100u), ro_rd32(dcomm_va, 0x104u), ro_rd32(dcomm_va, 0x108u), ro_rd32(dcomm_va, 0x220u),
            ro_rd32(dcomm_va, 0x234u), ro_rd32(dcomm_va, 0x238u), ro_rd32(dcomm_va, 0x300u), ro_rd32(dcomm_va, 0x400u),
            ro_rd32(dcomm_va, 0x420u), ro_rd32(dcomm_va, 0x428u), ro_rd32(dcomm_va, 0x440u),
            ro_rd32(mcomm_va, 0x100u), ro_rd32(mcomm_va, 0x104u), ro_rd32(mcomm_va, 0x108u), ro_rd32(mcomm_va, 0x220u),
            ro_rd32(mcomm_va, 0x234u), ro_rd32(mcomm_va, 0x238u), ro_rd32(mcomm_va, 0x300u), ro_rd32(mcomm_va, 0x400u),
            ro_rd32(mcomm_va, 0x420u), ro_rd32(mcomm_va, 0x428u), ro_rd32(mcomm_va, 0x440u),
            ro_rd32(sub0_va, 0x100u), ro_rd32(sub1_va, 0x100u), ro_rd32(sub0_va, 0x220u), ro_rd32(sub1_va, 0x220u),
            ro_rd32(sub0_va, 0x244u), ro_rd32(sub1_va, 0x244u), ro_rd32(sub0_va, 0x300u), ro_rd32(sub1_va, 0x300u),
            ro_rd32(larb0_va, 0x000u), ro_rd32(larb20_va, 0x000u), ro_rd32(larb0_va, 0x024u), ro_rd32(larb20_va, 0x024u),
            ro_rd32(larb0_va, 0x040u), ro_rd32(larb20_va, 0x040u), ro_rd32(larb0_va, 0x060u), ro_rd32(larb20_va, 0x060u),
            ro_rd32(larb0_va, 0x070u), ro_rd32(larb20_va, 0x070u), ro_rd32(larb0_va, 0x074u), ro_rd32(larb20_va, 0x074u),
            ro_rd32(larb0_va, 0x21cu), ro_rd32(larb20_va, 0x21cu), ro_rd32(larb0_va, 0x224u), ro_rd32(larb20_va, 0x224u),
            ro_rd32(larb0_va, 0x524u), ro_rd32(larb20_va, 0x524u));
    }

    /* 16-sample live scanout trace (500us step = 8ms, >1 full 144Hz frame) */
    uint32_t r0_ff_min = 0xffffu, r0_ff_max = 0u, o4_min = 0xffffu, o4_max = 0u, o6_min = 0xffffu, o6_max = 0u;
    uint32_t o4_urg = 0u, o6_urg = 0u;
    struct { uint16_t y0, ff0, y2, ff2; uint16_t c4, c6; uint32_t f4, f6; } tr[16];
    for (unsigned i = 0; i < 16u; i++) {
        uint32_t y0 = ro_rd32(rdma0_va, 0x12cu);
        uint32_t ff0 = ro_rd32(rdma0_va, 0x044u);
        uint32_t c4 = (ro_rd32(ovl4_va, 0x0c0u) >> 16) & 0xfffu;
        uint32_t f4 = ro_rd32(ovl4_va, 0x240u);
        uint32_t y2 = ro_rd32(rdma2_va, 0x12cu);
        uint32_t ff2 = ro_rd32(rdma2_va, 0x044u);
        uint32_t c6 = (ro_rd32(ovl6_va, 0x0c0u) >> 16) & 0xfffu;
        uint32_t f6 = ro_rd32(ovl6_va, 0x240u);
        tr[i].y0 = (uint16_t)y0; tr[i].ff0 = (uint16_t)ff0;
        tr[i].y2 = (uint16_t)y2; tr[i].ff2 = (uint16_t)ff2;
        tr[i].c4 = (uint16_t)c4; tr[i].c6 = (uint16_t)c6;
        tr[i].f4 = f4; tr[i].f6 = f6;
        if (ff0 < r0_ff_min) r0_ff_min = ff0;
        if (ff0 > r0_ff_max) r0_ff_max = ff0;
        if (c4 < o4_min) o4_min = c4;
        if (c4 > o4_max) o4_max = c4;
        if (c6 < o6_min) o6_min = c6;
        if (c6 > o6_max) o6_max = c6;
        if (f4 & (1u << 13)) o4_urg++;
        if (f6 & (1u << 13)) o6_urg++;
        if (i + 1u < 16u) delay(500);
    }
    if (off + 128 < cap) {
        off += (size_t)snprintf(buf + off, cap - off,
            "  scan16(8ms): r0_ff=[0x%x..0x%x] o4_c0=[0x%x..0x%x,urg=%u] o6_c0=[0x%x..0x%x,urg=%u]\n",
            r0_ff_min, r0_ff_max, o4_min, o4_max, o4_urg, o6_min, o6_max, o6_urg);
    }
    for (unsigned i = 0; i < 16u && off + 80 < cap; i++) {
        off += (size_t)snprintf(buf + off, cap - off,
            "    [%02u] y=%u/%u rff=%x/%x oc0=%x/%x flw=%x/%x\n",
            i, tr[i].y0, tr[i].y2, tr[i].ff0, tr[i].ff2,
            tr[i].c4, tr[i].c6, tr[i].f4, tr[i].f6);
    }
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_PROC(_kern_hakios, OID_AUTO, disp_pipe_ro, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, disp_pipe_ro_sysctl, "A", "MT6895 paired OVL4/OVL6 RDMA0/RDMA2 SMI/MMSYS/DSI0 RO telemetry");

static int
mali_prof_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    char buf[1536];
    (void)hakios_mali_prof_format(buf, sizeof(buf));
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_PROC(_kern_hakios, OID_AUTO, mali_prof, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, mali_prof_sysctl, "A", "Mali-G610 submit/sync/CSG/GPUEB live latency profiler");

static int
mali_fast_flush_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    int val = (int)hakios_mali_get_fast_flush();
    int err = sysctl_handle_int(oidp, &val, 0, req);
    if (err == 0 && req->newptr != USER_ADDR_NULL) {
        if (val < 0) val = 0;
        if (val > 3) val = 3;
        hakios_mali_set_fast_flush((uint32_t)val);
    }
    return err;
}

SYSCTL_PROC(_kern_hakios, OID_AUTO, mali_fast_flush, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, mali_fast_flush_sysctl, "I", "Mali-G610 CSF fast-flush/coalescing level (0=legacy,1=lsc,2=coalesced,3=pipelined)");
#endif
