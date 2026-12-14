#include "hakios.mt6895_vdec_pool.h"
#include <string.h>

static uint32_t align_up(uint32_t v, uint32_t a) { return (v + a - 1U) & ~(a - 1U); }

void hakios_vdec_compute_budget(hakios_vdec_profile_t prof, uint32_t max_au_bytes,
                                hakios_vdec_budget_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    switch (prof) {
    case HAKIOS_VDEC_PROF_320P_8B:
        out->width = 320U; out->height = 180U; out->bpp_bytes = 1U;
        out->num_slots = 8U; out->hw_pages = 2048U; break;
    case HAKIOS_VDEC_PROF_720P_8B:
        out->width = 1280U; out->height = 720U; out->bpp_bytes = 1U;
        out->num_slots = 8U; out->hw_pages = 4096U; break;
    case HAKIOS_VDEC_PROF_720P_10B:
        out->width = 1280U; out->height = 720U; out->bpp_bytes = 2U;
        out->num_slots = 8U; out->hw_pages = 4096U; break;
    case HAKIOS_VDEC_PROF_1080P_8B:
    default:
        out->width = 1920U; out->height = 1080U; out->bpp_bytes = 1U;
        out->num_slots = 6U; out->hw_pages = 8192U; break;
    }
    out->buf_w = align_up(out->width, 16U);
    out->buf_h = align_up(out->height, 32U);
    out->fb_bytes = (out->buf_w * out->buf_h * 3U / 2U) * out->bpp_bytes;
    out->fb_pages = (out->fb_bytes + HAKIOS_VDEC_PAGE_SIZE - 1U) / HAKIOS_VDEC_PAGE_SIZE;
    uint32_t bs_p = (max_au_bytes + HAKIOS_VDEC_PAGE_SIZE - 1U) / HAKIOS_VDEC_PAGE_SIZE;
    if (bs_p == 0U) bs_p = 1U;
    out->bs_pages = bs_p;

    /* Exact match to vcp_budget_calc.py (d7+d8+ube=35, l2_hw, l2_idr+1, pool=64K+align16K(L2*1K)+16K) */
    uint32_t idr_pages = out->fb_pages * out->num_slots + bs_p;
    uint32_t l2_hw = (out->hw_pages + 255U) / 256U;
    uint32_t l2_idr = (idr_pages + 255U) / 256U + 1U;
    out->l2_tables_needed = 35U + l2_hw + l2_idr;
    out->pool_bytes_needed = 81920U + align_up(out->l2_tables_needed * 1024U, 16384U);
}

hakios_vdec_rc_t hakios_vdec_ring_init(hakios_vdec_ring_t *r, hakios_vdec_profile_t prof,
                                       uint32_t max_au_bytes, uint32_t pool_cap_bytes,
                                       uint32_t l2_cap_tables) {
    if (!r) return HAKIOS_VDEC_ERR_INVAL;
    memset(r, 0, sizeof(*r));
    hakios_vdec_compute_budget(prof, max_au_bytes, &r->budget);
    r->pool_cap_bytes = pool_cap_bytes;
    r->l2_cap_tables = l2_cap_tables;
    if (r->budget.pool_bytes_needed > pool_cap_bytes || r->budget.l2_tables_needed > l2_cap_tables) {
        return HAKIOS_VDEC_ERR_POOL_CAP;
    }
    r->l2_allocated = r->budget.l2_tables_needed;
    uint64_t iova_base = 0x20000000ULL;
    uint64_t y_bytes = (uint64_t)r->budget.buf_w * (uint64_t)r->budget.buf_h * r->budget.bpp_bytes;
    uint64_t slot_stride = (uint64_t)r->budget.fb_pages * HAKIOS_VDEC_PAGE_SIZE;
    for (uint32_t i = 0; i < r->budget.num_slots; i++) {
        r->slots[i].state = HAKIOS_SLOT_FREE;
        r->slots[i].iova_y = iova_base + (uint64_t)i * slot_stride;
        r->slots[i].iova_uv = r->slots[i].iova_y + y_bytes;
    }
    return HAKIOS_VDEC_OK;
}

