#import "hakios_vt_bridge_vt.h"
#import "hakios_vt_vcpdev.h"

#import <CoreFoundation/CoreFoundation.h>
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurfaceRef.h>
#import <stdlib.h>
#include <errno.h>

struct hk_vt_vt_session {
    hk_vt_vcpdev_t      dev;
    hk_vt_session_t     core;
    hk_vt_vt_callback_t cb;
    void               *refcon;
    IOSurfaceRef        surf[HK_VT_MAX_SURFACES];
    uint32_t            n_surf;
    bool                valid;
};

static IOSurfaceRef make_surface(const hk_vt_plan_t *p) {
    NSDictionary *props = @{
        (NSString *)kIOSurfaceWidth:          @(p->pitch),
        (NSString *)kIOSurfaceHeight:         @(p->rows),
        (NSString *)kIOSurfaceBytesPerRow:    @(p->pitch),
        (NSString *)kIOSurfaceAllocSize:      @(p->raw_bytes),
        (NSString *)kIOSurfacePixelFormat:    @(p->pixfmt),
    };
    IOSurfaceRef s = IOSurfaceCreate((__bridge CFDictionaryRef)props);
    if (s) return s;
    /* Some raw decoder layouts do not fit a planar IOSurface description. */
    NSDictionary *raw = @{
        (NSString *)kIOSurfaceWidth:          @(p->raw_bytes),
        (NSString *)kIOSurfaceHeight:         @1,
        (NSString *)kIOSurfaceBytesPerRow:    @(p->raw_bytes),
        (NSString *)kIOSurfaceAllocSize:      @(p->raw_bytes),
    };
    return IOSurfaceCreate((__bridge CFDictionaryRef)raw);
}

static int vcpdev_ops_stream_open(void *ctx, const hk_vt_format_t *f) {
    if (!f) return HK_VT_ERR_PARAM;
    return hk_vt_vcpdev_stream_open(ctx, (uint32_t)f->codec, f->width, f->height, f->bitdepth);
}

static int vcpdev_ops_stream_open_ext(void *ctx, const hk_vt_format_t *f,
                                      const uint8_t *ext, size_t ext_len) {
    if (!f || !ext || ext_len == 0u) return HK_VT_ERR_PARAM;
    int rc = hk_vt_vcpdev_stream_open_ext(ctx, (uint32_t)f->codec, f->width, f->height,
                                          f->bitdepth, ext, ext_len);
    if (rc == -EOPNOTSUPP || rc == -ENOTTY || rc == -ENOSYS)
        return hk_vt_vcpdev_stream_open(ctx, (uint32_t)f->codec, f->width, f->height, f->bitdepth);
    return rc;
}

static int vcpdev_ops_stream_open_v2(void *ctx, const hk_vt_format_t *f,
                                     const uint8_t *ext, size_t ext_len,
                                     hk_vt_open_info_t *info) {
    if (!f || !ext || ext_len == 0u) return HK_VT_ERR_PARAM;
    return hk_vt_vcpdev_stream_open_v2(ctx, (uint32_t)f->codec, f->width, f->height,
                                       f->bitdepth, ext, ext_len, info);
}

static int vcpdev_ops_stream_close(void *ctx) {
    return hk_vt_vcpdev_stream_close(ctx);
}

static long vcpdev_ops_stream_read_frame(void *ctx, uint8_t *dst, size_t cap) {
    return hk_vt_vcpdev_stream_read_frame(ctx, dst, cap, NULL);
}

static long vcpdev_ops_stream_read_frame_meta(void *ctx, uint8_t *dst, size_t cap,
                                              hk_vt_frame_meta_t *meta) {
    return hk_vt_vcpdev_stream_read_frame_meta(ctx, dst, cap, meta);
}

static int vcpdev_ops_stream_drain(void *ctx) {
    return hk_vt_vcpdev_stream_drain(ctx);
}

static void vt_adapter_cb(void *refcon, int32_t status, uint32_t info_flags,
                          hk_vt_surface_t *surface, uint32_t sid, uint64_t pts) {
    hk_vt_vt_session_t *v = (hk_vt_vt_session_t *)refcon;
    IOSurfaceRef ios = NULL;
    if (status == HK_VT_OK && surface && sid < v->n_surf) ios = v->surf[sid];
    v->cb(v->refcon, status, info_flags, ios, pts);
}

