#ifndef HAKIOS_MT6895_DISP_DSC_H
#define HAKIOS_MT6895_DISP_DSC_H
#include <stdint.h>
#include <stdbool.h>

#define MT6895_DISP_DSC0_BASE   0x14015000ULL
#define MT6895_DISP_DSC1_BASE   0x14415000ULL
#define MT6895_DISP_MERGE0_BASE 0x14016000ULL
#define MT6895_DISP_MERGE1_BASE 0x14416000ULL

typedef struct {
    uint32_t pic_width;
    uint32_t pic_height;
    uint32_t slice_width;
    uint32_t slice_height;
    uint32_t bpc;       /* 8 or 10 */
    uint32_t bpp_x16;   /* e.g. 128 = 8.0 bpp */
    bool dual_pipe;
} mt6895_dsc_cfg_t;

typedef struct {
    uint32_t chunk_size_bytes;
    uint32_t slice_count_x;
    uint32_t slice_count_y;
    uint32_t left_out_width;
    uint32_t right_out_width;
    uint32_t total_frame_bytes;
} mt6895_dsc_plan_t;

int mt6895_disp_dsc_validate(const mt6895_dsc_cfg_t *cfg, mt6895_dsc_plan_t *out);
#endif
