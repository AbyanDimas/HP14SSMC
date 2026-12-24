#include "HP14SSMCLogic.hpp"

#include <cassert>
#include <cstdio>
#include <cstring>

using namespace HP14SSMCLogic;

int main() {
	// 1. Fan RPM formula matches \_TZ.TZ01.FRSP (0x00075300 / raw).
	uint16_t rpm = 0xFFFF;
	assert(decodeFrspRaw(0, rpm) && rpm == 0);
	assert(decodeFrspRaw(96, rpm) && rpm == 5000);   // FMAX = 0x1388
	assert(decodeFrspRaw(240, rpm) && rpm == 2000);
	assert(decodeFrspRaw(480, rpm) && rpm == 1000);
	assert(decodeFrspRaw(48, rpm) && rpm == 10000);  // exact sanity ceiling
	assert(!decodeFrspRaw(47, rpm));                 // 10212 > 10000 rejected
	assert(!decodeFrspRaw(1, rpm));                  // 480000 rejected

	assert(sanitizeFrspRpm(0, rpm) && rpm == 0);
	assert(sanitizeFrspRpm(3250, rpm) && rpm == 3250);
	assert(sanitizeFrspRpm(10000, rpm) && rpm == 10000);
	assert(!sanitizeFrspRpm(10001, rpm));
	assert(!sanitizeFrspRpm(0xFFFFFFFFULL, rpm));

	// 2. deci-Kelvin -> Celsius matches \_TZ.TZ01._TMP (2732 + C * 10).
	int16_t c = -1;
	assert(deciKelvinToCelsius(2732, c) && c == 0);
	assert(deciKelvinToCelsius(3182, c) && c == 45);
	assert(deciKelvinToCelsius(3492, c) && c == 76);
	assert(deciKelvinToCelsius(3982, c) && c == 125);
	assert(!deciKelvinToCelsius(2722, c));           // -1 C glitch rejected
	assert(!deciKelvinToCelsius(3992, c));           // 126 C glitch rejected
	assert(!deciKelvinToCelsius(100000ULL, c));

	// 3. SMC fpe2 big-endian encoding matches VirtualSMCAPI::encodeIntFp.
	uint8_t b[2] = {};
	encodeFpe2Bytes(0, b);
	assert(b[0] == 0x00 && b[1] == 0x00);
	encodeFpe2Bytes(2000, b);   // 2000 << 2 = 8000 = 0x1F40
	assert(b[0] == 0x1F && b[1] == 0x40);
	encodeFpe2Bytes(5000, b);   // 5000 << 2 = 20000 = 0x4E20
	assert(b[0] == 0x4E && b[1] == 0x20);
	encodeFpe2Bytes(20000, b);  // clamped to 16383 << 2 = 0xFFFC
	assert(b[0] == 0xFF && b[1] == 0xFC);

	// 4. SMC sp78 big-endian encoding matches VirtualSMCAPI::encodeSp.
	encodeSp78BytesFromDeciK(2732 + 450, b);  // 45.0 C -> 0x2D00
	assert(b[0] == 0x2D && b[1] == 0x00);
	encodeSp78BytesFromDeciK(2732 + 455, b);  // 45.5 C -> 0x2D80
	assert(b[0] == 0x2D && b[1] == 0x80);
	encodeSp78BytesFromDeciK(2732 + 760, b);  // 76.0 C -> 0x4C00
	assert(b[0] == 0x4C && b[1] == 0x00);
	encodeSp78BytesFromDeciK(2732 - 55, b);   // -5.5 C -> sign-magnitude 0x8580
	assert(b[0] == 0x85 && b[1] == 0x80);

	// 5. Poll interval clamping.
	assert(sanitizePollIntervalMs(0) == 1000);
	assert(sanitizePollIntervalMs(500) == 1000);
	assert(sanitizePollIntervalMs(2000) == 2000);
	assert(sanitizePollIntervalMs(99999) == 10000);

	// 6. HP thermal profile mapping matches \_SB.WMID.STPS (dsdt.dsl:89210-89232).
	assert(isValidProfile(0) && hpcmForProfile(0) == 0x04 && strcmp(profileName(0), "performance") == 0);
	assert(isValidProfile(1) && hpcmForProfile(1) == 0x01 && strcmp(profileName(1), "balanced") == 0);
	assert(isValidProfile(2) && hpcmForProfile(2) == 0x02 && strcmp(profileName(2), "cool") == 0);
	assert(isValidProfile(3) && hpcmForProfile(3) == 0x08 && strcmp(profileName(3), "quiet") == 0);
	assert(!isValidProfile(4) && strcmp(profileName(4), "unknown") == 0);

	// 7. Fan descriptor layout.
	FanDesc16 desc {};
	static_assert(sizeof(desc) == 16, "must be 16 bytes");
	assert(offsetof(FanDesc16, name) == 4);

	// 8. HP WMI GSAS / GBCC / GBCO / GFRC decoders (dsdt.dsl:87620-88359).
	assert(strcmp(acAdapterStatusName(1), "normal") == 0);
	assert(strcmp(acAdapterStatusName(2), "reduced") == 0);
	assert(strcmp(acAdapterStatusName(3), "throttle") == 0);
	assert(strcmp(acAdapterStatusName(4), "high-power") == 0);
	assert(strcmp(acAdapterStatusName(0), "unknown") == 0);

	assert(strcmp(batteryChargeCtrlName(0x00), "normal") == 0);
	assert(strcmp(batteryChargeCtrlName(0x01), "hold") == 0);
	assert(strcmp(batteryChargeCtrlName(0x02), "discharge") == 0);
	assert(strcmp(batteryChargeCtrlName(0x03), "hold+discharge") == 0);
	assert(strcmp(batteryChargeCtrlName(0xFF), "absent") == 0);
	assert(strcmp(batteryChargeCtrlName(0x42), "unknown") == 0);

	assert(strcmp(batteryCareModeName(0x00), "idle-full") == 0);
	assert(strcmp(batteryCareModeName(0x01), "charging") == 0);
	assert(strcmp(batteryCareModeName(0x02), "discharging") == 0);
	assert(strcmp(batteryCareModeName(0x03), "trickle") == 0);
	assert(strcmp(batteryCareModeName(0x04), "ac-hold") == 0);
	assert(strcmp(batteryCareModeName(0x05), "ship-mode") == 0);
	assert(strcmp(batteryCareModeName(0x06), "storage-mode") == 0);
	assert(strcmp(batteryCareModeName(0xFF), "absent") == 0);
	assert(strcmp(batteryCareModeName(0x77), "unknown") == 0);

	GfrcCaps caps {};
	assert(!decodeGfrcFlags(nullptr, 4, caps));
	const uint8_t shortBuf[3] = {0x80, 0x01, 0x20};
	assert(!decodeGfrcFlags(shortBuf, sizeof(shortBuf), caps));
	const uint8_t gfrcBuf[4] = {0x80, 0x01, 0x20, 0x02};
	assert(decodeGfrcFlags(gfrcBuf, sizeof(gfrcBuf), caps));
	assert(caps.cameraEnabled && caps.vtdEnabled && caps.kbdBacklightBit && caps.sapsEnabled);
	const uint8_t gfrcZero[4] = {0x00, 0x00, 0x00, 0x00};
	assert(decodeGfrcFlags(gfrcZero, sizeof(gfrcZero), caps));
	assert(!caps.cameraEnabled && !caps.vtdEnabled && !caps.kbdBacklightBit && !caps.sapsEnabled);

	// 9. Dynamic fan range, period check, and FSSP boost helpers.
	uint16_t fmin = 99, fmax = 99;
	sanitizeFanRange(0, 5000, fmin, fmax);
	assert(fmin == 0 && fmax == 5000);
	sanitizeFanRange(1000, 4800, fmin, fmax);
	assert(fmin == 1000 && fmax == 4800);
	sanitizeFanRange(5000, 5000, fmin, fmax);  // equal rejected -> fallback
	assert(fmin == 0 && fmax == 5000);
	sanitizeFanRange(0, 20000, fmin, fmax);    // out of range -> fallback
	assert(fmin == 0 && fmax == 5000);

	assert(expectedPeriodCheck(0) == 0);
	assert(expectedPeriodCheck(3200) == 150);
	assert(expectedPeriodCheck(150) == 3200);

	uint8_t flag = 99;
	assert(sanitizeBoolFlag(0, flag) && flag == 0);
	assert(sanitizeBoolFlag(1, flag) && flag == 1);
	assert(!sanitizeBoolFlag(2, flag));
	assert(effectiveFanMaxRpm(5000, 0) == 5000);
	assert(effectiveFanMaxRpm(5000, 4800) == 5000);
	assert(effectiveFanMaxRpm(5000, 5853) == 5853);   // real hp14s peak > BIOS FMAX
	assert(effectiveFanMaxRpm(5000, 7272) == 7000);   // clamped to 1.4x FMAX peak cap
	assert(targetRpmForFanMode(false, 0, 5000) == 0);
	assert(targetRpmForFanMode(false, 4800, 5853) == 4800);
	assert(targetRpmForFanMode(true, 4800, 5853) == 5853);

	// Peak debounce: reject single FRSP spike (e.g. 7272) and require 2 consecutive samples <= 7000.
	uint16_t peak = 0, pending = 0; uint8_t hits = 0;
	updatePeakObservedRpm(7272, 5000, peak, pending, hits);
	assert(peak == 0 && hits == 0);                   // > 7000 rejected
	updatePeakObservedRpm(6400, 5000, peak, pending, hits);
	assert(peak == 0 && hits == 1);                   // single spike ignored
	updatePeakObservedRpm(5404, 5000, peak, pending, hits);
	assert(peak == 0 && hits == 1);                   // different sample resets to 5404
	updatePeakObservedRpm(5454, 5000, peak, pending, hits);
	assert(peak == 5404 && hits == 0);                // 2 consecutive samples commit min(5404,5454)

	puts("PASS: test_hp14s_smc all assertions succeeded");
	return 0;
}
