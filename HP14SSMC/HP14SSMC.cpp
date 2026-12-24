#include "HP14SSMC.hpp"

#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOMessage.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <pexpert/pexpert.h>
#include <string.h>

OSDefineMetaClassAndStructors(HP14SSMC, IOService)

bool ADDPR(debugEnabled) = false;
uint32_t ADDPR(debugPrintDelay) = 0;

class HP14SFanRpmValue : public VirtualSMCValue {
	HP14SSMC *owner {nullptr};
public:
	explicit HP14SFanRpmValue(HP14SSMC *o) : owner(o) {}
protected:
	SMC_RESULT readAccess() override {
		uint16_t rpm = owner ? __atomic_load_n(&owner->cachedFanRpm, __ATOMIC_RELAXED) : 0;
		HP14SSMCLogic::encodeFpe2Bytes(rpm, data);
		return SmcSuccess;
	}
};

class HP14SFanModeValue : public VirtualSMCValue {
	HP14SSMC *owner {nullptr};
public:
	explicit HP14SFanModeValue(HP14SSMC *o) : owner(o) {}
protected:
	SMC_RESULT readAccess() override {
		data[0] = owner ? __atomic_load_n(&owner->cachedFanMode, __ATOMIC_RELAXED) : 0;
		return SmcSuccess;
	}
};

class HP14SFanMaxValue : public VirtualSMCValue {
	HP14SSMC *owner {nullptr};
public:
	explicit HP14SFanMaxValue(HP14SSMC *o) : owner(o) {}
protected:
	SMC_RESULT readAccess() override {
		uint16_t rpm = owner ? __atomic_load_n(&owner->cachedFanMaxRpm, __ATOMIC_RELAXED) : HP14SSMCLogic::kFanMaxRpm;
		HP14SSMCLogic::encodeFpe2Bytes(rpm, data);
		return SmcSuccess;
	}
};

class HP14SFanTargetValue : public VirtualSMCValue {
	HP14SSMC *owner {nullptr};
public:
	explicit HP14SFanTargetValue(HP14SSMC *o) : owner(o) {}
protected:
	SMC_RESULT readAccess() override {
		uint16_t rpm = owner ? __atomic_load_n(&owner->cachedFanTargetRpm, __ATOMIC_RELAXED) : 0;
		HP14SSMCLogic::encodeFpe2Bytes(rpm, data);
		return SmcSuccess;
	}
};

class HP14STempValue : public VirtualSMCValue {
	HP14SSMC *owner {nullptr};
public:
	explicit HP14STempValue(HP14SSMC *o) : owner(o) {}
protected:
	SMC_RESULT readAccess() override {
		uint32_t dk = owner ? __atomic_load_n(&owner->cachedTempDeciK, __ATOMIC_RELAXED) : HP14SSMCLogic::kDeciKelvinZeroC;
		HP14SSMCLogic::encodeSp78BytesFromDeciK(dk, data);
		return SmcSuccess;
	}
};

class HP14SSen1TempValue : public VirtualSMCValue {
	HP14SSMC *owner {nullptr};
public:
	explicit HP14SSen1TempValue(HP14SSMC *o) : owner(o) {}
protected:
	SMC_RESULT readAccess() override {
		uint32_t dk = owner ? __atomic_load_n(&owner->cachedSen1DeciK, __ATOMIC_RELAXED) : HP14SSMCLogic::kDeciKelvinZeroC;
		HP14SSMCLogic::encodeSp78BytesFromDeciK(dk, data);
		return SmcSuccess;
	}
};

static bool hasBootFlag(const char *flag) {
	int val = 0;
	return PE_parse_boot_argn(flag, &val, sizeof(val));
}

IOACPIPlatformDevice *HP14SSMC::findAcpiDevice(const char *path, const char *name) {
	if (IORegistryEntry *entry = IORegistryEntry::fromPath(path, gIOACPIPlane)) {
		IOACPIPlatformDevice *dev = OSDynamicCast(IOACPIPlatformDevice, entry);
		if (dev)
			return dev;  // retained by fromPath
		entry->release();
	}

	OSDictionary *matching = serviceMatching("IOACPIPlatformDevice");
	if (!matching)
		return nullptr;
	OSIterator *it = getMatchingServices(matching);
	matching->release();
	if (!it)
		return nullptr;

	IOACPIPlatformDevice *found = nullptr;
	while (OSObject *obj = it->getNextObject()) {
		IOACPIPlatformDevice *dev = OSDynamicCast(IOACPIPlatformDevice, obj);
		if (dev && dev->getName() && strcmp(dev->getName(), name) == 0) {
			dev->retain();
			found = dev;
			break;
		}
	}
	it->release();
	return found;
}

