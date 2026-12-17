#include "hakios.mt6895_audio_spk.h"
#include <string.h>

bool hakios_tfa98xx_rev_valid(uint16_t rev_word) {
    uint8_t lo = (uint8_t)(rev_word & 0xffu);
    return (lo == TFA9873_REV_LO || lo == TFA9874_REV_LO);
}

const char *hakios_tfa98xx_rev_name(uint16_t rev_word) {
    switch (rev_word & 0xffu) {
    case TFA9873_REV_LO: return "TFA9873";
    case TFA9874_REV_LO: return "TFA9874";
    default:             return "unknown";
    }
}

void hakios_tfa98xx_decode_regs(uint16_t rev, uint16_t sys0, uint16_t sys1,
                                uint16_t sta0, uint16_t sta1, tfa98xx_ro_info_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->rev_raw   = rev;
    out->rev_lo    = (uint8_t)(rev & 0xffu);
    out->rev_valid = hakios_tfa98xx_rev_valid(rev);
    out->sys0      = sys0;
    out->sys1      = sys1;
    out->sta0      = sta0;
    out->sta1      = sta1;
    out->pwdn      = (sys0 & TFA98XX_SYS0_PWDN_BIT) != 0u;
    out->ampe      = (sys0 & TFA98XX_SYS0_AMPE_BIT) != 0u;
}

#if defined(KERNEL) || defined(MACH_KERNEL_PRIVATE)
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <sys/hakios.power.h>
#include <sys/sysctl.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);

static void
audio_gpio_ro(vm_offset_t gpio_va, unsigned pin,
              uint32_t *mode, uint32_t *dir, uint32_t *dout, uint32_t *din)
{
    unsigned group = pin / 32u;
    unsigned bit   = pin % 32u;
    unsigned moff  = 0x300u + (pin / 8u) * 0x10u;
    unsigned msh   = (pin % 8u) * 4u;
    *dir  = (*(const volatile uint32_t *)(gpio_va + 0x000u + group * 0x10u) >> bit) & 1u;
    *dout = (*(const volatile uint32_t *)(gpio_va + 0x100u + group * 0x10u) >> bit) & 1u;
    *din  = (*(const volatile uint32_t *)(gpio_va + 0x200u + group * 0x10u) >> bit) & 1u;
    *mode = (*(const volatile uint32_t *)(gpio_va + moff) >> msh) & 0xfu;
}

static int
probe_tfa_one_ro(uint8_t addr7, tfa98xx_ro_info_t *info, uint32_t *cg_out)
{
    uint16_t rev = 0, sys0 = 0, sys1 = 0, sta0 = 0, sta1 = 0;
    int err = hakios_mt6895_i2c6_read16_be(addr7, TFA98XX_REG_REV, &rev, cg_out);
    if (err == 0) {
        (void)hakios_mt6895_i2c6_read16_be(addr7, TFA98XX_REG_SYS_CTRL0, &sys0, NULL);
        (void)hakios_mt6895_i2c6_read16_be(addr7, TFA98XX_REG_SYS_CTRL1, &sys1, NULL);
        (void)hakios_mt6895_i2c6_read16_be(addr7, TFA98XX_REG_STATUS0,   &sta0, NULL);
        (void)hakios_mt6895_i2c6_read16_be(addr7, TFA98XX_REG_STATUS1,   &sta1, NULL);
    }
    hakios_tfa98xx_decode_regs(rev, sys0, sys1, sta0, sta1, info);
    return err;
}

