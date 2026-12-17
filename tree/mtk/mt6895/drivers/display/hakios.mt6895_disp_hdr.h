#ifndef HAKIOS_MT6895_DISP_HDR_H
#define HAKIOS_MT6895_DISP_HDR_H

#include <stdint.h>
#include <stdbool.h>

#define MT6895_DISP_OVL0_PA       0x14002000ULL
/* DO NOT TOUCH 0x14008000 (disp_c3d0 absent in live xaga /sys/firmware/devicetree/base) */
#define MT6895_DISP_COLOR0_PA     0x14009000ULL
#define MT6895_DISP_CCORR0_PA     0x1400a000ULL
#define MT6895_DISP_CCORR1_PA     0x1400b000ULL
#define MT6895_DISP_AAL0_PA       0x1400d000ULL
#define MT6895_DISP_GAMMA0_PA     0x1400e000ULL
#define MT6895_DISP_DITHER0_PA    0x14010000ULL
#define MT6895_MDP_HDR0_PA        0x1f005000ULL
#define MT6895_MDP_HDR1_PA        0x1f006000ULL
#define MT6895_MML_HDR0_PA        0x1f805000ULL
#define MT6895_MML_HDR1_PA        0x1f806000ULL

#define DISP_CCORR_EN             0x0000U
#define DISP_CCORR_CFG            0x0020U
#define DISP_CCORR_SIZE           0x0030U
#define DISP_CCORR_COEF_0         0x0080U
#define CCORR_RELAY_MODE          (1U << 0)
#define CCORR_ENGINE_EN           (1U << 1)
#define DISP_DITHER_EN            0x0000U
#define DISP_DITHER_CFG           0x0020U
#define DISP_DITHER_SIZE          0x0030U
#define DITHER_RELAY_MODE         (1U << 0)
#define DITHER_ENGINE_EN          (1U << 1)

#define XAGA_PANEL_PEAK_NITS      650U
#define XAGA_PANEL_SDR_REF_NITS   320U
#define XAGA_PANEL_BLACK_MNITS    464U
#define XAGA_PANEL_BPC            8U

typedef enum {
    HAKIOS_HDR_SDR_SRGB    = 0,
    HAKIOS_HDR_SDR_P3      = 1,
    HAKIOS_HDR_HDR10_PQ    = 2,
    HAKIOS_HDR_HLG         = 3,
    HAKIOS_HDR_DV_P81      = 4,
    HAKIOS_HDR_DV_P5       = 5,
} hakios_hdr_mode_t;

typedef struct {
    uint32_t coef_reg[5];
    uint32_t ccorr_cfg;
    uint32_t dither_cfg;
    uint32_t edr_headroom_q8;
    bool     needs_metal_rpu;
    bool     tone_map_active;
} hakios_disp_hdr_plan_t;

void hakios_disp_hdr_build_plan(hakios_hdr_mode_t mode, uint32_t sdr_nits,
                                uint8_t wp_x, uint8_t wp_y, uint8_t maxlum_code,
                                hakios_disp_hdr_plan_t *out);
uint16_t hakios_hdr10_bt2390_tonemap_u10(uint16_t pq_code_10bit, uint32_t content_max_nits,
                                         uint32_t panel_peak_nits);
#endif