IOService *HP14SSMC::probe(IOService *provider, SInt32 *score) {
	if (hasBootFlag("-hp14ssmcoff")) {
		IOLog("HP14SSMC: disabled via -hp14ssmcoff\n");
		return nullptr;
	}
	if (!IOService::probe(provider, score))
		return nullptr;

	IOACPIPlatformDevice *foundTz = findAcpiDevice("IOACPIPlane:/_TZ/TZ01", "TZ01");
	if (!foundTz)
		return nullptr;

	bool fanOk = (foundTz->validateObject("FRSP") == kIOReturnSuccess) && !hasBootFlag("-hp14ssmcnofan");
	bool tempOk = (foundTz->validateObject("_TMP") == kIOReturnSuccess) && !hasBootFlag("-hp14ssmcnotemp");
	foundTz->release();

	if (!fanOk && !tempOk) {
		IOLog("HP14SSMC: TZ01 lacks FRSP/_TMP; skipping load\n");
		return nullptr;
	}
	return this;
}

bool HP14SSMC::evalWmidPackageBytes(const char *method, uint8_t *outBuf, size_t maxLen, size_t minLen, size_t &outLen) {
	outLen = 0;
	if (!wmid || !method || !outBuf || maxLen < minLen)
		return false;

	OSObject *res = nullptr;
	IOReturn ret = wmid->evaluateObject(method, &res);
	if (ret != kIOReturnSuccess || !res) {
		OSSafeReleaseNULL(res);
		errorCount++;
		return false;
	}

	bool ok = false;
	if (OSArray *pkg = OSDynamicCast(OSArray, res)) {
		if (pkg->getCount() >= 3) {
			OSNumber *status = OSDynamicCast(OSNumber, pkg->getObject(0));
			OSData *buf = OSDynamicCast(OSData, pkg->getObject(2));
			if (status && status->unsigned32BitValue() == 0 && buf && buf->getLength() >= minLen) {
				const uint8_t *bytes = static_cast<const uint8_t *>(buf->getBytesNoCopy());
				if (bytes) {
					size_t copyLen = buf->getLength();
					if (copyLen > maxLen)
						copyLen = maxLen;
					memcpy(outBuf, bytes, copyLen);
					outLen = copyLen;
					ok = true;
				}
			}
		}
	}
	res->release();
	return ok;
}

bool HP14SSMC::readProfileLocked() {
	if (!hasProfileRead)
		return false;
	uint8_t bytes[4] = {};
	size_t got = 0;
	if (!evalWmidPackageBytes("GTPS", bytes, sizeof(bytes), 1, got))
		return false;
	if (!HP14SSMCLogic::isValidProfile(bytes[0]))
		return false;
	currentProfile = bytes[0];
	return true;
}

bool HP14SSMC::applyProfileLocked(uint8_t id) {
	if (!wmid || !hasProfileWrite || !HP14SSMCLogic::isValidProfile(id))
		return false;

	OSNumber *arg = OSNumber::withNumber(static_cast<uint64_t>(id), 8);
	if (!arg)
		return false;
	OSObject *params[1] = { arg };
	OSObject *res = nullptr;
	IOReturn ret = wmid->evaluateObject("STPM", &res, params, 1);
	arg->release();

	bool ok = false;
	if (ret == kIOReturnSuccess) {
		if (OSNumber *num = OSDynamicCast(OSNumber, res))
			ok = (num->unsigned32BitValue() == 0);
		else
			ok = true;
	}
	OSSafeReleaseNULL(res);
	if (ok) {
		currentProfile = id;
		setProperty("HP14SThermalProfile", HP14SSMCLogic::profileName(id));
		setProperty("HP14SThermalProfileId", static_cast<uint64_t>(id), 8);
		IOLog("HP14SSMC: applied HP thermal profile %u (%s)\n", id, HP14SSMCLogic::profileName(id));
	} else {
		errorCount++;
		IOLog("HP14SSMC: failed to apply HP thermal profile %u (ret=0x%x)\n", id, ret);
	}
	return ok;
}

bool HP14SSMC::applyFanBoostLocked(bool enable) {
	if (!tz01 || !hasFanBoostCtrl || !fanCtrlEnabled)
		return false;

	OSNumber *arg = OSNumber::withNumber(enable ? 1ULL : 0ULL, 8);
	if (!arg)
		return false;
	OSObject *params[1] = { arg };
	IOReturn ret = tz01->evaluateObject("FSSP", nullptr, params, 1);
	arg->release();
	if (ret != kIOReturnSuccess) {
		errorCount++;
		IOLog("HP14SSMC: TZ01.FSSP(%d) failed (ret=0x%x)\n", enable ? 1 : 0, ret);
		return false;
	}

	uint8_t mode = enable ? 1U : 0U;
	uint16_t curRpm = __atomic_load_n(&cachedFanRpm, __ATOMIC_RELAXED);
	uint16_t effMax = HP14SSMCLogic::effectiveFanMaxRpm(fanMaxRpm, peakObservedRpm);
	uint16_t tgt = HP14SSMCLogic::targetRpmForFanMode(enable, curRpm, effMax);
	__atomic_store_n(&cachedFanMode, mode, __ATOMIC_RELEASE);
	__atomic_store_n(&cachedFanMaxRpm, effMax, __ATOMIC_RELEASE);
	__atomic_store_n(&cachedFanTargetRpm, tgt, __ATOMIC_RELEASE);
	setProperty("HP14SFanMode", enable ? "boost" : "auto");
	setProperty("HP14SFanBoostActive", enable);
	IOLog("HP14SSMC: fan mode set to %s (FSSP=%d)\n", enable ? "boost" : "auto", enable ? 1 : 0);
	return true;
}

