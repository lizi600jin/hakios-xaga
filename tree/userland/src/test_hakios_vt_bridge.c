#include "hakios_vt_bridge.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int32_t hk_vt_surface_gpu_acquire(hk_vt_session_t *s, uint32_t id);

typedef struct {
    int cmd_calls, stop_calls, read_calls, submit_calls, short_frame_once, force_err;
    int stream_open_calls, stream_close_calls, read_frame_calls;
    int stream_open_rc, read_frame_rc;
    char last_cmd[64];
} mock_ctx_t;

static int mock_cmd(void *ctx, const char *cmd, char *reply, size_t cap) {
    mock_ctx_t *m = (mock_ctx_t *)ctx;
    m->cmd_calls++;
    snprintf(m->last_cmd, sizeof(m->last_cmd), "%s", cmd);
    if (strcmp(cmd, "stop") == 0) m->stop_calls++;
    if (reply && cap) {
        if (m->force_err) snprintf(reply, cap, "state=READY_SEEN_AND_STOPPED_COLD err=-6 ok:%s", cmd);
        else snprintf(reply, cap, "state=READY err=0 ok:%s", cmd);
    }
    return 0;
}

static long mock_read_bin(void *ctx, const char *cmd, uint8_t *dst, size_t cap) {
    mock_ctx_t *m = (mock_ctx_t *)ctx;
    (void)cmd;
    m->read_calls++;
    if (m->short_frame_once) {
        m->short_frame_once = 0;
        memset(dst, 0xAA, cap > 64 ? 64 : cap);
        return 64;
    }
    memset(dst, 0x5A, cap);
    return (long)cap;
}

static int mock_submit(void *ctx, const uint8_t *au, size_t len, uint64_t pts) {
    mock_ctx_t *m = (mock_ctx_t *)ctx;
    (void)au; (void)len; (void)pts;
    m->submit_calls++;
    return 0;
}

static int mock_stream_cap(void *ctx) {
    mock_ctx_t *m = (mock_ctx_t *)ctx;
    return m->force_err ? 0 : 1;
}

static int mock_stream_open(void *ctx, const hk_vt_format_t *fmt) {
    mock_ctx_t *m = (mock_ctx_t *)ctx;
    (void)fmt;
    m->stream_open_calls++;
    return m->stream_open_rc;
}

static int mock_stream_close(void *ctx) {
    mock_ctx_t *m = (mock_ctx_t *)ctx;
    m->stream_close_calls++;
    return 0;
}

static long mock_stream_read_frame(void *ctx, uint8_t *dst, size_t cap) {
    mock_ctx_t *m = (mock_ctx_t *)ctx;
    m->read_frame_calls++;
    if (m->read_frame_rc != 0) return m->read_frame_rc;
    memset(dst, 0x33, cap);
    return (long)cap;
}

typedef struct {
    int ok_count, err_count, auto_release;
    int32_t last_status;
    uint64_t pts_log[16];
    hk_vt_session_t *sess;
} cb_ctx_t;

static void test_cb(void *refcon, int32_t status, uint32_t flags,
                    hk_vt_surface_t *surf, uint32_t sid, uint64_t pts) {
    cb_ctx_t *c = (cb_ctx_t *)refcon;
    (void)flags;
    c->last_status = status;
    if (status == HK_VT_OK) {
        assert(surf && (surf->holds & HK_VT_HOLD_CLIENT));
        c->pts_log[c->ok_count++] = pts;
        if (c->auto_release) {
            assert(hk_vt_surface_gpu_acquire(c->sess, sid) == HK_VT_OK);
            assert(hk_vt_surface_release(c->sess, sid, HK_VT_HOLD_CLIENT) == HK_VT_OK);
            assert(surf->in_use == true);
            assert(hk_vt_surface_release(c->sess, sid, HK_VT_HOLD_GPU) == HK_VT_OK);
            assert(surf->in_use == false);
        }
    } else {
        assert(surf == NULL);
        c->err_count++;
    }
}

static void test_plans_and_whitelist(void) {
    hk_vt_plan_t plan; hk_vcp_budget_t bud;
    hk_vt_format_t f1080 = { HK_VT_CODEC_H264, 1920, 1080, 8, 40465 };
    assert(hk_vt_plan_for_format(&f1080, &plan, &bud) == HK_VT_OK);
    assert(plan.pixfmt == HK_VT_PIXFMT_420V && plan.layout == HK_VT_LAYOUT_M2CS);
    assert(plan.metal == HK_VT_METAL_M2CS_M21S_TO_NV12 && !plan.hdr10 && plan.raw_bytes > 0);

    hk_vt_format_t fhdr = { HK_VT_CODEC_HEVC, 1280, 720, 10, 20000 };
    assert(hk_vt_plan_for_format(&fhdr, &plan, &bud) == HK_VT_OK);
    assert(plan.pixfmt == HK_VT_PIXFMT_X420 && plan.layout == HK_VT_LAYOUT_MTST);
    assert(plan.metal == HK_VT_METAL_MTST_TO_P010 && plan.hdr10);

    assert(hk_vt_cmd_allowed("stop") && hk_vt_cmd_allowed("stream-cap") && hk_vt_cmd_allowed("read-fb0"));
    assert(!hk_vt_cmd_allowed("reboot-bootloader") && !hk_vt_cmd_allowed("hyp") && !hk_vt_cmd_allowed("p1a-boot"));
}

