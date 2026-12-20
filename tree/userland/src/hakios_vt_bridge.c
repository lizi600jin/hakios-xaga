#include "hakios_vt_bridge.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <time.h>

/* ---------------------------------------------------------------- whitelist */

static const char *const k_allowed[] = {
    "status", "ro", "stop", "stream-cap",
    "p2b-lat-320-cold", "p2b-lat-720-cold", "p2b-lat-1080-cold",
    "p2b-lat-hevc-320-cold", "p2b-lat-hevc-720-10b-cold",
    "stream-open-hevc-720-10b",
};

bool hk_vt_cmd_allowed(const char *cmd) {
    if (!cmd) return false;
    size_t n = strlen(cmd);
    if (n == 0u || n >= HK_VT_CMD_MAX) return false;
    if (n == 8u && strncmp(cmd, "read-fb", 7) == 0 && cmd[7] >= '0' && cmd[7] <= '9') return true;
    for (size_t i = 0; i < sizeof(k_allowed) / sizeof(k_allowed[0]); i++)
        if (strcmp(cmd, k_allowed[i]) == 0) return true;
    return false;
}

static int32_t vt_cmd(hk_vt_session_t *s, const char *cmd) {
    if (!hk_vt_cmd_allowed(cmd)) return HK_VT_ERR_FORBIDDEN_CMD;
    if (!s->ops.command) return HK_VT_ERR_MALFUNCTION;
    s->last_reply[0] = '\0';
    int rc = s->ops.command(s->ops.ctx, cmd, s->last_reply, sizeof(s->last_reply));
    s->last_reply[sizeof(s->last_reply) - 1u] = '\0';
    if (rc != 0) return HK_VT_ERR_MALFUNCTION;
    /* The VCP char device returns 0 from write() even when its internal
     * state machine failed; the authoritative status is "err=<n>" in the
     * readback.  Never treat err=-6 (dirty one-shot cold session) as OK. */
    const char *ep = strstr(s->last_reply, "err=");
    if (ep != NULL) {
        char *endp = NULL;
        long erv = strtol(ep + 4, &endp, 10);
        if (endp != ep + 4 && erv != 0) return HK_VT_ERR_KERNEL_REPLY;
    }
    return HK_VT_OK;
}

/* ---------------------------------------------------------------- planning */

typedef struct {
    hk_vt_codec_t codec; uint32_t w, h, depth;
    uint32_t layout; hk_vt_metal_path_t metal; uint32_t rows; uint32_t raw; const char *cmd;
} vt_fixture_t;

/* Exactly the decode paths the live kernel exposes today. */
static const vt_fixture_t k_fixtures[] = {
    /* Layout metadata for every live decode path, plus a fixture command only
       where replay is proven safe.  boot-1369 real-silicon tests showed that
       a second cold fixture after a prior 320p session (p2b-lat-720-cold)
       resets into the loader USB-ECM state, and p2b-lat-hevc-720-10b-cold
       consistently ends QUARANTINED (err=-15).  Only 320p H.264 has a replay
       command; larger formats stay STREAM-only until a fresh-boot session
       coordinator exists. */
    { HK_VT_CODEC_H264,  320,  180,  8, HK_VT_LAYOUT_M21S, HK_VT_METAL_M21S_TO_NV12,       192,   92160u, "p2b-lat-320-cold" },
    { HK_VT_CODEC_H264, 1280,  720,  8, HK_VT_LAYOUT_M21S, HK_VT_METAL_M21S_TO_NV12,       736, 1413120u, NULL },
    { HK_VT_CODEC_H264, 1920, 1080,  8, HK_VT_LAYOUT_M2CS, HK_VT_METAL_M2CS_M21S_TO_NV12, 1088, 3146048u, NULL },
    { HK_VT_CODEC_HEVC,  320,  180,  8, HK_VT_LAYOUT_M21S, HK_VT_METAL_M21S_TO_NV12,       192,   92160u, NULL },
    { HK_VT_CODEC_HEVC, 1280,  720, 10, HK_VT_LAYOUT_MTST, HK_VT_METAL_MTST_TO_P010,       768, 1843200u, NULL },
};

