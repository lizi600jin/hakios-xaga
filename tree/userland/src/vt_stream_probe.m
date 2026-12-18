#import <Foundation/Foundation.h>
#import <IOSurface/IOSurfaceRef.h>
#include "hakios_vt_bridge_vt.h"
#include "vdec_vectors_720p.h"
#include <stdio.h>
#include <string.h>

static uint64_t fnv1a(const uint8_t *p, size_t n) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}

typedef struct { int ok, err; uint64_t last_pts; uint64_t hash; uint32_t bytes; hk_vt_vt_session_t *v; } cb_t;

static void on_vt(void *refcon, int32_t status, uint32_t info, IOSurfaceRef surf, uint64_t pts) {
    cb_t *c = (cb_t *)refcon;
    (void)info;
    if (status != HK_VT_OK || !surf) { c->err++; printf("vtstream: cb err st=%d surf=%p pts=%llu\n", status, surf, (unsigned long long)pts); return; }
    IOSurfaceLock(surf, kIOSurfaceLockReadOnly, NULL);
    uint8_t *base = (uint8_t *)IOSurfaceGetBaseAddress(surf);
    size_t alloc = IOSurfaceGetAllocSize(surf);
    uint64_t h = base && alloc ? fnv1a(base, alloc < 4096 ? alloc : 4096) : 0;
    if (base && alloc > 0 && (c->ok < 2 || ((c->ok + 1) % 12) == 0))
        printf("vtstream: cb ok pts=%llu alloc=%zu hash=%016llx first=%02x%02x%02x%02x\n",
            (unsigned long long)pts, alloc, (unsigned long long)h, base[0], base[1], base[2], base[3]);
    IOSurfaceUnlock(surf, kIOSurfaceLockReadOnly, NULL);
    c->ok++; c->last_pts = pts; c->hash = h; c->bytes = (uint32_t)alloc;
    if (c->v) {
        int32_t rrc = hk_vt_vt_surface_release(c->v, surf, HK_VT_HOLD_CLIENT);
        if (rrc != HK_VT_OK) { c->err++; printf("vtstream: release rc=%d\n", rrc); }
    }
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    int n = (argc > 1) ? atoi(argv[1]) : 72;
    if (n < 1 || n > 10000) n = 72;
    cb_t c = {0};
    hk_vt_vt_session_t *v = NULL;
    hk_vt_format_t f = { HK_VT_CODEC_H264, 1280, 720, 8, 65536 };
    int32_t rc = hk_vt_vt_create(&v, &f, on_vt, &c);
    printf("vtstream: create rc=%d v=%p\n", rc, v);
    if (rc != HK_VT_OK) return 2;
    c.v = v;
    const uint8_t *au = kVcpMulti720Au1;
    size_t len = sizeof(kVcpMulti720Au1);
    printf("vtstream: n=%d\n", n);
    for (int i = 0; i < n; i++) {
        uint64_t pts = (uint64_t)(((i * 5) % n) + 1) * 100u;
        rc = hk_vt_vt_decode_au(v, au, len, pts);
        if (i < 3 || (i % 12) == 11 || rc != HK_VT_OK)
            printf("vtstream: decode[%d] pts=%llu rc=%d\n", i, (unsigned long long)pts, rc);
        if (rc != HK_VT_OK) break;
    }
    int32_t frc = hk_vt_vt_finish(v);
    printf("vtstream: finish rc=%d ok=%d err=%d last_pts=%llu hash=%016llx\n",
        frc, c.ok, c.err, (unsigned long long)c.last_pts, (unsigned long long)c.hash);
    hk_vt_vt_invalidate(v);
    printf("vtstream: done %s\n", (c.ok == n && c.err == 0 && frc == 0) ? "PASS" : "FAIL");
    return (c.ok == n && c.err == 0 && frc == 0) ? 0 : 3;
}
