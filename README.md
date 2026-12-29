# HP14SSMC

VirtualSMC sensor plugin for HP Laptop 14s-dq5xxx (103c:8a1f, Board 8A1F, BIOS F.22, Intel Core i3-1215U) running macOS Sonoma 14.8.9 (23J631).

Personal hobby project, no warranty, issues and PRs disabled.

## Why this exists

On HP 14s-dq5xxx, SMCSuperIO reads fan speed (F0Ac) from the generic EC path (0xB0), while leaving fan metadata (F0ID, F0Md, F0Mn, F0Mx, F0Tg), the ACPI thermal zone (TZ01._TMP), the second thermal sensor (INTC1046 SEN1._TMP), and HP WMI status fields unexposed. Apps like Stats and HWMonitorSMC2 show -1.0 / forced and miss chassis/EC temperatures.

HP14SSMC reads those ACPI methods from the 8A1F DSDT/SSDTs via IOACPIPlatformDevice::evaluateObject: no raw 0x62/0x66 EC port I/O, no WSMI calls, and no unbounded EC loops.

## How it works

The plugin attaches to IOResources when ACPI is ready (IOProbeScore 1000, OSBundleRequired Root). All ACPI evaluations happen on a timer workloop under acpiLock and publish into atomic cache fields. VirtualSMC key callbacks only read those atomics, so ACPI is never evaluated inside VirtualSMC's IOSimpleLock.

```text
IOResources (ACPI)
  -> probe(): check -hp14ssmcoff, find \_TZ.TZ01, validate FRSP and/or _TMP
  -> start(): read FMIN/FMAX, find \_SB.SEN1 and \_SB.WMID, detect ec-device=generic
              build + qsort VirtualSMC keys, run initial pollOnce()
              register sleep/wake interest, 2000ms timer, PM, VirtualSMC handler
  -> pollOnce() under acpiLock:
       FRSP -> decodeFrspRaw() -> updatePeakObservedRpm() -> atomic F0Ac/F0Mx/F0Tg
       TZ01._TMP -> deciKelvinToCelsius() -> atomic TA0P
       SEN1._TMP -> deciKelvinToCelsius() -> atomic TS0P
       poll #1 and every 15th poll -> GTPS, GSAS, GBCC, GBCO, GBMF, GHKS
  -> VirtualSMC readAccess(): lock-free __atomic_load_n + fpe2/sp78 encode
  -> sleep/poweroff/restart/stop(): set sleeping=1, cancel timer, drain acpiLock, FSSP(0)
```

## SMC keys registered

