/*
 * xaga's internal battery in the IORegistry. The work loop is the sole
 * sampler while power_probe is active.
 */
#include <device/device_types.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSymbol.h>
#include <sys/hakios.power.h>

class AppleSmartBattery : public IOPMPowerSource {
	OSDeclareDefaultStructors(AppleSmartBattery);

public:
	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
	void free() APPLE_KEXT_OVERRIDE;
	void setVerbose(bool enabled) { verbose = enabled; }

private:
	IOWorkLoop *loop = nullptr;
	IOTimerEventSource *timer = nullptr;
	bool timerAttached = false;
	bool published = false;
	bool verbose = false;
	unsigned errors = 0, polls = 0;
	int lastStatus = -1;

	static void timerFired(OSObject *owner, IOTimerEventSource *sender);
	void stopPolling();
	void refresh();
	void number(const char *key, int value);
	void flag(const char *key, bool value);
};

OSDefineMetaClassAndStructors(AppleSmartBattery, IOPMPowerSource);

void
AppleSmartBattery::number(const char *key, int value)
{
	const OSSymbol *symbol = OSSymbol::withCString(key);
	OSNumber *property = OSNumber::withNumber(static_cast<uint32_t>(value), 32);

	if (symbol && property) {
		setPSProperty(symbol, property);
	}
	OSSafeReleaseNULL(property);
	OSSafeReleaseNULL(symbol);
}

void
AppleSmartBattery::flag(const char *key, bool value)
{
	const OSSymbol *symbol = OSSymbol::withCString(key);
	if (symbol) {
		setPSProperty(symbol, value ? kOSBooleanTrue : kOSBooleanFalse);
		symbol->release();
	}
}

enum {
	ChargerTrickle = 2,
	ChargerBackground = 6,
	ChargerDone = 7,
	ChargerFault = 8,
	ChargerOTG = 15
};

enum {
	BlockNoInput = 1u << 0,
	BlockFault = 1u << 1,
	BlockOTG = 1u << 2,
	BlockBATFET = 1u << 3,
	BlockUnknown = 1u << 4
};

void
AppleSmartBattery::refresh()
{
	struct hakios_power_sample sample {};
	int error = hakios_power_read_sample(&sample);

	if (error != 0) {
		if (errors++ < 4) {
			IOLog("hakios-battery: NFG1000B sample failed, errno=%d\n", error);
		}
		if (published) {
			flag("HakiosDataValid", false);
			flag("HakiosChargerDataValid", false);
			setIsCharging(false);
			setExternalChargeCapable(false);
			setTimeRemaining(-1);
			updateStatus();
		}
		return;
	}
	if (errors) {
		lastStatus = -1;
		errors = 0;
	}

	const bool chargerValid = sample.charger_error == 0;
	const int state = chargerValid ? sample.chg_stat & 0xf : -1;
	const bool enabled = chargerValid && (sample.chg_top1 & 1u);
	const bool netCharging = sample.current_ma > 0;
	/* PWR_RDY and OTG distinguish external input from self-sourced VBUS. */
	const bool external = chargerValid ?
	    state != ChargerOTG && (sample.chg_stat0 & 1u) : netCharging;
	unsigned block = 0;
	if (chargerValid) {
		block = (!external ? BlockNoInput : 0) |
		    (state == ChargerFault ? BlockFault : 0) |
		    (state == ChargerOTG ? BlockOTG : 0) |
		    (sample.chg_top1 & 0x40u ? BlockBATFET : 0);
	} else {
		block = BlockUnknown;
	}
	const bool full = external && (state == ChargerDone || sample.gauge_full);
	const bool capable = external && (chargerValid ? block == 0 : netCharging);
	/* The buck can be charging while the gauge measures net discharge under load. */
	const bool buckCharging = enabled && state >= ChargerTrickle && state <= ChargerBackground;
	const bool charging = capable && !full && (buckCharging || netCharging);

	setBatteryInstalled(true);
	setExternalConnected(external);
	setExternalChargeCapable(capable);
	setIsCharging(charging);
	flag("AppleRawExternalConnected", external);
	flag("FullyCharged", full);
	flag("HakiosDataValid", true);
	flag("HakiosChargerDataValid", chargerValid);
	flag("HakiosChargeEnabled", enabled);
	number("HakiosChargerState", state);
	number("HakiosChargeBlock", static_cast<int>(block));
	number("HakiosChargerErrno", sample.charger_error);

	setCurrentCapacity(sample.soc);
	setMaxCapacity(100);
	setAtWarnLevel(sample.soc <= 10);
	setAtCriticalLevel(sample.soc <= 3);
	setVoltage(sample.voltage_mv);
	setAmperage(sample.average_valid ? sample.average_ma : sample.current_ma);
	number("InstantAmperage", sample.current_ma);
	if (sample.average_valid) {
		number("AverageAmperage", sample.average_ma);
	}
	/* Apple's iPhone power source publishes Temperature in centi-Celsius. */
	number("Temperature", static_cast<int>(sample.temperature_dk) * 10 - 27315);
	number("HakiosTemperatureDeciKelvin", sample.temperature_dk);
	if (sample.remaining_mah >= 0) {
		number("AppleRawCurrentCapacity", sample.remaining_mah);
	}
	if (sample.full_mah > 0) {
		number("AppleRawMaxCapacity", sample.full_mah);
		number("NominalChargeCapacity", sample.full_mah);
	}
	if (sample.design_mah > 0) {
		number("DesignCapacity", sample.design_mah);
	}
	int health = sample.soh_percent;
	if (health < 0 && sample.full_mah > 0 && sample.design_mah > 0) {
		health = (sample.full_mah * 100 + sample.design_mah / 2) / sample.design_mah;
	}
	if (health >= 0) {
		number("MaximumCapacityPercent", health > 100 ? 100 : health);
	}
	if (sample.cycles >= 0) {
		setCycleCount(static_cast<unsigned>(sample.cycles));
	}

	int minutes = -1;
	const int rate = sample.average_valid ? sample.average_ma : sample.current_ma;
	if (full) {
		minutes = 0;
	} else if (charging && rate > 0 && sample.remaining_mah >= 0 &&
	    sample.full_mah >= sample.remaining_mah) {
		minutes = (sample.full_mah - sample.remaining_mah) * 60 / rate;
	} else if (!external && rate < 0 && sample.remaining_mah >= 0) {
		minutes = sample.remaining_mah * 60 / -rate;
	}
	setTimeRemaining(minutes);
	updateStatus();
	if (!published) {
		published = true;
		registerService();
		IOLog("hakios-battery: AppleSmartBattery registered (NFG1000B / MT6375)\n");
	}

	const int status = (external ? 1 : 0) | (charging ? 2 : 0) | (enabled ? 4 : 0) |
	    (full ? 8 : 0) | ((state + 1) << 4) | (static_cast<int>(block) << 9);
	if (verbose || status != lastStatus || polls % 30 == 0) {
		/* The trace uses Android's sign so it can be compared with xaga_maxcharge. */
		IOLog("hakios-battery: POWER usb=%u chg=%u en=%u state=%d block=%02x %u%% %umV %dmA\n",
		    static_cast<unsigned>(external), static_cast<unsigned>(charging),
		    static_cast<unsigned>(enabled), state, block, static_cast<unsigned>(sample.soc),
		    static_cast<unsigned>(sample.voltage_mv), -static_cast<int>(sample.current_ma));
		if (sample.charger_error) {
			IOLog("hakios-battery: MT6375 sample errno=%d\n", sample.charger_error);
		}
	}
	lastStatus = status;
	++polls;
}