void HP14SSMC::readThermalMetadataLocked() {
	if (!tz01)
		return;

	UInt32 dk = 0;
	int16_t c = 0;
	if (tz01->validateObject("XPSV") == kIOReturnSuccess &&
		tz01->evaluateInteger("XPSV", &dk) == kIOReturnSuccess &&
		HP14SSMCLogic::deciKelvinToCelsius(dk, c)) {
		setProperty("HP14STempPassiveC", static_cast<uint64_t>(c), 16);
	}
	if (tz01->validateObject("_HOT") == kIOReturnSuccess &&
		tz01->evaluateInteger("_HOT", &dk) == kIOReturnSuccess &&
		HP14SSMCLogic::deciKelvinToCelsius(dk, c)) {
		setProperty("HP14STempHotC", static_cast<uint64_t>(c), 16);
	}
	if (tz01->validateObject("_CRT") == kIOReturnSuccess &&
		tz01->evaluateInteger("_CRT", &dk) == kIOReturnSuccess &&
		HP14SSMCLogic::deciKelvinToCelsius(dk, c)) {
		setProperty("HP14STempCriticalC", static_cast<uint64_t>(c), 16);
	}

	UInt32 val = 0;
	if (tz01->validateObject("XTC1") == kIOReturnSuccess && tz01->evaluateInteger("XTC1", &val) == kIOReturnSuccess)
		setProperty("HP14SThermalTC1", static_cast<uint64_t>(val), 32);
	if (tz01->validateObject("XTC2") == kIOReturnSuccess && tz01->evaluateInteger("XTC2", &val) == kIOReturnSuccess)
		setProperty("HP14SThermalTC2", static_cast<uint64_t>(val), 32);
	if (tz01->validateObject("XTSP") == kIOReturnSuccess && tz01->evaluateInteger("XTSP", &val) == kIOReturnSuccess)
		setProperty("HP14SThermalTSP", static_cast<uint64_t>(val), 32);

	setProperty("HP14SSen1HasTmp", hasSen1Temp);
}

void HP14SSMC::readGfrcLocked() {
	if (!hasGfrc)
		return;
	uint8_t bytes[16] = {};
	size_t got = 0;
	if (!evalWmidPackageBytes("GFRC", bytes, sizeof(bytes), 4, got))
		return;
	HP14SSMCLogic::GfrcCaps caps {};
	if (HP14SSMCLogic::decodeGfrcFlags(bytes, got, caps)) {
		setProperty("HP14SHwCameraBit", caps.cameraEnabled);
		setProperty("HP14SHwVtdBit", caps.vtdEnabled);
		setProperty("HP14SHwKbdBlBit", caps.kbdBacklightBit);
		setProperty("HP14SHwSapsBit", caps.sapsEnabled);
	}
}

void HP14SSMC::readWmidStatusLocked() {
	uint8_t bytes[4] = {};
	size_t got = 0;

	if (hasGsas && evalWmidPackageBytes("GSAS", bytes, sizeof(bytes), 1, got)) {
		lastAcAdapterCode = bytes[0];
		setProperty("HP14SACAdapterStatus", HP14SSMCLogic::acAdapterStatusName(bytes[0]));
		setProperty("HP14SACAdapterCode", static_cast<uint64_t>(bytes[0]), 8);
	}
	if (hasGbcc && evalWmidPackageBytes("GBCC", bytes, sizeof(bytes), 1, got)) {
		lastBatChargeCtrl = bytes[0];
		setProperty("HP14SBatteryChargeCtrl", HP14SSMCLogic::batteryChargeCtrlName(bytes[0]));
		setProperty("HP14SBatteryChargeCtrlRaw", static_cast<uint64_t>(bytes[0]), 8);
	}
	if (hasGbco && evalWmidPackageBytes("GBCO", bytes, sizeof(bytes), 3, got)) {
		lastBatCareMode = bytes[0];
		lastBatStsp = bytes[2];
		setProperty("HP14SBatteryCareMode", HP14SSMCLogic::batteryCareModeName(bytes[0]));
		setProperty("HP14SBatteryCareRaw", static_cast<uint64_t>(bytes[0]), 8);
		setProperty("HP14SBatteryStsp", static_cast<uint64_t>(bytes[2]), 8);
	}
	if (hasGbmf && evalWmidPackageBytes("GBMF", bytes, sizeof(bytes), 1, got)) {
		lastBatFault = bytes[0];
		setProperty("HP14SBatteryFault", bytes[0] != 0);
	}
	if (hasGhks && evalWmidPackageBytes("GHKS", bytes, sizeof(bytes), 1, got)) {
		lastHotkeyRaw = bytes[0];
		setProperty("HP14SHotkeyRaw", static_cast<uint64_t>(bytes[0]), 8);
	}
}