int32_t hk_vt_plan_for_format(const hk_vt_format_t *f, hk_vt_plan_t *plan, hk_vcp_budget_t *budget) {
    if (!f || !plan || !budget) return HK_VT_ERR_PARAM;
    memset(plan, 0, sizeof(*plan));
    if ((f->codec != HK_VT_CODEC_H264 && f->codec != HK_VT_CODEC_HEVC) ||
        (f->bitdepth != 8u && f->bitdepth != 10u) || (f->codec == HK_VT_CODEC_H264 && f->bitdepth != 8u))
        return HK_VT_ERR_UNSUPPORTED;
    bool ten = f->bitdepth == 10u;
    hk_vcp_profile_t p = { f->width, f->height, HK_VCP_IDR_FB_COUNT,
                           f->max_au_bytes ? f->max_au_bytes : 1u,
                           ten ? HK_VCP_FMT_MTST_10 : HK_VCP_FMT_NV12_8 };
    uint32_t v = hakios_vcp_live_budget(&p, budget);
    if (v & HK_VCP_LIM_INVAL) return HK_VT_ERR_PARAM;
    if (v) return HK_VT_ERR_UNSUPPORTED;          /* outside 128 L2 / 800 FB pages / 64 KiB BS */

    plan->pixfmt = ten ? HK_VT_PIXFMT_X420 : HK_VT_PIXFMT_420V;
    plan->layout = ten ? HK_VT_LAYOUT_MTST : HK_VT_LAYOUT_M21S;
    plan->metal  = ten ? HK_VT_METAL_MTST_TO_P010 : HK_VT_METAL_M21S_TO_NV12;
    plan->pitch  = budget->buf_w;
    plan->rows   = budget->buf_h;
    plan->raw_bytes = budget->fb_bytes;
    plan->hdr10  = ten;
    plan->fourcc = plan->layout;
    plan->pic_w  = f->width;
    plan->pic_h  = f->height;
    plan->buf_w  = plan->pitch;
    plan->buf_h  = plan->rows;
    for (size_t i = 0; i < sizeof(k_fixtures) / sizeof(k_fixtures[0]); i++) {
        const vt_fixture_t *x = &k_fixtures[i];
        if (x->codec == f->codec && x->w == f->width && x->h == f->height && x->depth == f->bitdepth) {
            plan->layout = x->layout; plan->metal = x->metal; plan->rows = x->rows;
            plan->raw_bytes = x->raw; plan->fixture_cmd = x->cmd;
            plan->fourcc = x->layout;
            plan->pic_w = x->w; plan->pic_h = x->h;
            plan->buf_w = plan->pitch; plan->buf_h = x->rows;
            break;
        }
    }
    return HK_VT_OK;
}

/* Rebuild the decode plan from the exact metadata the kernel collected from
 * the first-IDR VSI (open_v2).  A mismatch or missing field fails closed. */
