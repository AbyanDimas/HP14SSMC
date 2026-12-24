#ifndef HP14SSMC_hpp
#define HP14SSMC_hpp

#include <IOKit/IOService.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <VirtualSMCSDK/kern_vsmcapi.hpp>
#include <Headers/kern_util.hpp>

#include "HP14SSMCLogic.hpp"

class EXPORT HP14SSMC : public IOService {
	OSDeclareDefaultStructors(HP14SSMC)

	friend class HP14SFanRpmValue;
	friend class HP14SFanModeValue;
	friend class HP14SFanMaxValue;
	friend class HP14SFanTargetValue;
	friend class HP14STempValue;
	friend class HP14SSen1TempValue;

	static constexpr SMC_KEY KeyFNum = SMC_MAKE_IDENTIFIER('F','N','u','m');
	static constexpr SMC_KEY KeyF0ID = SMC_MAKE_IDENTIFIER('F','0','I','D');
	static constexpr SMC_KEY KeyF0Ac = SMC_MAKE_IDENTIFIER('F','0','A','c');
	static constexpr SMC_KEY KeyF0Md = SMC_MAKE_IDENTIFIER('F','0','M','d');
	static constexpr SMC_KEY KeyF0Mn = SMC_MAKE_IDENTIFIER('F','0','M','n');
	static constexpr SMC_KEY KeyF0Mx = SMC_MAKE_IDENTIFIER('F','0','M','x');
	static constexpr SMC_KEY KeyF0Tg = SMC_MAKE_IDENTIFIER('F','0','T','g');
	static constexpr SMC_KEY KeyTA0P = SMC_MAKE_IDENTIFIER('T','A','0','P');
	static constexpr SMC_KEY KeyTS0P = SMC_MAKE_IDENTIFIER('T','S','0','P');

	enum PowerState {
		PowerStateOff,
		PowerStateOn,
		PowerStateMax
	};

	IOPMPowerState powerStates[PowerStateMax] {
		{kIOPMPowerStateVersion1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
		{kIOPMPowerStateVersion1, kIOPMPowerOn | kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0}
	};

	VirtualSMCAPI::Plugin vsmcPlugin {
		xStringify(PRODUCT_NAME),
		parseModuleVersion(xStringify(MODULE_VERSION)),
		VirtualSMCAPI::Version,
		{},
		{},
	};

	IOACPIPlatformDevice *tz01 {nullptr};
	IOACPIPlatformDevice *sen1 {nullptr};
	IOACPIPlatformDevice *wmid {nullptr};
	IONotifier *vsmcNotifier {nullptr};
	IONotifier *sleepNotifier {nullptr};
	IOWorkLoop *workLoop {nullptr};
	IOTimerEventSource *pollTimer {nullptr};
	IOLock *acpiLock {nullptr};

	bool hasFan {false};
	bool skipFanPrimary {false};
	bool hasFanBoostCtrl {false};
	bool fanCtrlEnabled {false};
	bool hasTemp {false};
	bool hasSen1Temp {false};
	bool hasProfileRead {false};
	bool hasProfileWrite {false};
	bool hasGsas {false};
	bool hasGbcc {false};
	bool hasGbco {false};
	bool hasGbmf {false};
	bool hasGhks {false};
	bool hasGfrc {false};
	bool optInProfile {false};
	uint8_t optInProfileId {HP14SSMCLogic::kProfileBalanced};
	uint16_t fanMinRpm {HP14SSMCLogic::kFanMinRpm};
	uint16_t fanMaxRpm {HP14SSMCLogic::kFanMaxRpm};
	uint32_t pollMs {HP14SSMCLogic::kDefaultPollMs};

	// Lock-free cached values read inside VirtualSMC's IOSimpleLock context.
	volatile uint16_t cachedFanRpm {0};
	volatile uint16_t cachedFanMaxRpm {HP14SSMCLogic::kFanMaxRpm};
	volatile uint16_t cachedFanTargetRpm {0};
	volatile uint8_t  cachedFanMode {0};
	volatile uint32_t cachedTempDeciK {HP14SSMCLogic::kDeciKelvinZeroC};
	volatile uint32_t cachedSen1DeciK {HP14SSMCLogic::kDeciKelvinZeroC};
	volatile uint32_t sleeping {0};

	uint64_t pollCount {0};
	uint64_t glitchCount {0};
	uint64_t errorCount {0};
	uint32_t lastRawFrsp {0};
	uint16_t peakObservedRpm {0};
	uint16_t pendingPeakRpm {0};
	uint8_t  pendingPeakHits {0};
	uint32_t currentProfile {0xFFU};
	uint32_t lastAcAdapterCode {0xFFU};
	uint32_t lastBatChargeCtrl {0x100U};
	uint32_t lastBatCareMode {0x100U};
	uint32_t lastBatStsp {0x100U};
	uint32_t lastBatFault {0xFFU};
	uint32_t lastHotkeyRaw {0x100U};

	bool detectGenericEcFan();

	IOACPIPlatformDevice *findAcpiDevice(const char *path, const char *name);
	bool evalWmidPackageBytes(const char *method, uint8_t *outBuf, size_t maxLen, size_t minLen, size_t &outLen);
	bool readProfileLocked();
	bool applyProfileLocked(uint8_t id);
	bool applyFanBoostLocked(bool enable);
	void readThermalMetadataLocked();
	void readGfrcLocked();
	void readWmidStatusLocked();
	void pollOnce();
	void publishTelemetry(bool haveTemp, int16_t tempC, bool haveSen1, int16_t sen1C);

	static void timerFired(OSObject *owner, IOTimerEventSource *sender);
	static bool vsmcNotificationHandler(void *target, void *refCon, IOService *vsmc, IONotifier *notifier);
	static IOReturn sleepWakeHandler(void *target, void *refCon, UInt32 messageType, IOService *provider, void *messageArgument, vm_size_t argSize);

public:
	IOService *probe(IOService *provider, SInt32 *score) override;
	bool start(IOService *provider) override;
	void stop(IOService *provider) override;
	void free() override;
	IOReturn setPowerState(unsigned long state, IOService *whatDevice) override;
	IOReturn setProperties(OSObject *properties) override;
};

#endif /* HP14SSMC_hpp */
