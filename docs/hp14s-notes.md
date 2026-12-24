# HP 14s-dq5xxx Verification Notes (v1.1.3)

Target: HP Laptop 14s-dq5xxx (103c:8a1f, Board 8A1F, BIOS F.22, Core i3-1215U), macOS Sonoma 14.8.9 (23J631), OpenCore 1.0.8.

## Why HP14SSMC exists alongside SMCSuperIO

SMCSuperIO detects ec-device = generic on 8A1F and reads F0Ac (1-RPM resolution from EC0 offset 0xB0), but does not expose fan metadata (F0ID, F0Md, F0Mn, F0Mx, F0Tg), TZ01._TMP, SEN1._TMP, or HP WMI status methods. Before HP14SSMC, Stats reported Minimal: -1, Maximum: -1, Target: -1, Mode: forced.

## Key design choices and fixed bugs

- gIODTPlane LPCB@1F detection (1.1.1): scans gIODTPlane before gIOServicePlane so SMCSuperIO ownership is detected reliably regardless of load order, avoiding duplicate F0Ac keys.
- Inverted FRSP decode (1.1.1): DSDT TZ01.FRSP returns period ticks; 480000 / raw matches live SMCSuperIO F0Ac within ~0.2% (5393 vs 5404 RPM).
- Dynamic F0Tg and F0Mx (1.1.2): F0Tg tracks live RPM in auto mode so Stats drops Target speed: -1.0; F0Mx tracks max(FMAX=5000, peakObservedRpm) so fans peaking at 5454 RPM do not exceed 100%.
- TS0P from SEN1._TMP and peak debounce (1.1.3): exposes OEM INTC1046 SEN1._TMP as SMC key TS0P (sp78) and requires 2 consecutive samples (capped at 7000 RPM / 1.4x FMAX) before raising F0Mx, preventing single transient FRSP glitches (such as raw 66 -> 7272 RPM) from permanently widening F0Mx.
- Safe EC access: uses IOACPIPlatformDevice::evaluateObject only (zero raw 0x62/0x66 I/O, zero WSMI calls, lock-free reads inside VirtualSMC IOSimpleLock). SBCC is intentionally never called because its DSDT loop has no timeout.
- Lifecycle cleanup: stop() drains acpiLock and reverts FSSP(0); start() tears down pollTimer, sleepNotifier, and PMstop() if VirtualSMCAPI::registerHandler fails.

## Live verification snapshot (internal EFI, post-sleep, 2026-12-24 13:26)

```text
HP14SSMCVersion="1.1.3"
HP14SFanOwnedBySMCSuperIO=Yes
HP14SFanRPM=5393  HP14SFanPeriodCheck=5393  HP14SFanPeakObservedRpm=5454
HP14STempC=58 (TA0P)  HP14SSen1TempC=51 (TS0P)
HP14SGlitchCount=0  HP14SLiveReadErrors=0
HP14SBatteryFault=Yes  (physical battery Service Recommended, ~2427/3620 mAh, 62 cycles)

Stats smc fans:
  Number of fans: 1.0
  0: CPU Fan
  Actual speed: 5390.0
  Minimal speed: -1.0   (Stats treats F0Mn=0.0 as unset)
  Maximum speed: 5454.0
  Target speed: 5393.0
  Mode: automatic
```

Binary SHA-256 (v1.1.3): f7c95c52c74cdd36882d735221e07afc6261942bf1a132691a04c3aa45f4804e
Info.plist SHA-256: e8589127cd035bb4ae3ba78e678e8320ccfe9e94ed65144feb939b9b52842a4b
SSDT-HP14S-THRM.aml SHA-256: 1b2870286e3753824244c1119284ff5ab10d559c58af3c8a1d875fcff1a0e5c7

## Notes for future sessions

- Do not remove the 7000 RPM debounce cap or revert to raw 0x62/0x66 port I/O (S0ix safety).
- Earlier HP14SGlitchCount=1 or 2 during boot bursts means out-of-range EC reads were safely rejected (not a false 0 RPM fan stop).
- Building requires MacKernelSDK, Lilu, and VirtualSMC paths passed via SCRATCH or SDK/LILU/VSMC.
- Repo policy: issues and discussions disabled, main branch protected.