static void maybe_recycle(hakios_vdec_slot_t *s) {
    if (s->state == HAKIOS_SLOT_DISPLAY_QUEUED && !s->dpb_ref && !s->display_held) {
        s->state = HAKIOS_SLOT_FREE;
        s->poc = 0; s->pts = 0;
    }
}

hakios_vdec_rc_t hakios_vdec_ring_acquire(hakios_vdec_ring_t *r, uint32_t au_bytes,
                                          uint32_t poc, uint64_t pts, bool is_ref,
                                          uint32_t *slot_out) {
    if (!r || !slot_out || r->l2_allocated == 0U) return HAKIOS_VDEC_ERR_INVAL;
    if (au_bytes == 0U || au_bytes > r->budget.bs_pages * HAKIOS_VDEC_PAGE_SIZE) {
        return HAKIOS_VDEC_ERR_BS_SMALL;
    }
    uint32_t n = r->budget.num_slots;
    for (uint32_t k = 0; k < n; k++) {
        uint32_t idx = (r->next_alloc_cursor + k) % n;
        if (r->slots[idx].state == HAKIOS_SLOT_FREE) {
            r->slots[idx].state = HAKIOS_SLOT_DECODING;
            r->slots[idx].poc = poc;
            r->slots[idx].pts = pts;
            r->slots[idx].dpb_ref = is_ref;
            r->slots[idx].display_held = true;
            r->next_alloc_cursor = (idx + 1U) % n;
            *slot_out = idx;
            return HAKIOS_VDEC_OK;
        }
    }
    return HAKIOS_VDEC_RING_FULL;
}

hakios_vdec_rc_t hakios_vdec_ring_decode_done(hakios_vdec_ring_t *r, uint32_t slot) {
    if (!r || slot >= r->budget.num_slots) return HAKIOS_VDEC_ERR_BAD_SLOT;
    if (r->slots[slot].state != HAKIOS_SLOT_DECODING) return HAKIOS_VDEC_ERR_BAD_SLOT;
    r->slots[slot].state = HAKIOS_SLOT_DISPLAY_QUEUED;
    return HAKIOS_VDEC_OK;
}

hakios_vdec_rc_t hakios_vdec_ring_release_display(hakios_vdec_ring_t *r, uint32_t slot) {
    if (!r || slot >= r->budget.num_slots) return HAKIOS_VDEC_ERR_BAD_SLOT;
    hakios_vdec_slot_t *s = &r->slots[slot];
    if (s->state != HAKIOS_SLOT_DISPLAY_QUEUED || !s->display_held) return HAKIOS_VDEC_ERR_BAD_SLOT;
    s->display_held = false;
    maybe_recycle(s);
    return HAKIOS_VDEC_OK;
}

hakios_vdec_rc_t hakios_vdec_ring_unref_dpb(hakios_vdec_ring_t *r, uint32_t slot) {
    if (!r || slot >= r->budget.num_slots) return HAKIOS_VDEC_ERR_BAD_SLOT;
    hakios_vdec_slot_t *s = &r->slots[slot];
    if (s->state == HAKIOS_SLOT_FREE || !s->dpb_ref) return HAKIOS_VDEC_ERR_BAD_SLOT;
    s->dpb_ref = false;
    maybe_recycle(s);
    return HAKIOS_VDEC_OK;
}

void hakios_vdec_ring_flush(hakios_vdec_ring_t *r) {
    if (!r) return;
    for (uint32_t i = 0; i < r->budget.num_slots; i++) {
        r->slots[i].state = HAKIOS_SLOT_FREE;
        r->slots[i].dpb_ref = false;
        r->slots[i].display_held = false;
        r->slots[i].poc = 0; r->slots[i].pts = 0;
    }
    r->next_alloc_cursor = 0;
}

void hakios_vdec_ring_teardown(hakios_vdec_ring_t *r) {
    if (!r) return;
    hakios_vdec_ring_flush(r);
    r->l2_allocated = 0;
}

#if defined(KERNEL) || defined(MACH_KERNEL_PRIVATE)
#include <libkern/libkern.h>
#include <sys/sysctl.h>