static int32_t vt_plan_apply_open_info(hk_vt_session_t *s, const hk_vt_open_info_t *info,
                                       const hk_vt_format_t *f) {
    if (!s || !info || !f) return HK_VT_ERR_PARAM;
    if (info->fourcc == 0u || info->pic_w == 0u || info->pic_h == 0u ||
        info->buf_w == 0u || info->buf_h == 0u || info->raw_bytes == 0u)
        return HK_VT_ERR_KERNEL_REPLY;
    if (info->pic_w > info->buf_w || info->pic_h > info->buf_h ||
        info->pic_w < f->width || info->pic_h < f->height)
        return HK_VT_ERR_KERNEL_REPLY;
    uint64_t px15 = (uint64_t)info->pic_w * info->pic_h * 15ull;
    if ((uint64_t)info->raw_bytes * 16ull < px15)
        return HK_VT_ERR_KERNEL_REPLY;
    if ((uint64_t)info->raw_bytes > (uint64_t)HK_VCP_IDR_MAX_FB_PAGES * HK_VCP_PAGE_4K)
        return HK_VT_ERR_KERNEL_REPLY;
    bool ten = f->bitdepth == 10u;
    uint32_t layout, pixfmt;
    hk_vt_metal_path_t metal;
    bool hdr10 = false;
    switch (info->fourcc) {
    case HK_VT_LAYOUT_M21S:
        if (ten) return HK_VT_ERR_KERNEL_REPLY;
        layout = HK_VT_LAYOUT_M21S; pixfmt = HK_VT_PIXFMT_420V;
        metal = HK_VT_METAL_M21S_TO_NV12;
        break;
    case HK_VT_LAYOUT_M2CS:
        if (ten) return HK_VT_ERR_KERNEL_REPLY;
        layout = HK_VT_LAYOUT_M2CS; pixfmt = HK_VT_PIXFMT_420V;
        metal = HK_VT_METAL_M2CS_M21S_TO_NV12;
        break;
    case HK_VT_LAYOUT_MTST:
        if (!ten) return HK_VT_ERR_KERNEL_REPLY;
        layout = HK_VT_LAYOUT_MTST; pixfmt = HK_VT_PIXFMT_X420;
        metal = HK_VT_METAL_MTST_TO_P010; hdr10 = true;
        break;
    default:
        return HK_VT_ERR_KERNEL_REPLY;
    }
    s->open_info = *info;
    s->have_open_info = true;
    s->plan.layout = layout;
    s->plan.metal = metal;
    s->plan.pixfmt = pixfmt;
    s->plan.hdr10 = hdr10;
    s->plan.pitch = info->buf_w;
    s->plan.rows = info->buf_h;
    s->plan.raw_bytes = info->raw_bytes;
    s->plan.fixture_cmd = NULL;
    s->plan.fourcc = info->fourcc;
    s->plan.pic_w = info->pic_w; s->plan.pic_h = info->pic_h;
    s->plan.buf_w = info->buf_w; s->plan.buf_h = info->buf_h;
    return HK_VT_OK;
}

static bool vt_open_errno_fallback(int rc) {
    if (rc == -ENOTTY || rc == -ENOSYS) return true;
#if defined(EOPNOTSUPP)
    if (rc == -EOPNOTSUPP) return true;
#endif
#if defined(ENOTSUP) && (!defined(EOPNOTSUPP) || ENOTSUP != EOPNOTSUPP)
    if (rc == -ENOTSUP) return true;
#endif
    return false;
}

static bool vt_meta_matches(const hk_vt_session_t *s, const hk_vt_frame_meta_t *m, uint32_t got) {
    if (!m || m->bytes != got || m->bytes != s->plan.raw_bytes) return false;
    if (m->fourcc == 0u || m->pic_w == 0u || m->pic_h == 0u || m->buf_w == 0u || m->buf_h == 0u)
        return false;
    if (m->pic_w > m->buf_w || m->pic_h > m->buf_h) return false;
    if (s->have_open_info) {
        if (m->fourcc != s->plan.fourcc ||
            m->pic_w != s->plan.pic_w || m->pic_h != s->plan.pic_h ||
            m->buf_w != s->plan.buf_w || m->buf_h != s->plan.buf_h)
            return false;
    } else {
        if (m->fourcc != s->plan.layout) return false;
        if (m->buf_w != s->plan.pitch || m->buf_h != s->plan.rows) return false;
    }
    return true;
}

/* ---------------------------------------------------------------- session */

