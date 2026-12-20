#ifndef HAKIOS_VT_BRIDGE_H
#define HAKIOS_VT_BRIDGE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "hakios.mt6895_vcp_limits.h"

/*
 * HakiOS MT6895 VideoToolbox / MediaToolbox decode-session bridge (portable C core).
 *
 * Reuses - does not re-implement - the existing pipeline:
 *   kernel  : /dev/hakios-vcp char device (same write-command / read-reply protocol as
 *             userland/src/vcpctl.c; binary frame readback via "read-fbN")
 *   GPU     : userland/src/hakios_video_metal.{h,m}
 *             M2CS -> HKEncodeM2CSToM21S -> HKEncodeM21SToNV12   (xaga 1080p H.264)
 *             M21S -> HKEncodeM21SToNV12                          (8-bit)
 *             MTST -> HKEncodeMTSTToP010 [-> HKEncodeHDR10P010ToP3] (HEVC Main10 HDR10)
 *   VT glue : hakios_vt_bridge_vt.m (VTDecompressionSession-shaped callback + IOSurface)
 *
 * Current kernel reality (read-only audit of hakios.mt6895_vcp.c):
 *   - decode is driven by fixed fixture commands p2b-lat-*-cold; there is NO generic
 *     "submit AU" command yet. The bridge therefore runs in FIXTURE mode and exposes a
 *     STREAM seam (ops->submit_au) that stays NULL until the kernel grows one.
 *   - read-fbN returns fb_probe_bytes, which is 0 -> 6144 B for 720p/1080p/HEVC; the
 *     bridge reports HK_VT_ERR_SHORT_FRAME instead of emitting a fake partial frame.
 *   - Only a whitelist of commands can ever be written (no reboot-bootloader, hyp, p1a*).
 */

#define HK_VT_MAX_SURFACES   12u   /* == VCP_IDR_FB_COUNT */
#define HK_VT_MAX_REORDER     3u   /* same bound metal_vt.inc checkIPB enforces */
#define HK_VT_CMD_MAX        32u

/* CoreVideo four-char codes (no CoreVideo dependency in the core). */
#define HK_VT_PIXFMT_420V    0x34323076u   /* '420v' kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange   */
#define HK_VT_PIXFMT_X420    0x78343230u   /* 'x420' kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange  */
#define HK_VT_LAYOUT_M21S    0x5331324du
#define HK_VT_LAYOUT_M2CS    0x5343324du
#define HK_VT_LAYOUT_MTST    0x5453544du

/* OSStatus-compatible error codes (match VideoToolbox values where one exists). */
#define HK_VT_OK                     0
#define HK_VT_ERR_PARAM            (-12902)   /* kVTParameterErr                 */
#define HK_VT_ERR_UNSUPPORTED      (-12906)   /* kVTCouldNotFindVideoDecoderErr  */
#define HK_VT_ERR_BAD_DATA         (-12909)   /* kVTVideoDecoderBadDataErr       */
#define HK_VT_ERR_MALFUNCTION      (-12911)   /* kVTVideoDecoderMalfunctionErr   */
#define HK_VT_ERR_INVALID_SESSION  (-12903)   /* kVTInvalidSessionErr            */
#define HK_VT_ERR_NO_SURFACE       (-12904)   /* kVTAllocationFailedErr          */
#define HK_VT_ERR_SHORT_FRAME      (-17001)   /* hakios: kernel returned partial FB */
#define HK_VT_ERR_FORBIDDEN_CMD    (-17002)   /* hakios: command not whitelisted    */
#define HK_VT_ERR_NO_STREAM_PATH   (-17003)   /* hakios: kernel lacks submit-AU     */
#define HK_VT_ERR_SESSION_DIRTY    (-17004)   /* hakios: cold session already consumed */
#define HK_VT_ERR_KERNEL_REPLY     (-17005)   /* hakios: kernel reply reported err != 0 */