static int
vdec_pool_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    hakios_vdec_budget_t b320, b720, b720_10, b1080;
    hakios_vdec_compute_budget(HAKIOS_VDEC_PROF_320P_8B, 4096U, &b320);
    hakios_vdec_compute_budget(HAKIOS_VDEC_PROF_720P_8B, 17855U, &b720);
    hakios_vdec_compute_budget(HAKIOS_VDEC_PROF_720P_10B, 5107U, &b720_10);
    hakios_vdec_compute_budget(HAKIOS_VDEC_PROF_1080P_8B, 32768U, &b1080);

    hakios_vdec_ring_t ring;
    hakios_vdec_rc_t rc_init = hakios_vdec_ring_init(&ring, HAKIOS_VDEC_PROF_720P_8B,
        32768U, HAKIOS_VDEC_POOL_BYTES_720P, HAKIOS_VDEC_L2_LIMIT_720P);
    uint32_t s0 = 99U, s_extra = 99U;
    hakios_vdec_rc_t rc_bs_err = hakios_vdec_ring_acquire(&ring, 65536U, 0U, 0ULL, true, &s0);
    hakios_vdec_rc_t rc_acq = hakios_vdec_ring_acquire(&ring, 17855U, 0U, 1000ULL, true, &s0);
    hakios_vdec_rc_t rc_dec = hakios_vdec_ring_decode_done(&ring, s0);
    hakios_vdec_rc_t rc_rel = hakios_vdec_ring_release_display(&ring, s0);
    bool held_by_dpb = (ring.slots[s0].state == HAKIOS_SLOT_DISPLAY_QUEUED && ring.slots[s0].dpb_ref);
    hakios_vdec_rc_t rc_unref = hakios_vdec_ring_unref_dpb(&ring, s0);
    bool recycled = (ring.slots[s0].state == HAKIOS_SLOT_FREE);

    bool fill_ok = true;
    for (uint32_t i = 0; i < ring.budget.num_slots; i++) {
        uint32_t sl = 99U;
        if (hakios_vdec_ring_acquire(&ring, 4096U, i, (uint64_t)i * 33U, false, &sl) != HAKIOS_VDEC_OK) {
            fill_ok = false;
            break;
        }
    }
    hakios_vdec_rc_t rc_full = hakios_vdec_ring_acquire(&ring, 4096U, 99U, 999ULL, false, &s_extra);
    hakios_vdec_ring_flush(&ring);
    hakios_vdec_rc_t rc_post_flush = hakios_vdec_ring_acquire(&ring, 4096U, 10U, 330ULL, false, &s_extra);
    hakios_vdec_ring_teardown(&ring);

    bool ring_ok = (rc_init == HAKIOS_VDEC_OK && rc_bs_err == HAKIOS_VDEC_ERR_BS_SMALL &&
                    rc_acq == HAKIOS_VDEC_OK && rc_dec == HAKIOS_VDEC_OK &&
                    rc_rel == HAKIOS_VDEC_OK && held_by_dpb &&
                    rc_unref == HAKIOS_VDEC_OK && recycled && fill_ok &&
                    rc_full == HAKIOS_VDEC_RING_FULL && rc_post_flush == HAKIOS_VDEC_OK &&
                    ring.l2_allocated == 0U);

    char buf[384];
    snprintf(buf, sizeof(buf),
        "vdec_pool: 320p=(l2=%u,pool=0x%x) 720p8=(l2=%u,pool=0x%x,bs=%u) "
        "720p10=(l2=%u,pool=0x%x) 1080p8=(l2=%u,pool=0x%x) ring_ok=%d",
        b320.l2_tables_needed, b320.pool_bytes_needed,
        b720.l2_tables_needed, b720.pool_bytes_needed, b720.bs_pages,
        b720_10.l2_tables_needed, b720_10.pool_bytes_needed,
        b1080.l2_tables_needed, b1080.pool_bytes_needed,
        (int)ring_ok);
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios, OID_AUTO, vdec_pool, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, vdec_pool_sysctl, "A", "MT6895 VDEC 720p/1080p L2 budget & dual-ref DPB ring");
#endif