// Match "generic" ec-device value as OSString or OSData (with or without trailing NUL).
static bool isGenericEcDeviceProp(OSObject *ecProp) {
	if (!ecProp)
		return false;
	const char *val = nullptr;
	size_t maxLen = 0;
	if (OSString *s = OSDynamicCast(OSString, ecProp)) {
		val = s->getCStringNoCopy();
		maxLen = val ? strlen(val) : 0;
	} else if (OSData *d = OSDynamicCast(OSData, ecProp)) {
		val = static_cast<const char *>(d->getBytesNoCopy());
		maxLen = d->getLength();
	}
	return val && maxLen >= 7 && strncmp(val, "generic", 7) == 0 && (maxLen == 7 || val[7] == '\0');
}

bool HP14SSMC::detectGenericEcFan() {
	// Check IODeviceTree first: DeviceProperties on LPCB@1F exist before IOPCIDevice
	// finishes registering on gIOServicePlane (and before SMCSuperIO starts).
	const char *dtPaths[] = {
		"IODeviceTree:/PC00@0/LPCB@1F",
		"IODeviceTree:/PCI0@0/LPCB@1F",
	};
	for (const char *p : dtPaths) {
		if (IORegistryEntry *entry = IORegistryEntry::fromPath(p, gIODTPlane)) {
			bool hit = isGenericEcDeviceProp(entry->getProperty("ec-device"));
			entry->release();
			if (hit)
				return true;
		}
	}

	if (IORegistryIterator *it = IORegistryIterator::iterateOver(gIODTPlane, kIORegistryIterateRecursively)) {
		bool hit = false;
		while (IORegistryEntry *entry = it->getNextObject()) {
			if (isGenericEcDeviceProp(entry->getProperty("ec-device"))) {
				hit = true;
				break;
			}
		}
		it->release();
		if (hit)
			return true;
	}

	OSDictionary *matching = serviceMatching("IOPCIDevice");
	if (!matching)
		return false;
	OSIterator *it = getMatchingServices(matching);
	matching->release();
	if (!it)
		return false;

	bool found = false;
	while (OSObject *obj = it->getNextObject()) {
		IOService *dev = OSDynamicCast(IOService, obj);
		if (dev && isGenericEcDeviceProp(dev->getProperty("ec-device"))) {
			found = true;
			break;
		}
	}
	it->release();
	return found;
}

void HP14SSMC::publishTelemetry(bool haveTemp, int16_t tempC, bool haveSen1, int16_t sen1C) {
	setProperty("HP14SFanRPM", static_cast<uint64_t>(__atomic_load_n(&cachedFanRpm, __ATOMIC_RELAXED)), 16);
	setProperty("HP14SFanRawFRSP", static_cast<uint64_t>(lastRawFrsp), 32);
	setProperty("HP14SFanPeakObservedRpm", static_cast<uint64_t>(peakObservedRpm), 16);
	setProperty("HP14SFanPeriodCheck", static_cast<uint64_t>(HP14SSMCLogic::expectedPeriodCheck(lastRawFrsp)), 32);
	if (haveTemp)
		setProperty("HP14STempC", static_cast<uint64_t>(tempC), 16);
	if (haveSen1)
		setProperty("HP14SSen1TempC", static_cast<uint64_t>(sen1C), 16);
	if (currentProfile != 0xFFU) {
		setProperty("HP14SThermalProfile", HP14SSMCLogic::profileName(currentProfile));
		setProperty("HP14SThermalProfileId", static_cast<uint64_t>(currentProfile), 8);
	}
	setProperty("HP14SPollCount", pollCount, 64);
	setProperty("HP14SGlitchCount", glitchCount, 64);
	setProperty("HP14SLiveReadErrors", errorCount, 64);
}

