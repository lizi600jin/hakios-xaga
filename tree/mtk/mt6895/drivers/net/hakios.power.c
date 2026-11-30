/*
 * xaga power sampling for AppleSmartBattery. Sysctls are diagnostic views
 * of the same sample and never access the buses.
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/hakios.power.h>
#include <sys/hakios_mt6895_chg_arbiter.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

enum {
	POWER_OFF, POWER_NATIVE, POWER_NATIVE_VERBOSE
};

enum {
	SAMPLE_ERRNO = -1,
	GAUGE_SOC = 0, GAUGE_TEMP, GAUGE_VOLTAGE, GAUGE_CURRENT, GAUGE_SOH
};

enum {
	CHARGER_STAT, CHARGER_STAT0, CHARGER_TOP1, CHARGER_TOP2, CHARGER_EOC, CHARGER_COUNT
};

enum {
	ARB_TARGET, ARB_ENVELOPE, ARB_REASONS
};

/* The PMU bank uses slave 0x34 and an eight-bit command on the wire. */
#define MT6375_PMU_ADDR    0x34u
#define MT6375_DEV_INFO    0x00u
#define MT6375_VENDOR_MASK 0xf0u
#define MT6375_VENDOR_ID   0x70u
#define MT6375_TCPC_ADDR   0x4eu
#define MT6375_TCPC_VID    0x29cfu
#define MT6375_TCPC_PID    0x6375u
#define TCPC_REG_VBUS_VOLTAGE  0x70u
#define TCPC_VBUS_MONITOR_OFF  (1u << 6)
#define TCPC_VBUS_PRESENT      (1u << 2)
#define TCPC_UNINITIALIZED    (1u << 6)

static const uint8_t charger_commands[CHARGER_COUNT] = {
	[CHARGER_STAT]  = 0x34u,
	[CHARGER_STAT0] = 0xe0u,
	[CHARGER_TOP1]  = 0x20u,
	[CHARGER_TOP2]  = 0x21u,
	[CHARGER_EOC]   = 0x28u,
};

struct power_sample {
	uint64_t updated_at;
	int error;
	int values[CHARGER_COUNT];
};

static LCK_GRP_DECLARE(power_lck_grp, "hakios-power");
static LCK_MTX_DECLARE(power_lock, &power_lck_grp);
static int power_probe;
static struct power_sample gauge = { .error = ENODATA };
static struct power_sample charger = { .error = ENODATA };
static struct power_sample decision = { .error = ENODATA };
static struct chg_arb arbiter;
static bool arbiter_enabled;
/*
 * vbus_mon=1: clear POWER_CTRL's VBUS_VOLTAGE_MONITOR_OFF once, after the part has identified
 * itself, and leave it on. Read-only otherwise -- nothing here changes a charge decision, it
 * only makes 0x70 answer with a voltage instead of the zero the spec requires while off.
 */
static bool vbus_monitor_wanted;
static bool vbus_monitor_done;

SYSCTL_DECL(_kern_hakios);
SYSCTL_NODE(_kern_hakios, OID_AUTO, power, CTLFLAG_RD | CTLFLAG_LOCKED, 0,
    "xaga battery and charger diagnostics");

bool
hakios_mt6895_power_init(void)
{
	int mode = 0;
	int control_mode = CHG_CTRL_READONLY;

	if (!PE_parse_boot_argn("power_probe", &mode, sizeof(mode)) || mode == POWER_OFF) {
		return false;
	}
	if (mode != POWER_NATIVE && mode != POWER_NATIVE_VERBOSE) {
		printf("hakios-power: unsupported power_probe=%d\n", mode);
		return false;
	}
	PE_parse_boot_argn("chg_ctrl", &control_mode, sizeof(control_mode));
	{
		int vmon = 0;

		if (PE_parse_boot_argn("vbus_mon", &vmon, sizeof(vmon)) && vmon != 0) {
			vbus_monitor_wanted = true;
		}
	}
	arbiter_enabled = control_mode == CHG_CTRL_READONLY;
	if (arbiter_enabled) {
		struct chg_arb_config config;

		chg_arb_config_default(&config, 1);
		chg_arb_init(&arbiter, &config);
	} else {
		printf("hakios-power: chg_ctrl=%d unavailable; use chg_ctrl=0 for diagnostics\n", control_mode);
	}
	lck_mtx_lock(&power_lock);
	power_probe = mode;
	lck_mtx_unlock(&power_lock);
	if (!hakios_xaga_battery_start(mode == POWER_NATIVE_VERBOSE)) {
		lck_mtx_lock(&power_lock);
		power_probe = POWER_OFF;
		lck_mtx_unlock(&power_lock);
		printf("hakios-power: cannot start AppleSmartBattery\n");
		return false;
	}
	printf("hakios-power: power_probe=%d, AppleSmartBattery sampling every 2 seconds\n", mode);
	return true;
}

