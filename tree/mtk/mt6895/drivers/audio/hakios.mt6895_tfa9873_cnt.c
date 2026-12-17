#include "hakios.mt6895_tfa9873_cnt.h"

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

bool hakios_tfa_cnt_parse_hdr(const uint8_t *buf, size_t len, hk_tfa_cnt_info_t *out) {
    if (!buf || !out || len < HK_TFA_CNT_MIN_HEADER || len > HK_TFA_CNT_MAX_BYTES) return false;
    for (uint32_t i = 0; i < sizeof(*out); i++) ((uint8_t *)out)[i] = 0u;

    uint16_t id = rd16(buf + 0);
    uint16_t ver = rd16(buf + 2);
    uint32_t sz = rd32(buf + 4);
    uint32_t crc = rd32(buf + 8);
    uint16_t ndev = rd16(buf + 12);
    uint16_t nprof = rd16(buf + 14);

    if (id != HK_TFA_CNT_MAGIC_V1 || sz < HK_TFA_CNT_MIN_HEADER || sz > len) return false;
    if (ndev == 0u || ndev > 4u || nprof == 0u || nprof > 32u) return false;

    out->id = id; out->version = ver; out->size = sz; out->crc = crc;
    out->ndev = ndev; out->nprof = nprof; out->valid = true;
    return true;
}

static void push_rmw(hk_tfa_bypass_seq_t *s, uint8_t addr, uint8_t reg, uint16_t mask, uint16_t val) {
    if (s->count < HK_TFA_BYPASS_MAX_OPS) {
        s->ops[s->count].addr = addr; s->ops[s->count].reg = reg;
        s->ops[s->count].mask = mask; s->ops[s->count].val = val;
        s->count++;
    }
}

bool hakios_tfa_build_i2s3_bypass(uint8_t i2c_addr, uint8_t tdm_slot, uint8_t atten_db,
                                  hk_tfa_bypass_seq_t *seq) {
    if (!seq || (i2c_addr != 0x34u && i2c_addr != 0x35u) || tdm_slot > 1u) return false;
    for (uint32_t i = 0; i < sizeof(*seq); i++) ((uint8_t *)seq)[i] = 0u;
    uint8_t safe_atten = (atten_db < 12u) ? 12u : (atten_db > 127u ? 127u : atten_db);

    /* Safe non-DSP bypass bring-up for I2S3 48kHz/24-bit L/R slot, >=12dB attenuation */
    push_rmw(seq, i2c_addr, 0x00u, 0x0002u, 0x0002u); /* soft I2CR reset */
    push_rmw(seq, i2c_addr, 0x0Au, 0x00FFu, safe_atten); /* conservative volume */
    push_rmw(seq, i2c_addr, 0x06u, 0x00FFu, (uint16_t)(0x0018u | (tdm_slot ? 0x0004u : 0x0000u)));
    push_rmw(seq, i2c_addr, 0x00u, 0x0089u, 0x0080u); /* MANSCONF=1, PWDN=0, AMPE=0 (PLL lock) */
    push_rmw(seq, i2c_addr, 0x00u, 0x0099u, 0x0098u); /* AMPE=1, DCA=1 */
    return true;
}

#if defined(KERNEL) || defined(MACH_KERNEL_PRIVATE)
#include <libkern/libkern.h>
#include <sys/hakios.power.h>
#include <sys/sysctl.h>

static int
tfa9873_cnt_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    uint8_t hdr[64] = {0};
    hdr[0] = 0x50u; hdr[1] = 0x4Du; /* 'PM' */
    hdr[2] = 0x01u; hdr[3] = 0x00u;
    hdr[4] = 64u;
    hdr[12] = 2u;                   /* L=0x34, R=0x35 */
    hdr[14] = 4u;                   /* 4 profiles */

    hk_tfa_cnt_info_t info;
    bool ok_hdr = hakios_tfa_cnt_parse_hdr(hdr, sizeof(hdr), &info) &&
                  info.valid && info.ndev == 2u && info.nprof == 4u;
    hdr[0] = 0u;
    bool ok_bad = !hakios_tfa_cnt_parse_hdr(hdr, sizeof(hdr), &info);

    hk_tfa_bypass_seq_t seq_l, seq_r, seq_bad;
    bool ok_rej = !hakios_tfa_build_i2s3_bypass(0x36u, 0u, 18u, &seq_bad);
    bool ok_l   = hakios_tfa_build_i2s3_bypass(0x34u, 0u, 6u, &seq_l) &&
                  seq_l.count == 5u && seq_l.ops[1].val == 12u;
    bool ok_r   = hakios_tfa_build_i2s3_bypass(0x35u, 1u, 18u, &seq_r) &&
                  seq_r.count == 5u && seq_r.ops[1].val == 18u && ((seq_r.ops[2].val & 0x4u) != 0u);
    bool model_ok = ok_hdr && ok_bad && ok_rej && ok_l && ok_r;

    uint16_t rev_l = 0u, rev_r = 0u;
    int le = hakios_mt6895_i2c6_read16_be(0x34u, 0x03u, &rev_l, NULL);
    int re = hakios_mt6895_i2c6_read16_be(0x35u, 0x03u, &rev_r, NULL);

    char buf[256];
    snprintf(buf, sizeof(buf),
        "tfa9873_cnt: model_ok=%d hdr=%d ops=%u atten_floor=%udB "
        "live_rev(L=0x%04x[err=%d] R=0x%04x[err=%d]) ro=1",
        (int)model_ok, (int)ok_hdr, seq_l.count, (unsigned)seq_l.ops[1].val,
        (unsigned)rev_l, le, (unsigned)rev_r, re);
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios, OID_AUTO, tfa9873_cnt, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, tfa9873_cnt_sysctl, "A",
    "Wave 46 MT6895 TFA9873 .cnt validator & I2S3 bypass planner (RO dry-run)");
#endif
