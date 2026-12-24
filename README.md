# HP14SSMC (`1.1.3`)

VirtualSMC plugin kext tailored to the **HP Laptop 14s-dq5xxx (Board `8A1F`, BIOS `F.22`)** DSDT.

## Features (100% DSDT-verified, zero SMC key collisions)
- **Non-colliding Fan Metadata & Telemetry:**
  - Registers `F0Mn` (`0`, matching DSDT `FMIN`), `F0Mx` (dynamic `max(FMAX, peakObservedRpm)` with 2-sample debounce capped at `7000 RPM` / `1.4x FMAX` so transient EC `FRSP` glitches never widen `F0Mx`), `F0ID` (`"CPU Fan"`, `LEFT_LOWER_REAR`), `F0Md` (`0` = auto, `1` = boost), and `F0Tg` (tracks live RPM in auto mode so `Stats` does not show `Target speed: -1.0`; `0` when stopped, `effectiveMax` in boost mode).
  - Polls OEM SSDT `INTC1046` `SEN1._TMP` (`HP14SSen1HasTmp`, `HP14SSen1TempC`) and exposes it as SMC key **`TS0P`** (`sp78`).
  - Automatically skips `FNum`/`F0Ac` when `SMCSuperIO` owns `ec-device = "generic"` (scans `gIODTPlane` `LPCB@1F` first so it beats `SMCSuperIO` load order; override with `-hp14ssmcforcefan`), decodes inverted DSDT `TZ01.FRSP` via `decodeFrspRaw()` (`480000 / raw`, matching live `SMCSuperIO` `5404` RPM within 0.2% as `5393`), and publishes `HP14SFanRawFRSP`, `HP14SFanPeriodCheck`, and `HP14SFanPeakObservedRpm`.
- **Opt-in Fan Max-Boost Control (`\_TZ.TZ01.FSSP`):** gated by `-hp14ssmcfanctrl`, controlled via `setProperties({"HP14SFanBoostRequest": 0|1})`, and automatically reverted to BIOS auto (`FSSP(0)`) on sleep, shutdown, restart, and `stop()`.
- **EC Thermal Zone Sensor (`TA0P`, `sp78`)** via `\_TZ.TZ01._TMP` (`2732 + (EC0.RTMP * 10)` deci-Kelvin, sanity range `0..125 °C`) + one-shot firmware thermal thresholds (`XPSV`, `_HOT`, `_CRT`, `XTC1`, `XTC2`, `XTSP`).
- **Live Read-Only HP WMI Telemetry** (pure EC/RAM reads — zero WSMI calls, zero unbounded loops):
  - `GTPS`: thermal profile (`HP14SThermalProfile`, `HP14SThermalProfileId`)
  - `GSAS`: AC adapter status (`normal`, `reduced`, `throttle`, `high-power`)
  - `GBCC`: battery charge-control state (`normal`, `hold`, `discharge`, `absent`)
  - `GBCO`: battery care/charging mode (`idle-full`, `charging`, `discharging`, `trickle`, `ac-hold`, `ship-mode`, `storage-mode`) + `EC0.STSP`
  - `GBMF`: battery health/thermal fault bit (`BCTF || BMNF`)
  - `GHKS`: special hotkey EC state (`EC0.SFHK`, guarded by `EC0.MUT1`)
  - `GFRC` (one-shot + wake): camera, VT-d, keyboard-backlight (`KBLS`), and `SAPS` flags
- **Optional Thermal Profile Control (`SSDT-HP14S-THRM.aml`)** exposing `\_SB.WMID.STPM(0..3)` (`0=performance`, `1=balanced`, `2=cool`, `3=quiet`) — opt-in via `hp14sprofile=0..3` or `setProperties("HP14SThermalProfileRequest")`.
- **Safe S0ix / EC design:** uses `IOACPIPlatformDevice::evaluateObject` (zero raw `0x62/0x66` EC port I/O), lock-free atomic reads inside VirtualSMC's `IOSimpleLock` context, drains `acpiLock` on sleep/`stop()`, and skips polling during sleep.

## Boot-Args
- `-hp14ssmcoff` — disable kext
- `-hp14ssmcdbg` — verbose glitch/debug logging
- `-hp14ssmcnofan` — omit fan keys
- `-hp14ssmcnotemp` — omit `TA0P`
- `-hp14ssmcforcefan` — register `FNum`/`F0Ac` even when `SMCSuperIO` Generic EC is present
- `-hp14ssmcfanctrl` — enable opt-in `TZ01.FSSP` fan boost via `setProperties("HP14SFanBoostRequest")`
- `hp14ssmcpoll=<1000..10000>` — polling interval in ms (default `2000`)
- `hp14sprofile=<0..3>` — opt-in HP thermal profile (requires optional `SSDT-HP14S-THRM.aml`)

## Build & Verify
```sh
make test && make all && make acpi
```