static int
read_charger(struct power_sample *sample)
{
	uint8_t value;
	int error;

	error = hakios_mt6895_i2c_mt6375_read8(MT6375_PMU_ADDR, MT6375_DEV_INFO, &value);
	if (error != 0) {
		return error;
	}
	if ((value & MT6375_VENDOR_MASK) != MT6375_VENDOR_ID) {
		return ENODEV;
	}
	for (unsigned i = 0; i < CHARGER_COUNT; i++) {
		error = hakios_mt6895_i2c_mt6375_read8(MT6375_PMU_ADDR, charger_commands[i], &value);
		if (error != 0) {
			return error;
		}
		sample->values[i] = value;
	}
	return 0;
}

static int
read_buck_config(struct hakios_power_sample *sample)
{
	int error;

	error = hakios_mt6895_i2c_mt6375_read8(MT6375_PMU_ADDR, 0x22u, &sample->chg_aicr);
	if (error != 0) {
		return error;
	}
	error = hakios_mt6895_i2c_mt6375_read8(MT6375_PMU_ADDR, 0x26u, &sample->chg_ichg);
	if (error != 0) {
		return error;
	}
	return hakios_mt6895_i2c_mt6375_read8(MT6375_PMU_ADDR, 0x51u, &sample->chg_bc12_stat);
}

static int
read_tcpc(struct hakios_power_sample *sample)
{
	uint16_t id;
	int error;

	error = hakios_mt6895_i2c_mt6375_read16(MT6375_TCPC_ADDR, 0x00u, &id);
	if (error != 0 || id != MT6375_TCPC_VID) {
		return error != 0 ? error : ENODEV;
	}
	error = hakios_mt6895_i2c_mt6375_read16(MT6375_TCPC_ADDR, 0x02u, &id);
	if (error != 0 || id != MT6375_TCPC_PID) {
		return error != 0 ? error : ENODEV;
	}
	const struct {
		uint8_t command;
		uint8_t *value;
	} registers[] = {
		{ 0x1au, &sample->tcpc_role_ctrl },
		{ 0x1du, &sample->tcpc_cc_status },
		{ 0x1eu, &sample->tcpc_power_status },
		{ 0x1cu, &sample->tcpc_power_ctrl },
	};

	for (unsigned i = 0; i < sizeof(registers) / sizeof(registers[0]); i++) {
		error = hakios_mt6895_i2c_mt6375_read8(MT6375_TCPC_ADDR,
		    registers[i].command, registers[i].value);
		if (error != 0) {
			return error;
		}
	}
	if (sample->tcpc_power_status & TCPC_UNINITIALIZED) {
		return EAGAIN;
	}
	/*
	 * vbus_mon=1: with the part identified and its control read, clear VBUS_VOLTAGE_MONITOR_OFF
	 * once and leave it clear, so 0x70 answers a voltage instead of the zero the spec requires
	 * while the monitor is off. One read-modify-write, a read-back to prove it took, and then
	 * never again -- 0x68 is expected to become 0x28.
	 */
	if (vbus_monitor_wanted && !vbus_monitor_done) {
		uint8_t want = (uint8_t)(sample->tcpc_power_ctrl & ~(uint8_t)TCPC_VBUS_MONITOR_OFF);
		uint8_t got = 0;
		int werr;

		vbus_monitor_done = true;               /* one attempt, whatever it says */
		werr = hakios_mt6895_i2c_mt6375_write8(MT6375_TCPC_ADDR, 0x1cu, want);
		if (werr == 0 && hakios_mt6895_i2c_mt6375_read8(MT6375_TCPC_ADDR, 0x1cu, &got) == 0) {
			sample->tcpc_power_ctrl = got;
			printf("hakios-power: vbus_mon: POWER_CTRL 0x%02x -> wanted 0x%02x, reads 0x%02x%s\n",
			    sample->tcpc_power_ctrl | TCPC_VBUS_MONITOR_OFF, want, got,
			    (got & TCPC_VBUS_MONITOR_OFF) ? " (still off)" : "");
		} else {
			printf("hakios-power: vbus_mon: the write or its read-back failed (%d)\n", werr);
		}
	}
	/* Read the register even when the voltage monitor is disabled. */
	sample->tcpc_vbus_error = hakios_mt6895_i2c_mt6375_read16(MT6375_TCPC_ADDR,
	    TCPC_REG_VBUS_VOLTAGE, &sample->tcpc_vbus_raw);
	if (sample->tcpc_vbus_error != 0 || (sample->tcpc_power_ctrl & TCPC_VBUS_MONITOR_OFF)) {
		return 0;
	}
	uint16_t raw = sample->tcpc_vbus_raw;
	unsigned scale = (raw >> 10) & 3u;
	unsigned code = raw & 0x3ffu;
	bool input_present = (sample->tcpc_power_status & TCPC_VBUS_PRESENT) ||
	    (sample->charger_error == 0 && (sample->chg_stat0 & 1u));

	if ((raw & 0xf000u) == 0 && scale != 3 && (code != 0 || !input_present)) {
		sample->chg_vbus_mv = (int)(code * (25u << scale));
	}
	return 0;
}

