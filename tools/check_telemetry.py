"""Test time-correlated signals in an isolated VM using a test-only /init."""
import json
from pathlib import Path
import re
import subprocess

build = Path("build")
log = build / "telemetry-fixture.log"
with log.open("wb") as f:
    subprocess.run(["qemu-system-x86_64", "-machine", "q35", "-cpu", "max", "-smp", "2",
                    "-m", "256", "-nic", "none", "-display", "none", "-monitor", "none",
                    "-kernel", str(build/"LINUX.EFI"), "-initrd", str(build/"trace-test.cpio"),
                    "-append", "console=ttyS0 quiet rdinit=/init", "-serial", "stdio", "-no-reboot"],
                   check=True, timeout=150, stdout=f)
traces = re.findall(r"BEGIN-TRACE\n(.*?)END-TRACE", log.read_text(errors="replace"), re.S)
if len(traces) != 5:
    raise RuntimeError(f"Expected five simulated runs in {log}")
changed, hot, normal, lost, prehot = map(json.loads, traces)
t = changed["telemetry"]
if (t["ac_changes"] != 2 or t["discharge_streak"] != 4 or not t["power_warning"]
        or changed["benchmark"]["ac_state"] != "unknown" or changed["status"]["thermal"] != "WARN"
        or t["package_intervals"] != 1 or t["core_intervals"] != 1
        or t["first_throttle_ms"] != t["samples"][9][0]
        or not t["heating_mc_s"] > 0 or not t["cooling_mc_s"] < 0):
    raise RuntimeError("Failed to distinguish AC transitions, thermal events or recovery")
if (hot["status"]["thermal"] != "FAIL" or hot["benchmark"]["completed"]
        or hot["benchmark"]["has_retention"] or hot["benchmark"]["abort_reason"] != "temperature_limit"
        or hot["telemetry"]["samples"][-1][2] != 99000 or hot["disposition"] != "NEEDS_SERVICE"):
    raise RuntimeError("Temperature limit did not abort the workload")
if (normal["status"]["thermal"] != "PASS" or normal["telemetry"]["power_warning"]
        or normal["benchmark"]["ac_state"] != "ac" or not normal["benchmark"]["completed"]):
    raise RuntimeError("An isolated discharge sample should not raise a warning")
if (lost["status"]["thermal"] != "N/A" or not lost["telemetry"]["incomplete"]
        or lost["benchmark"]["completed"] or lost["telemetry"]["samples"][-1][1] != "ramp"):
    raise RuntimeError("Lost CPU sensor did not interrupt ramp")
if (prehot["status"]["thermal"] != "FAIL" or prehot["benchmark"]["workers"] != 0
        or len(prehot["telemetry"]["samples"]) != 1):
    raise RuntimeError("Unsafe starting temperature did not prevent worker startup")
print("QEMU telemetry verified: sensor loss, pre-load cutoff, AC transitions, sustained vs transient discharge, throttle, cutoff and recovery")
