#ifndef HAKIOS_MT6895_TFA9873_SEQ_H
#define HAKIOS_MT6895_TFA9873_SEQ_H

#include <stdint.h>
#include <stdbool.h>

#define HK_TFA9873_ADDR_L       0x34u
#define HK_TFA9873_ADDR_R       0x35u
#define HK_TFA9873_REV_EXPECTED 0x0B73u
#define HK_TFA_REG_SYS_CTRL     0x00u
#define HK_TFA_REG_AUDIO_CTR    0x06u
#define HK_TFA_REG_VOL_CTRL     0x0Au
#define HK_TFA_SYS_PWDN         (1u << 0)
#define HK_TFA_SYS_AMPE         (1u << 3)
#define HK_TFA_SYS_DCA          (1u << 4)
#define HK_TFA_SYS_MANSCONF     (1u << 7)
#define HK_TFA_MAX_OPS          12u
#define HK_TFA_MAX_TEMP_C       85

typedef enum {
    HK_TFA_STATE_OFF       = 0,
    HK_TFA_STATE_RO_PROBED = 1,
    HK_TFA_STATE_ACTIVE    = 2,
    HK_TFA_STATE_FAULT     = 3,
} hk_tfa_state_t;

typedef struct { uint8_t addr, reg; uint16_t val, delay_us; } hk_tfa_op_t;

typedef struct {
    uint16_t rev_l, rev_r;
    bool     i2s3_clk_locked, afe_ready, write_unlocked;
    int16_t  temp_l_c, temp_r_c;
    uint8_t  vol_atten_db;
    hk_tfa_state_t state;
} hk_tfa_ctx_t;

typedef struct {
    bool        ok, commit_allowed;
    uint32_t    op_count;
    hk_tfa_op_t ops[HK_TFA_MAX_OPS];
} hk_tfa_plan_t;

void hakios_tfa9873_init(hk_tfa_ctx_t *ctx);
bool hakios_tfa9873_probe_ro(hk_tfa_ctx_t *ctx, uint16_t rev_l, uint16_t rev_r, bool afe_ready);
bool hakios_tfa9873_plan_enable(hk_tfa_ctx_t *ctx, bool i2s3_clk_locked, uint8_t target_atten_db,
                                int16_t temp_l_c, int16_t temp_r_c, hk_tfa_plan_t *plan);
bool hakios_tfa9873_plan_shutdown(hk_tfa_ctx_t *ctx, hk_tfa_plan_t *plan);
#endif