| Key | Type | Source | Notes |
| :--- | :--- | :--- | :--- |
| F0ID | {fds | static | CPU Fan, LEFT_LOWER_REAR (16-byte layout) |
| F0Md | ui8 | state | 0 = BIOS auto, 1 = max boost |
| F0Mn | fpe2 | \_TZ.TZ01.FMIN | 0 on 8A1F (fan stop allowed; Stats CLI displays 0.0 as -1.0) |
| F0Mx | fpe2 | \_TZ.TZ01.FMAX + peak | max(FMAX, peakObservedRpm) with 2-sample debounce capped at 7000 RPM (1.4x FMAX) |
| F0Tg | fpe2 | live / boost | Tracks live RPM in auto mode (0 when stopped) or effectiveMax in boost mode |
| FNum / F0Ac | ui8 / fpe2 | skipped by default | Omitted when SMCSuperIO owns ec-device = generic; force with -hp14ssmcforcefan |
| TA0P | sp78 | \_TZ.TZ01._TMP | 2732 + (EC0.RTMP * 10) deci-Kelvin, filtered to 0..125 C |
| TS0P | sp78 | \_SB.SEN1._TMP | OEM INTC1046 secondary thermal sensor |

Keys are sorted with qsort(VirtualSMCKeyValue::compare) before VirtualSMCAPI::SubmitPlugin because VirtualSMC requires strictly ordered plugin key storage.

## Core logic (HP14SSMC/HP14SSMCLogic.hpp)

All pure math, bounds checks, and DSDT mappings live in HP14SSMCLogic.hpp so the same header builds in both the kext and the host test binary.

### Firmware constants and fan descriptor

```cpp
// Firmware constants directly verified from HP 14s-dq5xxx (Board 8A1F, BIOS F.22) DSDT:
//   \_TZ.TZ01.FRSP (dsdt.dsl:97249): raw = (EC0.RPM2 << 8) | EC0.RPM1; rpm = raw ? 480000 / raw : 0
//   \_TZ.TZ01.FMIN (dsdt.dsl:97248): 0
//   \_TZ.TZ01.FMAX (dsdt.dsl:97247): 0x1388 (5000)
//   \_TZ.TZ01._TMP (dsdt.dsl:96978): 0x0AAC + (EC0.RTMP * 10)  (deci-Kelvin, 0x0AAC = 2732)
static constexpr uint32_t kFanRpmNumerator = 0x00075300U;  // 480000
static constexpr uint16_t kFanMinRpm       = 0;
static constexpr uint16_t kFanMaxRpm       = 5000;         // 0x1388
static constexpr uint16_t kFanMaxPeakRpm   = 7000;         // max believable peak for F0Mx widening (1.4x FMAX)
static constexpr uint16_t kFanMaxSaneRpm   = 10000;        // glitch ceiling (2x FMAX)

static constexpr uint32_t kDeciKelvinZeroC = 2732;         // 0x0AAC from DSDT _TZ.TZ01._TMP
static constexpr int16_t  kTempMinSaneC    = 0;
static constexpr int16_t  kTempMaxSaneC    = 125;

static constexpr uint8_t  kFanTypePwmTach  = 0;  // FAN_PWM_TACH
static constexpr uint8_t  kFanLocLLRear    = 9;  // LEFT_LOWER_REAR (index 9)

struct FanDesc16 {
	uint8_t type;
	uint8_t zone;
	uint8_t location;
	uint8_t reserved;
	char    name[12];
};

static_assert(sizeof(FanDesc16) == 16, "SMC {fds descriptor must be exactly 16 bytes");
```

### FRSP decode and SMC fixed-point encoding

On 8A1F (BIOS F.22), EC0.RPM1/RPM2 already hold RPM directly (~5404 under load), so DSDT TZ01.FRSP returns 480000 / RPM (~89). Inverting with decodeFrspRaw() recovers ~5393 RPM (within ~0.2% integer rounding compared with SMCSuperIO).

```cpp
inline bool decodeFrspRaw(uint16_t raw, uint16_t &outRpm) {
	if (raw == 0) {
		outRpm = 0;
		return true;
	}
	uint32_t rpm = kFanRpmNumerator / static_cast<uint32_t>(raw);
	if (rpm > kFanMaxSaneRpm)
		return false;
	outRpm = static_cast<uint16_t>(rpm);
	return true;
}

// Convert deci-Kelvin (2732 + C * 10) to signed whole Celsius with sanity check.
inline bool deciKelvinToCelsius(uint64_t deciK, int16_t &outC) {
	if (deciK > 65535ULL)
		return false;
	int32_t delta = static_cast<int32_t>(deciK) - static_cast<int32_t>(kDeciKelvinZeroC);
	int32_t c = (delta >= 0) ? ((delta + 5) / 10) : ((delta - 5) / 10);
	if (c < kTempMinSaneC || c > kTempMaxSaneC)
		return false;
	outC = static_cast<int16_t>(c);
	return true;
}

// Big-endian SMC fpe2 (unsigned 14.2 fixed point) bytes [hi, lo] for RPM in [0, 16383].
inline void encodeFpe2Bytes(uint16_t rpm, uint8_t out[2]) {
	uint16_t clamped = (rpm > 16383U) ? 16383U : rpm;
	uint16_t v = static_cast<uint16_t>(clamped << 2);
	out[0] = static_cast<uint8_t>((v >> 8) & 0xFFU);
	out[1] = static_cast<uint8_t>(v & 0xFFU);
}

// Big-endian SMC sp78 (signed 7.8 sign-magnitude fixed point, matching VirtualSMCAPI::encodeSp).
inline void encodeSp78BytesFromDeciK(uint32_t deciK, uint8_t out[2]) {
	int32_t delta = static_cast<int32_t>(deciK) - static_cast<int32_t>(kDeciKelvinZeroC);
	bool neg = delta < 0;
	uint32_t absDelta = static_cast<uint32_t>(neg ? -delta : delta);
	uint32_t mag = (absDelta * 256U + 5U) / 10U;
	if (mag > 0x7FFFU)
		mag = 0x7FFFU;
	uint16_t v = static_cast<uint16_t>(mag | (neg ? 0x8000U : 0U));
	out[0] = static_cast<uint8_t>((v >> 8) & 0xFFU);
	out[1] = static_cast<uint8_t>(v & 0xFFU);
}
```

### Peak RPM debounce for F0Mx

The physical fan on 8A1F spins past BIOS FMAX (5000 RPM) up to ~5454 RPM under load. F0Mx widens to match observed peak speed, while requiring two consecutive readings within +/-150 RPM and clamping at 7000 RPM (1.4x FMAX) so a single EC spike (for example raw 66 -> 7272 RPM) never stretches F0Mx permanently.

```cpp
inline uint16_t effectiveFanMaxRpm(uint16_t biosMax, uint16_t peakObserved) {
	uint16_t eff = (peakObserved > biosMax) ? peakObserved : biosMax;
	uint16_t cap = (biosMax > kFanMaxPeakRpm) ? biosMax : kFanMaxPeakRpm;
	return (eff > cap) ? cap : eff;
}

inline void updatePeakObservedRpm(uint16_t sample, uint16_t biosMax, uint16_t &peak,
                                  uint16_t &pending, uint8_t &pendingHits) {
	uint16_t cap = (biosMax > kFanMaxPeakRpm) ? biosMax : kFanMaxPeakRpm;
	if (sample <= peak || sample > cap) {
		pending = 0;
		pendingHits = 0;
		return;
	}
	if (pending > 0 && sample >= (pending > 150 ? pending - 150 : 0) &&
		sample <= (pending < 65385 ? pending + 150 : 65535)) {
		pendingHits++;
		uint16_t low = (sample < pending) ? sample : pending;
		if (pendingHits >= 2) {
			peak = low;
			pending = 0;
			pendingHits = 0;
		}
	} else {
		pending = sample;
		pendingHits = 1;
	}
}

inline uint16_t targetRpmForFanMode(bool boostActive, uint16_t currentRpm, uint16_t effectiveMax) {
	return boostActive ? effectiveMax : currentRpm;
}
```

### HP WMI decoders (dsdt.dsl:87620-89232)

All WMI status reads go through evalWmidPackageBytes(), which expects a 3-element ACPI package where element 0 is an OSNumber equal to 0 and element 2 is an OSData buffer meeting minLen (4 bytes for GFRC, 3 bytes for GBCO, 1 byte for GTPS/GSAS/GBCC/GBMF/GHKS).

| Method | WMI ID | DSDT lines | Mapping |
| :--- | :--- | :--- | :--- |
| STPS / GTPS | thermal profile | 89210-89232 | 0=performance (HPCM 0x04), 1=balanced (0x01), 2=cool (0x02), 3=quiet (0x08) |
| GSAS | 0x0F | 87664-87707 | 1=normal, 2=reduced, 3=throttle, 4=high-power |
| GBCC | 0x1F | 88055-88100 | 0x00=normal, 0x01=hold, 0x02=discharge, 0x03=hold+discharge, 0xFF=absent |
| GBCO | 0x2B | 88268-88359 | 0x00=idle-full, 0x01=charging, 0x02=discharging, 0x03=trickle, 0x04=ac-hold, 0x05=ship-mode, 0x06=storage-mode, 0xFF=absent; bytes[2] saved as HP14SBatteryStsp |
| GFRC | 0x0D | 87620-87662 | bytes[0]&0x80 camera, bytes[1]&0x01 VT-d, bytes[2]&0x20 kbd backlight bit, bytes[3]&0x02 SAPS |

```cpp
// Matches \_SB.WMID.GFRC (dsdt.dsl:87620-87662, HP WMI 0x0D).
inline bool decodeGfrcFlags(const uint8_t *bytes, size_t len, GfrcCaps &out) {
	if (!bytes || len < 4)
		return false;
	out.cameraEnabled   = (bytes[0] & 0x80U) != 0;
	out.vtdEnabled      = (bytes[1] & 0x01U) != 0;
	out.kbdBacklightBit = (bytes[2] & 0x20U) != 0;
	out.sapsEnabled     = (bytes[3] & 0x02U) != 0;
	return true;
}
```

## Kext internals (HP14SSMC/HP14SSMC.cpp)

### Lock-free VirtualSMC key reads

Each dynamic SMC key wraps a VirtualSMCValue subclass that loads cached integers atomically and encodes them in place (no locks, no ACPI calls in readAccess()):

```cpp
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
```

HP14SFanModeValue, HP14SFanMaxValue, HP14SFanTargetValue, and HP14SSen1TempValue follow the same pattern.

### SMCSuperIO generic EC ownership detection

DeviceProperties on LPCB@1F appear in gIODTPlane before IOPCIDevice finishes registering on gIOServicePlane (and before SMCSuperIO starts). detectGenericEcFan() checks gIODTPlane first (PC00@0/LPCB@1F, PCI0@0/LPCB@1F, then recursive scan), falling back to IOPCIDevice matching on gIOServicePlane, accepting ec-device = "generic" as either OSString or OSData:

```cpp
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
```

When detected (and -hp14ssmcforcefan is absent), skipFanPrimary is set to true so FNum and F0Ac are left to SMCSuperIO while HP14SSMC still publishes F0ID, F0Md, F0Mn, F0Mx, F0Tg, TA0P, and TS0P.

### Polling loop

pollOnce() runs once synchronously at start() and then every pollMs (1000..10000 ms, default 2000 ms) from timerFired(). It bails out immediately if sleeping is set, serializes ACPI access with acpiLock, rejects out-of-range FRSP or _TMP reads into HP14SGlitchCount, and refreshes WMI methods only on poll #1 and every 15th poll (every 30 s at the default 2000 ms interval):

```cpp
	if (hasFan) {
		UInt32 raw = 0;
		IOReturn ret = tz01->evaluateInteger("FRSP", &raw);
		if (ret == kIOReturnSuccess) {
			lastRawFrsp = raw;
			uint16_t rpm = 0;
			if (raw <= 0xFFFFU && HP14SSMCLogic::decodeFrspRaw(static_cast<uint16_t>(raw), rpm)) {
				__atomic_store_n(&cachedFanRpm, rpm, __ATOMIC_RELEASE);
				HP14SSMCLogic::updatePeakObservedRpm(rpm, fanMaxRpm, peakObservedRpm, pendingPeakRpm, pendingPeakHits);
				uint16_t effMax = HP14SSMCLogic::effectiveFanMaxRpm(fanMaxRpm, peakObservedRpm);
				__atomic_store_n(&cachedFanMaxRpm, effMax, __ATOMIC_RELEASE);
				bool boost = (__atomic_load_n(&cachedFanMode, __ATOMIC_RELAXED) != 0);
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

	if (pollCount == 1 || (pollCount % 15) == 0) {
		if (hasProfileRead)
			(void)readProfileLocked();
		readWmidStatusLocked();
	}
```

### Sleep/wake, teardown, and kernel stop

- On kIOMessageSystemWillSleep, kIOMessageSystemWillPowerOff, or kIOMessageSystemWillRestart: sleepWakeHandler() sets sleeping = 1, cancels pollTimer, locks acpiLock to drain any in-flight pollOnce(), and reverts TZ01.FSSP(0) if boost mode was active.
- On kIOMessageSystemHasPoweredOn or kIOMessageSystemWillNotSleep: sets sleeping = 0, re-applies optInProfile (when set and STPM exists), re-reads GFRC and WMI status, and restarts pollTimer.
- If VirtualSMCAPI::registerHandler() fails during start(), the rollback path sets sleeping = 1, removes pollTimer and sleepNotifier, and calls PMstop().
- stop() repeats the sleeping=1 / timer cancel / acpiLock drain / FSSP(0) revert sequence before removing sleepNotifier and vsmcNotifier.
- HP14SSMC_kern_stop() returns KERN_FAILURE intentionally because VirtualSMC retains pointers to submitted plugin structures.

### Kext metadata and matching

HP14SSMC/kmod_info.c exports KMOD_EXPLICIT_DECL(com.hp14s.HP14SSMC, KEXT_VERSION, _start, _stop) with _realmain = HP14SSMC_kern_start and _antimain = HP14SSMC_kern_stop. HP14SSMC/Info.plist declares OSBundleLibraries dependencies on as.vit9696.Lilu (1.2.0), as.vit9696.VirtualSMC (1.0.0), and com.apple.iokit.IOACPIFamily (1.0.0d1).

## Optional SSDT (ACPI/SSDT-HP14S-THRM.dsl)

HP14SSMC reads fan speed, temperatures, and WMI status (including GTPS) without any SSDT. To enable profile writes via hp14sprofile=0..3 or setProperties, add SSDT-HP14S-THRM.aml, which exposes \_SB.WMID.STPM(Arg0) using the same EC0.HPCM and ODV0 values as stock \_SB.WMID.STPS (dsdt.dsl:89204-89247):

```asl
    Scope (\_SB.WMID)
    {
        Method (STPM, 1, Serialized)
        {
            If ((Arg0 > 0x03))
            {
                Return (One)
            }

            If ((\_SB.PC00.LPCB.EC0.ECOK != One))
            {
                Return (0x02)
            }

            \_SB.WMID.WTPS = Arg0
            Switch (ToInteger (Arg0))
            {
                Case (Zero)
                {
                    \_SB.PC00.LPCB.EC0.HPCM = 0x04
                }
                Case (One)
                {
                    \_SB.PC00.LPCB.EC0.HPCM = One
                }
                Case (0x02)
                {
                    \_SB.PC00.LPCB.EC0.HPCM = 0x02
                }
                Case (0x03)
                {
                    \_SB.PC00.LPCB.EC0.HPCM = 0x08
                }
            }

            \ODV0 = (Arg0 + One)
            Notify (\_SB.IETM, 0x88) // Device-Specific
            Return (Zero)
        }
    }
```

Return codes: 0 on success, 1 if Arg0 > 3, 2 if EC0.ECOK != 1.

## IORegistry keys (HP14SSMC service)

One-shot at start():
- HP14SSMCVersion, HP14SFanEnabled, HP14SFanOwnedBySMCSuperIO, HP14SFanMinRpm, HP14SFanMaxRpm, HP14SFanMode, HP14SFanBoostReady, HP14SFanBoostActive, HP14STempEnabled, HP14SPollIntervalMs, HP14SProfileReadReady, HP14SProfileWriteReady
- Firmware thresholds: HP14STempPassiveC (XPSV), HP14STempHotC (_HOT), HP14STempCriticalC (_CRT), HP14SThermalTC1 (XTC1), HP14SThermalTC2 (XTC2), HP14SThermalTSP (XTSP), HP14SSen1HasTmp

Updated on poll (hp14ssmcpoll, default 2000 ms):
- HP14SFanRPM, HP14SFanRawFRSP, HP14SFanPeakObservedRpm, HP14SFanPeriodCheck, HP14STempC, HP14SSen1TempC, HP14SThermalProfile, HP14SThermalProfileId, HP14SPollCount, HP14SGlitchCount, HP14SLiveReadErrors

Read-only HP WMI keys (poll #1, every 15th poll, and wake):
- GTPS: HP14SThermalProfile, HP14SThermalProfileId
- GSAS: HP14SACAdapterStatus (normal, reduced, throttle, high-power), HP14SACAdapterCode
- GBCC: HP14SBatteryChargeCtrl (normal, hold, discharge, hold+discharge, absent), HP14SBatteryChargeCtrlRaw
- GBCO: HP14SBatteryCareMode (idle-full, charging, discharging, trickle, ac-hold, ship-mode, storage-mode, absent), HP14SBatteryCareRaw, HP14SBatteryStsp
- GBMF: HP14SBatteryFault
- GHKS: HP14SHotkeyRaw (EC0.SFHK, guarded by EC0.MUT1)
- GFRC (one-shot + wake): HP14SHwCameraBit, HP14SHwVtdBit, HP14SHwKbdBlBit, HP14SHwSapsBit

## Optional controls via setProperties

HP14SSMC::setProperties() handles two OSNumber keys sent via IORegistryEntrySetCFProperties on the HP14SSMC service:

- HP14SThermalProfileRequest (0..3): calls \_SB.WMID.STPM and saves optInProfile/optInProfileId so the chosen profile is re-applied after wake.
- HP14SFanBoostRequest (0 or 1): requires -hp14ssmcfanctrl and TZ01.FSSP; calls TZ01.FSSP(0|1) and updates cachedFanMode/cachedFanMaxRpm/cachedFanTargetRpm.

Error returns: kIOReturnUnsupported if neither key is present, kIOReturnBadArgument if out of range (profile > 3 or boost > 1), kIOReturnNotReady if STPM/FSSP or -hp14ssmcfanctrl is missing, kIOReturnBusy while sleeping, kIOReturnIOError if the ACPI call fails.

## Boot-args

| Argument | Effect |
| :--- | :--- |
| -hp14ssmcoff | Disable plugin |
| -hp14ssmcdbg | Verbose glitch/debug logging (also enabled by -vsmcdbg or -liludbgall) |
| -hp14ssmcnofan | Do not register fan keys |
| -hp14ssmcnotemp | Do not register TA0P or TS0P |
| -hp14ssmcforcefan | Register FNum/F0Ac even when SMCSuperIO generic EC is present |
| -hp14ssmcfanctrl | Allow opt-in TZ01.FSSP boost via setProperties |
| hp14ssmcpoll=1000..10000 | Polling interval in ms (default 2000) |
| hp14sprofile=0..3 | Opt-in HP thermal profile (needs SSDT-HP14S-THRM.aml) |

## Diagnostics

```sh
# Dump all published properties on HP14SSMC
ioreg -r -c HP14SSMC -l

# Inspect recent kernel log lines
log show --last 5m --predicate 'eventMessage CONTAINS "HP14SSMC"'
```

Expected checks on 8A1F: HP14SFanOwnedBySMCSuperIO = Yes, HP14SFanRPM matches HP14SFanPeriodCheck, HP14SGlitchCount stays low (0 after boot bursts settle), and HP14SLiveReadErrors = 0.

## Build and test

Requires Xcode Command Line Tools, iasl (for the optional SSDT), and checkouts of MacKernelSDK, Lilu, and VirtualSMC.

Makefile defaults: VERSION=1.1.3, MIN_OS=10.13, SCRATCH=deps. Compiles x86_64 with -mkernel -nostdinc -fno-builtin -fno-common -mno-red-zone -DPRODUCT_NAME=HP14SSMC -std=gnu++17 -fapple-kext -fno-rtti -fno-exceptions -fno-stack-protector -Os, links with -kext -undefined dynamic_lookup -no_fixup_chains against libkmod.a and libclang_rt.cc_kext.a, and strips debug symbols (strip -S).

```sh
# Host unit tests (AddressSanitizer + UndefinedBehaviorSanitizer, -Wall -Wextra -Werror)
make test

# Build HP14SSMC.kext
make all SCRATCH=/path/to/deps
# Or pass individual paths:
make all SDK=/path/to/MacKernelSDK LILU=/path/to/Lilu/Lilu VSMC=/path/to/VirtualSMC

# Compile optional SSDT-HP14S-THRM.aml with iasl -ve
make acpi
```

Load HP14SSMC.kext after Lilu.kext and VirtualSMC.kext in OpenCore (Kernel -> Add).

### Host test groups (tests/test_hp14s_smc.cpp)

1. decodeFrspRaw() and sanitizeFrspRpm(): 0, 5000 (raw 96), 2000 (240), 1000 (480), exact 10000 ceiling (48), and rejections above 10000.
2. deciKelvinToCelsius(): 0 C (2732), 45 C (3182), 76 C (3492), 125 C (3982), and out-of-range rejections (-1 C, 126 C, 100000).
3. encodeFpe2Bytes(): 0, 2000 (0x1F40), 5000 (0x4E20), and clamp at 16383 (0xFFFC).
4. encodeSp78BytesFromDeciK(): 45.0 C (0x2D00), 45.5 C (0x2D80), 76.0 C (0x4C00), and -5.5 C sign-magnitude (0x8580).
5. sanitizePollIntervalMs(): clamping to 1000..10000 ms.
6. HP thermal profile map (STPS): IDs 0..3 -> HPCM 0x04/0x01/0x02/0x08 and names; ID 4 rejected.
7. FanDesc16 layout: sizeof == 16 and offsetof(name) == 4.
8. HP WMI decoders: GSAS, GBCC, GBCO, and GFRC (null/short buffer rejection, all bits set, all bits clear).
9. sanitizeFanRange(), expectedPeriodCheck(), sanitizeBoolFlag(), effectiveFanMaxRpm(), targetRpmForFanMode(), and updatePeakObservedRpm() (reject 7272 spike, ignore single 6400 spike, reset on 5404, commit min(5404, 5454) = 5404 on second sample).

## Limitations

- Tested only on HP 14s-dq5xxx (8A1F, BIOS F.22); ACPI paths (TZ01, SEN1, WMID, EC0.MUT1) may differ on other HP models.
- Stats CLI prints Minimal speed: -1.0 when F0Mn = 0.0 (display quirk in Stats, not a missing SMC key).
- HP14SGlitchCount increments on rejected out-of-range EC reads (e.g. during boot bursts) and avoids reporting 0 RPM as a fake fan-stop.
- SBCC is not called because its DSDT loop has no timeout.
- HP14SSMC_kern_stop() returns KERN_FAILURE, so kextunload is refused while VirtualSMC holds plugin references.

## Credits and references

- [Acidanthera](https://github.com/acidanthera) (Lilu, VirtualSMC, MacKernelSDK)
- HP 14s-dq5xxx (Board 8A1F, BIOS F.22) DSDT methods: \_TZ.TZ01 (FRSP, FMIN, FMAX, FSSP, _TMP, XPSV, _HOT, _CRT, XTC1, XTC2, XTSP), \_SB.SEN1 (_TMP), and \_SB.WMID (STPS, GTPS, GSAS, GBCC, GBCO, GBMF, GHKS, GFRC)

Test output and notes: [docs/hp14s-notes.md](docs/hp14s-notes.md).