static int
audio_spk_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    /* 1. Pure-C TFA98xx revision/register decoder self-test */
    tfa98xx_ro_info_t m73, m74, mbad;
    hakios_tfa98xx_decode_regs(0x0b73u, 0x0001u, 0x0000u, 0x0000u, 0x0000u, &m73);
    hakios_tfa98xx_decode_regs(0x0074u, 0x0018u, 0x0004u, 0x0000u, 0x0000u, &m74);
    hakios_tfa98xx_decode_regs(0xffffu, 0x0000u, 0x0000u, 0x0000u, 0x0000u, &mbad);
    bool model_ok = m73.rev_valid && m73.pwdn && !m73.ampe &&
                    m74.rev_valid && !m74.pwdn && m74.ampe &&
                    !mbad.rev_valid;

    /* 2. Strictly read-only Dual TFA98xx probe on i2c-6 (0x11281000) @ 0x34 (Left) & 0x35 (Right) */
    uint32_t cg_c = 0xffffffffu;
    tfa98xx_ro_info_t left, right;
    int l_err = probe_tfa_one_ro(TFA98XX_LEFT_ADDR_7B,  &left,  &cg_c);
    int r_err = probe_tfa_one_ro(TFA98XX_RIGHT_ADDR_7B, &right, NULL);

    /* Post-probe sanity read of shared KTZ8863A backlight @ 0x11 (reg 0x01 == 0x12) */
    uint8_t bl_id = 0;
    int bl_err = hakios_mt6895_i2c6_read8(KTZ8863A_I2C_ADDR_7B, KTZ8863A_ID_REG, &bl_id, NULL);

    /* 3. Strictly read-only GPIO + Audio PD/clock snapshot (never touches gated AFE) */
    static vm_offset_t gpio_va, spm_va, infra_va, top_va, afe_va;
    if (!gpio_va)  gpio_va  = ml_io_map(0x10005000ULL, 0x1000u);
    if (!spm_va)   spm_va   = ml_io_map(0x1c001000ULL, 0x1000u);
    if (!infra_va) infra_va = ml_io_map(0x10001000ULL, 0x1000u);
    if (!top_va)   top_va   = ml_io_map(0x10000000ULL, 0x1000u);

    uint32_t m213 = 0xfu, d213 = 0u, o213 = 0u, i213 = 0u;
    uint32_t m160 = 0xfu, d160 = 0u, o160 = 0u, i160 = 0u;
    uint32_t m21 = 0xfu, m22 = 0xfu, m24 = 0xfu, tmp = 0u;
    if (gpio_va) {
        audio_gpio_ro(gpio_va, 213u, &m213, &d213, &o213, &i213);
        audio_gpio_ro(gpio_va, 160u, &m160, &d160, &o160, &i160);
        audio_gpio_ro(gpio_va,  21u, &m21,  &tmp,  &tmp,  &tmp);
        audio_gpio_ro(gpio_va,  22u, &m22,  &tmp,  &tmp,  &tmp);
        audio_gpio_ro(gpio_va,  24u, &m24,  &tmp,  &tmp,  &tmp);
    }

    uint32_t aud_pwr = spm_va   ? *(const volatile uint32_t *)(spm_va + 0x0e14u)   : 0u;
    uint32_t inf_prt = infra_va ? *(const volatile uint32_t *)(infra_va + 0x0220u) : 0xffffffffu;
    uint32_t cfg_aud = top_va   ? *(const volatile uint32_t *)(top_va + 0x0090u)   : 0xffffffffu;
    uint32_t cfg_int = top_va   ? *(const volatile uint32_t *)(top_va + 0x00a0u)   : 0xffffffffu;

    unsigned pd_ack     = (aud_pwr >> 30) & 3u;
    unsigned sram_ack   = (aud_pwr >> 12) & 1u;
    bool     pd_on      = (pd_ack == 3u) && (sram_ack == 0u);
    bool     prot_clear = (inf_prt & 0x00500000u) == 0u;
    bool     clk_on     = ((cfg_aud & (1u << 15)) == 0u) && ((cfg_int & (1u << 15)) == 0u);
    uint32_t afe_dac = 0u, afe_i2s3 = 0u;
    bool     afe_ok = false;
    if (pd_on && prot_clear && clk_on) {
        if (!afe_va) afe_va = ml_io_map(0x1e100000ULL, 0x1000u);
        if (afe_va) {
            afe_dac  = *(const volatile uint32_t *)(afe_va + 0x0010u);
            afe_i2s3 = *(const volatile uint32_t *)(afe_va + 0x0040u);
            afe_ok   = true;
        }
    }

    char buf[512];
    snprintf(buf, sizeof(buf),
        "audio_spk: model_ok=%d i2c6(0x11281000 cg_c=0x%x) "
        "L(0x34 err=%d rev=0x%04x[%s,ok=%d] sys0=0x%04x[pwdn=%d,ampe=%d] sta0=0x%04x) "
        "R(0x35 err=%d rev=0x%04x[%s,ok=%d] sys0=0x%04x[pwdn=%d,ampe=%d] sta0=0x%04x) "
        "bl(0x11 err=%d id=0x%02x) "
        "gpio(rst213=m%u/d%u/o%u/i%u sw160=m%u/d%u/o%u i2s3=%u/%u/%u) "
        "aud_pd(ack=%u sram=%u prot_clr=%d clk=%d afe_ok=%d dac=0x%x i2s3=0x%x) ro=1",
        (int)model_ok, cg_c,
        l_err, (unsigned)left.rev_raw,  hakios_tfa98xx_rev_name(left.rev_raw),  (int)left.rev_valid,
        (unsigned)left.sys0,  (int)left.pwdn,  (int)left.ampe,  (unsigned)left.sta0,
        r_err, (unsigned)right.rev_raw, hakios_tfa98xx_rev_name(right.rev_raw), (int)right.rev_valid,
        (unsigned)right.sys0, (int)right.pwdn, (int)right.ampe, (unsigned)right.sta0,
        bl_err, (unsigned)bl_id,
        m213, d213, o213, i213, m160, d160, o160, m21, m22, m24,
        pd_ack, sram_ack, (int)prot_clear, (int)clk_on, (int)afe_ok, afe_dac, afe_i2s3);
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios, OID_AUTO, audio_spk, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, audio_spk_sysctl, "A",
    "MT6895 dual TFA98xx (i2c-6 0x34/0x35) read-only speaker amplifier probe");
#endif