void HP14SSMC::pollOnce() {
	if (__atomic_load_n(&sleeping, __ATOMIC_ACQUIRE) || !tz01 || !acpiLock)
		return;

	bool haveTemp = false;
	int16_t tempC = 0;
	bool haveSen1 = false;
	int16_t sen1C = 0;

	IOLockLock(acpiLock);
	if (__atomic_load_n(&sleeping, __ATOMIC_ACQUIRE)) {
		IOLockUnlock(acpiLock);
		return;
	}

	pollCount++;

	if (hasFan) {
		UInt32 raw = 0;
		IOReturn ret = tz01->evaluateInteger("FRSP", &raw);
		if (ret == kIOReturnSuccess) {
			lastRawFrsp = raw;
			uint16_t rpm = 0;
			// On HP 14s-dq5xxx (8A1F, BIOS F.22), EC0.RPM1/RPM2 already hold RPM directly
			// (~5404 under load), so DSDT TZ01.FRSP returns 480000 / RPM (~89).
			// Inverting with decodeFrspRaw() recovers the true RPM (~5393, within 0.2%).
			if (raw <= 0xFFFFU && HP14SSMCLogic::decodeFrspRaw(static_cast<uint16_t>(raw), rpm)) {
				__atomic_store_n(&cachedFanRpm, rpm, __ATOMIC_RELEASE);
				HP14SSMCLogic::updatePeakObservedRpm(rpm, fanMaxRpm, peakObservedRpm, pendingPeakRpm, pendingPeakHits);
				uint16_t effMax = HP14SSMCLogic::effectiveFanMaxRpm(fanMaxRpm, peakObservedRpm);
				__atomic_store_n(&cachedFanMaxRpm, effMax, __ATOMIC_RELEASE);
				bool boost = (__atomic_load_n(&cachedFanMode, __ATOMIC_RELAXED) != 0);
				// Track real RPM in auto mode so F0Tg is valid (avoids Stats "-1.0" target)
				// and reports 0 honestly when the fan stops passively.
				__atomic_store_n(&cachedFanTargetRpm,
					HP14SSMCLogic::targetRpmForFanMode(boost, rpm, effMax), __ATOMIC_RELEASE);
			} else {
				glitchCount++;
				if (ADDPR(debugEnabled))
					IOLog("HP14SSMC: rejected out-of-range FRSP=%u\n", static_cast<unsigned>(raw));
			}
		} else {
			errorCount++;
		}
	}

	if (hasTemp) {
		UInt32 deciK = 0;
		IOReturn ret = tz01->evaluateInteger("_TMP", &deciK);
		if (ret == kIOReturnSuccess) {
			if (HP14SSMCLogic::deciKelvinToCelsius(deciK, tempC)) {
				__atomic_store_n(&cachedTempDeciK, static_cast<uint32_t>(deciK), __ATOMIC_RELEASE);
				haveTemp = true;
			} else {
				glitchCount++;
				if (ADDPR(debugEnabled))
					IOLog("HP14SSMC: rejected out-of-range _TMP=%u\n", static_cast<unsigned>(deciK));
			}
		} else {
			errorCount++;
		}
	}

	if (hasSen1Temp && sen1) {
		UInt32 deciK = 0;
		IOReturn ret = sen1->evaluateInteger("_TMP", &deciK);
		if (ret == kIOReturnSuccess && HP14SSMCLogic::deciKelvinToCelsius(deciK, sen1C)) {
			__atomic_store_n(&cachedSen1DeciK, static_cast<uint32_t>(deciK), __ATOMIC_RELEASE);
			haveSen1 = true;
		}
	}

	if (pollCount == 1 || (pollCount % 15) == 0) {
		if (hasProfileRead)
			(void)readProfileLocked();
		readWmidStatusLocked();
	}

	IOLockUnlock(acpiLock);

	publishTelemetry(haveTemp, tempC, haveSen1, sen1C);
}

void HP14SSMC::timerFired(OSObject *owner, IOTimerEventSource *) {
	HP14SSMC *self = OSDynamicCast(HP14SSMC, owner);
	if (!self || __atomic_load_n(&self->sleeping, __ATOMIC_ACQUIRE))
		return;
	self->pollOnce();
	if (self->pollTimer && !__atomic_load_n(&self->sleeping, __ATOMIC_ACQUIRE))
		self->pollTimer->setTimeoutMS(self->pollMs);
}

bool HP14SSMC::vsmcNotificationHandler(void *target, void *, IOService *vsmc, IONotifier *) {
	HP14SSMC *self = static_cast<HP14SSMC *>(target);
	if (!self || !vsmc)
		return false;
	auto ret = vsmc->callPlatformFunction(VirtualSMCAPI::SubmitPlugin, true, self, &self->vsmcPlugin, nullptr, nullptr);
	if (ret == kIOReturnSuccess) {
		IOLog("HP14SSMC: submitted VirtualSMC plugin (fan=%d skipPrimary=%d temp=%d)\n",
			  self->hasFan ? 1 : 0, self->skipFanPrimary ? 1 : 0, self->hasTemp ? 1 : 0);
		return true;
	}
	if (ret != kIOReturnUnsupported)
		IOLog("HP14SSMC: SubmitPlugin failed 0x%x\n", ret);
	return false;
}

IOReturn HP14SSMC::sleepWakeHandler(void *target, void *, UInt32 messageType, IOService *, void *messageArgument, vm_size_t) {
	if (messageType != kIOMessageSystemWillSleep &&
		messageType != kIOMessageSystemHasPoweredOn &&
		messageType != kIOMessageSystemWillNotSleep &&
		messageType != kIOMessageSystemWillPowerOff &&
		messageType != kIOMessageSystemWillRestart) {
		return kIOReturnUnsupported;
	}

	auto *swNote = static_cast<sleepWakeNote *>(messageArgument);
	HP14SSMC *self = OSDynamicCast(HP14SSMC, static_cast<OSObject *>(target));

	if (messageType == kIOMessageSystemWillSleep ||
		messageType == kIOMessageSystemWillPowerOff ||
		messageType == kIOMessageSystemWillRestart) {
		if (self) {
			__atomic_store_n(&self->sleeping, 1, __ATOMIC_RELEASE);
			if (self->pollTimer)
				self->pollTimer->cancelTimeout();
			// Drain any in-flight pollOnce() ACPI call and revert fan boost before sleep/shutdown.
			if (self->acpiLock) {
				IOLockLock(self->acpiLock);
				if (self->fanCtrlEnabled && self->hasFanBoostCtrl &&
					__atomic_load_n(&self->cachedFanMode, __ATOMIC_RELAXED) != 0) {
					(void)self->applyFanBoostLocked(false);
				}
				IOLockUnlock(self->acpiLock);
			}
		}
	} else if (messageType == kIOMessageSystemHasPoweredOn ||
			   messageType == kIOMessageSystemWillNotSleep) {
		if (self) {
			__atomic_store_n(&self->sleeping, 0, __ATOMIC_RELEASE);
			if (self->acpiLock) {
				IOLockLock(self->acpiLock);
				if (self->optInProfile && self->hasProfileWrite)
					(void)self->applyProfileLocked(self->optInProfileId);
				self->readGfrcLocked();
				self->readWmidStatusLocked();
				IOLockUnlock(self->acpiLock);
			}
			if (self->pollTimer)
				self->pollTimer->setTimeoutMS(self->pollMs);
		}
	}

	if (swNote) {
		swNote->returnValue = 0;
		acknowledgeSleepWakeNotification(swNote->powerRef);
	}
	return kIOReturnSuccess;
}

