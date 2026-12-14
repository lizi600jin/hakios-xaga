#ifndef HAKIOS_MT6895_CMDQ_GCE_H
#define HAKIOS_MT6895_CMDQ_GCE_H
#include <stdint.h>
#include <stdbool.h>

#define MT6895_GCE0_BASE        0x1E980000ULL
#define MT6895_GCE1_BASE        0x1E990000ULL
#define MT6895_GCE_MAX_INST     64U

#define MT6895_CMDQ_OP_MASK     0x02U
#define MT6895_CMDQ_OP_WRITE    0x04U
#define MT6895_CMDQ_OP_WFE      0x20U
#define MT6895_CMDQ_OP_EOC      0x40U
#define MT6895_CMDQ_OP_JUMP     0x10U

#define MT6895_GCE_SUBSYS_DISP0 0x0EU /* 0x1400xxxx */
#define MT6895_GCE_SUBSYS_DISP1 0x0FU /* 0x1440xxxx */
#define MT6895_GCE_EV_DSI0_TE   0x01U
#define MT6895_GCE_EV_MUTEX0    0x02U

typedef struct {
    uint64_t inst[MT6895_GCE_MAX_INST];
    uint32_t count;
    bool finalized;
} mt6895_cmdq_pkt_t;

int mt6895_cmdq_pkt_init(mt6895_cmdq_pkt_t *pkt);
int mt6895_cmdq_pkt_wfe(mt6895_cmdq_pkt_t *pkt, uint16_t event_id, bool clear_ev);
int mt6895_cmdq_pkt_write(mt6895_cmdq_pkt_t *pkt, uint8_t subsys, uint16_t offset, uint32_t value, uint32_t mask);
int mt6895_cmdq_pkt_finalize(mt6895_cmdq_pkt_t *pkt);
int mt6895_cmdq_build_dual_ovl_flip(mt6895_cmdq_pkt_t *pkt, uint32_t left_addr, uint32_t right_addr);
#endif