static void
update_arbiter(struct hakios_power_sample *sample, int gauge_error, struct power_sample *result)
{
	struct chg_arb_out out;
	uint64_t now_ns;

	sample->arb_valid = false;
	if (!arbiter_enabled) {
		result->error = EOPNOTSUPP;
		return;
	}
	if (!arbiter.armed && gauge_error != 0) {
		result->error = ENODATA;
		return;
	}
	absolutetime_to_nanoseconds(result->updated_at, &now_ns);
	if (gauge_error == 0) {
		chg_arb_note_vbat(&arbiter, sample->voltage_mv, now_ns);
		chg_arb_note_ibat(&arbiter, sample->current_ma, now_ns);
		chg_arb_note_soc(&arbiter, sample->soc, now_ns);
		chg_arb_note_temp(&arbiter, CHG_T_BAT, (int)sample->temperature_dk - 2730, now_ns);
	}
	chg_arb_tick(&arbiter, now_ns, &out);
	sample->arb_valid = true;
	sample->arb_target_ma = out.target_ma;
	sample->arb_envelope_ma = out.envelope_ma;
	sample->arb_reasons = out.reasons;
	result->values[ARB_TARGET] = (int)out.target_ma;
	result->values[ARB_ENVELOPE] = (int)out.envelope_ma;
	result->values[ARB_REASONS] = (int)out.reasons;
}

int
hakios_power_read_sample(struct hakios_power_sample *sample)
{
	struct power_sample gauge_sample = { 0 }, charger_sample = { 0 };
	struct power_sample arb_sample = { 0 };

	gauge_sample.error = hakios_mt6895_i2c_gauge_sample(sample);
	if (gauge_sample.error == 0 &&
	    (sample->soc > 100 || sample->temperature_dk < 1930 ||
	    sample->temperature_dk > 3730 || sample->voltage_mv < 2000 ||
	    sample->voltage_mv > 5000)) {
		gauge_sample.error = ERANGE;
	}
	if (gauge_sample.error == 0) {
		gauge_sample.values[GAUGE_SOC] = sample->soc;
		gauge_sample.values[GAUGE_TEMP] = (int)sample->temperature_dk - 2730;
		gauge_sample.values[GAUGE_VOLTAGE] = sample->voltage_mv * 1000;
		gauge_sample.values[GAUGE_CURRENT] = -sample->current_ma * 1000;
		gauge_sample.values[GAUGE_SOH] = sample->soh_percent;
	}
	charger_sample.error = read_charger(&charger_sample);
	sample->charger_error = charger_sample.error;
	sample->buck_config_error = charger_sample.error;
	if (charger_sample.error == 0) {
		sample->chg_stat = (uint8_t)charger_sample.values[CHARGER_STAT];
		sample->chg_stat0 = (uint8_t)charger_sample.values[CHARGER_STAT0];
		sample->chg_top1 = (uint8_t)charger_sample.values[CHARGER_TOP1];
		sample->chg_top2 = (uint8_t)charger_sample.values[CHARGER_TOP2];
		sample->chg_eoc = (uint8_t)charger_sample.values[CHARGER_EOC];
		sample->buck_config_error = read_buck_config(sample);
	}
	sample->chg_vbus_mv = -1;
	sample->tcpc_vbus_error = ENODATA;
	sample->tcpc_error = read_tcpc(sample);
	gauge_sample.updated_at = charger_sample.updated_at =
	    arb_sample.updated_at = mach_continuous_time();
	update_arbiter(sample, gauge_sample.error, &arb_sample);
	lck_mtx_lock(&power_lock);
	gauge = gauge_sample;
	charger = charger_sample;
	decision = arb_sample;
	lck_mtx_unlock(&power_lock);
	return gauge_sample.error;
}

static int
sysctl_power_probe SYSCTL_HANDLER_ARGS
{
	int mode;

	lck_mtx_lock(&power_lock);
	mode = power_probe;
	lck_mtx_unlock(&power_lock);
	return sysctl_handle_int(oidp, NULL, mode, req);
}

