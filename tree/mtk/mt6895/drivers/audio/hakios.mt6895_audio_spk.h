#ifndef HAKIOS_MT6895_AUDIO_SPK_H
#define HAKIOS_MT6895_AUDIO_SPK_H

#include <stdint.h>
#include <stdbool.h>

/*
 * Dual SmartPA TFA98xx (TFA9873N1B / TFA9874) Read-Only Probe for xaga (MT6895)
 *   - Real xaga DTB: i2c@11281000 (i2c-6, IMP_IIC_WRAP_C bit 1)
 *     - Left  (RCV): 7-bit I2C addr 0x34
 *     - Right (SPK): 7-bit I2C addr 0x35
 *     - Shared KTZ8863A LCD backlight on same i2c-6 @ 0x11 (ID reg 0x01 == 0x12)
 *   - 8-bit register address, 16-bit big-endian data; reg 0x03 low byte is 0x73 (TFA9873) or 0x74 (TFA9874).
 */
#define TFA98XX_I2C_BUS_XAGA     6U
#define TFA98XX_LEFT_ADDR_7B     0x34U
#define TFA98XX_RIGHT_ADDR_7B    0x35U
#define KTZ8863A_I2C_ADDR_7B     0x11U
#define KTZ8863A_ID_REG          0x01U

#define TFA98XX_REG_SYS_CTRL0    0x00U
#define TFA98XX_REG_SYS_CTRL1    0x01U
#define TFA98XX_REG_REV          0x03U
#define TFA98XX_REG_STATUS0      0x10U
#define TFA98XX_REG_STATUS1      0x11U

#define TFA9873_REV_LO           0x73U
#define TFA9874_REV_LO           0x74U
#define TFA9873N1B_REV_FULL      0x0B73U

#define TFA98XX_SYS0_PWDN_BIT    (1U << 0)
#define TFA98XX_SYS0_AMPE_BIT    (1U << 3)
#define TFA98XX_SYS0_DCA_BIT     (1U << 4)

typedef struct {
    uint16_t rev_raw;
    uint8_t  rev_lo;
    bool     rev_valid;
    uint16_t sys0;
    uint16_t sys1;
    uint16_t sta0;
    uint16_t sta1;
    bool     pwdn;
    bool     ampe;
} tfa98xx_ro_info_t;

bool        hakios_tfa98xx_rev_valid(uint16_t rev_word);
const char *hakios_tfa98xx_rev_name(uint16_t rev_word);
void        hakios_tfa98xx_decode_regs(uint16_t rev, uint16_t sys0, uint16_t sys1,
                                       uint16_t sta0, uint16_t sta1, tfa98xx_ro_info_t *out);

#endif
