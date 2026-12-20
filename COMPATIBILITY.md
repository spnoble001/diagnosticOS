# DiagnosticsOS 2.0.0 · Hardware Compatibility Matrix

This document records **only verified boot and telemetry observations** produced by DiagnosticsOS 2.0.0. No unverified hardware entries are fabricated.

## Automated Reference Validation Suite (`make release`, Virtual QEMU/OVMF)

| Target | Scope Verified | Disposition / Gate |
| --- | --- | --- |
| `make check` | Unit tests across RAM patterns, SMART NVMe/ATA, SMBIOS, USB-PD, PCIe/AER, Peripherals, Interactive helpers, Correlation, Decision, Memcore, Session & CPU integrity | All assertions pass |
| `make smoke` | Read-only 64 MiB USB boot under OVMF with synthetic NVMe + SATA; confirms USB exclusion, Express 100/100, expected read-only export failure stays on screen | `MANUAL_REVIEW` (no CPU sensor in QEMU) |
| `make smoke-export` | Writable USB boot under OVMF; byte-for-byte verified `.txt` + `.json` export to `DIAGREP:/reports` and automatic power-off | `MANUAL_REVIEW` + verified export |
| `make smoke-memtest` | 6 Pre-OS UEFI Memory Engine checks (>4 GiB fault blocks Linux, alloc failure, interruption, uncapped 100.00% pass + Linux handoff, duplicate USB rejection, no-CLFLUSH) | All 6 acceptance checks pass |
| `make smoke-cpu` | Production UI AVX2/AVX/SSE2 + cancellation on 4 vCPUs + isolated logical-CPU-2 fault injection | Pass + fault isolation verified |
| `make smoke-storage` | Production UI Extended read, SMART protection gate, cancellation, medium-error injection & SHA-256 read-only disk immutability check | Zero disk writes confirmed |
| `make smoke-telemetry` | Isolated QEMU telemetry scenarios: AC transitions, sustained/transient discharge, throttling, thermal cutoff, lost CPU sensor | All telemetry states verified |
| `make smoke-pcie` | 7 injected PCIe/bus fault scenarios (ASPM, width+AER_cor, AER_fatal, lost device, missing upstream caps, Root Port-only AER, lost AER) + live QEMU Root Port + NVMe boot | All 8 checks pass |
| `make smoke-correlate` | Cross-component correlation (bus-vs-SSD, media-vs-bus, power-load, RAM systemic risk) | All 4 scenarios pass |
| `make smoke-decision` | Diagnostic Decision Engine (`REUSE_READY` HIGH/MEDIUM, `MANUAL_REVIEW` bus-vs-SSD action priority, `NEEDS_SERVICE` RAM fail) | All 4 scenarios pass |
| `make smoke-periph` | 4 synthetic peripheral/firmware/RFKill/correlation scenarios + live production QEMU `e1000e` Ethernet & VGA boot | All 5 checks pass |
| `make smoke-interactive` | Production UI `General -> Interactive checks` with virtual USB keyboard & mouse (FB display patterns, real `evdev` scancodes, pointer move/click, ports, camera skip, USB export) | 4 PASS / 1 SKIP exported |
| `check_session.py` + `check_release.py` + `check_calibration.py` | Pre-OS-to-Linux session CRC/UUID binding, pristine 64 MiB distribution hygiene (empty `reports/` & `firmware/`, zero test-harness strings in production `BOOTX64.EFI`), calibration filtering & self-verified `SHA256SUMS` | Release gate passed |

## Physical Laptop Validation Matrix

Populate this table directly from exported USB evidence (`DIAGREP/reports/diag-*.json`) using:

```bash
make matrix REPORTS=/path/to/mounted/DIAGREP/reports
```

| Vendor | Model | BIOS | CPU | Storage | Battery | Thermal | PCIe | Interactive | Disposition | Confidence |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| *(pending physical validation runs)* | | | | | | | | | | |

## Physical Validation Protocol (per Laptop)

1. **Verify checksums & flash USB safely:**
   - Run `(cd build && sha256sum -c SHA256SUMS)`.
   - Optionally stage local Linux Wi-Fi/Ethernet firmware packs onto the image via `make stage-firmware FW_ARGS="--profile compact"` (or `--profile wide`).
   - Write raw to a spare USB stick using `sudo ./tools/flash_usb.sh /dev/sdX`.
2. **BIOS/UEFI setup:** Disable Secure Boot (DiagnosticsOS `BOOTX64.EFI` is unsigned). Connect only **one** DiagnosticsOS USB and boot via the UEFI boot menu.
3. **Pre-OS UEFI Memory Engine (optional or full audit):**
   - Press `1` (Fail Fast) or `2` (Collect Evidence) within 5 seconds for exhaustive physical RAM testing above and below 4 GiB, or let the timer chain-load Linux.
4. **Automated Linux diagnostics (`Automatic`):**
   - Verify legible framebuffer UI on the built-in panel (`8x16` standard / `TER16x32` HiDPI).
   - Confirm internal NVMe (including Intel VMD) and/or SATA drives appear in SMART & bounded reads while the diagnostic USB is excluded.
   - Confirm SMBIOS RAM, UEFI/Secure Boot, TPM, ACPI `MSDM`/`WPBT`, Battery/AC/UCSI, PCIe AER, Peripherals, and CPU temperature (`coretemp`/`k10temp`) report real measurements or honest `N/A`.
   - Confirm `USB export: VERIFIED (diag-<serial>-NNN.txt + .json ...)` and automatic power-off.
5. **Guided Interactive Hardware Checks (`General -> Interactive checks`):**
   - Run one pass across Display (7 full-screen patterns), Keyboard (`evdev` QWERTY matrix + stuck-key check), Touchpad/Mouse, live USB-A/USB-C port hotplug, and UVC Webcam preview, then press `S` to save to USB.
6. **Publish evidence & calibration:**
   - Run `make matrix REPORTS=/mnt/DIAGREP/reports` to populate the table above.
   - Once `>= 5` distinct eligible units (`decision.calibration_eligible == true`) per `(model, cpu, ac_state, workers, duration_s)` are collected, run:
     ```bash
     python3 tools/collect_reports.py --calibration /mnt/DIAGREP/reports > build/raw-cal.tsv
     python3 tools/mkprofiles.py build/raw-cal.tsv > profiles/reference.tsv
     ```
