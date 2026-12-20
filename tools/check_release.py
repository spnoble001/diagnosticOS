"""Validate the exported artifacts, not just the serial success message."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

build = Path(sys.argv[1])
with tempfile.TemporaryDirectory() as folder:
    dest = Path(folder)
    subprocess.run(["mcopy", "-i", str(build/"smoke-rw.img")+"@@59M",
                    "::/reports/*", folder+"/"], check=True)
    files = list(dest.glob("diag-*.json"))
    if len(files) != 1:
        sys.exit("Expected one JSON report")
    report = json.loads(files[0].read_text())
    trace = report["telemetry"]
    samples = [dict(zip(trace["columns"], row, strict=True)) for row in trace["samples"]]
    if ([s["phase"] for s in samples] != ["idle"]*4 + ["ramp"]*2 + ["load"]*6 + ["cooldown"]*5
            or any(a["ms"] >= b["ms"] for a,b in zip(samples,samples[1:]))
            or any(s["cpu_mc"] is not None for s in samples)
            or any(not s["units_s"] for s in samples if s["phase"] == "load")
            or not trace["missing_cpu_temperature"] or trace["power_warning"]
            or trace["core_intervals"] is not None or trace["package_intervals"] is not None
            or report["benchmark"]["version"] != "diag-mc-v2"):
        sys.exit("Unexpected production thermal telemetry")
    storage = report["storage_integrity"]
    disks = storage["devices"]
    if (storage["mode"] != "safe" or {d["block"] for d in disks} != {"sda", "nvme0n1"}
            or any(d["completed"] != 16 or d["read_bytes"] != 64 * 1024**2
                   or d["status"] != "PASS" or d["after"]["status"] != "PASS" for d in disks)):
        sys.exit("Unexpected storage sampling result")
    transcript = files[0].with_suffix(".txt").read_text()
    if (report["os_version"] != "2.0.0" or report["status"]["thermal"] != "N/A"
            or "bus_integrity" not in report
            or "correlation" not in report
            or "decision" not in report
            or "peripherals" not in report
            or report["peripherals"]["gpu_count"] < 1
            or report["decision"]["disposition"] != "MANUAL_REVIEW"
            or report["decision"]["calibration_eligible"]
            or not any(r["code"] == "THERMAL_INCOMPLETE" for r in report["decision"]["reasons"])
            or report["cpu_integrity"]["mode"] != "quick"
            or report["cpu_integrity"]["passed"] != report["cpu_integrity"]["eligible"]
            or report["cpu_integrity"]["passed"] < 1
            or len(report["session_id"]) != 32
            or report["uefi_memory"]["verdict"] != "SKIPPED"
            or report["uefi_memory"]["report"] is not None
            or report["combined_memory"] != "PASS_LIMITED"
            or report["disposition"] != "MANUAL_REVIEW"
            or not report["benchmark"]["completed"]
            or report["benchmark"]["has_temp_sensor"]
            or report["coverage"]["unavailable"] != list(report["status"].values()).count("N/A")
            or not transcript.endswith("Disposition: MANUAL_REVIEW\n")):
        sys.exit("Unexpected assessment in QEMU export")

    # Production 2.0.0 distribution hygiene checks.
    dist_img = build / "diagnostics-uefi.img"
    if dist_img.stat().st_size != 64 * 1024 * 1024:
        sys.exit(f"Expected 64 MiB distribution image, got {dist_img.stat().st_size} bytes")
    for part_spec, label in ((f"{dist_img}@@59M", "::/reports"), (f"{dist_img}@@1M", "::/firmware")):
        listing = subprocess.run(["mdir", "-b", "-i", part_spec, label],
                                 capture_output=True, text=True)
        if listing.returncode == 0 and listing.stdout.strip():
            sys.exit(f"Pristine distribution image must have empty {label}, found:\n{listing.stdout}")
    boot_efi = (build / "BOOTX64.EFI").read_bytes()
    for forbidden in (b"inject_high", b"sim_alloc_fail", b"sim_interrupt", b"MEMTEST.CFG"):
        if forbidden in boot_efi:
            sys.exit(f"Production BOOTX64.EFI contains test-harness marker {forbidden!r}")
    print("Production 2.0.0 distribution image, QEMU TXT and JSON verified")