IOReturn HP14SSMC::setPowerState(unsigned long, IOService *) {
	return kIOPMAckImplied;
}

IOReturn HP14SSMC::setProperties(OSObject *properties) {
	OSDictionary *dict = OSDynamicCast(OSDictionary, properties);
	if (!dict)
		return kIOReturnUnsupported;

	OSNumber *profReq = OSDynamicCast(OSNumber, dict->getObject("HP14SThermalProfileRequest"));
	OSNumber *fanReq  = OSDynamicCast(OSNumber, dict->getObject("HP14SFanBoostRequest"));
	if (!profReq && !fanReq)
		return kIOReturnUnsupported;

	if (!acpiLock)
		return kIOReturnNotReady;
	if (__atomic_load_n(&sleeping, __ATOMIC_ACQUIRE))
		return kIOReturnBusy;

	IOReturn result = kIOReturnSuccess;

	if (profReq) {
		uint32_t id = profReq->unsigned32BitValue();
		if (!HP14SSMCLogic::isValidProfile(id))
			return kIOReturnBadArgument;
		if (!hasProfileWrite)
			return kIOReturnNotReady;
		IOLockLock(acpiLock);
		if (__atomic_load_n(&sleeping, __ATOMIC_ACQUIRE)) {
			IOLockUnlock(acpiLock);
			return kIOReturnBusy;
		}
		bool ok = applyProfileLocked(static_cast<uint8_t>(id));
		if (ok) {
			optInProfile = true;
			optInProfileId = static_cast<uint8_t>(id);
		} else {
			result = kIOReturnIOError;
		}
		IOLockUnlock(acpiLock);
	}

	if (fanReq) {
		uint8_t boost = 0;
		if (!HP14SSMCLogic::sanitizeBoolFlag(fanReq->unsigned32BitValue(), boost))
			return kIOReturnBadArgument;
		if (!hasFanBoostCtrl || !fanCtrlEnabled)
			return kIOReturnNotReady;
		IOLockLock(acpiLock);
		if (__atomic_load_n(&sleeping, __ATOMIC_ACQUIRE)) {
			IOLockUnlock(acpiLock);
			return kIOReturnBusy;
		}
		if (!applyFanBoostLocked(boost != 0))
			result = kIOReturnIOError;
		IOLockUnlock(acpiLock);
	}

	return result;
}

