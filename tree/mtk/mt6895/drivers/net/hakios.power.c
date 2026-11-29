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

/* The PMU bank uses slave 0x34 and an eight-bit command on the wire. */
#define MT6375_DEV_INFO    0x00u
#define MT6375_VENDOR_MASK 0xf0u
#define MT6375_VENDOR_ID   0x70u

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

SYSCTL_DECL(_kern_hakios);
SYSCTL_NODE(_kern_hakios, OID_AUTO, power, CTLFLAG_RD | CTLFLAG_LOCKED, 0,
    "xaga battery and charger diagnostics");

bool
hakios_mt6895_power_init(void)
{
	int mode = 0;

	if (!PE_parse_boot_argn("power_probe", &mode, sizeof(mode)) || mode == POWER_OFF) {
		return false;
	}
	if (mode != POWER_NATIVE && mode != POWER_NATIVE_VERBOSE) {
		printf("hakios-power: unsupported power_probe=%d\n", mode);
		return false;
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

	error = hakios_mt6895_i2c_mt6375_read8(MT6375_DEV_INFO, &value);
	if (error != 0) {
		return error;
	}
	if ((value & MT6375_VENDOR_MASK) != MT6375_VENDOR_ID) {
		return ENODEV;
	}
	for (unsigned i = 0; i < CHARGER_COUNT; i++) {
		error = hakios_mt6895_i2c_mt6375_read8(charger_commands[i], &value);
		if (error != 0) {
			return error;
		}
		sample->values[i] = value;
	}
	return 0;
}

int
hakios_power_read_sample(struct hakios_power_sample *sample)
{
	struct power_sample gauge_sample = { 0 }, charger_sample = { 0 };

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
	if (charger_sample.error == 0) {
		sample->chg_stat = (uint8_t)charger_sample.values[CHARGER_STAT];
		sample->chg_stat0 = (uint8_t)charger_sample.values[CHARGER_STAT0];
		sample->chg_top1 = (uint8_t)charger_sample.values[CHARGER_TOP1];
	}
	gauge_sample.updated_at = charger_sample.updated_at = mach_continuous_time();
	lck_mtx_lock(&power_lock);
	gauge = gauge_sample;
	charger = charger_sample;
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

SYSCTL_PROC(_kern_hakios_power, OID_AUTO, ccc_ua, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    0, POWER_CCC, sysctl_power_control, "I", "battery-wide charge current limit request in microamps");
SYSCTL_PROC(_kern_hakios_power, OID_AUTO, input_suspend, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    0, POWER_INPUT_SUSPEND, sysctl_power_control, "I", "charging input suspend request");
SYSCTL_PROC(_kern_hakios_power, OID_AUTO, sconfig, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    0, POWER_SCONFIG, sysctl_power_control, "I", "Android thermal scenario compatibility endpoint");
