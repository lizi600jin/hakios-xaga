#ifndef _SYS_HAKIOS_POWER_H_
#define _SYS_HAKIOS_POWER_H_

#include <stdbool.h>
#include <stdint.h>

struct hakios_power_sample {
	uint16_t soc, voltage_mv, temperature_dk;
	int16_t current_ma;                  /* gauge convention: positive while charging */
	int average_ma;
	bool average_valid, gauge_full;
	int remaining_mah, full_mah, design_mah, cycles;  /* -1 if unavailable */
	int soh_percent;                                /* -1 if unavailable */
	int charger_error;
	uint8_t chg_stat, chg_stat0, chg_top1, chg_top2, chg_eoc;
	int buck_config_error;
	uint8_t chg_aicr, chg_ichg, chg_bc12_stat;
	int tcpc_error, tcpc_vbus_error, chg_vbus_mv;    /* VBUS is -1 if unavailable */
	uint16_t tcpc_vbus_raw;
	uint8_t tcpc_role_ctrl, tcpc_cc_status, tcpc_power_status, tcpc_power_ctrl;
	bool arb_valid;
	uint32_t arb_target_ma, arb_envelope_ma, arb_reasons;
};

#ifdef __cplusplus
extern "C" {
#endif

bool hakios_mt6895_power_init(void);
bool hakios_xaga_battery_start(bool verbose);
/* The AppleSmartBattery work loop owns these transfers. */
int hakios_power_read_sample(struct hakios_power_sample *sample);
int hakios_mt6895_i2c_gauge_sample(struct hakios_power_sample *sample);
int hakios_mt6895_i2c_mt6375_read8(uint8_t slave, uint8_t command, uint8_t *value);
int hakios_mt6895_i2c_mt6375_read16(uint8_t slave, uint8_t command, uint16_t *value);
int hakios_mt6895_i2c_mt6375_write8(uint8_t slave, uint8_t command, uint8_t value);
bool hakios_power_get_last_sample(struct hakios_power_sample *out);
int hakios_mt6895_i2c7_read8(uint8_t slave, uint8_t command, uint8_t *value);
int hakios_mt6895_i2c9_read8(uint8_t slave, uint8_t command, uint8_t *value, uint32_t *diag_out);
int hakios_mt6895_i2c6_read16_be(uint8_t slave, uint8_t command, uint16_t *val_be, uint32_t *diag_out);
int hakios_mt6895_i2c6_read8(uint8_t slave, uint8_t command, uint8_t *value, uint32_t *diag_out);

#ifdef __cplusplus
}
#endif
#endif
