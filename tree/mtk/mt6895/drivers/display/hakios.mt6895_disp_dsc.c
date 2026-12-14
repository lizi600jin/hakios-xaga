#include "hakios.mt6895_disp_dsc.h"
#include <stddef.h>

int mt6895_disp_dsc_validate(const mt6895_dsc_cfg_t *cfg, mt6895_dsc_plan_t *out) {
    if (!cfg || !out) return -1;
    if (cfg->pic_width == 0 || cfg->pic_height == 0 || cfg->slice_width == 0 || cfg->slice_height == 0)
        return -2;
    if ((cfg->pic_width % cfg->slice_width) != 0 || (cfg->pic_height % cfg->slice_height) != 0)
        return -3;
    if (cfg->bpc != 8U && cfg->bpc != 10U) return -4;
    if (cfg->bpp_x16 < 96U || cfg->bpp_x16 > 192U) return -5;
    uint32_t sx = cfg->pic_width / cfg->slice_width;
    if (cfg->dual_pipe && (sx % 2U) != 0U) return -6;
    /* VESA DSC 1.1: chunk_size = ceil(slice_width * bpp / 8) = ceil(slice_width * bpp_x16 / 128) */
    uint32_t chunk = (cfg->slice_width * cfg->bpp_x16 + 127U) / 128U;
    out->chunk_size_bytes = chunk;
    out->slice_count_x = sx;
    out->slice_count_y = cfg->pic_height / cfg->slice_height;
    out->left_out_width = cfg->dual_pipe ? (cfg->pic_width / 2U) : cfg->pic_width;
    out->right_out_width = cfg->dual_pipe ? (cfg->pic_width / 2U) : 0U;
    out->total_frame_bytes = chunk * sx * cfg->pic_height;
    return 0;
}

#ifdef KERNEL
#include <sys/types.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <string.h>

static int
disp_dsc_sysctl SYSCTL_HANDLER_ARGS
{
    (void)oidp; (void)arg1; (void)arg2;
    mt6895_dsc_cfg_t c8  = { 1080u, 2460u, 540u, 20u,  8u, 128u, true };
    mt6895_dsc_cfg_t c10 = { 1080u, 2460u, 540u, 20u, 10u, 128u, true };
    mt6895_dsc_cfg_t bad = { 1080u, 2460u, 500u, 20u,  8u, 128u, true };
    mt6895_dsc_plan_t p8, p10, pbad;
    int r8   = mt6895_disp_dsc_validate(&c8, &p8);
    int r10  = mt6895_disp_dsc_validate(&c10, &p10);
    int rbad = mt6895_disp_dsc_validate(&bad, &pbad);
    bool ok = (r8 == 0 && r10 == 0 && rbad == -3 &&
               p8.chunk_size_bytes == 540u && p8.slice_count_x == 2u && p8.slice_count_y == 123u &&
               p8.left_out_width == 540u && p8.right_out_width == 540u && p8.total_frame_bytes == 2656800u &&
               p10.chunk_size_bytes == 540u);
    char buf[256];
    snprintf(buf, sizeof(buf),
        "disp_dsc: ok=%d xaga_1080x2460(chunk=%uB sx=%u sy=%u lr=%u+%u tot=%uB) bpc10_ok=%d bad_slice=%d",
        (int)ok, p8.chunk_size_bytes, p8.slice_count_x, p8.slice_count_y,
        p8.left_out_width, p8.right_out_width, p8.total_frame_bytes,
        (int)(r10 == 0), rbad);
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios, OID_AUTO, disp_dsc, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, disp_dsc_sysctl, "A", "MT6895 Wave30 dual-pipe 540+540 DSC 1.1 validator self-test");
#endif