int32_t hk_vt_session_create(hk_vt_session_t *s, const hk_vt_format_t *f, const hk_vt_ops_t *ops,
                             hk_vt_output_cb cb, void *refcon) {
    if (!s) return HK_VT_ERR_PARAM;
    memset(s, 0, sizeof(*s));
    if (!f || !ops || !cb || !ops->command || !ops->read_bin) return HK_VT_ERR_PARAM;
    int32_t rc = hk_vt_plan_for_format(f, &s->plan, &s->budget);
    if (rc) return rc;
    s->fmt = *f; s->ops = *ops; s->cb = cb; s->refcon = refcon;
    if (s->plan.fixture_cmd) {
        s->mode = HK_VT_MODE_FIXTURE;
    } else if (ops->submit_au && ops->stream_cap && ops->stream_open &&
               ops->stream_close && (ops->stream_read_frame || ops->stream_read_frame_meta) &&
               ops->stream_cap(ops->ctx) > 0) {
        /* Fail closed: a callback pointer alone is not proof that the live
         * kernel has the STREAM seam.  Capability must be explicitly probed
         * (e.g. vcp stream-cap returns stream=1) or creation stays blocked.
         * Once advertised, open the persistent codec session immediately so
         * decode_au always owns a live session. */
        s->mode = HK_VT_MODE_STREAM;
        bool v2_dyn = (f->extradata && f->extradata_len && ops->stream_open_v2 &&
                       ((f->codec == HK_VT_CODEC_H264 && f->width == 1920u &&
                         f->height == 1080u && f->bitdepth == 8u) ||
                        (f->codec == HK_VT_CODEC_HEVC && f->width == 1280u &&
                         f->height == 720u && f->bitdepth == 10u)));
        if (v2_dyn) {
            hk_vt_open_info_t info;
            memset(&info, 0, sizeof(info));
            int v2rc = ops->stream_open_v2(ops->ctx, f, f->extradata, f->extradata_len, &info);
            if (v2rc == 0) {
                int32_t prc = vt_plan_apply_open_info(s, &info, f);
                if (prc != HK_VT_OK) {
                    if (ops->stream_close) (void)ops->stream_close(ops->ctx);
                    s->mode = HK_VT_MODE_FIXTURE;
                    fprintf(stderr, "hakios-vt: open_v2 metadata invalid (fcc=%#x pic=%ux%u buf=%ux%u raw=%u)\n",
                            info.fourcc, info.pic_w, info.pic_h, info.buf_w, info.buf_h, info.raw_bytes);
                    return prc;
                }
                rc = 0;
            } else if (vt_open_errno_fallback(v2rc)) {
                /* Older kernel without V2: keep the proven 720p-style
                 * OPEN_EXT path and let first-frame metadata verify. */
                fprintf(stderr, "hakios-vt: open_v2 unsupported (%d), falling back to OPEN_EXT\n", v2rc);
                rc = ops->stream_open_ext ?
                    ops->stream_open_ext(ops->ctx, f, f->extradata, f->extradata_len) :
                    ops->stream_open(ops->ctx, f);
            } else {
                rc = v2rc;
            }
        } else if (f->extradata && f->extradata_len && ops->stream_open_ext) {
            rc = ops->stream_open_ext(ops->ctx, f, f->extradata, f->extradata_len);
        } else {
            rc = ops->stream_open(ops->ctx, f);
        }
        if (rc != 0) {
            s->mode = HK_VT_MODE_FIXTURE;
            fprintf(stderr, "hakios-vt: stream open failed rc=%d (%ux%u@%u)\n",
                    rc, f->width, f->height, f->bitdepth);
            return HK_VT_ERR_MALFUNCTION;
        }
        s->stream_available = true;
    } else {
        return HK_VT_ERR_NO_STREAM_PATH;
    }
    s->valid = true;
    return HK_VT_OK;
}

int32_t hk_vt_session_attach_surface(hk_vt_session_t *s, uint8_t *backing, size_t cap, uint32_t *id_out) {
    if (!s || !s->valid) return HK_VT_ERR_INVALID_SESSION;
    if (!backing || !id_out || cap < s->plan.raw_bytes) return HK_VT_ERR_PARAM;
    if (s->n_surf >= HK_VT_MAX_SURFACES) return HK_VT_ERR_NO_SURFACE;
    hk_vt_surface_t *x = &s->surf[s->n_surf];
    memset(x, 0, sizeof(*x));
    x->data = backing; x->cap = cap;
    *id_out = s->n_surf++;
    return HK_VT_OK;
}

static int32_t vt_free_surface(hk_vt_session_t *s, uint32_t *id) {
    for (uint32_t i = 0; i < s->n_surf; i++)
        if (!s->surf[i].in_use && s->surf[i].holds == 0u) { *id = i; return HK_VT_OK; }
    return HK_VT_ERR_NO_SURFACE;
}