bool HP14SSMC::start(IOService *provider) {
	if (!IOService::start(provider))
		return false;

	ADDPR(debugEnabled) = hasBootFlag("-hp14ssmcdbg") || hasBootFlag("-vsmcdbg") || hasBootFlag("-liludbgall");
	fanCtrlEnabled = hasBootFlag("-hp14ssmcfanctrl");

	uint32_t reqPoll = HP14SSMCLogic::kDefaultPollMs;
	if (PE_parse_boot_argn("hp14ssmcpoll", &reqPoll, sizeof(reqPoll)))
		pollMs = HP14SSMCLogic::sanitizePollIntervalMs(reqPoll);

	uint32_t reqProf = 0;
	if (PE_parse_boot_argn("hp14sprofile", &reqProf, sizeof(reqProf)) && HP14SSMCLogic::isValidProfile(reqProf)) {
		optInProfile = true;
		optInProfileId = static_cast<uint8_t>(reqProf);
	}

	tz01 = findAcpiDevice("IOACPIPlane:/_TZ/TZ01", "TZ01");
	if (!tz01) {
		IOLog("HP14SSMC: TZ01 disappeared before start\n");
		return false;
	}

	hasFan = (tz01->validateObject("FRSP") == kIOReturnSuccess) && !hasBootFlag("-hp14ssmcnofan");
	hasFanBoostCtrl = (tz01->validateObject("FSSP") == kIOReturnSuccess);
	hasTemp = (tz01->validateObject("_TMP") == kIOReturnSuccess) && !hasBootFlag("-hp14ssmcnotemp");

	if (hasFan) {
		UInt32 rawMin = HP14SSMCLogic::kFanMinRpm;
		UInt32 rawMax = HP14SSMCLogic::kFanMaxRpm;
		if (tz01->validateObject("FMIN") == kIOReturnSuccess)
			(void)tz01->evaluateInteger("FMIN", &rawMin);
		if (tz01->validateObject("FMAX") == kIOReturnSuccess)
			(void)tz01->evaluateInteger("FMAX", &rawMax);
		HP14SSMCLogic::sanitizeFanRange(rawMin, rawMax, fanMinRpm, fanMaxRpm);
		__atomic_store_n(&cachedFanMaxRpm, fanMaxRpm, __ATOMIC_RELEASE);
	}

	if (!hasBootFlag("-hp14ssmcnotemp")) {
		sen1 = findAcpiDevice("IOACPIPlane:/_SB/SEN1", "SEN1");
		if (sen1) {
			hasSen1Temp = (sen1->validateObject("_TMP") == kIOReturnSuccess);
			if (!hasSen1Temp)
				OSSafeReleaseNULL(sen1);
		}
	}

	wmid = findAcpiDevice("IOACPIPlane:/_SB/WMID", "WMID");
	if (wmid) {
		hasProfileRead  = (wmid->validateObject("GTPS") == kIOReturnSuccess);
		hasProfileWrite = (wmid->validateObject("STPM") == kIOReturnSuccess);
		hasGsas         = (wmid->validateObject("GSAS") == kIOReturnSuccess);
		hasGbcc         = (wmid->validateObject("GBCC") == kIOReturnSuccess);
		hasGbco         = (wmid->validateObject("GBCO") == kIOReturnSuccess);
		hasGbmf         = (wmid->validateObject("GBMF") == kIOReturnSuccess);
		hasGhks         = (wmid->validateObject("GHKS") == kIOReturnSuccess);
		hasGfrc         = (wmid->validateObject("GFRC") == kIOReturnSuccess);
	}

	if (!hasFan && !hasTemp) {
		IOLog("HP14SSMC: no active sensors on TZ01\n");
		return false;
	}

	acpiLock = IOLockAlloc();
	if (!acpiLock)
		return false;

	if (hasFan) {
		skipFanPrimary = detectGenericEcFan() && !hasBootFlag("-hp14ssmcforcefan");
		if (!skipFanPrimary) {
			VirtualSMCAPI::addKey(KeyFNum, vsmcPlugin.data,
				VirtualSMCAPI::valueWithUint8(1, nullptr, SMC_KEY_ATTRIBUTE_CONST | SMC_KEY_ATTRIBUTE_READ));
			VirtualSMCAPI::addKey(KeyF0Ac, vsmcPlugin.data,
				VirtualSMCAPI::valueWithFp(0, SmcKeyTypeFpe2, new HP14SFanRpmValue(this), SMC_KEY_ATTRIBUTE_READ));
		}
		VirtualSMCAPI::addKey(KeyF0Md, vsmcPlugin.data,
			VirtualSMCAPI::valueWithUint8(0, new HP14SFanModeValue(this), SMC_KEY_ATTRIBUTE_READ));
		VirtualSMCAPI::addKey(KeyF0Mn, vsmcPlugin.data,
			VirtualSMCAPI::valueWithFp(fanMinRpm, SmcKeyTypeFpe2, nullptr, SMC_KEY_ATTRIBUTE_CONST | SMC_KEY_ATTRIBUTE_READ));
		VirtualSMCAPI::addKey(KeyF0Mx, vsmcPlugin.data,
			VirtualSMCAPI::valueWithFp(fanMaxRpm, SmcKeyTypeFpe2, new HP14SFanMaxValue(this), SMC_KEY_ATTRIBUTE_READ));
		VirtualSMCAPI::addKey(KeyF0Tg, vsmcPlugin.data,
			VirtualSMCAPI::valueWithFp(0, SmcKeyTypeFpe2, new HP14SFanTargetValue(this), SMC_KEY_ATTRIBUTE_READ));

		HP14SSMCLogic::FanDesc16 desc {};
		desc.type = HP14SSMCLogic::kFanTypePwmTach;
		desc.zone = 0;
		desc.location = HP14SSMCLogic::kFanLocLLRear;
		desc.reserved = 0;
		strlcpy(desc.name, "CPU Fan", sizeof(desc.name));
		VirtualSMCAPI::addKey(KeyF0ID, vsmcPlugin.data,
			VirtualSMCAPI::valueWithData(reinterpret_cast<const SMC_DATA *>(&desc), sizeof(desc), SmcKeyTypeFds, nullptr, SMC_KEY_ATTRIBUTE_CONST | SMC_KEY_ATTRIBUTE_READ));
	}

	if (hasTemp) {
		VirtualSMCAPI::addKey(KeyTA0P, vsmcPlugin.data,
			VirtualSMCAPI::valueWithSp(0, SmcKeyTypeSp78, new HP14STempValue(this), SMC_KEY_ATTRIBUTE_READ));
	}
	if (hasSen1Temp) {
		VirtualSMCAPI::addKey(KeyTS0P, vsmcPlugin.data,
			VirtualSMCAPI::valueWithSp(0, SmcKeyTypeSp78, new HP14SSen1TempValue(this), SMC_KEY_ATTRIBUTE_READ));
	}

	// VirtualSMC requires plugin key storage to be strictly sorted.
	if (vsmcPlugin.data.size() > 1) {
		qsort(const_cast<VirtualSMCKeyValue *>(vsmcPlugin.data.data()),
			  vsmcPlugin.data.size(), sizeof(VirtualSMCKeyValue), VirtualSMCKeyValue::compare);
	}

	setProperty("HP14SSMCVersion", xStringify(MODULE_VERSION));
	setProperty("HP14SFanEnabled", hasFan);
	setProperty("HP14SFanOwnedBySMCSuperIO", skipFanPrimary);
	setProperty("HP14SFanMinRpm", static_cast<uint64_t>(fanMinRpm), 16);
	setProperty("HP14SFanMaxRpm", static_cast<uint64_t>(fanMaxRpm), 16);
	setProperty("HP14SFanMode", "auto");
	setProperty("HP14SFanBoostReady", hasFanBoostCtrl && fanCtrlEnabled);
	setProperty("HP14SFanBoostActive", false);
	setProperty("HP14STempEnabled", hasTemp);
	setProperty("HP14SPollIntervalMs", pollMs, 32);
	setProperty("HP14SProfileReadReady", hasProfileRead);
	setProperty("HP14SProfileWriteReady", hasProfileWrite);

	IOLockLock(acpiLock);
	if (optInProfile && hasProfileWrite)
		(void)applyProfileLocked(optInProfileId);
	readThermalMetadataLocked();
	readGfrcLocked();
	IOLockUnlock(acpiLock);

	// Initial read so SMC keys and IORegistry have real telemetry immediately on publish.
	pollOnce();

	sleepNotifier = registerSleepWakeInterest(sleepWakeHandler, this);
	workLoop = IOWorkLoop::workLoop();
	if (workLoop) {
		pollTimer = IOTimerEventSource::timerEventSource(this, timerFired);
		if (pollTimer && workLoop->addEventSource(pollTimer) == kIOReturnSuccess) {
			pollTimer->setTimeoutMS(pollMs);
		} else {
			OSSafeReleaseNULL(pollTimer);
		}
	}

	PMinit();
	provider->joinPMtree(this);
	registerPowerDriver(this, powerStates, arrsize(powerStates));

	vsmcNotifier = VirtualSMCAPI::registerHandler(vsmcNotificationHandler, this);
	if (!vsmcNotifier) {
		IOLog("HP14SSMC: failed to register VirtualSMC handler\n");
		__atomic_store_n(&sleeping, 1, __ATOMIC_RELEASE);
		if (pollTimer) {
			pollTimer->cancelTimeout();
			if (workLoop)
				workLoop->removeEventSource(pollTimer);
			OSSafeReleaseNULL(pollTimer);
		}
		if (sleepNotifier) {
			sleepNotifier->remove();
			sleepNotifier = nullptr;
		}
		PMstop();
		return false;
	}

	registerService();
	IOLog("HP14SSMC: started v%s (fan=%d skipPrimary=%d boostReady=%d temp=%d wmi=[%d%d%d%d%d%d%d] poll=%ums)\n",
		  xStringify(MODULE_VERSION), hasFan ? 1 : 0, skipFanPrimary ? 1 : 0,
		  (hasFanBoostCtrl && fanCtrlEnabled) ? 1 : 0, hasTemp ? 1 : 0,
		  hasProfileRead ? 1 : 0, hasProfileWrite ? 1 : 0, hasGsas ? 1 : 0,
		  hasGbcc ? 1 : 0, hasGbco ? 1 : 0, hasGbmf ? 1 : 0, hasGhks ? 1 : 0,
		  pollMs);
	return true;
}