int32_t hk_vt_vt_create(hk_vt_vt_session_t **out, const hk_vt_format_t *fmt,
                        hk_vt_vt_callback_t cb, void *refcon) {
    if (!out || !fmt || !cb) return HK_VT_ERR_PARAM;
    *out = NULL;
    hk_vt_vt_session_t *v = (hk_vt_vt_session_t *)calloc(1, sizeof(*v));
    if (!v) return HK_VT_ERR_NO_SURFACE;
    if (hk_vt_vcpdev_init(&v->dev, "/dev/hakios-vcp") != 0) { free(v); return HK_VT_ERR_MALFUNCTION; }
    hk_vt_ops_t ops = {0};
    ops.ctx = &v->dev;
    ops.command = hk_vt_vcpdev_command;
    ops.read_bin = hk_vt_vcpdev_read_bin;
    ops.submit_au = hk_vt_vcpdev_submit_au;
    ops.stream_cap = hk_vt_vcpdev_stream_cap;
    ops.stream_open = vcpdev_ops_stream_open;
    ops.stream_close = vcpdev_ops_stream_close;
    ops.stream_read_frame = vcpdev_ops_stream_read_frame;
    ops.stream_open_ext = vcpdev_ops_stream_open_ext;
    ops.stream_open_v2 = vcpdev_ops_stream_open_v2;
    ops.stream_read_frame_meta = vcpdev_ops_stream_read_frame_meta;
    ops.stream_drain = vcpdev_ops_stream_drain;
    int32_t rc = hk_vt_session_create(&v->core, fmt, &ops, vt_adapter_cb, v);
    if (rc) { hk_vt_vcpdev_close(&v->dev); free(v); return rc; }
    v->cb = cb; v->refcon = refcon;
    for (uint32_t i = 0; i < HK_VT_MAX_SURFACES; i++) {
        IOSurfaceRef s = make_surface(&v->core.plan);
        if (!s) break;
        if (IOSurfaceGetAllocSize(s) < (size_t)v->core.plan.raw_bytes ||
            !IOSurfaceGetBaseAddress(s)) {
            CFRelease(s);
            break;
        }
        uint32_t id = 0;
        if (hk_vt_session_attach_surface(&v->core, (uint8_t *)IOSurfaceGetBaseAddress(s),
                                         IOSurfaceGetAllocSize(s), &id) != HK_VT_OK) {
            CFRelease(s);
            break;
        }
        v->surf[v->n_surf++] = s;
    }
    if (v->n_surf == 0u) {
        hk_vt_session_invalidate(&v->core);
        hk_vt_vcpdev_close(&v->dev);
        free(v);
        return HK_VT_ERR_NO_SURFACE;
    }
    v->valid = true;
    *out = v;
    return HK_VT_OK;
}

int32_t hk_vt_vt_decode_fixture(hk_vt_vt_session_t *v, uint32_t n_frames, const uint64_t *pts) {
    if (!v || !v->valid) return HK_VT_ERR_INVALID_SESSION;
    return hk_vt_decode_fixture(&v->core, n_frames, pts);
}

int32_t hk_vt_vt_decode_au(hk_vt_vt_session_t *v, const uint8_t *au, size_t len, uint64_t pts) {
    if (!v || !v->valid) return HK_VT_ERR_INVALID_SESSION;
    return hk_vt_decode_au(&v->core, au, len, pts);
}

int32_t hk_vt_vt_surface_release(hk_vt_vt_session_t *v, IOSurfaceRef surf, uint32_t hold) {
    if (!v || !v->valid || !surf) return HK_VT_ERR_PARAM;
    for (uint32_t i = 0; i < v->n_surf; i++) {
        if (v->surf[i] == surf)
            return hk_vt_surface_release(&v->core, i, hold);
    }
    return HK_VT_ERR_PARAM;
}

int32_t hk_vt_vt_finish(hk_vt_vt_session_t *v) {
    if (!v || !v->valid) return HK_VT_ERR_INVALID_SESSION;
    return hk_vt_finish_delayed(&v->core);
}

int32_t hk_vt_vt_drain(hk_vt_vt_session_t *v) {
    if (!v || !v->valid) return HK_VT_ERR_INVALID_SESSION;
    return hk_vt_drain(&v->core);
}

void hk_vt_vt_invalidate(hk_vt_vt_session_t *v) {
    if (!v) return;
    if (v->valid) hk_vt_session_invalidate(&v->core);
    for (uint32_t i = 0; i < v->n_surf; i++) {
        if (v->surf[i]) CFRelease(v->surf[i]);
        v->surf[i] = NULL;
    }
    v->n_surf = 0u;
    hk_vt_vcpdev_close(&v->dev);
    v->valid = false;
    free(v);
}

uint32_t hk_vt_vt_surface_bytes(const hk_vt_vt_session_t *v) {
    return (v && v->valid) ? v->core.plan.raw_bytes : 0u;
}

const hk_vt_plan_t *hk_vt_vt_plan(const hk_vt_vt_session_t *v) {
    return (v && v->valid) ? &v->core.plan : NULL;
}