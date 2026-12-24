#ifndef HP14SSMCLogic_hpp
#define HP14SSMCLogic_hpp

#include <stdint.h>
#include <stddef.h>

namespace HP14SSMCLogic {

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

static constexpr uint32_t kDefaultPollMs   = 2000;
static constexpr uint32_t kMinPollMs       = 1000;
static constexpr uint32_t kMaxPollMs       = 10000;

static constexpr uint8_t  kProfilePerf     = 0;  // EC0.HPCM = 0x04, ODV0 = 1
static constexpr uint8_t  kProfileBalanced = 1;  // EC0.HPCM = 0x01, ODV0 = 2 (BIOS default)
static constexpr uint8_t  kProfileCool     = 2;  // EC0.HPCM = 0x02, ODV0 = 3
static constexpr uint8_t  kProfileQuiet    = 3;  // EC0.HPCM = 0x08, ODV0 = 4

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

inline bool sanitizeFrspRpm(uint64_t rpm, uint16_t &outRpm) {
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

inline uint32_t sanitizePollIntervalMs(uint32_t ms) {
	if (ms < kMinPollMs)
		return kMinPollMs;
	if (ms > kMaxPollMs)
		return kMaxPollMs;
	return ms;
}

inline bool isValidProfile(uint32_t id) {
	return id <= kProfileQuiet;
}

// Matches \_SB.WMID.STPS in dsdt.dsl:89210-89232.
inline uint8_t hpcmForProfile(uint8_t id) {
	switch (id) {
		case kProfilePerf:     return 0x04;
		case kProfileBalanced: return 0x01;
		case kProfileCool:     return 0x02;
		case kProfileQuiet:    return 0x08;
		default:               return 0x01;
	}
}

inline const char *profileName(uint32_t id) {
	switch (id) {
		case kProfilePerf:     return "performance";
		case kProfileBalanced: return "balanced";
		case kProfileCool:     return "cool";
		case kProfileQuiet:    return "quiet";
		default:               return "unknown";
	}
}

// Matches \_SB.WMID.GSAS (dsdt.dsl:87664-87707, HP WMI 0x0F).
inline const char *acAdapterStatusName(uint32_t code) {
	switch (code) {
		case 1:  return "normal";
		case 2:  return "reduced";
		case 3:  return "throttle";
		case 4:  return "high-power";
		default: return "unknown";
	}
}

// Matches \_SB.WMID.GBCC (dsdt.dsl:88055-88100, HP WMI 0x1F).
inline const char *batteryChargeCtrlName(uint32_t raw) {
	switch (raw) {
		case 0x00: return "normal";
		case 0x01: return "hold";
		case 0x02: return "discharge";
		case 0x03: return "hold+discharge";
		case 0xFF: return "absent";
		default:   return "unknown";
	}
}

// Matches \_SB.WMID.GBCO (dsdt.dsl:88268-88359, HP WMI 0x2B).
inline const char *batteryCareModeName(uint32_t raw) {
	switch (raw) {
		case 0x00: return "idle-full";
		case 0x01: return "charging";
		case 0x02: return "discharging";
		case 0x03: return "trickle";
		case 0x04: return "ac-hold";
		case 0x05: return "ship-mode";
		case 0x06: return "storage-mode";
		case 0xFF: return "absent";
		default:   return "unknown";
	}
}

// Matches \_SB.WMID.GFRC (dsdt.dsl:87620-87662, HP WMI 0x0D).
struct GfrcCaps {
	bool cameraEnabled;
	bool vtdEnabled;
	bool kbdBacklightBit;
	bool sapsEnabled;
};

inline bool decodeGfrcFlags(const uint8_t *bytes, size_t len, GfrcCaps &out) {
	if (!bytes || len < 4)
		return false;
	out.cameraEnabled   = (bytes[0] & 0x80U) != 0;
	out.vtdEnabled      = (bytes[1] & 0x01U) != 0;
	out.kbdBacklightBit = (bytes[2] & 0x20U) != 0;
	out.sapsEnabled     = (bytes[3] & 0x02U) != 0;
	return true;
}

inline void sanitizeFanRange(uint64_t rawMin, uint64_t rawMax, uint16_t &outMin, uint16_t &outMax) {
	if (rawMin <= kFanMaxSaneRpm && rawMax <= kFanMaxSaneRpm && rawMax > rawMin) {
		outMin = static_cast<uint16_t>(rawMin);
		outMax = static_cast<uint16_t>(rawMax);
	} else {
		outMin = kFanMinRpm;
		outMax = kFanMaxRpm;
	}
}

inline uint32_t expectedPeriodCheck(uint32_t frspVal) {
	return (frspVal == 0) ? 0U : (kFanRpmNumerator / frspVal);
}

inline bool sanitizeBoolFlag(uint32_t val, uint8_t &out) {
	if (val > 1U)
		return false;
	out = static_cast<uint8_t>(val);
	return true;
}

inline uint16_t effectiveFanMaxRpm(uint16_t biosMax, uint16_t peakObserved) {
	uint16_t eff = (peakObserved > biosMax) ? peakObserved : biosMax;
	uint16_t cap = (biosMax > kFanMaxPeakRpm) ? biosMax : kFanMaxPeakRpm;
	return (eff > cap) ? cap : eff;
}

// Require 2 consecutive samples above peak (and <= kFanMaxPeakRpm) so a single
// transient EC FRSP glitch (e.g. 66 -> 7272 RPM) never widens F0Mx.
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

}  // namespace HP14SSMCLogic

#endif /* HP14SSMCLogic_hpp */
