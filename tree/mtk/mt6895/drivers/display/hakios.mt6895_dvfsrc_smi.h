#ifndef HAKIOS_MT6895_DVFSRC_SMI_H
#define HAKIOS_MT6895_DVFSRC_SMI_H
#include <stdint.h>
#include <stdbool.h>

#define MT6895_DVFSRC_BASE         0x1C00F000ULL
#define MT6895_SMI_DISP_SUB0_BASE  0x1E809000ULL
#define MT6895_SMI_DISP_SUB1_BASE  0x1E80A000ULL
#define MT6895_DVFSRC_OPP_COUNT    9U
#define MT6895_RDMA_INT_UNDERFLOW  (1U << 4)
#define MT6895_OVL_INT_ABNORMAL    0x34U
#define MT6895_RDMA_FIFO_LOW_WM    0x1000U

typedef enum {
    MT6895_BW_CLIENT_DISP = 0,
    MT6895_BW_CLIENT_GPU  = 1,
    MT6895_BW_CLIENT_VDEC = 2,
    MT6895_BW_CLIENT_MAX  = 3
} mt6895_bw_client_t;

typedef struct {
    bool initialized;
    uint32_t client_mbps[MT6895_BW_CLIENT_MAX];
    uint32_t current_opp;      /* 0=lowest .. 8=highest */
    uint32_t min_opp_floor;
    uint32_t vcore_uv;
    bool disp_ultra_en;
    uint32_t underflow_events;
} mt6895_dvfsrc_smi_state_t;

int mt6895_dvfsrc_smi_init(mt6895_dvfsrc_smi_state_t *st);
int mt6895_dvfsrc_smi_vote_bw(mt6895_dvfsrc_smi_state_t *st, mt6895_bw_client_t client, uint32_t mbps);
int mt6895_dvfsrc_smi_audit_disp(mt6895_dvfsrc_smi_state_t *st, uint32_t ovl4_int, uint32_t rdma0_int, uint32_t rdma0_ff);
uint32_t mt6895_dvfsrc_smi_total_mbps(const mt6895_dvfsrc_smi_state_t *st);
#endif