static void test_fixture_reorder_and_short_frame(void) {
    mock_ctx_t m = {0};
    hk_vt_ops_t ops = { &m, mock_cmd, mock_read_bin, NULL, NULL, NULL, NULL, NULL };
    hk_vt_session_t s;
    cb_ctx_t c = { .sess = &s, .auto_release = 1 };
    hk_vt_format_t f = { HK_VT_CODEC_H264, 320, 180, 8, 16384 };
    assert(hk_vt_session_create(&s, &f, &ops, test_cb, &c) == HK_VT_OK);
    hk_vt_session_t blocked; hk_vt_format_t f1080b = { HK_VT_CODEC_H264, 1920, 1080, 8, 60000 };
    assert(hk_vt_session_create(&blocked, &f1080b, &ops, test_cb, &c) == HK_VT_ERR_NO_STREAM_PATH);

    uint8_t *bufs[4];
    for (int i = 0; i < 4; i++) {
        bufs[i] = (uint8_t *)malloc(s.plan.raw_bytes);
        uint32_t id = 99;
        assert(bufs[i] && hk_vt_session_attach_surface(&s, bufs[i], s.plan.raw_bytes, &id) == HK_VT_OK && id == (uint32_t)i);
    }
    uint64_t pts[4] = { 300, 100, 200, 400 };
    assert(hk_vt_decode_fixture(&s, 4, pts) == HK_VT_OK && hk_vt_finish_delayed(&s) == HK_VT_OK);
    assert(c.ok_count == 4 && c.err_count == 0);
    assert(c.pts_log[0] == 100 && c.pts_log[1] == 200 && c.pts_log[2] == 300 && c.pts_log[3] == 400);

    /* Second fixture in same boot is rejected BEFORE touching read-fb. */
    int reads_before = m.read_calls;
    uint64_t pts2[1] = { 500 };
    assert(hk_vt_decode_fixture(&s, 1, pts2) == HK_VT_ERR_SESSION_DIRTY);
    assert(m.read_calls == reads_before && c.err_count == 1 && c.last_status == HK_VT_ERR_SESSION_DIRTY);

    uint8_t dummy[8] = {0};
    assert(hk_vt_decode_au(&s, dummy, sizeof(dummy), 600) == HK_VT_ERR_NO_STREAM_PATH);
    assert(hk_vt_decode_au(&s, dummy, HK_VCP_BS_BYTES + 1u, 600) == HK_VT_ERR_BAD_DATA);

    hk_vt_session_invalidate(&s);
    assert(m.stop_calls == 1 && hk_vt_finish_delayed(&s) == HK_VT_ERR_INVALID_SESSION);
    for (int i = 0; i < 4; i++) free(bufs[i]);
}

static void test_fixture_short_frame_and_kernel_err(void) {
    mock_ctx_t m = {0};
    hk_vt_ops_t ops = { &m, mock_cmd, mock_read_bin, NULL, NULL, NULL, NULL, NULL };
    hk_vt_session_t s; cb_ctx_t c = { .sess = &s, .auto_release = 0 };
    hk_vt_format_t f = { HK_VT_CODEC_H264, 320, 180, 8, 16384 };
    assert(hk_vt_session_create(&s, &f, &ops, test_cb, &c) == HK_VT_OK);
    uint8_t *buf = (uint8_t *)malloc(s.plan.raw_bytes); uint32_t id = 0;
    assert(buf && hk_vt_session_attach_surface(&s, buf, s.plan.raw_bytes, &id) == HK_VT_OK);
    m.short_frame_once = 1;
    uint64_t pts[1] = { 500 };
    assert(hk_vt_decode_fixture(&s, 1, pts) == HK_VT_OK);
    assert(c.err_count == 1 && c.last_status == HK_VT_ERR_SHORT_FRAME);
    hk_vt_session_invalidate(&s);

    memset(&m, 0, sizeof(m)); m.force_err = 1;
    assert(hk_vt_session_create(&s, &f, &ops, test_cb, &c) == HK_VT_OK);
    id = 0; assert(hk_vt_session_attach_surface(&s, buf, s.plan.raw_bytes, &id) == HK_VT_OK);
    int reads_before = m.read_calls;
    assert(hk_vt_decode_fixture(&s, 1, pts) == HK_VT_ERR_KERNEL_REPLY);
    assert(m.read_calls == reads_before && s.fixture_started == false);
    hk_vt_session_invalidate(&s);
    free(buf);
}

