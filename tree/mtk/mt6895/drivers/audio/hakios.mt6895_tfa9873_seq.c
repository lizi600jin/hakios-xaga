#include "hakios.mt6895_tfa9873_seq.h"

static void add_op(hk_tfa_plan_t *p, uint8_t addr, uint8_t reg, uint16_t val, uint16_t delay_us) {
    if (p->op_count < HK_TFA_MAX_OPS) {
        p->ops[p->op_count].addr = addr; p->ops[p->op_count].reg = reg;
        p->ops[p->op_count].val = val;   p->ops[p->op_count].delay_us = delay_us;
        p->op_count++;
    }
}

void hakios_tfa9873_init(hk_tfa_ctx_t *ctx) {
    if (!ctx) return;
    for (uint32_t i = 0; i < sizeof(*ctx); i++) ((uint8_t *)ctx)[i] = 0u;
    ctx->vol_atten_db = 127u;
    ctx->state = HK_TFA_STATE_OFF;
}

bool hakios_tfa9873_probe_ro(hk_tfa_ctx_t *ctx, uint16_t rev_l, uint16_t rev_r, bool afe_ready) {
    if (!ctx) return false;
    ctx->rev_l = rev_l; ctx->rev_r = rev_r; ctx->afe_ready = afe_ready;
    if (rev_l == HK_TFA9873_REV_EXPECTED && rev_r == HK_TFA9873_REV_EXPECTED && afe_ready) {
        ctx->state = HK_TFA_STATE_RO_PROBED;
        return true;
    }
    ctx->state = HK_TFA_STATE_FAULT;
    return false;
}

bool hakios_tfa9873_plan_enable(hk_tfa_ctx_t *ctx, bool i2s3_clk_locked, uint8_t target_atten_db,
                                int16_t temp_l_c, int16_t temp_r_c, hk_tfa_plan_t *plan) {
    if (!ctx || !plan) return false;
    for (uint32_t i = 0; i < sizeof(*plan); i++) ((uint8_t *)plan)[i] = 0u;
    ctx->i2s3_clk_locked = i2s3_clk_locked; ctx->temp_l_c = temp_l_c; ctx->temp_r_c = temp_r_c;
    if (ctx->state == HK_TFA_STATE_OFF || ctx->state == HK_TFA_STATE_FAULT) return false;
    if (!ctx->afe_ready || !i2s3_clk_locked) return false;
    if (temp_l_c >= HK_TFA_MAX_TEMP_C || temp_r_c >= HK_TFA_MAX_TEMP_C) { ctx->state = HK_TFA_STATE_FAULT; return false; }

    uint8_t atten = (target_atten_db > 127u) ? 127u : target_atten_db;
    add_op(plan, HK_TFA9873_ADDR_L, HK_TFA_REG_VOL_CTRL, 127u, 0u);
    add_op(plan, HK_TFA9873_ADDR_R, HK_TFA_REG_VOL_CTRL, 127u, 0u);
    add_op(plan, HK_TFA9873_ADDR_L, HK_TFA_REG_AUDIO_CTR, 0x0018u, 100u);
    add_op(plan, HK_TFA9873_ADDR_R, HK_TFA_REG_AUDIO_CTR, 0x0018u, 100u);
    add_op(plan, HK_TFA9873_ADDR_L, HK_TFA_REG_SYS_CTRL, HK_TFA_SYS_MANSCONF, 2000u);
    add_op(plan, HK_TFA9873_ADDR_R, HK_TFA_REG_SYS_CTRL, HK_TFA_SYS_MANSCONF, 2000u);
    add_op(plan, HK_TFA9873_ADDR_L, HK_TFA_REG_SYS_CTRL, HK_TFA_SYS_MANSCONF | HK_TFA_SYS_AMPE | HK_TFA_SYS_DCA, 500u);
    add_op(plan, HK_TFA9873_ADDR_R, HK_TFA_REG_SYS_CTRL, HK_TFA_SYS_MANSCONF | HK_TFA_SYS_AMPE | HK_TFA_SYS_DCA, 500u);
    add_op(plan, HK_TFA9873_ADDR_L, HK_TFA_REG_VOL_CTRL, atten, 0u);
    add_op(plan, HK_TFA9873_ADDR_R, HK_TFA_REG_VOL_CTRL, atten, 0u);

    ctx->vol_atten_db = atten; ctx->state = HK_TFA_STATE_ACTIVE;
    plan->ok = true; plan->commit_allowed = ctx->write_unlocked;
    return true;
}

bool hakios_tfa9873_plan_shutdown(hk_tfa_ctx_t *ctx, hk_tfa_plan_t *plan) {
    if (!ctx || !plan) return false;
    for (uint32_t i = 0; i < sizeof(*plan); i++) ((uint8_t *)plan)[i] = 0u;
    add_op(plan, HK_TFA9873_ADDR_L, HK_TFA_REG_VOL_CTRL, 127u, 500u);
    add_op(plan, HK_TFA9873_ADDR_R, HK_TFA_REG_VOL_CTRL, 127u, 500u);
    add_op(plan, HK_TFA9873_ADDR_L, HK_TFA_REG_SYS_CTRL, HK_TFA_SYS_MANSCONF, 500u);
    add_op(plan, HK_TFA9873_ADDR_R, HK_TFA_REG_SYS_CTRL, HK_TFA_SYS_MANSCONF, 500u);
    add_op(plan, HK_TFA9873_ADDR_L, HK_TFA_REG_SYS_CTRL, HK_TFA_SYS_PWDN, 0u);
    add_op(plan, HK_TFA9873_ADDR_R, HK_TFA_REG_SYS_CTRL, HK_TFA_SYS_PWDN, 0u);
    ctx->vol_atten_db = 127u; ctx->state = HK_TFA_STATE_RO_PROBED;
    plan->ok = true; plan->commit_allowed = ctx->write_unlocked;
    return true;
}