static void vt_emit_one(hk_vt_session_t *s) {
    uint32_t best = 0;
    for (uint32_t i = 1; i < s->n_pending; i++)
        if (s->surf[s->pending[i]].pts < s->surf[s->pending[best]].pts) best = i;
    uint32_t id = s->pending[best];
    s->pending[best] = s->pending[--s->n_pending];
    hk_vt_surface_t *x = &s->surf[id];
    x->holds = (x->holds & ~HK_VT_HOLD_DECODER) | HK_VT_HOLD_CLIENT;
    s->next_emit_pts = x->pts; s->have_emit_pts = true;
    s->frames_out++;
    s->cb(s->refcon, HK_VT_OK, 0u, x, id, x->pts);
}

static void vt_error(hk_vt_session_t *s, int32_t st, uint64_t pts) {
    s->errors++;
    s->cb(s->refcon, st, 0u, NULL, 0u, pts);
}

int32_t hk_vt_decode_fixture(hk_vt_session_t *s, uint32_t n_frames, const uint64_t *pts) {
    if (!s || !s->valid) return HK_VT_ERR_INVALID_SESSION;
    if (!pts || n_frames == 0u || n_frames > HK_VT_MAX_SURFACES)
        return HK_VT_ERR_PARAM;
    if (s->mode != HK_VT_MODE_FIXTURE) return HK_VT_ERR_NO_STREAM_PATH;
    /* boot-1370 proved a second cold fixture in the same boot returns
     * err=-6 and leaves the sentinel-filled 0xa0 frame buffers untouched.
     * Fail closed before issuing the command; never surface stale bytes. */
    if (s->fixture_started) {
        vt_error(s, HK_VT_ERR_SESSION_DIRTY, pts[0]);
        return HK_VT_ERR_SESSION_DIRTY;
    }
    int32_t rc = vt_cmd(s, s->plan.fixture_cmd);
    if (rc) { vt_error(s, rc, pts[0]); return rc; }
    s->fixture_started = true;
    for (uint32_t f = 0; f < n_frames; f++) {
        uint32_t id;
        if (vt_free_surface(s, &id)) { vt_error(s, HK_VT_ERR_NO_SURFACE, pts[f]); return HK_VT_ERR_NO_SURFACE; }
        hk_vt_surface_t *x = &s->surf[id];
        char cmd[16];
        snprintf(cmd, sizeof(cmd), "read-fb%u", (unsigned)f);
        if (!hk_vt_cmd_allowed(cmd)) return HK_VT_ERR_FORBIDDEN_CMD;
        long got = s->ops.read_bin(s->ops.ctx, cmd, x->data, x->cap);
        if (got < 0) { vt_error(s, HK_VT_ERR_BAD_DATA, pts[f]); continue; }
        if ((unsigned long)got < s->plan.raw_bytes) { vt_error(s, HK_VT_ERR_SHORT_FRAME, pts[f]); continue; }
        x->in_use = true; x->holds = HK_VT_HOLD_DECODER;
        x->pts = pts[f]; x->fb_index = f; x->bytes = s->plan.raw_bytes;
        s->pending[s->n_pending++] = id;
        while (s->n_pending >= HK_VT_MAX_REORDER) vt_emit_one(s);
    }
    return HK_VT_OK;
}

