#ifndef HAKIOS_VT_BRIDGE_VT_H
#define HAKIOS_VT_BRIDGE_VT_H

#include <IOSurface/IOSurfaceRef.h>
#include "hakios_vt_bridge.h"

/*
 * VTDecompressionSession-shaped adapter around hakios_vt_bridge.
 * Each decoder surface is backed by an IOSurface so the GPU stage
 * (hakios_video_metal.h) can import it without a copy.
 */

typedef struct hk_vt_vt_session hk_vt_vt_session_t;

typedef void (*hk_vt_vt_callback_t)(void *refcon, int32_t status, uint32_t info_flags,
                                    IOSurfaceRef surface, uint64_t pts);

int32_t hk_vt_vt_create(hk_vt_vt_session_t **out, const hk_vt_format_t *fmt,
                        hk_vt_vt_callback_t cb, void *refcon);
int32_t hk_vt_vt_decode_fixture(hk_vt_vt_session_t *v, uint32_t n_frames, const uint64_t *pts);
int32_t hk_vt_vt_decode_au(hk_vt_vt_session_t *v, const uint8_t *au, size_t len, uint64_t pts);
int32_t hk_vt_vt_finish(hk_vt_vt_session_t *v);
int32_t hk_vt_vt_drain(hk_vt_vt_session_t *v);
int32_t hk_vt_vt_surface_release(hk_vt_vt_session_t *v, IOSurfaceRef surf, uint32_t hold);
void    hk_vt_vt_invalidate(hk_vt_vt_session_t *v);
uint32_t hk_vt_vt_surface_bytes(const hk_vt_vt_session_t *v);
const hk_vt_plan_t *hk_vt_vt_plan(const hk_vt_vt_session_t *v);

#endif