static int
sysctl_power_sample SYSCTL_HANDLER_ARGS
{
	const struct power_sample *sample = arg1;
	int value = 0;
	int error;
	uint64_t age_ns;

	lck_mtx_lock(&power_lock);
	if (power_probe == POWER_OFF) {
		error = ENXIO;
	} else {
		error = sample->error;
		if (error == 0) {
			absolutetime_to_nanoseconds(mach_continuous_time() - sample->updated_at, &age_ns);
			if (age_ns > 30 * NSEC_PER_SEC) {
				error = ETIMEDOUT;
			}
		}
	}
	if (arg2 == SAMPLE_ERRNO) {
		value = error;
		error = 0;
	} else if (error == 0) {
		value = sample->values[arg2];
	}
	lck_mtx_unlock(&power_lock);
	return error != 0 ? error : sysctl_handle_int(oidp, NULL, value, req);
}

enum {
	POWER_CCC, POWER_INPUT_SUSPEND, POWER_SCONFIG
};

static int
sysctl_power_control SYSCTL_HANDLER_ARGS
{
	bool active;
	int value, error;

	lck_mtx_lock(&power_lock);
	active = power_probe != POWER_OFF;
	lck_mtx_unlock(&power_lock);
	if (!active) {
		return ENXIO;
	}
	if (req->newptr == NULL) {
		return EOPNOTSUPP;
	}
	error = SYSCTL_IN(req, &value, sizeof(value));
	if (error != 0) {
		return error;
	}
	if ((arg2 == POWER_CCC && value < 0) ||
	    (arg2 == POWER_INPUT_SUSPEND && value != 0 && value != 1)) {
		return EINVAL;
	}

	/* A control needs a hardware owner that can report the applied state. */
	return EOPNOTSUPP;
}

SYSCTL_PROC(_kern_hakios_power, OID_AUTO, probe, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED,
    0, 0, sysctl_power_probe, "I", "active power_probe level");

#define POWER_READING(name, source, field, description) \
	SYSCTL_PROC(_kern_hakios_power, OID_AUTO, name, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED, \
	    &source, field, sysctl_power_sample, "I", description)

POWER_READING(gauge_errno, gauge, SAMPLE_ERRNO, "gauge sample errno, zero when valid");
POWER_READING(capacity, gauge, GAUGE_SOC, "fuel-gauge relative state of charge in percent");
POWER_READING(temp_decic, gauge, GAUGE_TEMP, "battery temperature in tenths of a degree Celsius");
POWER_READING(voltage_uv, gauge, GAUGE_VOLTAGE, "battery voltage in microvolts");
POWER_READING(current_ua, gauge, GAUGE_CURRENT, "battery current in microamps, negative while charging");
POWER_READING(soh_percent, gauge, GAUGE_SOH, "measured battery health in percent, -1 if unavailable");

POWER_READING(mt6375_errno, charger, SAMPLE_ERRNO, "charger sample errno, zero when valid");
POWER_READING(mt6375_chg_stat, charger, CHARGER_STAT, "raw MT6375 CHG_STAT");
POWER_READING(mt6375_chg_stat0, charger, CHARGER_STAT0, "raw MT6375 CHG_STAT0");
POWER_READING(mt6375_chg_top1, charger, CHARGER_TOP1, "raw MT6375 CHG_TOP1");
POWER_READING(mt6375_chg_top2, charger, CHARGER_TOP2, "raw MT6375 CHG_TOP2");
POWER_READING(mt6375_chg_eoc, charger, CHARGER_EOC, "raw MT6375 CHG_EOC");

POWER_READING(arb_target_ma, decision, ARB_TARGET, "read-only phase-1 target in milliamps");
POWER_READING(arb_envelope_ma, decision, ARB_ENVELOPE, "read-only phase-1 envelope in milliamps");
POWER_READING(arb_reasons, decision, ARB_REASONS, "read-only phase-1 decision reason bitmap");

SYSCTL_PROC(_kern_hakios_power, OID_AUTO, ccc_ua, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    0, POWER_CCC, sysctl_power_control, "I", "battery-wide charge current limit request in microamps");
SYSCTL_PROC(_kern_hakios_power, OID_AUTO, input_suspend, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    0, POWER_INPUT_SUSPEND, sysctl_power_control, "I", "charging input suspend request");
SYSCTL_PROC(_kern_hakios_power, OID_AUTO, sconfig, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    0, POWER_SCONFIG, sysctl_power_control, "I", "Android thermal scenario compatibility endpoint");