typedef enum { HK_VT_CODEC_H264 = 0, HK_VT_CODEC_HEVC = 1 } hk_vt_codec_t;
typedef enum { HK_VT_MODE_FIXTURE = 0, HK_VT_MODE_STREAM = 1 } hk_vt_mode_t;

typedef enum {
    HK_VT_METAL_M21S_TO_NV12      = 0,   /* HKEncodeM21SToNV12                         */
    HK_VT_METAL_M2CS_M21S_TO_NV12 = 1,   /* HKEncodeM2CSToM21S + HKEncodeM21SToNV12    */
    HK_VT_METAL_MTST_TO_P010      = 2,   /* HKEncodeMTSTToP010                         */
} hk_vt_metal_path_t;

typedef struct {
    hk_vt_codec_t codec;
    uint32_t width, height, bitdepth;
    uint32_t max_au_bytes;
    /* Optional caller-supplied Annex-B parameter sets + first IDR/AU
     * (H.264 720p/1080p).  NULL/0 keeps the built-in fixture stream-open path. */
    const uint8_t *extradata;
    uint32_t extradata_len;
} hk_vt_format_t;

/* Kernel transport. Real impl: hakios_vt_vcpdev.c (POSIX open/write/read on /dev/hakios-vcp). */
typedef struct {
    uint32_t fourcc;
    uint32_t pic_w, pic_h;
    uint32_t buf_w, buf_h;
    uint32_t raw_bytes;
} hk_vt_open_info_t;

typedef struct {
    uint32_t bytes;
    uint32_t fb_index;
    uint32_t fb_display;
    uint32_t fourcc;
    uint32_t pic_w, pic_h;
    uint32_t buf_w, buf_h;
} hk_vt_frame_meta_t;

typedef struct {
    void *ctx;
    int  (*command)(void *ctx, const char *cmd, char *reply, size_t reply_cap);   /* 0 or -errno */
    long (*read_bin)(void *ctx, const char *cmd, uint8_t *dst, size_t cap);       /* bytes or -errno */
    int  (*submit_au)(void *ctx, const uint8_t *au, size_t len, uint64_t pts);    /* STREAM seam */
    int  (*stream_cap)(void *ctx);   /* >0 kernel advertises generic submit-AU; 0/<0 absent */
    int  (*stream_open)(void *ctx, const hk_vt_format_t *fmt);   /* open persistent codec session */
    int  (*stream_close)(void *ctx);                             /* close persistent codec session */
    long (*stream_read_frame)(void *ctx, uint8_t *dst, size_t cap); /* latest decoded raw FB or -errno */
    int  (*stream_open_ext)(void *ctx, const hk_vt_format_t *fmt,
                            const uint8_t *ext, size_t ext_len); /* optional extradata open */
    /* Appended optional ops: legacy initializers leave these NULL. */
    int  (*stream_open_v2)(void *ctx, const hk_vt_format_t *fmt,
                           const uint8_t *ext, size_t ext_len,
                           hk_vt_open_info_t *info);            /* exact-plan open (1080p) */
    long (*stream_read_frame_meta)(void *ctx, uint8_t *dst, size_t cap,
                                   hk_vt_frame_meta_t *meta);   /* read frame + exact VSI meta */
    /* Optional: send A004 EOS/DRAIN so the last reordered frames leave the
     * firmware DPB and become readable through READ_FRAME. NULL when the
     * kernel predates VCPIOC_STREAM_DRAIN. */
    int  (*stream_drain)(void *ctx);
} hk_vt_ops_t;

