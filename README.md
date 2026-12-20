# DiagnosticsOS 2.0.0 · x86_64 UEFI

**Standalone, host-OS-independent hardware diagnostics OS for x86_64 UEFI laptops and workstations.**

Boot directly from a single **64 MiB GPT USB image** (or bootable **UEFI ISO**) — no GRUB, no desktop environment, no installed OS required, and zero writes to internal drives. DiagnosticsOS combines a **Pre-OS UEFI Memory Engine** (`BOOTX64.EFI`) with a minimal embedded **Linux 6.12.123 LTS** EFI stub (`LINUX.EFI`), a direct 32-bit framebuffer UI, cross-component correlation, an auditable technician decision engine, and byte-for-byte verified TXT/JSON evidence export.

## Download

Prebuilt binaries are compiled, tested in QEMU/OVMF, and published automatically via GitHub Actions on every tagged release:

- **Direct ISO download (v2.0.0):** [`DiagnosticsOS-2.0.0.iso`](https://github.com/spnoble001/diagnosticOS/releases/download/v2.0.0/DiagnosticsOS-2.0.0.iso) — *read-only UEFI ISO for Ventoy, VMs (VirtualBox, VMware, QEMU) and virtual media; results stay on screen.*
- **Direct USB image download (v2.0.0):** [`DiagnosticsOS-2.0.0.img`](https://github.com/spnoble001/diagnosticOS/releases/download/v2.0.0/DiagnosticsOS-2.0.0.img) — *raw 64 MiB GPT image recommended for physical laptops; enables autonomous TXT/JSON report export to `DIAGREP` and automatic power-off.*
- **Checksums:** [`SHA256SUMS`](https://github.com/spnoble001/diagnosticOS/releases/download/v2.0.0/SHA256SUMS) · [Latest release](https://github.com/spnoble001/diagnosticOS/releases/latest)

## Key Capabilities

| Area | What it checks |
| --- | --- |
| **Pre-OS UEFI Memory** | Tests `EfiConventionalMemory` above and below 4 GiB via `AllocateAddress` before Linux boots (address patterns, real moving inversions, SplitMix64 PRNG, `CLFLUSH`/fence). |
| **CPU Integrity** | Per-logical-CPU pinned workers verifying integer, floating-point, SSE2/AVX/AVX2 SIMD lanes and working sets (up to 64 threads) with thermal cutoff. |
| **Storage Health** | SMART-gated NVMe & SATA/ATA screening with bounded read-only `O_DIRECT` sampling, protection mode, peak temperature and SATA UDMA CRC deltas. |
| **Power & Thermal** | Phased workload (idle → ramp → full load → cooldown) tracking CPU temperature, frequency, RAPL power, fan RPM, AC transitions, AC discharge streaks and throttle events. |
| **PCIe & Bus Integrity** | Dynamic link width/speed monitoring under load, kernel PCIe AER (endpoint + Root Port), surprise-down detection and session-wide monotonic event log. |
| **Peripherals & Firmware** | Wide in-tree Ethernet/Wi-Fi drivers (`e1000e`, `igc`, `r8169`, `r8152`, `iwlwifi`, `rtw88`/`rtw89`, `mt7921e`/`mt7925e`, `ath11k`/`ath12k`) with optional external firmware staging (zero blobs in repo). |
| **Interactive Checks** | Guided one-pass operator tests for Display (7 full-screen patterns), Keyboard (`evdev` QWERTY matrix + stuck keys), Touchpad/Mouse, live USB/USB-C hotplug and UVC Webcam preview. |
| **Correlation & Decision** | Multi-domain root-cause findings (e.g., PCIe bus vs. healthy SSD), deterministic `REUSE_READY` / `MANUAL_REVIEW` / `NEEDS_SERVICE` disposition, conservative confidence and prioritized actions. |

## Screenshots

> Real UEFI framebuffer captures from QEMU/OVMF validation runs (version labels reflect the milestone capture; the 2.0.0 layout adds **Interactive checks** and confidence/next-action summary lines).

| Boot Home (Automatic 5 s countdown) | General Menu (Individual checks & duration) |
| --- | --- |
| ![DiagnosticsOS Boot Home](docs/images/boot-home.png) | ![DiagnosticsOS General Menu](docs/images/general-menu.png) |

| Live Power & Thermal Load | Results Summary & Verified USB Export |
| --- | --- |
| ![DiagnosticsOS Live Power and Thermal Load](docs/images/thermal-load.png) | ![DiagnosticsOS Results Summary](docs/images/results-summary.png) |

| Per-Logical-CPU Integrity Report | Storage SMART & Safe Read Report |
| --- | --- |
| ![DiagnosticsOS Per-CPU Integrity Report](docs/images/cpu-report.png) | ![DiagnosticsOS Storage SMART Report](docs/images/storage-report.png) |

## Quick Start

```sh
# 1. Build, run the full 11-target QEMU/OVMF verification suite and generate SHA256SUMS
make -j8 release OVMF=/usr/share/edk2/ovmf/OVMF.stateless.fd

# 2. (Optional) Stage local Linux Wi-Fi/Ethernet firmware packs into ESP:/firmware
make stage-firmware FW_ARGS="--profile compact"   # or --profile wide

# 3. Flash raw image to a spare, unmounted USB stick (never an internal drive)
sudo ./tools/flash_usb.sh /dev/sdX
```

Disable Secure Boot in UEFI setup (the binary is unsigned), plug in only **one** DiagnosticsOS USB, and boot from it. See [COMPATIBILITY.md](COMPATIBILITY.md) for the physical validation protocol and compatibility matrix.

## Image Layout

The USB image is `build/diagnostics-uefi.img`. It is a 64 MiB GPT disk image with two partitions: a 58 MiB FAT32 EFI System Partition (`DIAGOS`) containing `EFI/BOOT/BOOTX64.EFI` (the pre-OS UEFI Memory Engine), `EFI/DIAGOS/LINUX.EFI` (the embedded Linux 6.12.123 LTS EFI stub), and an optional `/firmware` directory for externally staged Linux firmware packs, plus a dedicated 4 MiB FAT16 reports partition (`DIAGREP`, fixed GPT `PARTUUID` `d1a60500-0000-4000-8000-000000000001`) with a `/reports` directory for exported evidence. Copying the `.img` file as a regular file inside a partition does not make it bootable; write it raw to the USB device.

## Pre-OS UEFI Memory Engine

At boot, `EFI/BOOT/BOOTX64.EFI` runs under UEFI Boot Services (with firmware watchdog management and GOP + serial output) before Linux allocates RAM:

- **Menu (5s countdown):** Press `1`/`M` for **Deep Memory Test (Fail Fast)**, `2`/`C` for **Deep Memory Test (Collect Evidence)**, or `3`/Enter/timeout to chain-load `\EFI\DIAGOS\LINUX.EFI` via `LoadImage()` + `StartImage()`.
- **Safe physical testing:** Reads `GetMemoryMap()`, selects only `EfiConventionalMemory` (excluding page 0, its own image, firmware, ACPI, runtime memory and MMIO), claims each chunk exclusively via `AllocatePages(AllocateAddress, ...)` before writing, tests low and high ranges (including `> 4 GiB`) in alternating order using shared portable routines (`src/memcore.c`: address patterns, real forward/reverse moving inversions, and seeded SplitMix64 PRNG with `clflush` and `mfence` between phases on supported CPUs), and frees each range immediately after verification. Reports `Installed memory`, `Eligible memory`, `Tested memory`, `Eligible coverage`, and `Installed coverage` separately; partial coverage or range-table overflow yields `INCOMPLETE` unless an error already established `FAIL`.
- **Error limits.** Fail Fast stops at the first mismatch. Collect Evidence stops at 64 mismatches or after two passes. Press Esc or Q to cancel. A partially verified range does not count toward completed coverage.
- **Cache support.** CPUs without CLFLUSH use a memory fence only. This orders accesses but does not evict cache lines. The TXT and JSON reports record this limitation. A clean result applies only to the tested ranges and conditions.
- **Evidence & handoff:** Exports `reports/memtest-NNN.txt` and `reports/memtest-NNN.json` to the single designated USB `DIAGREP` partition (matched via USB + GPT GUID Device Path; rejects duplicate DiagnosticsOS USB sticks) with byte-for-byte verification. Only a `PASS` with verified export chain-loads Linux automatically; any mismatch (`FAIL`), interruption/missed coverage (`INCOMPLETE`), or failed export keeps evidence on screen for explicit operator input (`L` boot Linux, `R` reboot, `P` power off).
- **Acceptance checks:** Production `build/BOOTX64.EFI` contains no fault-injection or simulation code. Run `make smoke-memtest OVMF=/path/to/OVMF.fd` (using the isolated `-DUEFI_TEST_HARNESS` build `BOOTX64_TEST.EFI`) to validate >4 GiB fault injection (5 GiB VM, Linux blocked), simulated allocation failure (`INCOMPLETE`), simulated interruption (`INCOMPLETE`), uncapped 100.00% clean pass export + Linux handoff, duplicate USB rejection and a CPU without CLFLUSH.

The Linux 6.12.123 LTS kernel embeds an EFI Stub and an initramfs containing the static C binary as `/init`. It requires no GRUB, no root filesystem, and no host OS (such as Fedora) to boot. It requires x64 UEFI firmware with Secure Boot disabled. The binary is unsigned. Legacy BIOS boot is not included.

## Unified diagnostic session

The first menu creates a 128-bit correlation ID for this boot. Linux receives the ID, pre-OS verdict, JSON slot, byte counts, errors, completed passes and CRC32 through EFI load options. The ID uses firmware randomness when available and a timing-based fallback otherwise. The ID and CRC detect mix-ups and accidental corruption. They do not authenticate the device or the report.

Linux reads only the named JSON from the single designated USB, mounted read-only during import. It checks the exact bytes against the CRC and checks the report version, session ID and verdict. It keeps the result in RAM across General menu runs. It never imports a previous boot by timestamp. A later boot creates a new session.

Open the Linux `diag-*.json` for the consolidated assessment. Match `session_id` with the UEFI report referenced by `uefi_memory.report`. The original address, masks and pattern samples remain in that file. The Linux TXT includes the ID and memory summary. A skipped pre-OS test creates no new memory report.

| Pre-OS memory | Linux quick RAM | Combined result | Effect |
| --- | --- | --- | --- |
| Confirmed failure, even without a saved file | Any | FAIL | NEEDS_SERVICE |
| Any | FAIL | FAIL | NEEDS_SERVICE |
| Verified pass | PASS | PASS | Other checks still apply |
| Skipped by the operator or timer | PASS | PASS_LIMITED | Only the quick test ran |
| Interrupted, incomplete, missing or mismatched evidence | PASS | INCOMPLETE | At least MANUAL_REVIEW |

The existing `status.memory` uses PASS for a limited pass and N/A for incomplete coverage. Use `combined_memory` for the distinction and `linux_memory` for the individual Linux result. A missing or invalid handoff also requires review. Other confirmed faults always take precedence. A Linux-only host CLI run has no EFI session.

## Boot menu and controls

The C interface draws directly into a 32-bit true-color Linux framebuffer using the current console font. It needs no display server, desktop, or external fonts. If framebuffer access is unavailable, it uses a text console of at least 78 × 24 cells. With no suitable local terminal it retains the unattended console workflow.

- **Automatic** starts after five seconds without input. Use an arrow key to stop the countdown. The full run saves TXT and JSON on the designated USB. After successful verification, the summary stays up for 15 seconds. Press Enter to stop shutdown and read the report. Failed export leaves results on screen.
- **General** lets you run the full sequence, CPU, RAM, storage, audit or thermal checks individually. On the duration row, use left/right to select 6, 30, 60, 120 or 300 seconds. The selection also applies to subsequent full runs during this boot. General never starts an automatic shutdown.
- **System information** shows the inventory without running tests. Enter switches between summary and transcript. Up/down scroll one line and left/right move one page. N/A can mean unavailable or untested.
- **S** saves the current result to USB. Save before leaving results with Esc. Starting another run replaces the in-memory transcript. **P** requests shutdown and **R** requests restart from results. Confirm with Enter or cancel with Esc.

## CPU Integrity Engine

**Automatic and Full diagnostics** run one quick round on each logical CPU available to Linux. The separate thermal benchmark retains its original workload and reference profiles. A confirmed CPU mismatch or thermal stop prevents the follow-up load.

**General → CPU integrity** repeats the checks concurrently. Set **Stress test duration** first (6, 30, 60, 120 or 300 seconds). Press Q or Esc to stop the CPU test, Enter to inspect individual results and S to save the current report. The host CLI accepts any whole duration from 6 through 300 seconds.

```sh
./build/diagnostics --cpu --load=60 --export=cpu.txt --json=cpu.json
```

Each worker pins itself to one logical CPU and verifies affinity. It checks a 64-bit integer recurrence against fixed answers, compares floating-point sums with an exact closed-form result and checks vector lanes against scalar results. SSE2 runs on all supported x86-64 systems. AVX and AVX2 are used only when CPUID and the OS-enabled register state permit them. The reported SIMD name is the highest path exercised. Pattern sweeps cover 32 KiB and 256 KiB working sets, plus 2 MiB per worker during timed tests.

- **PASS** requires a complete round on every eligible logical CPU and, for continuous mode, completion of the requested time. This build supports up to 64 logical CPUs. Linux affinity restrictions can narrow coverage.
- **FAIL** stops the load and records the logical CPU, workload, elapsed time, expected bits and observed bits. The assessment becomes `NEEDS_SERVICE`. The CPU ID identifies where the mismatch was observed. Memory, power and cooling can also affect the result.
- **INCOMPLETE** covers cancellation, unavailable workers and partial coverage. The legacy CPU status uses `N/A`. The engine checks CPU temperature before loading and approximately every 250 ms during the test. The stop threshold is 98 °C or a lower supported CPU critical limit. Without a readable sensor, the software cannot enforce this cutoff. The temperature is reported as unavailable.

The JSON `cpu_integrity` object includes timing, temperature, coverage and `logical_cpus`. Package and core IDs come from Linux topology when available (-1 otherwise). Hybrid P/E labels require Intel CPUID support. Other configurations report `unknown`. Working-set tests exercise the cache and memory path together and do not localize a failure to a specific cache level.

## Storage Health & Integrity Engine

Automatic and Full diagnostics use Safe read. In **General → Storage health**, use Left or Right to choose the read budget and Enter to start. Q or Esc cancels sampling, including subsequent drives in this run. Enter opens the report and S saves it. On a Linux host, `./build/diagnostics --storage` selects Safe read. Extended read is exclusive to the interactive menu.

| Mode | Per eligible drive | Target time |
| --- | --- | --- |
| Safe read | Up to 64 regions of 4 MiB each (256 MiB) | 10 s |
| Extended read | Up to 256 regions of 4 MiB each (1 GiB) | 60 s |

**Before reading.** The engine checks SMART for each local ATA drive and NVMe controller. Only PASS permits sampling. The designated USB is excluded. Unknown health, invalid data, a warning, an ambiguous namespace or a confirmed pre-OS memory fault blocks sampling on the affected path. Express also blocks sampling after a confirmed CPU or quick RAM failure. A controller with multiple namespaces receives a passive check only. The engine records at most 16 devices and flags overflow.

**Protection mode.** Critical NVMe flags, spare below threshold, reported media errors, ATA threshold failure, pending sectors or offline uncorrectable sectors block active reads and trigger service review. NVMe wear of at least 80% or any reported ATA reallocations trigger a warning and block sampling. These are screening thresholds. ATA raw attribute meanings can vary by vendor. Estimated wear alone cannot establish a read failure. If a drive is already suspected of failing and data is irreplaceable, prioritize recovery before booting diagnostics.

**During sampling.** The engine distributes non-overlapping aligned requests across the logical address space. It uses a single 4 MiB buffer, one synchronous `pread` at a time, `O_RDONLY | O_DIRECT`, no application retries and no filesystem mounts on internal drives. The only drive commands are geometry queries, NVMe Get Log Page and ATA SMART RETURN STATUS / READ DATA. No internal write, discard, self-test or repair command is issued. Firmware and Linux can still perform discovery reads, split or retry a request, and carry out internal maintenance. Cancellation and time limits are checked between requests. They cannot interrupt a blocked kernel operation.

SMART is checked again after a completed sample and roughly once per second for longer runs. NVMe at 70 °C or ATA attribute 194 at 60 °C pauses eligibility. A new error log entry, lost health reading, short read or failed read stops that drive. No temperature cutoff can be enforced without a sensor. A confirmed read error requires service. Unsupported direct I/O and incomplete sampling yield N/A. A PASS means the requested regions were readable. It cannot verify file contents, the mapping to physical NAND or untested addresses.

**Evidence.** The JSON `storage_integrity.devices` array contains the before and latest SMART snapshots, health flags, wear, error counters, thermal history where available, selected and completed regions, bytes, maximum request latency, elapsed time and stop reason. A missing follow-up is `null`. A value of -1 denotes unavailable SMART telemetry. The last offset is the start of the request, not the precise failed sector. Compare `read_bytes` with `capacity_bytes` when capacity is known. No sampled data is exported.

## Power & Thermal Integrity Engine

Select **General → Stress test duration** with Left or Right, then choose **Power and thermal**. Automatic and Full diagnostics run the same engine after the quick checks when CPU integrity permits. Use Q or Esc during any phase to stop. Press Enter to read the report and S to save it. The Linux CLI supports `./build/diagnostics --thermal --load=30 --json=run.json`.

| Requested full load | Idle | Worker ramp | Full load | Recovery |
| --- | --- | --- | --- | --- |
| 6–29 s | 3 s | 2 s | requested duration | 5 s |
| 30–300 s | 10 s | 10 s | requested duration | 30 s |

The default sequence targets 16 seconds plus sampling and scheduling overhead. The ramp starts workers in groups up to the number of online logical CPUs, capped at 64. A single logical CPU cannot ramp by worker count. The benchmark compares the first and final thirds of full load. Its version is `diag-mc-v2` because ramp-up changes the initial conditions. Profiles from v1 remain separate.

**Interpreting the timeline.** The TXT report summarizes each phase. In JSON, use `telemetry.columns` to decode each row in `telemetry.samples`. There is one initial reading and approximately one sample per second. The timestamps use elapsed monotonic milliseconds within this run. Correlate the report with pre-OS evidence via the boot session ID. Absent measurements are JSON `null`. A full 300-second run fits in 351 rows. A new run starts a fresh timeline.

- CPU temperature is in millidegrees Celsius. CPU0 frequency is in MHz. RPM is the highest available hwmon fan input, which may belong to another component. Package power uses successive RAPL domain 0 energy readings when available. It does not measure wall power.
- AC is 1 for online, 0 for offline or null when unknown. Adapter mW comes from instantaneous voltage and current on a single online source. A negotiated USB-PD contract cannot be inferred from these values. Battery mW is positive while charging and negative while discharging. Voltage in mV is shown only for a single system battery.
- Package and core event columns each indicate whether any corresponding counter increased in the interval. Repeated reports from sibling threads count once within each scope. Never sum both scopes or interpret intervals as the duration of throttling. The first reported time marks observation, not exact onset.
- Heating and cooling rates use endpoint temperature differences divided by elapsed time from idle end to load end and load end to cooldown end. Cooling normally has a negative sign. These slopes alone do not establish a fault.
- A supply transition or three consecutive full-load samples discharging on AC triggers manual review. Hybrid power can be intentional. Do not infer a defective charger from this warning. Unknown supply, transitions, power warnings and interrupted tests exclude calibration.
- Supported CPU hwmon critical limits between 50 and 98 °C lower the 98 °C ceiling. A cutoff stops the load and marks thermal FAIL. Losing a previously sampled temperature stops the test as incomplete. If no CPU sensor is exposed, the run can measure throughput but software protection is unavailable and thermal remains N/A. Cancellation invalidates retention. Firmware limits, charging policy and fan controls are left unchanged.

For hardware validation, start with the default duration on a stable adapter. Inspect the timeline for sensor availability before selecting a longer run. Avoid extending the test when CPU temperature is unavailable.

## PCIe & Bus Integrity Engine

Version **1.7.0** adds continuous communication-path diagnostics across PCIe links and SATA interfaces, built on a session-wide monotonic clock (`session_ms()`) and a unified discrete event log (`events`, up to 1024 timestamped events).

- **Kernel AER support:** Enables `CONFIG_PCIEPORTBUS=y` and `CONFIG_PCIEAER=y` in `kernel/diagnostics.fragment`. Availability still depends on hardware and firmware (`ACPI _OSC`); each device records `aer_available: true/false` separately so missing firmware handoff is never mistaken for verified AER health.
- **Dynamic link observation:** Discovers PCIe endpoints and their upstream bridges/root ports (`bus_discover()`), samples link speed, lane width and device presence during active storage reads (`bus_sample_load()`), and evaluates final deltas (`bus_finalize()`) without writing to PCIe configuration registers, forcing retraining or changing ASPM policies.
- **ASPM-aware evaluation:** An idle speed drop that ramps up to the effective ceiling under load (`Gen1 → Gen4 → Gen1`, steady lane width, zero new AER errors) passes cleanly. Lane-width drops, speed stuck below effective capacity under load, new correctable AER errors, or active SATA `UDMA CRC` (`SMART ID 199`) deltas during sampling trigger `WARN` (`MANUAL_REVIEW`). New non-fatal/fatal AER errors or unexpected device disappearance (`Surprise Down` / vanished sysfs entry) trigger `FAIL` (`NEEDS_SERVICE`). Unknown upstream capabilities are never turned into false-positive downgrades.
- **CLI & testing:** On a Linux host, run `./build/diagnostics --pcie --json=pcie.json`. Run `make smoke-pcie OVMF=/path/to/OVMF.fd` to validate both seven deterministic injected fault scenarios (ASPM, width downgrade + correctable AER, fatal AER, lost device, missing upstream caps, Root Port-only AER, lost AER telemetry) and a live QEMU `pcie-root-port` + NVMe boot with the unmodified production USB image.

## Cross-component Correlation Engine

Version **1.8.0** adds `src/correlate.c` to synthesize cross-domain findings from all subsystems and the unified session event log (`events`), separating observed evidence from physical hypotheses:

- **Storage ↔ PCIe / SATA:** Distinguishes `PCIE_BUS_INSTABILITY_HEALTHY_SSD` (healthy SMART & reads over an unstable PCIe link), `STORAGE_READ_FAULT_WITH_PCIE_ERROR`, `SATA_LINK_CRC_HEALTHY_MEDIA` (clean media with active UDMA CRC growth), and `STORAGE_MEDIA_FAULT_CLEAN_BUS` (drive failure over a verified clean link).
- **Power ↔ Thermal ↔ Performance:** Identifies `POWER_DELIVERY_UNDER_LOAD` (AC transitions or sustained AC discharge streaks coinciding with throttling/retention drops), `THERMAL_THROTTLING_PERF_IMPACT`, and `THERMAL_COOLING_DEFICIT` (slow post-load cooldown after high peak temperature).
- **Memory / CPU Systemic Coupling:** Flags `MEMORY_FAULT_SYSTEMIC_RISK` when a confirmed RAM failure invalidates downstream tests, `CPU_THERMAL_COUPLING` when CPU errors occur near the thermal ceiling, and `PCIE_AER_TELEMETRY_LOST` / `TELEMETRY_COVERAGE_LIMIT` so blind spots are explicit.
- **Evidence & testing:** Exported under `"correlation"` in JSON and `--- Cross-component correlation ---` in TXT. Run `make smoke-correlate` to validate multi-domain scenarios in an isolated QEMU VM.

## Diagnostic Decision Engine

Version **1.9.0** adds `src/decision.c` to turn the per-subsystem statuses, telemetry flags, PCIe bus state and cross-component correlation findings into an auditable technician decision:

- **Deterministic disposition & confidence:** Pairs `disposition` (`REUSE_READY`, `MANUAL_REVIEW`, `NEEDS_SERVICE`) with a conservative `confidence` (`HIGH`, `MEDIUM`, `LOW`). Any confirmed failure (`NEEDS_SERVICE`) or active warning (`MANUAL_REVIEW`) carries `HIGH` confidence; `REUSE_READY` achieves `HIGH` only when pre-OS UEFI memory, PCIe AER (when PCIe devices are present), battery, PCIe and performance are all verified, dropping to `MEDIUM` or `LOW` as observability gaps accumulate.
- **Ordered blocker reasons:** Records every rule that prevented `REUSE_READY` (`FAIL` blockers first, then `WARN` / power instability / AER telemetry loss, then `UNAVAILABLE` core gates) with machine-readable codes (`MEMORY_FAIL`, `PCIE_BUS_WARN`, `THERMAL_INCOMPLETE`, etc.) and human-readable detail.
- **Correlation-prioritized actions:** Emits a deduplicated, prioritized `actions[]` list where cross-component root-cause recommendations (such as inspecting M.2 seating before replacing a healthy NVMe SSD) appear ahead of generic single-component guidance.
- **Coverage & calibration gate:** Exposes `core_passed`/`core_total`, `optional_passed`/`optional_total`, `preos_memory_verified`, `cpu_temp_available`, `pcie_aer_available`, and `calibration_eligible` (matching `tools/collect_reports.py` rules for `diag-mc-v2`).
- **Evidence & testing:** Exported under `"decision"` in JSON, `--- Diagnostic decision ---` in TXT, and surfaced on the framebuffer summary screen (disposition + confidence and top next action). Run `make smoke-decision` to validate `REUSE_READY` (`HIGH`/`MEDIUM`), `MANUAL_REVIEW` (bus-vs-SSD) and `NEEDS_SERVICE` (RAM fault) scenarios in an isolated QEMU VM.

## Peripherals, Network & External Firmware Engine

Version **1.9.5** adds `src/periph.c` and wide in-tree Linux 6.12 network/wireless driver support **without bundling proprietary blobs** inside `LINUX.EFI` or the repository:

- **In-tree kernel drivers + compressed external firmware loader:** Enables `CONFIG_FW_LOADER` with transparent `.xz` and `.zst` decompression, `CONFIG_RFKILL`, `cfg80211`/`mac80211`, corporate Ethernet (`e1000e`, `igc`, `r8169`, USB `r8152`) and corporate Wi-Fi (`iwlwifi`/`iwlmvm`, Realtek `rtw88`/`rtw89`, MediaTek `mt7921e`/`mt7925e`, Qualcomm `ath11k_pci`/`ath12k`). Proprietary out-of-tree GPU drivers (NVIDIA) and DRM/KMS mode switches remain intentionally excluded from the core image to keep `efifb` reliable on hybrid-GPU laptops and avoid black-screen regressions.
- **Zero-blob distribution + host staging (`tools/stage_firmware.sh`):** The pristine 64 MiB USB image ships with an empty `ESP:/firmware` directory. Operators who want active Wi-Fi initialization can stage redistributable firmware from their local Linux host (`/usr/lib/firmware` or `/lib/firmware`) into the USB image using `make stage-firmware FW_ARGS="--profile compact"` (or `--profile wide` / `--profile intel,realtek`).
- **Safe runtime loading:** During peripheral probing, DiagnosticsOS mounts the single designated USB `DIAGOS` ESP read-only, points `firmware_class.path` at `/mnt/fw/firmware`, re-probes only unbound/uninitialized PCI network adapters, records GPU/Wi-Fi/Ethernet/Audio/USB inventory (including RFKill hard-block, MAC and link state), restores `firmware_class.path`, and unmounts the ESP before report export.
- **Honest status & correlation:** Unstaged firmware (`firmware_not_staged`) or GPUs without KMS (`pci_enumerated_no_kms`) report `N/A` and never produce false failures or block `REUSE_READY`. Hardware RFKill switches (`rfkill_hard_blocked`) or Wi-Fi adapters that fail initialization despite staged firmware (`wifi_init_failed_with_firmware`) raise `WARN` (`MANUAL_REVIEW`) and correlate with PCIe AER/link telemetry (`PERIPH_PCIE_LINK_INSTABILITY`).
- **CLI & testing:** Run `./build/diagnostics --periph --json=periph.json` on a host, or `make smoke-periph OVMF=/path/to/OVMF.fd` to validate both four synthetic sysfs/firmware/RFKill/correlation scenarios and a live QEMU `e1000e` + VGA boot using the unmodified production image.

## Interactive Hardware Checks

Version **1.9.6** adds **General → Interactive checks** (`src/interactive.c`) so a technician can verify every operator-checked physical component in one guided pass while keeping **Automatic** mode 100% unattended:

1. **Display (LCD / pixels / backlight):** Cycles 7 full-screen 32-bit framebuffer patterns (Red, Green, Blue, White, Black, 4-band RGB/grayscale gradient, alignment border & grid) to expose dead/stuck pixels, lines, tint or backlight bleed.
2. **Keyboard matrix (`CONFIG_INPUT_EVDEV`):** Renders a visual 6-row QWERTY keyboard map reading raw Linux keycodes from `/dev/input/event*`, lighting held keys cyan and verified keys green, and checking `EVIOCGKEY` for pre-existing stuck keys. Press **Esc twice** (within 1 s) or **F10** to end capture without colliding with `P`/`F`/`S` key testing.
3. **Touchpad & mouse (`CONFIG_INPUT_EVDEV`, `CONFIG_HID_MULTITOUCH`, `CONFIG_MOUSE_PS2`):** Tracks live relative (`REL_X`/`REL_Y`) and absolute precision-touchpad (`ABS_X`/`ABS_Y`) movement in an on-screen box plus left/right button indicators.
4. **Live USB-A & USB-C port hotplug:** Monitors `/sys/bus/usb/devices` and `/sys/class/typec/port*` in real time as the technician plugs a test drive or USB-C cable into each physical port, logging negotiated USB speed (`USB 2.0` / `USB 3.x+`) and Type-C power/data roles and orientation.
5. **Webcam preview (`CONFIG_USB_VIDEO_CLASS` / V4L2):** Captures live `YUYV` frames from `/dev/video*`, blits a scaled RGB32 preview directly into `/dev/fb0`, and checks frame luma variance to warn if a privacy shutter is closed or the sensor outputs solid black.

Every check records `PASS`, `FAIL` or `SKIPPED` (`N/A`) under `"interactive"` in JSON and `--- Interactive hardware checks ---` in TXT. Skipping an absent component (for example, a camera-less workstation) never blocks `REUSE_READY`, whereas any operator-confirmed `FAIL` escalates `disposition` to `NEEDS_SERVICE` with a matching `INTERACTIVE_*_FAIL` reason and technician action. Run `make smoke-interactive OVMF=/path/to/OVMF.fd` to exercise the full production UI menu, framebuffer display patterns, live `evdev` USB keyboard/mouse input and USB report export in QEMU.

## Hardware test · 2.0.0

1. From the project directory run `(cd build && sha256sum -c SHA256SUMS)`. All three entries must pass.
2. Use a spare USB drive. Identify it with `lsblk -o NAME,SIZE,MODEL,TRAN,RM,MOUNTPOINTS`. Back up its contents and unmount all its partitions. Writing the raw image destroys the existing partition layout.
3. Use `sudo ./tools/flash_usb.sh /dev/sdX` with the correct whole USB disk. Never use an internal drive. Boot in x86_64 UEFI mode with Secure Boot disabled. If the machine uses disk encryption, have its recovery key available before changing firmware settings. Restore the original setting after testing.
4. Connect just one DiagnosticsOS USB. Press 1 or 2 within five seconds to test physical memory. The timeout skips the pre-OS test and boots Linux. For unattended Linux diagnostics, let Automatic start. After both files are verified and the reports volume is unmounted, the machine requests shutdown. If export fails, leave the results on screen for inspection. The reports may contain device serial numbers and UUIDs.
5. On another computer open the second partition, DIAGREP, and inspect `reports/memtest-*.txt` and its JSON for the pre-OS run. For Linux results, inspect `reports/diag-*.txt` and the matching JSON. The pristine distribution image contains no test reports.

## Unprivileged Build

On Linux x86_64 you need GCC, static libc, binutils, GNU make, bash, flex, bison, m4, bc, Perl, libelf and zlib development headers, curl, sha256sum, tar, xz, cpio, gzip, gdisk, mtools, and `xorriso` (for `make iso`). Python 3 is required for EFI packaging and release validation. For VM testing you need QEMU x86_64 and non-Secure-Boot OVMF. Build from a path without spaces.

- `make -j8 uefi` downloads the source tarball from [kernel.org](https://cdn.kernel.org/pub/linux/kernel/v6.x/), verifies the pinned SHA-256 in the Makefile, and builds with `allnoconfig` plus `kernel/diagnostics.fragment`. The absolute CPIO path is appended at configure time. For offline builds, place the official `.tar.xz` in `build/` under its original filename. If you move the project directory, rebuild `build/` from scratch.
- `make verify` validates the GPT layout and compares both EFI files in the image against their build outputs.
- `make iso` packages `build/BOOTX64.EFI` and `build/LINUX.EFI` into a hybrid bootable UEFI ISO (`build/DiagnosticsOS-2.0.0.iso`) using `xorriso` and a FAT16 El Torito EFI boot image.
- `make smoke-iso OVMF=/path/to/OVMF.fd` boots `build/DiagnosticsOS-2.0.0.iso` under QEMU/OVMF and verifies the pre-OS memory menu, Linux 6.12.123 kernel boot, and diagnostics completion.
- `make boot-uefi OVMF=/path/to/OVMF.fd` boots the virtual USB with graphical display and serial console. Use a complete firmware image, not CODE-only.
- `make smoke OVMF=/path/to/OVMF.fd` boots the read-only image with synthetic SATA and NVMe disks, stops once diagnostics complete (up to 80 s timeout), and verifies `build/serial.log`.
- `make smoke-export OVMF=/path/to/OVMF.fd` boots a writable copy of the USB image, verifies byte-for-byte `.txt` and `.json` report export into `DIAGREP:/reports/`, and confirms automatic power off.
- `make smoke-memtest OVMF=/path/to/OVMF.fd` runs all 6 pre-OS UEFI Memory Engine acceptance checks (>4 GiB mismatch with Linux halted, failed allocation, interrupted run, uncapped 100.00% clean run exporting `memtest-001.txt`/`.json` and booting Linux, duplicate USB rejection and a CPU without CLFLUSH) using the isolated test-harness build.
- `make smoke-cpu OVMF=/path/to/OVMF.fd` tests AVX2, AVX, SSE2 and cancellation through the production UI with four virtual processors. A separate QEMU boot uses an external test-only initramfs to inject an integer mismatch on logical CPU 2. The release USB contains only the production initramfs.
- `make smoke-storage OVMF=/path/to/OVMF.fd` drives the production menu, verifies protected and cancelled drives, injects a medium error in QEMU and compares SHA-256 hashes of writable raw disks before and after. This check uses Python 3.11 or later.
- `make smoke-telemetry` boots a separate QEMU test initramfs. Synthetic samples exercise AC transitions, sustained and transient discharge, throttle counters, thermal cutoff, loss of a sensor and recovery. Production export checks use OVMF and the unmodified distribution image.
- `make smoke-pcie OVMF=/path/to/OVMF.fd` verifies seven synthetic PCIe/bus fault scenarios in an isolated QEMU initramfs plus a real QEMU `pcie-root-port` + NVMe boot using the unmodified distribution image.
- `make smoke-correlate` boots an isolated QEMU test initramfs verifying cross-component correlation findings (bus-vs-SSD, media-vs-bus, power-load, and RAM systemic risk).
- `make smoke-decision` boots an isolated QEMU test initramfs verifying the Diagnostic Decision Engine (`REUSE_READY` at `HIGH`/`MEDIUM` confidence, `MANUAL_REVIEW` prioritizing M.2 bus inspection over SSD replacement, and `NEEDS_SERVICE` on confirmed RAM failure).
- `make smoke-periph OVMF=/path/to/OVMF.fd` validates four synthetic peripheral/firmware/RFKill/correlation scenarios in an isolated QEMU initramfs plus a real QEMU `e1000e` NIC + VGA boot using the unmodified production USB image.
- `make smoke-interactive OVMF=/path/to/OVMF.fd` drives the production `General → Interactive checks` flow in QEMU with virtual USB keyboard and mouse, validating framebuffer display patterns, real `evdev` scancodes, pointer movement/click, ports, camera skip and verified JSON export.
- `make stage-firmware FW_ARGS="--profile compact"` (or `--profile wide`) copies optional firmware packs from the local host's `/usr/lib/firmware` into `build/diagnostics-uefi.img` (`ESP:/firmware`) without embedding blobs in the repository or `LINUX.EFI`.
- `make -j8 release OVMF=/path/to/OVMF.fd` runs the full production verification pipeline (`check`, `smoke`, `smoke-export`, `smoke-memtest`, `smoke-cpu`, `smoke-storage`, `smoke-telemetry`, `smoke-pcie`, `smoke-correlate`, `smoke-decision`, `smoke-periph`, `smoke-interactive`, `tools/check_session.py`, `tools/check_release.py` distribution hygiene gates, and `tools/check_calibration.py`), then generates and self-verifies `build/SHA256SUMS` for `diagnostics-uefi.img`, `BOOTX64.EFI` and `LINUX.EFI`.
- `python3 tools/check_session.py /path/to/OVMF.fd` uses the production image and the isolated test binary after `make smoke-memtest`. It checks failure and interruption overrides, an incorrect checksum, a full production run and stale report isolation. Virtual USB copies are disposable.
- `make matrix REPORTS=/path/to/DIAGREP/reports` generates the Markdown compatibility table for `COMPATIBILITY.md` from exported `diag-*.json` files.
- `sudo ./tools/flash_usb.sh /dev/sdX` safely flashes `build/diagnostics-uefi.img` to a removable, unmounted USB stick.
- `make check` tests the RAM algorithm, including single-bit error detection, and runs the local diagnostic. `make all` also builds a standalone initramfs. The legacy `make boot` target is only for development against the local host kernel.

## Diagnostics

Under UEFI, `/init` mounts `devtmpfs`, `proc`, `sysfs`, and read-only `efivarfs`. It waits two seconds before querying the inventory. Internal drives remain strictly read-only and are never mounted. In automatic mode, after completing the assessment and classifying the disposition (`REUSE_READY`, `MANUAL_REVIEW`, `NEEDS_SERVICE`), `/init` mounts only the designated USB `DIAGREP` partition (matched by both USB bus and fixed GPT `PARTUUID`), writes a non-overwriting report into `/reports/`, verifies it byte-for-byte after `fsync()`, unmounts cleanly, and powers off automatically. If USB export fails (for example on read-only media), results remain on screen.

Output is shown on screen and, when available, mirrored to `ttyS0` at 115200 baud. On the local keyboard (when results remain on screen), `P` followed by Enter requests power off and `R` followed by Enter reboots. On a host system, `./build/diagnostics` prints the inventory, `--ram` runs the memory test, `--cpu` runs continuous CPU integrity checks, `--express` runs Express plus the audit, multicore thermal load, 4-dimension summary, and disposition, `--audit` runs only the configuration/reuse audit, `--thermal` runs only the multicore load and thermal response, `--load=6..300` sets the CPU integrity or thermal load duration in seconds (under UEFI, pass `diag.load=SECS` on the kernel command line), `--profiles=FILE` selects an offline reference profile table, `--export=FILE` writes and verifies the `.txt` transcript, and `--json=FILE` writes and verifies structured JSON. Use `tools/collect_reports.py --matrix` or `--calibration` on exported `diag-*.json` files, and `tools/mkprofiles.py` to build validated offline reference rows.

## Express engine

Automatic runs Express by default. On Linux run `./build/diagnostics --express`. A normal user may lack access to the NVMe controller. A missing reading is reported as N/A.

The first port follows [Diagnostico-HW at d12f35a](https://github.com/spnoble001/Diagnostico-HW/tree/d12f35a/src).

- `integrity.c` runs the quick CPU checks described above. The original single-worker repeatability check in `cpu.c` remains in the regression suite.
- ram.c checks 8 MiB of virtual memory with zeros, ones, two checkerboards, walking ones and zeros, address XOR and index hash. Each failing pattern reports the first word offset, expected value, observed value and bit mask. This is not exhaustive physical memory coverage.
- `storage.c` gates active checks on SMART health. `storage_read.c` performs bounded direct reads and serializes per-device evidence. See Storage Health & Integrity Engine above.
- engine.c deducts 25 points per failed check and 7 per warning, down to zero. Storage is scored per controller. Missing evidence suppresses the score and yields INCOMPLETE unless a failure already requires repair. Express PASS applies only to these checks and does not certify the device for reuse.

Exit codes are 0 for success, 1 for a confirmed failure, 2 for incomplete checks or export errors, and 3 for warnings. A RAM-only JSON contains the RAM result and marks other checks unavailable. JSON without a diagnostic mode is rejected. The smoke test expects Express PASS (100/100) across CPU, RAM, SATA, and NVMe fixtures. No disk write benchmark is run.

## Reading a 2.0.0 report

- Express scores CPU, RAM and storage. Final coverage counts eight status fields alongside `bus_integrity`, `peripherals`, optional `interactive`, `correlation` and `decision`. The default QEMU fixture has no CPU temperature sensor, so Express can pass while the final disposition is `MANUAL_REVIEW` (`THERMAL_INCOMPLETE`).
- Missing CPU thermal readings prevent thermal PASS. Generic ACPI zones are excluded. The software checks the CPU limit before loading and approximately every 200 ms during the power and thermal run. It supplements hardware protection and cannot act on missing readings.
- The benchmark records requested seconds, elapsed milliseconds, completion and abort reason. Aborted loads have no valid retention or sustained performance comparison. The default measures six seconds at full load plus idle, ramp and recovery.
- Calibration uses only complete, healthy `REUSE_READY` runs with `decision.calibration_eligible == true`, measured temperature, known power source and device identity. The collector takes one median per serial and matching configuration. At least five different eligible units are needed. No measured baseline ships with this build.
- Run `python3 tools/check_calibration.py` to exercise the collector. The release target also verifies that the pristine 64 MiB distribution image contains empty `DIAGREP:/reports` and `DIAGOS:/firmware`, zero test-harness markers in production `BOOTX64.EFI`, and complete 2.0.0 JSON/TXT reports.

## Reuse assessment roadmap

DiagnosticsOS aims to help a technician decide whether a corporate laptop can be reused, needs service, or requires manual review. The following milestones track progress. Version **2.0.0** consolidates the Pre-OS UEFI Memory Engine, per-CPU integrity, SMART-gated bounded storage reads, Power & Thermal telemetry, PCIe & Bus AER integrity, external-firmware peripheral/network diagnostics, guided Interactive Hardware Checks, Cross-component Correlation, and the Diagnostic Decision Engine into a verified, reproducible 64 MiB UEFI USB image.

| Version | Scope |
| --- | --- |
| 0.3 | CPU repeatability, RAM patterns, NVMe and SATA/ATA SMART |
| 0.4 | SMBIOS 16/17 memory layout, ACPI MSDM/WPBT, PCIe link audit, TPM, UEFI/Secure Boot, and corporate reuse audit. |
| 0.5.1 | Battery wear, USB-PD/UCSI, upgradeability, and conservative validation against incomplete or contradictory data. |
| 0.6 | Multicore throughput (initial, sustained, retention), thermal/frequency/RAPL/throttle telemetry, and cooldown recovery. |
| 0.7 | Versioned C benchmark (`diag-mc-v1`), offline reference profiles (`profiles/reference.tsv`, `tools/mkprofiles.py`), separate 4-dimension reporting, and RAM-error score override. |
| 0.8.1 | Stabilization: direct GPT GUID detection on USB, unified multi-dimension classification (`struct assessment`), dynamic report capture with truncation guard, strict CPU hwmon filtering + 98 C thermal abort, exact-worker profile grouping. |
| 0.9 | Physical-laptop readiness: I2C HID keyboards, HiDPI console font, RIMM/FB-DIMM & PCIe width-vs-ASPM distinction, configurable thermal soak (`--load` / `diag.load`), verified `.json` evidence export, and `tools/collect_reports.py` for 1.0 matrix & calibration. |
| 1.0 | Release packaging (`make release`, `build/SHA256SUMS`), safe USB flashing (`tools/flash_usb.sh`), physical validation protocol and compatibility matrix ([COMPATIBILITY.md](COMPATIBILITY.md)). |
| 1.0.1 | Kernel I²C dependencies, thermal safety and timing, report coverage, duplicate USB rejection, calibration filtering and export verification. |
| 1.1.0 | Direct framebuffer menu, automatic and interactive runs, paged reports and manual USB export. |
| 1.1.1 | English menus, progress messages and results. Press S to save to USB. |
| 1.2.2 | Pre-OS memory tests, physical coverage reports, cache capability detection, strict error limits and duplicate USB checks. |
| 1.3.0 | One boot session links pre-OS evidence to Linux results. Confirmed UEFI errors override the quick RAM check. |
| 1.4.0 | Per-logical-CPU integrity checks, timed stress testing, SIMD dispatch and per-worker evidence. |
| 1.5.0 | Storage Health & Integrity Engine with SMART gates, bounded direct reads and per-drive evidence. |
| 1.6.0 | Power & Thermal Integrity Engine, phase telemetry, supply transitions and separate throttle signals. |
| 1.7.0 | PCIe & Bus Integrity Engine: kernel AER, dynamic link observation under load, SATA UDMA CRC deltas, global session clock and unified discrete event log. |
| 1.8.0 | Cross-component Correlation Engine: multi-domain findings, confidence levels, recommended technician actions and explicit coverage blind spots. |
| 1.9.0 | Diagnostic Decision Engine: auditable disposition + conservative confidence, ordered blocker reasons, correlation-prioritized technician actions and calibration eligibility. |
| 1.9.5 | Peripheral, Network & External Firmware Engine: 64 MiB USB layout, wide in-tree Ethernet/Wi-Fi drivers, `.xz`/`.zst` external firmware loader (`tools/stage_firmware.sh`), RFKill + GPU/USB inventory and PCIe/peripheral correlation. |
| 1.9.6 | Interactive Hardware Checks: guided one-pass operator verification for Display (7 full-screen FB patterns), Keyboard (`evdev` QWERTY matrix + stuck-key check), Touchpad/Mouse (`evdev` + HID multitouch), live USB/USB-C hotplug and live UVC Webcam preview. |
| 2.0.0 · current | Production Release: unified 64 MiB UEFI USB image, production distribution hygiene gates (pristine empty reports/firmware, zero test-harness markers in production binaries, self-verified `SHA256SUMS`), full 11-target QEMU validation suite, and updated compatibility matrix. |

### One boot, one assessment

The planned run captures inventory and idle readings, applies a repeatable workload, measures recovery, then exports the findings. Correlation uses observations from this session and persistent hardware counters such as SMART. It requires no resident daemon or history from the installed OS. Automatic shutdown should occur only after verifying the report on the designated USB. If export fails, keep the results on screen. Internal drives remain read-only.

### Configuration and upgradeability

Preserve the checks from the [Windows PoC](https://github.com/spnoble001/Diagnostico-HW/tree/d12f35a/src) while replacing Windows data sources with Linux interfaces.

| PoC module | Planned Linux check | Interpretation |
| --- | --- | --- |
| `pcie_audit.rs` | Read negotiated PCIe width and speed from sysfs for the device and its upstream port. | Compare against the lower of both reported limits under load. Recheck idle downshifts before flagging a link. |
| `windows_low_level.rs` | Read SMBIOS types 16 and 17 for memory layout, capacity, form factor and configured speed. | Distinguish reported soldered memory from replaceable modules. Leave uncertain slot counts, channel mode and upgrade limits unknown. |
| `battery.rs`, `reusability.rs` | Read battery capacities, charge state and available power data through power_supply and UCSI. | Keep net battery power separate from negotiated adapter power. Missing telemetry cannot establish a weak charger. |

### Corporate reuse audit

Keep ownership and provisioning questions separate from hardware failures. Record the evidence source and distinguish an absent feature from an unavailable interface.

- Collect manufacturer, model, serial number, UUID, asset tag and BIOS version from SMBIOS. An asset tag can prompt review but does not establish ownership.
- Check TPM presence and version, UEFI boot mode and Secure Boot state. The current unsigned image requires Secure Boot disabled. Do not penalize that boot condition or infer the previous setting.
- Report ACPI MSDM and WPBT presence without exporting product keys. MSDM alone cannot confirm activation, and WPBT alone cannot confirm active Absolute or Computrace enrollment.
- Report BIOS password status and Intel AMT provisioning only when a supported interface provides evidence. Hardware capability alone does not establish provisioning. Leave Autopilot and MDM enrollment unverified offline.

### Performance baselines

| Question | Evidence required |
| --- | --- |
| How did this laptop respond during the run? | One machine. Record idle temperature, initial and sustained throughput under the same workload, frequency, power, throttle counters and cooldown where available. |
| Is that behavior unusual for this model? | A validated reference group with comparable CPU, chassis, memory configuration, power limits, AC or battery state, workload and test duration. |

Calculate throughput retention as `100 × sustained throughput / initial loaded throughput` when the initial value is positive. A drop after turbo boost can be normal. Without a comparable reference, report the measurements and mark the comparison unavailable.

[PassMark PerformanceTest for Linux](https://www.passmark.com/products/pt_linux/index.php) is a candidate for calibration on reference machines. Run both benchmarks on the same systems and validate any relationship on a separate sample. CPU Mark and DiagnosticsOS throughput use different workloads and units. Do not divide one by the other or infer thermal health from a CPU average. Review [PassMark data licensing](https://www.passmark.com/services/market-analysis.php) before redistributing external scores.

Generate compact offline profiles outside the USB runtime. Include CPU and platform identifiers, test conditions, benchmark version, sample count, provenance, median and percentile ranges. Report integrity, wear, relative performance and test coverage separately. A confirmed memory error should override an otherwise high aggregate score.
