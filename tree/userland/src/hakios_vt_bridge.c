#include "hakios_vt_bridge.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

/* ---------------------------------------------------------------- whitelist */

static const char *const k_allowed[] = {
    "status", "ro", "stop", "stream-cap",
    "p2b-lat-320-cold", "p2b-lat-720-cold", "p2b-lat-1080-cold",
    "p2b-lat-hevc-320-cold", "p2b-lat-hevc-720-10b-cold",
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
    for (size_t i = 0; i < sizeof(k_fixtures) / sizeof(k_fixtures[0]); i++) {
        const vt_fixture_t *x = &k_fixtures[i];
        if (x->codec == f->codec && x->w == f->width && x->h == f->height && x->depth == f->bitdepth) {
            plan->layout = x->layout; plan->metal = x->metal; plan->rows = x->rows;
            plan->raw_bytes = x->raw; plan->fixture_cmd = x->cmd;
            break;
        }
    }
    return HK_VT_OK;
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
               ops->stream_close && ops->stream_read_frame &&
               ops->stream_cap(ops->ctx) > 0) {
        /* Fail closed: a callback pointer alone is not proof that the live
         * kernel has the STREAM seam.  Capability must be explicitly probed
         * (e.g. vcp stream-cap returns stream=1) or creation stays blocked.
         * Once advertised, open the persistent codec session immediately so
         * decode_au always owns a live session. */
        s->mode = HK_VT_MODE_STREAM;
        if (f->extradata && f->extradata_len && ops->stream_open_ext)
            rc = ops->stream_open_ext(ops->ctx, f, f->extradata, f->extradata_len);
        else
            rc = ops->stream_open(ops->ctx, f);
        if (rc != 0) {
            s->mode = HK_VT_MODE_FIXTURE;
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
        !s->ops.stream_read_frame)
        return HK_VT_ERR_NO_STREAM_PATH;
    if (s->ops.stream_cap && s->ops.stream_cap(s->ops.ctx) <= 0)
        return HK_VT_ERR_NO_STREAM_PATH;
    uint32_t id;
    if (vt_free_surface(s, &id)) {
        vt_error(s, HK_VT_ERR_NO_SURFACE, pts);
        return HK_VT_ERR_NO_SURFACE;
    }
    hk_vt_surface_t *x = &s->surf[id];
    if (s->ops.submit_au(s->ops.ctx, au, len, pts) != 0) {
        vt_error(s, HK_VT_ERR_MALFUNCTION, pts);
        return HK_VT_ERR_MALFUNCTION;
    }
    long got = s->ops.stream_read_frame(s->ops.ctx, x->data, x->cap);
    if (got < 0) {
        vt_error(s, HK_VT_ERR_BAD_DATA, pts);
        return HK_VT_ERR_BAD_DATA;
    }
    if ((size_t)got < s->plan.raw_bytes) {
        vt_error(s, HK_VT_ERR_SHORT_FRAME, pts);
        return HK_VT_ERR_SHORT_FRAME;
    }
    x->in_use = true;
    x->holds = HK_VT_HOLD_DECODER;
    x->pts = pts;
    x->fb_index = s->frames_out + s->n_pending;
    x->bytes = (uint32_t)got;
    s->pending[s->n_pending++] = id;
    while (s->n_pending >= HK_VT_MAX_REORDER) vt_emit_one(s);
    return HK_VT_OK;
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
