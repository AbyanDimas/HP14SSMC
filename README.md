# HP14SSMC

`VirtualSMC` sensor plugin built for the **HP Laptop 14s-dq5xxx** (`103c:8a1f`, Board `8A1F`, BIOS `F.22`, Intel Core `i3-1215U`) running macOS Sonoma `14.8.9` (`23J631`).

> Personal hobby project, no warranty, issues/PRs disabled.

## Why this exists

On the HP `14s-dq5xxx`, `SMCSuperIO` reads fan speed (`F0Ac`) from the generic EC path (`0xB0`), while leaving fan metadata (`F0ID`, `F0Md`, `F0Mn`, `F0Mx`, `F0Tg`), the ACPI thermal zone (`TZ01._TMP`), the second thermal sensor (`INTC1046` `SEN1._TMP`), and HP WMI status fields unexposed. Monitoring apps such as `Stats` and `HWMonitorSMC2` show missing bounds/targets (`-1.0` / `forced`) and miss chassis/EC temperatures.

`HP14SSMC` reads those exact ACPI methods from the `8A1F` DSDT/SSDTs via `IOACPIPlatformDevice::evaluateObject` — zero raw `0x62`/`0x66` EC port I/O, zero `WSMI` calls, and no unbounded EC loops.

## SMC keys registered

| Key | Type | Source | Notes |
| :--- | :--- | :--- | :--- |
| `F0ID` | `{fds` | static | `"CPU Fan"`, `LEFT_LOWER_REAR` (16-byte layout) |
| `F0Md` | `ui8 ` | state | `0` = BIOS auto, `1` = max boost |
| `F0Mn` | `fpe2` | `\_TZ.TZ01.FMIN` | `0` on `8A1F` (passive stop allowed; `Stats` CLI displays `0.0` as `-1.0`) |
| `F0Mx` | `fpe2` | `\_TZ.TZ01.FMAX` + peak | Dynamic `max(FMAX, peakObservedRpm)` with 2-sample debounce capped at `7000 RPM` (`1.4x FMAX`) |
| `F0Tg` | `fpe2` | live / boost | Tracks live RPM in auto mode (`0` when stopped) or `effectiveMax` in boost mode |
| `FNum` / `F0Ac` | `ui8 ` / `fpe2` | skipped by default | Omitted when `SMCSuperIO` owns `ec-device = "generic"`; force with `-hp14ssmcforcefan` |
| `TA0P` | `sp78` | `\_TZ.TZ01._TMP` | `2732 + (EC0.RTMP * 10)` deci-Kelvin, filtered to `0..125 °C` |
| `TS0P` | `sp78` | `\_SB.SEN1._TMP` | OEM `INTC1046` secondary thermal sensor |

`TZ01.FRSP` is inverted (`480000 / raw`). In live checks against `SMCSuperIO` (`5404 RPM`), `decodeFrspRaw()` reports `5393 RPM` (~`0.2%` integer quantization delta).

## IORegistry telemetry (`HP14SSMC` service)

Published from polling (`hp14ssmcpoll`, default `2000` ms) and one-shot reads at `start()` / wake:

- **Fan & thermal diagnostics:** `HP14SSMCVersion`, `HP14SFanOwnedBySMCSuperIO`, `HP14SFanRPM`, `HP14SFanRawFRSP`, `HP14SFanPeriodCheck`, `HP14SFanPeakObservedRpm`, `HP14STempC`, `HP14SSen1HasTmp`, `HP14SSen1TempC`, `HP14SGlitchCount`, `HP14SLiveReadErrors`.
- **Firmware thresholds (one-shot):** `XPSV`, `_HOT`, `_CRT`, `XTC1`, `XTC2`, `XTSP`.
- **HP WMI read-only telemetry (every 15th poll + poll #1 + wake):**
  - `GTPS`: thermal profile (`HP14SThermalProfile`, `HP14SThermalProfileId`)
  - `GSAS`: AC adapter status (`normal`, `reduced`, `throttle`, `high-power`)
  - `GBCC`: battery charge control (`normal`, `hold`, `discharge`, `absent`)
  - `GBCO`: HP Battery Care mode (`idle-full`, `charging`, `discharging`, `trickle`, `ac-hold`, `ship-mode`, `storage-mode`) + `EC0.STSP`
  - `GBMF`: battery/thermal fault flag (`HP14SBatteryFault`)
  - `GHKS`: hotkey status byte (`EC0.SFHK`, guarded by `EC0.MUT1`)
  - `GFRC` (one-shot + wake): camera, VT-d, keyboard backlight (`KBLS`), and `SAPS` bits

## Optional controls

- **Fan max-boost (`\_TZ.TZ01.FSSP`):** opt-in with `-hp14ssmcfanctrl`, toggled via `setProperties({"HP14SFanBoostRequest": 0|1})`. Automatically reset to BIOS auto (`FSSP(0)`) on sleep, shutdown, restart, and `stop()`.
- **Thermal profile (`SSDT-HP14S-THRM.aml`):** exposes `\_SB.WMID.STPM(0..3)` (`0=performance`, `1=balanced`, `2=cool`, `3=quiet`) for `hp14sprofile=0..3` or `setProperties({"HP14SThermalProfileRequest": 0..3})`. Not required for sensors or WMI telemetry.

## Boot arguments

| Argument | Effect |
| :--- | :--- |
| `-hp14ssmcoff` | Disable plugin |
| `-hp14ssmcdbg` | Verbose glitch/debug logging |
| `-hp14ssmcnofan` | Do not register fan keys |
| `-hp14ssmcnotemp` | Do not register `TA0P` |
| `-hp14ssmcforcefan` | Register `FNum`/`F0Ac` even when `SMCSuperIO` Generic EC is present |
| `-hp14ssmcfanctrl` | Allow opt-in `TZ01.FSSP` boost via `setProperties` |
| `hp14ssmcpoll=<1000..10000>` | Polling interval in ms (default `2000`) |
| `hp14sprofile=<0..3>` | Opt-in HP thermal profile (needs `SSDT-HP14S-THRM.aml`) |

## Build & test

Requires Xcode Command Line Tools, `iasl` (for the optional SSDT), and checkouts of `MacKernelSDK`, `Lilu`, and `VirtualSMC`.

```sh
# Host unit tests (AddressSanitizer + UndefinedBehaviorSanitizer)
make test

# Build HP14SSMC.kext
make all SCRATCH=/path/to/deps
# Or pass individual paths:
make all SDK=/path/to/MacKernelSDK LILU=/path/to/Lilu/Lilu VSMC=/path/to/VirtualSMC

# Compile optional SSDT-HP14S-THRM.aml
make acpi
```

Load `HP14SSMC.kext` after `Lilu.kext` and `VirtualSMC.kext` in OpenCore (`Kernel -> Add`).

## Limitations

- Tested only on HP `14s-dq5xxx` (`8A1F`, BIOS `F.22`); ACPI paths (`TZ01`, `SEN1`, `WMID`, `EC0.MUT1`) are board-specific and may differ on other HP models.
- `Stats`'s CLI prints `Minimal speed: -1.0` when `F0Mn = 0.0` (display quirk in `Stats`, not a missing SMC key).
- `HP14SGlitchCount` increments on rejected out-of-range EC reads (e.g. during boot bursts) and does not report `0 RPM` as a false fan-stop.
- `SBCC` is intentionally not called because its DSDT implementation loops without a timeout.

## Credits

- [Acidanthera](https://github.com/acidanthera) (Lilu, VirtualSMC, MacKernelSDK)

Detailed verification logs and design notes: [docs/hp14s-notes.md](docs/hp14s-notes.md).
