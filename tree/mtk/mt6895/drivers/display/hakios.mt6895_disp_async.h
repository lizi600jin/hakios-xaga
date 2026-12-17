#ifndef HAKIOS_MT6895_DISP_ASYNC_H
#define HAKIOS_MT6895_DISP_ASYNC_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HAKIOS_ASYNC_FLIP_BUF_A_PA      0xfe14e000u
#define HAKIOS_ASYNC_FLIP_BUF_B_PA      0xff5c4000u
#define HAKIOS_ASYNC_FLIP_RIGHT_OFF     0x870u
#define HAKIOS_ASYNC_FLIP_GCE_EOF_EVT   313u
#define HAKIOS_ASYNC_RDMA_FIFO_LOW      0x0800u  /* Alert if RDMA0 << RDMA2 (0x3fff) */

typedef struct {
    uint16_t refresh_hz;          /* 60, 90, 120, 144 */
    uint16_t rdma_fifo_min;       /* Low-water threshold for left/right parity */
    bool     use_gce_eof;         /* Prefer GCE-D evt 313 async commit */
    bool     ro_only;
} hakios_disp_async_cfg_t;

typedef struct {
    hakios_disp_async_cfg_t cfg;
    uint8_t  front_idx;           /* 0=A, 1=B */
    uint8_t  pending_idx;
    bool     pending_valid;
    uint32_t submitted;
    uint32_t coalesced;           /* Overwritten before VFP -> zero blocking */
    uint32_t committed_in_win;
    uint32_t left_fifo_alerts;
    uint32_t ovl4_irq_anomalies;
    uint32_t disp_hz_clamp;       /* Hard invariant: ALWAYS 0 */
    uint16_t last_rdma0_ff;
    uint16_t last_rdma2_ff;
    uint32_t last_ovl4_int;
    uint32_t last_ovl6_int;
} hakios_disp_async_state_t;

typedef struct {
    uint32_t ovl4_pa;
    uint32_t ovl6_pa;
    uint16_t gce_event;
    bool     committed;
    bool     dry_run;
} hakios_disp_async_commit_t;

void hakios_disp_async_init(hakios_disp_async_state_t *st, const hakios_disp_async_cfg_t *cfg);
bool hakios_disp_async_set_hz(hakios_disp_async_state_t *st, uint16_t hz);
bool hakios_disp_async_submit(hakios_disp_async_state_t *st, uint8_t target_idx);
bool hakios_disp_async_on_vfp_eof(hakios_disp_async_state_t *st, bool in_vfp_wait_sof, hakios_disp_async_commit_t *out);
bool hakios_disp_async_sample_pipes(hakios_disp_async_state_t *st,
                                    uint16_t rdma0_ff, uint16_t rdma2_ff,
                                    uint32_t ovl4_int, uint32_t ovl6_int);
int hakios_disp_async_format_status(const hakios_disp_async_state_t *st, char *buf, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* HAKIOS_MT6895_DISP_ASYNC_H */
