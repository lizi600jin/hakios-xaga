#include "hakios.mt6895_usb_ecm_fifo.h"
#ifdef KERNEL
#include <libkern/libkern.h>
#else
#include <stdio.h>
#include <string.h>
#endif

static void ecm_clear_ring(hk_usb_ecm_fifo_t *u) {
    for (uint32_t i = 0u; i < HK_ECM_RING_SZ; i++) {
        u->rx_ring[i].seq = 0u; u->rx_ring[i].len = 0u; u->rx_ring[i].ready = false;
    }
    u->rx_deq = 0u; u->rx_enq = 0u;
}

void hakios_usb_ecm_init(hk_usb_ecm_fifo_t *u) {
    if (!u) return;
    *u = (hk_usb_ecm_fifo_t){
        .state = HK_ECM_DISCONNECTED, .worker_prio = 91u,
        .chg_en_allowed = false, .disp_hz_clamp = 0u, .ro_locked = true
    };
}

bool hakios_usb_ecm_vbus_event(hk_usb_ecm_fifo_t *u, bool vbus_present) {
    if (!u) return false;
    if (!vbus_present) {
        if (u->state != HK_ECM_DISCONNECTED) {
            u->state = HK_ECM_UNPLUG_QUIESCE;
            ecm_clear_ring(u);
            u->state = HK_ECM_DISCONNECTED;
        }
        return true;
    }
    if (u->state == HK_ECM_DISCONNECTED) {
        ecm_clear_ring(u);
        u->state = HK_ECM_VBUS_RISE;
        return true;
    }
    return false;
}

bool hakios_usb_ecm_step_bringup(hk_usb_ecm_fifo_t *u, bool phy_ready, bool set_cfg_ok) {
    if (!u) return false;
    if (u->state == HK_ECM_VBUS_RISE) {
        u->state = HK_ECM_PHY_RESET; u->phy_resets++;
        return true;
    }
    if (u->state == HK_ECM_PHY_RESET) {
        if (!phy_ready) return false;
        u->state = HK_ECM_ENUMERATED;
        return true;
    }
    if (u->state == HK_ECM_ENUMERATED) {
        if (!set_cfg_ok) return false;
        u->state = HK_ECM_ACTIVE; u->replug_count++;
        return true;
    }
    return u->state == HK_ECM_ACTIVE;
}

bool hakios_usb_ecm_rx_complete(hk_usb_ecm_fifo_t *u, uint32_t slot_idx, uint32_t seq, uint16_t len) {
    if (!u || u->state != HK_ECM_ACTIVE || slot_idx >= HK_ECM_RING_SZ || len == 0u) return false;
    if (u->rx_ring[slot_idx].ready) { u->rx_drops++; return false; }
    u->rx_ring[slot_idx].seq = seq;
    u->rx_ring[slot_idx].len = len;
    u->rx_ring[slot_idx].ready = true;
    if (slot_idx != (u->rx_deq & HK_ECM_RING_MASK)) u->rx_ooo_prevented++;
    u->rx_enq++;
    return true;
}

uint32_t hakios_usb_ecm_rx_drain_fifo(hk_usb_ecm_fifo_t *u, uint32_t *out_seqs, uint32_t max_out) {
    if (!u || u->state != HK_ECM_ACTIVE) return 0u;
    uint32_t drained = 0u;
    while (drained < max_out) {
        uint32_t idx = u->rx_deq & HK_ECM_RING_MASK;
        if (!u->rx_ring[idx].ready) break;
        if (out_seqs) out_seqs[drained] = u->rx_ring[idx].seq;
        u->rx_ring[idx].ready = false;
        u->rx_ring[idx].len = 0u;
        u->rx_deq++; u->rx_in_order++; drained++;
    }
    return drained;
}

uint32_t hakios_usb_ecm_tx_plan_chunks(hk_usb_ecm_fifo_t *u, uint32_t payload_len, bool is_retry) {
    if (!u || payload_len == 0u) return 0u;
    if (is_retry) {
        u->tx_retries++;
        uint32_t chunks = (payload_len + HK_ECM_SPLIT_MTU - 1u) / HK_ECM_SPLIT_MTU;
        if (chunks > 1u) u->tx_split_1024++;
        return chunks;
    }
    return 1u;
}

int hakios_usb_ecm_format_status(const hk_usb_ecm_fifo_t *u, char *buf, uint32_t bufsz) {
    if (!u || !buf || bufsz == 0u) return -1;
    return snprintf(buf, bufsz,
        "usb_ecm_fifo: st=%u prio=%u replug=%u phy_rst=%u rx_ok=%u ooo_prev=%u drop=%u tx_ret=%u split1k=%u chg_en=%u hz_clamp=%u ro=%u\n",
        (unsigned)u->state, u->worker_prio, u->replug_count, u->phy_resets, u->rx_in_order,
        u->rx_ooo_prevented, u->rx_drops, u->tx_retries, u->tx_split_1024,
        u->chg_en_allowed ? 1u : 0u, u->disp_hz_clamp, u->ro_locked ? 1u : 0u);
}