#if defined(KERNEL) || defined(MACH_KERNEL_PRIVATE)
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <sys/hakios.power.h>
#include <sys/sysctl.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);

static int
tfa9873_seq_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    /* 1. Strictly read-only live hardware probe: Dual TFA9873 on i2c-6 (0x34/0x35) + Audio PD/clk */
    uint16_t rev_l = 0u, rev_r = 0u;
    int l_err = hakios_mt6895_i2c6_read16_be(HK_TFA9873_ADDR_L, 0x03u, &rev_l, NULL);
    int r_err = hakios_mt6895_i2c6_read16_be(HK_TFA9873_ADDR_R, 0x03u, &rev_r, NULL);

    static vm_offset_t spm_va, infra_va, top_va;
    if (!spm_va)   spm_va   = ml_io_map(0x1c001000ULL, 0x1000u);
    if (!infra_va) infra_va = ml_io_map(0x10001000ULL, 0x1000u);
    if (!top_va)   top_va   = ml_io_map(0x10000000ULL, 0x1000u);

    uint32_t aud_pwr = spm_va   ? *(const volatile uint32_t *)(spm_va + 0x0e14u)   : 0u;
    uint32_t inf_prt = infra_va ? *(const volatile uint32_t *)(infra_va + 0x0220u) : 0xffffffffu;
    uint32_t cfg_aud = top_va   ? *(const volatile uint32_t *)(top_va + 0x0090u)   : 0xffffffffu;
    uint32_t cfg_int = top_va   ? *(const volatile uint32_t *)(top_va + 0x00a0u)   : 0xffffffffu;

    bool pd_on      = (((aud_pwr >> 30) & 3u) == 3u) && (((aud_pwr >> 12) & 1u) == 0u);
    bool prot_clear = (inf_prt & 0x00500000u) == 0u;
    bool clk_on     = ((cfg_aud & (1u << 15)) == 0u) && ((cfg_int & (1u << 15)) == 0u);
    bool afe_ok     = pd_on && prot_clear && clk_on;

    /* 2. Dry-run verification driven by live silicon readings (write_unlocked stays 0!) */
    hk_tfa_ctx_t ctx;
    hk_tfa_plan_t en_plan, sd_plan, th_plan;
    hakios_tfa9873_init(&ctx);

    bool bad_rej   = !hakios_tfa9873_probe_ro(&ctx, HK_TFA9873_REV_EXPECTED, 0x0000u, true) &&
                     (ctx.state == HK_TFA_STATE_FAULT);
    bool live_prob = (l_err == 0 && r_err == 0) &&
                     hakios_tfa9873_probe_ro(&ctx, rev_l, rev_r, afe_ok) &&
                     (ctx.state == HK_TFA_STATE_RO_PROBED);
    bool clk_gate  = !hakios_tfa9873_plan_enable(&ctx, false, 12u, 32, 33, &en_plan);
    bool en_ok     = hakios_tfa9873_plan_enable(&ctx, true, 12u, 32, 33, &en_plan) &&
                     en_plan.ok && !en_plan.commit_allowed && (en_plan.op_count == 10u) &&
                     (en_plan.ops[0].val == 127u) && (en_plan.ops[1].val == 127u) &&
                     (en_plan.ops[4].val == HK_TFA_SYS_MANSCONF) &&
                     ((en_plan.ops[6].val & HK_TFA_SYS_AMPE) != 0u) &&
                     (en_plan.ops[9].val == 12u);
    bool sd_ok     = hakios_tfa9873_plan_shutdown(&ctx, &sd_plan) &&
                     sd_plan.ok && !sd_plan.commit_allowed && (sd_plan.op_count == 6u) &&
                     (sd_plan.ops[0].val == 127u) && (sd_plan.ops[5].val == HK_TFA_SYS_PWDN);
    bool therm85   = !hakios_tfa9873_plan_enable(&ctx, true, 0u, 86, 33, &th_plan) &&
                     (ctx.state == HK_TFA_STATE_FAULT) && !th_plan.commit_allowed;
    bool model_ok  = bad_rej && live_prob && clk_gate && en_ok && sd_ok && therm85;

    char buf[384];
    snprintf(buf, sizeof(buf),
        "tfa9873_seq: model_ok=%d hw_ro(i2c6 l_err=%d rev_l=0x%04x r_err=%d rev_r=0x%04x afe_ok=%d) "
        "dry_run(bad_rej=%d probe=%d clk_gate=%d en_ops=%u en_commit=%d sd_ops=%u sd_commit=%d therm85=%d) ro=1",
        (int)model_ok, l_err, (unsigned)rev_l, r_err, (unsigned)rev_r, (int)afe_ok,
        (int)bad_rej, (int)live_prob, (int)clk_gate,
        (unsigned)en_plan.op_count, (int)en_plan.commit_allowed,
        (unsigned)sd_plan.op_count, (int)sd_plan.commit_allowed,
        (int)therm85);
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios, OID_AUTO, tfa9873_seq, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, tfa9873_seq_sysctl, "A",
    "Wave 40 MT6895 dual TFA9873 pop-free enable/shutdown & thermal guard dry-run verifier");
#endif