static void test_stream_seam(void) {
    mock_ctx_t m = {0};
    hk_vt_ops_t ops = { &m, mock_cmd, mock_read_bin, mock_submit, mock_stream_cap,
                        mock_stream_open, mock_stream_close, mock_stream_read_frame };
    hk_vt_session_t s; cb_ctx_t c = { .sess = &s, .auto_release = 0 };
    hk_vt_format_t f = { HK_VT_CODEC_H264, 1280, 720, 8, 32000 };
    assert(hk_vt_session_create(&s, &f, &ops, test_cb, &c) == HK_VT_OK &&
           s.mode == HK_VT_MODE_STREAM && s.stream_available && m.stream_open_calls == 1);

    uint8_t *bufs[4];
    for (int i = 0; i < 4; i++) {
        bufs[i] = (uint8_t *)malloc(s.plan.raw_bytes);
        uint32_t id = 99;
        assert(bufs[i] && hk_vt_session_attach_surface(&s, bufs[i], s.plan.raw_bytes, &id) == HK_VT_OK &&
               id == (uint32_t)i);
    }
    uint8_t au[16] = { 0, 0, 0, 1, 0x67 };
    uint64_t pts[4] = { 300, 100, 200, 400 };
    for (int i = 0; i < 4; i++)
        assert(hk_vt_decode_au(&s, au, sizeof(au), pts[i]) == HK_VT_OK);
    assert(m.submit_calls == 4 && m.read_frame_calls == 4);
    assert(hk_vt_finish_delayed(&s) == HK_VT_OK);
    assert(c.ok_count == 4 && c.err_count == 0);
    assert(c.pts_log[0] == 100 && c.pts_log[1] == 200 &&
           c.pts_log[2] == 300 && c.pts_log[3] == 400);
    for (int i = 0; i < 4; i++) {
        assert(hk_vt_surface_release(&s, (uint32_t)i, HK_VT_HOLD_CLIENT) == HK_VT_OK);
        free(bufs[i]);
    }

    /* Short frame from kernel must be reported, never reordered as OK. */
    uint8_t *buf = (uint8_t *)malloc(s.plan.raw_bytes); uint32_t id = 0;
    assert(buf && hk_vt_session_attach_surface(&s, buf, s.plan.raw_bytes, &id) == HK_VT_OK);
    m.read_frame_rc = 64;
    assert(hk_vt_decode_au(&s, au, sizeof(au), 500) == HK_VT_ERR_SHORT_FRAME);
    assert(c.err_count == 1 && c.last_status == HK_VT_ERR_SHORT_FRAME);
    m.read_frame_rc = 0;

    /* Capability withdrawal must fail closed (kernel lacks live STREAM seam). */
    m.force_err = 1;
    int subs = m.submit_calls;
    assert(hk_vt_decode_au(&s, au, sizeof(au), 2000) == HK_VT_ERR_NO_STREAM_PATH);
    assert(m.submit_calls == subs);
    m.force_err = 0;
    hk_vt_session_invalidate(&s);
    assert(m.stream_close_calls == 1 && m.stop_calls == 0);

    /* stream_open failure aborts creation. */
    memset(&m, 0, sizeof(m)); m.stream_open_rc = -5;
    assert(hk_vt_session_create(&s, &f, &ops, test_cb, &c) == HK_VT_ERR_MALFUNCTION);
    assert(!s.valid && m.stream_open_calls == 1);

    /* Missing read_frame callback is never accepted as STREAM. */
    memset(&m, 0, sizeof(m));
    hk_vt_ops_t noframe = { &m, mock_cmd, mock_read_bin, mock_submit, mock_stream_cap,
                            mock_stream_open, mock_stream_close, NULL };
    assert(hk_vt_session_create(&s, &f, &noframe, test_cb, &c) == HK_VT_ERR_NO_STREAM_PATH);
    assert(m.stream_open_calls == 0);

    /* submit_au pointer alone without stream_cap is never accepted. */
    memset(&m, 0, sizeof(m));
    hk_vt_ops_t nocap = { &m, mock_cmd, mock_read_bin, mock_submit, NULL,
                          mock_stream_open, mock_stream_close, mock_stream_read_frame };
    assert(hk_vt_session_create(&s, &f, &nocap, test_cb, &c) == HK_VT_ERR_NO_STREAM_PATH);
    free(buf);
}

int main(void) {
    test_plans_and_whitelist();
    test_fixture_reorder_and_short_frame();
    test_fixture_short_frame_and_kernel_err();
    test_stream_seam();
    printf("PASS: test_hakios_vt_bridge (plans, whitelist, reorder, GPU-hold, short-frame, stream-seam)\n");
    return 0;
}
