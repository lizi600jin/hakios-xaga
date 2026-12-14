#include "hakios.mt6895_mdp_hdr_lut.h"
#include <string.h>

static const int16_t kBt2020ToP3Q11[9] = {
    3400, -1203,  -149,
     -88,  2173,   -37,
     -38,  -148,  2234
};
static const int16_t kIdentityQ11[9] = { 2048, 0, 0, 0, 2048, 0, 0, 0, 2048 };

static uint16_t nits_to_pq_u10_approx(uint32_t nits) {
    if (nits <= 100U)  return 520U;
    if (nits <= 320U)  return 642U;
    if (nits <= 650U)  return 722U;
    if (nits <= 1000U) return 769U;
    if (nits <= 2000U) return 846U;
    if (nits <= 4000U) return 924U;
    return 1023U;
}

static uint32_t pack_q11_pair(int16_t a, int16_t b) {
    return (((uint32_t)(int32_t)a) & 0x1FFFU) | ((((uint32_t)(int32_t)b) & 0x1FFFU) << 16);
}

bool hakios_mt6895_mdp_hdr_pa_valid(uint64_t pa) {
    return pa == MT6895_MDP_HDR0_PA || pa == MT6895_MDP_HDR1_PA ||
           pa == MT6895_MML_HDR0_PA || pa == MT6895_MML_HDR1_PA;
}

static uint16_t bt2390_int_u10(uint16_t x, uint16_t src_max, uint16_t dst_max) {
    if (x == 0U) return 0U;
    if (src_max <= dst_max) return x > 1023U ? 1023U : x;
    int32_t ks = (3 * (int32_t)dst_max - (int32_t)src_max) / 2;
    int32_t ks_min = ((int32_t)dst_max * 3) / 4;
    if (ks < ks_min) ks = ks_min;
    if ((int32_t)x <= ks) return x;
    if (x >= src_max) return dst_max;
    int64_t den = (int64_t)((int32_t)src_max - ks);
    int64_t t = (den > 0) ? (((int64_t)((int32_t)x - ks) << 12) / den) : 4096;
    if (t > 4096) t = 4096;
    int64_t h = (2 * t) - ((t * t) >> 12);
    int64_t out = (int64_t)ks + (((int64_t)((int32_t)dst_max - ks) * h) >> 12);
    if (out < ks) out = ks;
    if (out > dst_max) out = dst_max;
    return (uint16_t)out;
}

void hakios_mt6895_mdp_hdr_build_frame(uint64_t mmio_base, uint32_t width, uint32_t height,
                                       hakios_hdr_mode_t mode, uint32_t content_max_nits,
                                       uint32_t panel_max_nits, mt6895_mdp_hdr_reg_frame_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->mmio_base = mmio_base;
    out->width = width; out->height = height;
    out->content_max_nits = content_max_nits ? content_max_nits : 1000U;
    out->panel_max_nits = panel_max_nits ? panel_max_nits : XAGA_PANEL_PEAK_NITS;
    out->size_0 = (height << 16) | (width & 0xFFFFU);
    out->size_1 = ((height - 1U) << 16) | ((width - 1U) & 0xFFFFU);
    bool is_hdr = (mode == HAKIOS_HDR_HDR10_PQ || mode == HAKIOS_HDR_HLG || mode == HAKIOS_HDR_DV_P81);
    out->bypass = !is_hdr || !hakios_mt6895_mdp_hdr_pa_valid(mmio_base);
    out->hdr_relay = out->bypass ? 1U : 0U;
    out->hdr_top = out->bypass ? 0U : 1U;
    const int16_t *mat = out->bypass ? kIdentityQ11 : kBt2020ToP3Q11;
    memcpy(out->csc_q11, mat, sizeof(out->csc_q11));
    out->csc_regs[0] = pack_q11_pair(mat[0], mat[1]);
    out->csc_regs[1] = pack_q11_pair(mat[2], mat[3]);
    out->csc_regs[2] = pack_q11_pair(mat[4], mat[5]);
    out->csc_regs[3] = pack_q11_pair(mat[6], mat[7]);
    out->csc_regs[4] = pack_q11_pair(mat[8], 0);
    uint16_t src_pq = nits_to_pq_u10_approx(out->content_max_nits);
    uint16_t dst_pq = nits_to_pq_u10_approx(out->panel_max_nits);
    for (uint32_t k = 0; k < MDP_HDR_LUT_KNOTS; k++) {
        uint16_t x = (k == 32U) ? 1023U : (uint16_t)(k * 32U);
        out->tonemap_lut[k] = out->bypass ? x : bt2390_int_u10(x, src_pq, dst_pq);
    }
}

