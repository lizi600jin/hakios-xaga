#ifndef HAKIOS_MT6895_DISP_HZ_H
#define HAKIOS_MT6895_DISP_HZ_H
#include <stdint.h>
#include <stdbool.h>

#define MT6895_DSI0_BASE           0x14017000ULL
#define MT6895_RDMA0_BASE          0x14006000ULL
#define MT6895_DISP_MUTEX0_BASE    0x14001000ULL
#define MT6895_DISP1_MUTEX0_BASE   0x14401000ULL
#define MT6895_DISP_MUTEX0_EN      0x020U
#define MT6895_DISP_MUTEX0_CTL     0x024U
#define MT6895_RDMA_IN_P_CNT       0x12CU

#define MT6895_DSI_START           0x000U
#define MT6895_DSI_INTSTA          0x00CU
#define MT6895_DSI_MODE_CTRL       0x014U
#define MT6895_DSI_VSA_NL          0x020U
#define MT6895_DSI_VBP_NL          0x024U
#define MT6895_DSI_VFP_NL          0x028U
#define MT6895_DSI_VACT_NL         0x02CU
#define MT6895_DSI_VFP_EARLYSTOP   0x048U
#define MT6895_DSI_HSA_WC          0x050U
#define MT6895_DSI_HBP_WC          0x054U
#define MT6895_DSI_HFP_WC          0x058U
#define MT6895_DSI_CMDQ_SIZE       0x060U
#define MT6895_DSI_VM_CMD_CON      0x200U
#define MT6895_DSI_CMDQ0           0xD00U

#define MT6895_DSI_START_EN        (1U << 0)
#define MT6895_DSI_START_VM_CMD    (1U << 16)
#define MT6895_DSI_INT_VM_CMD_DONE (1U << 5)
#define MT6895_DSI_INT_BUSY        (1U << 31)
#define MT6895_DSI_CMDQ_SIZE_SEL   (1U << 15)

#define MT6895_DISP_HZ_THERM_CLAMP_MC 84000 /* legacy constant; thermal refresh clamp disabled */

typedef enum {
    MT6895_HZ_60  = 60,
    MT6895_HZ_90  = 90,
    MT6895_HZ_120 = 120,
    MT6895_HZ_144 = 144
} mt6895_disp_hz_t;

typedef struct {
    uint32_t hz;
    uint32_t vfp_nl;
    uint32_t vtotal;
    uint32_t vsync_period_ns;
    uint32_t cadisplay_rate_16_16;
    uint32_t min_dvfsrc_opp;
    bool require_disp_ultra;
} mt6895_disp_hz_timing_t;

typedef struct {
    bool initialized;
    uint32_t vact;
    uint32_t vsa;
    uint32_t vbp;
    uint32_t base_hz;
    uint32_t base_vtotal;
    uint32_t user_target_hz;
    uint32_t active_hz;
    bool thermal_clamped;
    uint32_t switch_count;
    uint32_t rollback_count;
    mt6895_disp_hz_timing_t active_timing;
} mt6895_disp_hz_state_t;

typedef enum {
    MT6895_HZ_BLK_DSI0   = 0,
    MT6895_HZ_BLK_RDMA0  = 1,
    MT6895_HZ_BLK_MUTEX0 = 2,
    MT6895_HZ_BLK_MUTEX1 = 3
} mt6895_disp_hz_blk_t;

typedef enum {
    MT6895_HZ_HW_OFF  = 0, /* model + MiniIOMobileFramebuffer only */
    MT6895_HZ_HW_CMDQ = 1, /* stock mediatek-drm.ko stop-VDO + DSI_CMDQ0 (+0xd00) + HFP_WC */
    MT6895_HZ_HW_VM   = 2  /* DSI_VM_CMD_CON (+0x200) + VM_CMD_DONE poll + VBLANK HFP sync */
} mt6895_disp_hz_hw_mode_t;

typedef enum {
    MT6895_HZ_PATH_NONE         = 0,
    MT6895_HZ_PATH_VFP_FAST     = 1,
    MT6895_HZ_PATH_CMDQ_STOPVDO = 2,
    MT6895_HZ_PATH_VM_SYNC      = 3
} mt6895_disp_hz_path_t;

typedef struct {
    uint32_t hz;
    uint32_t vfp_nl;
    uint32_t hfp_wc;
    uint8_t  ddic_reg18;
} mt6895_csot_l16_mode_t;

typedef struct {
    uint32_t (*rd32)(void *ctx, uint32_t block, uint32_t off);
    void     (*wr32)(void *ctx, uint32_t block, uint32_t off, uint32_t val);
    void     (*udelay)(void *ctx, uint32_t usec);
} mt6895_disp_hz_io_t;

typedef struct {
    uint32_t vact;
    uint32_t cur_vfp;
    uint32_t cur_hfp;
    uint8_t  cur_ddic18;
    uint32_t vfp_fast_commits;
    uint32_t cmdq_commits;
    uint32_t vm_commits;
    uint32_t busy_timeouts;
    uint32_t vm_done_timeouts;
    uint32_t last_path;
} mt6895_disp_hz_hw_ctx_t;

bool mt6895_disp_hz_is_supported(uint32_t hz);
const mt6895_csot_l16_mode_t *mt6895_disp_hz_csot_mode(uint32_t hz);
uint64_t mt6895_disp_hz_q0_32_min_interval(uint32_t hz);
int mt6895_disp_hz_init(mt6895_disp_hz_state_t *st, uint32_t vact, uint32_t vsa, uint32_t vbp, uint32_t boot_vfp, uint32_t boot_hz);
int mt6895_disp_hz_plan(const mt6895_disp_hz_state_t *st, uint32_t target_hz, mt6895_disp_hz_timing_t *out);
int mt6895_disp_hz_apply(mt6895_disp_hz_state_t *st, uint32_t target_hz, int32_t soc_temp_mc, bool dsi_commit_ok);
bool mt6895_disp_hz_commit_csot_io(const mt6895_disp_hz_io_t *io, void *io_ctx,
                                   mt6895_disp_hz_hw_ctx_t *hw,
                                   uint32_t target_hz, uint32_t hw_mode);
#endif