void
AppleSmartBattery::timerFired(OSObject *owner, IOTimerEventSource *sender)
{
	static_cast<AppleSmartBattery *>(owner)->refresh();
	sender->setTimeoutMS(2000);
}

bool
AppleSmartBattery::start(IOService *provider)
{
	if (!IOPMPowerSource::start(provider)) {
		return false;
	}
	loop = IOWorkLoop::workLoop();
	if (!loop) {
		return false;
	}
	timer = IOTimerEventSource::timerEventSource(this, &AppleSmartBattery::timerFired);
	if (!timer || loop->addEventSource(timer) != kIOReturnSuccess) {
		return false;
	}
	timerAttached = true;
	return timer->setTimeoutMS(1) == kIOReturnSuccess;
}

void
AppleSmartBattery::stopPolling()
{
	if (timer) {
		timer->disable();
		if (timerAttached) {
			loop->removeEventSource(timer);
			timerAttached = false;
		}
		timer->cancelTimeout();
		OSSafeReleaseNULL(timer);
	}
	OSSafeReleaseNULL(loop);
}

void
AppleSmartBattery::stop(IOService *provider)
{
	stopPolling();
	IOPMPowerSource::stop(provider);
}

void
AppleSmartBattery::free()
{
	stopPolling();
	IOPMPowerSource::free();
}

bool
hakios_xaga_battery_start(bool verbose)
{
	IOService *platform = IOService::getPlatform();
	if (!platform) {
		return false;
	}
	AppleSmartBattery *battery = OSTypeAlloc(AppleSmartBattery);
	if (!battery) {
		return false;
	}
	/* The no-argument IOPMPowerSource initializer allocates its property table. */
	if (!battery->init() || !battery->attach(platform)) {
		battery->release();
		return false;
	}
	battery->setName("AppleSmartBattery");
	battery->setProperty("HakiosBatteryBackend", "NFG1000B / MT6375");
	battery->setVerbose(verbose);
	if (!battery->start(platform)) {
		battery->detach(platform);
		battery->release();
		return false;
	}
	battery->release(); /* The attached service is retained by the registry. */
	return true;
}