int32_t hk_vt_decode_au(hk_vt_session_t *s, const uint8_t *au, size_t len, uint64_t pts) {
    if (!s || !s->valid) return HK_VT_ERR_INVALID_SESSION;
    if (!au || len == 0u) return HK_VT_ERR_PARAM;
    if (len > (size_t)HK_VCP_BS_BYTES) { vt_error(s, HK_VT_ERR_BAD_DATA, pts); return HK_VT_ERR_BAD_DATA; }
    if (s->mode != HK_VT_MODE_STREAM || !s->stream_available || !s->ops.submit_au ||
        (!s->ops.stream_read_frame && !s->ops.stream_read_frame_meta))
        return HK_VT_ERR_NO_STREAM_PATH;
    if (s->ops.stream_cap && s->ops.stream_cap(s->ops.ctx) <= 0)
        return HK_VT_ERR_NO_STREAM_PATH;
    uint32_t id;
    if (vt_free_surface(s, &id)) {
        vt_error(s, HK_VT_ERR_NO_SURFACE, pts);
        return HK_VT_ERR_NO_SURFACE;
    }
    int32_t subrc = s->ops.submit_au(s->ops.ctx, au, len, pts);
    if (subrc != 0) {
        vt_error(s, subrc, pts);
        return subrc;
    }
    bool have_meta = (s->ops.stream_read_frame_meta != NULL);
    uint32_t produced = 0u;
    /* B-frame reorder can make several display frames ready after one AU.
     * READ_FRAME now returns at most one FIFO frame per call; drain until
     * EAGAIN so no reordered frame stays behind in the kernel display ring. */
    for (uint32_t iter = 0u; iter < HK_VT_MAX_SURFACES; iter++) {
        if (vt_free_surface(s, &id)) break;
        hk_vt_surface_t *x = &s->surf[id];
        hk_vt_frame_meta_t meta;
        memset(&meta, 0, sizeof(meta));
        long got = have_meta ?
            s->ops.stream_read_frame_meta(s->ops.ctx, x->data, x->cap, &meta) :
            s->ops.stream_read_frame(s->ops.ctx, x->data, x->cap);
        if (got == -EAGAIN || got == -EWOULDBLOCK) {
            /* No more display frames ready for this AU. */
            break;
        }
        if (got < 0) {
            /* Pass the raw kernel/errno value to the callback so diagnostics
             * distinguish EBUSY (-EBUSY), EIO, meta errors, etc. */
            vt_error(s, (int32_t)got, pts);
            return HK_VT_ERR_BAD_DATA;
        }
        if ((size_t)got != s->plan.raw_bytes || (size_t)got > x->cap) {
            vt_error(s, HK_VT_ERR_SHORT_FRAME, pts);
            if (have_meta) hk_vt_session_invalidate(s);
            return HK_VT_ERR_SHORT_FRAME;
        }
        if (have_meta && !vt_meta_matches(s, &meta, (uint32_t)got)) {
            fprintf(stderr, "hakios-vt: frame meta mismatch got=%ld fcc=%#x pic=%ux%u buf=%ux%u plan(fcc=%#x pic=%ux%u buf=%ux%u raw=%u)\n",
                    got, meta.fourcc, meta.pic_w, meta.pic_h, meta.buf_w, meta.buf_h,
                    s->plan.fourcc, s->plan.pic_w, s->plan.pic_h, s->plan.buf_w, s->plan.buf_h,
                    s->plan.raw_bytes);
            vt_error(s, HK_VT_ERR_BAD_DATA, pts);
            hk_vt_session_invalidate(s);
            return HK_VT_ERR_BAD_DATA;
        }
        x->in_use = true;
        x->holds = HK_VT_HOLD_DECODER;
        x->pts = pts + produced;
        x->fb_index = have_meta ? meta.fb_index : (s->frames_out + s->n_pending);
        x->bytes = (uint32_t)got;
        s->pending[s->n_pending++] = id;
        produced++;
        while (s->n_pending >= HK_VT_MAX_REORDER) vt_emit_one(s);
    }
    return HK_VT_OK;
}

/* End of stream: ask the kernel to DRAIN the DPB, then read out the frames
 * that released (the same read loop hk_vt_decode_au uses). Older kernels
 * without stream_drain just return HK_VT_OK. */