uint16_t hakios_mt6895_mdp_hdr_eval_lut_u10(const mt6895_mdp_hdr_reg_frame_t *f, uint16_t pq_u10) {
    if (!f) return pq_u10;
    if (pq_u10 >= 1023U) return f->tonemap_lut[32];
    uint32_t idx = pq_u10 >> 5, frac = pq_u10 & 31U;
    uint32_t y0 = f->tonemap_lut[idx], y1 = f->tonemap_lut[idx + 1U];
    return (uint16_t)(y0 + (((y1 - y0) * frac + 16U) >> 5));
}

void hakios_mt6895_mdp_hdr_apply_csc_q11(const mt6895_mdp_hdr_reg_frame_t *f,
                                         int32_t r_in, int32_t g_in, int32_t b_in,
                                         int32_t *r_out, int32_t *g_out, int32_t *b_out) {
    const int16_t *m = f->csc_q11;
    int32_t r = (m[0] * r_in + m[1] * g_in + m[2] * b_in + 1024) >> 11;
    int32_t g = (m[3] * r_in + m[4] * g_in + m[5] * b_in + 1024) >> 11;
    int32_t b = (m[6] * r_in + m[7] * g_in + m[8] * b_in + 1024) >> 11;
    if (r_out) *r_out = r < 0 ? 0 : (r > 1023 ? 1023 : r);
    if (g_out) *g_out = g < 0 ? 0 : (g > 1023 ? 1023 : g);
    if (b_out) *b_out = b < 0 ? 0 : (b > 1023 ? 1023 : b);
}

#if defined(KERNEL) || defined(MACH_KERNEL_PRIVATE)
#include <libkern/libkern.h>
#include <sys/sysctl.h>

static int
mdp_hdr_lut_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    mt6895_mdp_hdr_reg_frame_t hdr, deny;
    hakios_mt6895_mdp_hdr_build_frame(MT6895_MDP_HDR0_PA, 1080U, 2460U,
        HAKIOS_HDR_HDR10_PQ, 4000U, 650U, &hdr);
    hakios_mt6895_mdp_hdr_build_frame(0x14008000ULL, 1080U, 2460U,
        HAKIOS_HDR_HDR10_PQ, 4000U, 650U, &deny);

    bool mono = true;
    uint16_t prev = 0;
    for (uint16_t x = 0; x <= 1023U; x++) {
        uint16_t y = hakios_mt6895_mdp_hdr_eval_lut_u10(&hdr, x);
        if (y < prev || y > 1023U) { mono = false; break; }
        prev = y;
    }
    int32_t wr = 0, wg = 0, wb = 0;
    hakios_mt6895_mdp_hdr_apply_csc_q11(&hdr, 1023, 1023, 1023, &wr, &wg, &wb);
    bool white_ok = (wr == 1023 && wg == 1023 && wb == 1023);

    char buf[384];
    snprintf(buf, sizeof(buf),
        "mdp_hdr_lut: pa_ok=%d c3d_bypass=%d bypass=%d mono=%d white=(%d,%d,%d ok=%d) "
        "lut(0=%u,16=%u,24=%u,32=%u) csc=(%08x,%08x,%08x,%08x,%08x)",
        (int)hakios_mt6895_mdp_hdr_pa_valid(MT6895_MDP_HDR0_PA),
        (int)deny.bypass, (int)hdr.bypass, (int)mono,
        wr, wg, wb, (int)white_ok,
        (unsigned)hdr.tonemap_lut[0], (unsigned)hdr.tonemap_lut[16],
        (unsigned)hdr.tonemap_lut[24], (unsigned)hdr.tonemap_lut[32],
        hdr.csc_regs[0], hdr.csc_regs[1], hdr.csc_regs[2], hdr.csc_regs[3], hdr.csc_regs[4]);
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios, OID_AUTO, mdp_hdr_lut, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, mdp_hdr_lut_sysctl, "A", "MT6895 MDP-HDR BT.2390 33-knot LUT & BT.2020->P3 CSC");
#endif
