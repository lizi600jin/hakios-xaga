#ifndef HAKIOS_MT6895_TFA9873_CNT_H
#define HAKIOS_MT6895_TFA9873_CNT_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/*
 * Wave 46: NXP TFA9873 (.cnt) Container Header Validator & Safe Bypass/I2S3
 *          Bring-Up Register Stream Builder (Pure C99, Zero Dynamic Alloc)
 */

#define HK_TFA_CNT_MAGIC_V1      0x4D50u  /* 'PM' little-endian container id */
#define HK_TFA_CNT_MIN_HEADER    32u
#define HK_TFA_CNT_MAX_BYTES     (128u * 1024u)
#define HK_TFA_BYPASS_MAX_OPS    8u

typedef struct {
    uint16_t id;
    uint16_t version;
    uint32_t size;
    uint32_t crc;
    uint16_t ndev;
    uint16_t nprof;
    bool     valid;
} hk_tfa_cnt_info_t;

typedef struct {
    uint8_t  addr;
    uint8_t  reg;
    uint16_t mask;
    uint16_t val;
} hk_tfa_rmw_op_t;

typedef struct {
    uint32_t        count;
    hk_tfa_rmw_op_t ops[HK_TFA_BYPASS_MAX_OPS];
} hk_tfa_bypass_seq_t;

bool hakios_tfa_cnt_parse_hdr(const uint8_t *buf, size_t len, hk_tfa_cnt_info_t *out);
bool hakios_tfa_build_i2s3_bypass(uint8_t i2c_addr, uint8_t tdm_slot, uint8_t atten_db,
                                  hk_tfa_bypass_seq_t *seq);
#endif