int32_t hk_vt_drain(hk_vt_session_t *s) {
    if (!s || !s->valid) return HK_VT_ERR_INVALID_SESSION;
    if (s->mode != HK_VT_MODE_STREAM || !s->stream_available) return HK_VT_OK;
    if (!s->ops.stream_drain) return HK_VT_OK;
    int32_t drc = s->ops.stream_drain(s->ops.ctx);
    if (drc != 0 && drc != -ENOTTY) s->last_reply[0] = 0;
    bool have_meta = (s->ops.stream_read_frame_meta != NULL);
    /* DRAIN_ACK can arrive before the last reordered frames reach the
     * display ring (the ring still had 2 entries after the ACK in the first
     * test), so poll for a short window instead of stopping at the first
     * EAGAIN. */
    unsigned idle_polls = 0u;
    for (unsigned poll = 0u; poll < 150u; poll++) {
        bool got_any = false;
        for (uint32_t iter = 0u; iter < HK_VT_MAX_SURFACES; iter++) {
            uint32_t id;
            if (vt_free_surface(s, &id)) break;
            hk_vt_surface_t *x = &s->surf[id];
            hk_vt_frame_meta_t meta;
            memset(&meta, 0, sizeof(meta));
            long got = have_meta ?
                s->ops.stream_read_frame_meta(s->ops.ctx, x->data, x->cap, &meta) :
                s->ops.stream_read_frame(s->ops.ctx, x->data, x->cap);
            if (got == -EAGAIN || got == -EWOULDBLOCK) break;
            if (got < 0) break;
            if ((size_t)got != s->plan.raw_bytes || (size_t)got > x->cap) break;
            x->in_use = true;
            x->holds = HK_VT_HOLD_DECODER;
            x->pts = s->frames_out + s->n_pending;
            x->bytes = (uint32_t)got;
            s->pending[s->n_pending++] = id;
            while (s->n_pending >= HK_VT_MAX_REORDER) vt_emit_one(s);
            got_any = true;
        }
        if (got_any) { idle_polls = 0u; continue; }
        if (++idle_polls >= 8u) break;
        struct timespec ts = { 0, 5000000L }; /* 5 ms */
        nanosleep(&ts, NULL);
    }
    while (s->n_pending) vt_emit_one(s);
    return drc == -ENOTTY ? HK_VT_OK : drc;
}

int32_t hk_vt_finish_delayed(hk_vt_session_t *s) {
    if (!s || !s->valid) return HK_VT_ERR_INVALID_SESSION;
    while (s->n_pending) vt_emit_one(s);
    return HK_VT_OK;
}

int32_t hk_vt_surface_release(hk_vt_session_t *s, uint32_t id, uint32_t hold) {
    if (!s || !s->valid) return HK_VT_ERR_INVALID_SESSION;
    if (id >= s->n_surf || (hold & ~(HK_VT_HOLD_CLIENT | HK_VT_HOLD_GPU)) || hold == 0u) return HK_VT_ERR_PARAM;
    hk_vt_surface_t *x = &s->surf[id];
    if ((x->holds & hold) != hold) return HK_VT_ERR_PARAM;
    x->holds &= ~hold;
    if (x->holds == 0u) x->in_use = false;
    return HK_VT_OK;
}

/* GPU stage acquires before encoding from the surface (called by the ObjC adapter). */
int32_t hk_vt_surface_gpu_acquire(hk_vt_session_t *s, uint32_t id);
int32_t hk_vt_surface_gpu_acquire(hk_vt_session_t *s, uint32_t id) {
    if (!s || !s->valid) return HK_VT_ERR_INVALID_SESSION;
    if (id >= s->n_surf || !(s->surf[id].holds & HK_VT_HOLD_CLIENT) || (s->surf[id].holds & HK_VT_HOLD_GPU))
        return HK_VT_ERR_PARAM;
    s->surf[id].holds |= HK_VT_HOLD_GPU;
    return HK_VT_OK;
}

void hk_vt_session_invalidate(hk_vt_session_t *s) {
    if (!s) return;
    if (s->valid) {
        if (s->mode == HK_VT_MODE_STREAM && s->stream_available && s->ops.stream_close) {
            if (s->ops.stream_close(s->ops.ctx) != 0) s->errors++;
        } else if (s->ops.command) {
            (void)vt_cmd(s, "stop");
        }
    }
    s->stream_available = false;
    s->valid = false;
    s->n_pending = 0u;
}