void HP14SSMC::stop(IOService *provider) {
	__atomic_store_n(&sleeping, 1, __ATOMIC_RELEASE);
	if (pollTimer) {
		pollTimer->cancelTimeout();
		if (workLoop)
			workLoop->removeEventSource(pollTimer);
	}
	// Drain any in-flight pollOnce() and revert fan boost before tearing down.
	if (acpiLock) {
		IOLockLock(acpiLock);
		if (fanCtrlEnabled && hasFanBoostCtrl &&
			__atomic_load_n(&cachedFanMode, __ATOMIC_RELAXED) != 0) {
			(void)applyFanBoostLocked(false);
		}
		IOLockUnlock(acpiLock);
	}
	if (sleepNotifier) {
		sleepNotifier->remove();
		sleepNotifier = nullptr;
	}
	if (vsmcNotifier) {
		vsmcNotifier->remove();
		vsmcNotifier = nullptr;
	}
	PMstop();
	IOService::stop(provider);
}

void HP14SSMC::free() {
	OSSafeReleaseNULL(pollTimer);
	OSSafeReleaseNULL(workLoop);
	OSSafeReleaseNULL(tz01);
	OSSafeReleaseNULL(sen1);
	OSSafeReleaseNULL(wmid);
	if (acpiLock) {
		IOLockFree(acpiLock);
		acpiLock = nullptr;
	}
	IOService::free();
}

EXPORT extern "C" kern_return_t HP14SSMC_kern_start(kmod_info_t *, void *) {
	return KERN_SUCCESS;
}

EXPORT extern "C" kern_return_t HP14SSMC_kern_stop(kmod_info_t *, void *) {
	// VirtualSMC keeps references to submitted plugin structures.
	return KERN_FAILURE;
}