typedef struct {
    uint32_t pixfmt;            /* HK_VT_PIXFMT_*        */
    uint32_t layout;            /* HK_VT_LAYOUT_*        */
    hk_vt_metal_path_t metal;
    uint32_t pitch, rows;       /* HKVideoLayout for hakios_video_metal */
    uint32_t raw_bytes;         /* bytes of one decoder FB the GPU stage reads */
    bool     hdr10;             /* chain HKEncodeHDR10P010ToP3 for display */
    const char *fixture_cmd;    /* p2b-lat-*-cold, NULL if no fixture for this format */
    /* Exact kernel-reported metadata (filled by hk_vt_open_info_t when
     * stream_open_v2 is used; otherwise mirrors the static fixture table). */
    uint32_t fourcc;
    uint32_t pic_w, pic_h;
    uint32_t buf_w, buf_h;
} hk_vt_plan_t;

typedef struct {
    bool     in_use;
    uint32_t holds;             /* bit0 decoder, bit1 client (VT callback retain), bit2 GPU fence */
    uint64_t pts;
    uint32_t fb_index;
    uint32_t bytes;
    uint8_t *data;              /* caller-provided backing (IOSurface base address on device) */
    size_t   cap;
} hk_vt_surface_t;

#define HK_VT_HOLD_DECODER  (1u << 0)
#define HK_VT_HOLD_CLIENT   (1u << 1)
#define HK_VT_HOLD_GPU      (1u << 2)

/* VTDecompressionOutputCallback-shaped. surface is NULL on error. */
typedef void (*hk_vt_output_cb)(void *refcon, int32_t status, uint32_t info_flags,
                                hk_vt_surface_t *surface, uint32_t surface_id, uint64_t pts);

typedef struct {
    bool              valid;
    hk_vt_mode_t      mode;
    hk_vt_format_t    fmt;
    hk_vt_plan_t      plan;
    hk_vcp_budget_t   budget;
    hk_vt_ops_t       ops;
    hk_vt_output_cb   cb;
    void             *refcon;
    hk_vt_surface_t   surf[HK_VT_MAX_SURFACES];
    uint32_t          n_surf;
    /* PTS reorder queue (surface ids), emitted in ascending PTS */
    uint32_t          pending[HK_VT_MAX_SURFACES];
    uint32_t          n_pending;
    uint64_t          next_emit_pts;
    bool              have_emit_pts;
    char              last_reply[128];
    bool              fixture_started;   /* cold fixture is one-shot per boot */
    bool              stream_available;  /* kernel advertised + validated STREAM seam */
    bool              have_open_info;     /* plan rebuilt from kernel open_v2 metadata */
    hk_vt_open_info_t open_info;
    uint32_t          frames_out, errors;
} hk_vt_session_t;

int32_t hk_vt_plan_for_format(const hk_vt_format_t *f, hk_vt_plan_t *plan, hk_vcp_budget_t *budget);
bool    hk_vt_cmd_allowed(const char *cmd);
int32_t hk_vt_session_create(hk_vt_session_t *s, const hk_vt_format_t *f, const hk_vt_ops_t *ops,
                             hk_vt_output_cb cb, void *refcon);
int32_t hk_vt_session_attach_surface(hk_vt_session_t *s, uint8_t *backing, size_t cap, uint32_t *id_out);
int32_t hk_vt_decode_fixture(hk_vt_session_t *s, uint32_t n_frames, const uint64_t *pts);
int32_t hk_vt_decode_au(hk_vt_session_t *s, const uint8_t *au, size_t len, uint64_t pts);
int32_t hk_vt_finish_delayed(hk_vt_session_t *s);
/* End of stream: ask the kernel to drain the DPB, then read out whatever
 * frames that released (up to HK_VT_MAX_SURFACES). Call once after the last
 * AU. A session whose ops has no stream_drain returns HK_VT_OK and does
 * nothing, so older kernels keep their previous behaviour. */
int32_t hk_vt_drain(hk_vt_session_t *s);
int32_t hk_vt_surface_release(hk_vt_session_t *s, uint32_t id, uint32_t hold);
void    hk_vt_session_invalidate(hk_vt_session_t *s);

#endif /* HAKIOS_VT_BRIDGE_H */
