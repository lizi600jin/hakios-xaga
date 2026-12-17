#ifndef HAKIOS_MT6895_USB_ECM_FIFO_H
#define HAKIOS_MT6895_USB_ECM_FIFO_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HK_ECM_RING_SZ          128u
#define HK_ECM_RING_MASK        (HK_ECM_RING_SZ - 1u)
#define HK_ECM_SPLIT_MTU        1024u

typedef enum {
    HK_ECM_DISCONNECTED = 0,
    HK_ECM_VBUS_RISE    = 1,
    HK_ECM_PHY_RESET    = 2,
    HK_ECM_ENUMERATED   = 3,
    HK_ECM_ACTIVE       = 4,
    HK_ECM_UNPLUG_QUIESCE = 5
} hk_ecm_state_t;

typedef struct {
    uint32_t seq;
    uint16_t len;
    bool     ready;
} hk_ecm_rx_slot_t;

typedef struct {
    hk_ecm_state_t   state;
    hk_ecm_rx_slot_t rx_ring[HK_ECM_RING_SZ];
    uint32_t rx_deq;
    uint32_t rx_enq;
    uint32_t rx_in_order;
    uint32_t rx_ooo_prevented;
    uint32_t rx_drops;
    uint32_t tx_retries;
    uint32_t tx_split_1024;
    uint32_t replug_count;
    uint32_t phy_resets;
    uint32_t worker_prio;
    bool     chg_en_allowed;
    uint32_t disp_hz_clamp;
    bool     ro_locked;
} hk_usb_ecm_fifo_t;

void     hakios_usb_ecm_init(hk_usb_ecm_fifo_t *u);
bool     hakios_usb_ecm_vbus_event(hk_usb_ecm_fifo_t *u, bool vbus_present);
bool     hakios_usb_ecm_step_bringup(hk_usb_ecm_fifo_t *u, bool phy_ready, bool set_cfg_ok);
bool     hakios_usb_ecm_rx_complete(hk_usb_ecm_fifo_t *u, uint32_t slot_idx, uint32_t seq, uint16_t len);
uint32_t hakios_usb_ecm_rx_drain_fifo(hk_usb_ecm_fifo_t *u, uint32_t *out_seqs, uint32_t max_out);
uint32_t hakios_usb_ecm_tx_plan_chunks(hk_usb_ecm_fifo_t *u, uint32_t payload_len, bool is_retry);
int      hakios_usb_ecm_format_status(const hk_usb_ecm_fifo_t *u, char *buf, uint32_t bufsz);

#ifdef __cplusplus
}
#endif
#endif
