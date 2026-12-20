"""Validate Diagnostic Decision Engine inside an isolated QEMU VM."""
import json
from pathlib import Path
import re
import subprocess

BUILD = Path("build")
log = BUILD / "decision-fixture.log"
with log.open("wb") as f:
    subprocess.run(
        ["qemu-system-x86_64", "-machine", "q35", "-cpu", "max", "-smp", "2",
         "-m", "256", "-nic", "none", "-display", "none", "-monitor", "none",
         "-kernel", str(BUILD / "LINUX.EFI"), "-initrd", str(BUILD / "decision-test.cpio"),
         "-append", "console=ttyS0 quiet rdinit=/init", "-serial", "stdio", "-no-reboot"],
        check=True, timeout=90, stdout=f,
    )

blocks = re.findall(r"BEGIN-DEC\n(.*?)END-DEC", log.read_text(errors="replace"), re.S)
if len(blocks) != 4:
    raise RuntimeError(f"Expected 4 decision scenarios in {log}, got {len(blocks)}")

reuse_high, reuse_med, review_bus, service_ram = map(json.loads, blocks)

d0 = reuse_high["decision"]
if (d0["disposition"] != "REUSE_READY"
        or d0["confidence"] != "HIGH"
        or not d0["calibration_eligible"]
        or d0["core_passed"] != 4
        or not d0["preos_memory_verified"]
        or not d0["pcie_aer_available"]
        or d0["reasons"]):
    raise RuntimeError(f"Scenario 0 failed: {d0}")

d1 = reuse_med["decision"]
if (d1["disposition"] != "REUSE_READY"
        or d1["confidence"] != "MEDIUM"
        or d1["preos_memory_verified"]
        or d1["pcie_aer_available"]
        or not any("UEFI Deep Memory Test" in act for act in d1["actions"])):
    raise RuntimeError(f"Scenario 1 failed: {d1}")

d2 = review_bus["decision"]
if (d2["disposition"] != "MANUAL_REVIEW"
        or d2["confidence"] != "HIGH"
        or d2["calibration_eligible"]
        or not any(r["code"] == "PCIE_BUS_WARN" for r in d2["reasons"])
        or not d2["actions"]
        or "M.2" not in d2["actions"][0]):
    raise RuntimeError(f"Scenario 2 failed: {d2}")

d3 = service_ram["decision"]
if (d3["disposition"] != "NEEDS_SERVICE"
        or d3["confidence"] != "HIGH"
        or d3["calibration_eligible"]
        or not d3["reasons"]
        or d3["reasons"][0]["code"] != "MEMORY_FAIL"
        or not d3["actions"]
        or "RAM" not in d3["actions"][0]):
    raise RuntimeError(f"Scenario 3 failed: {d3}")

print("QEMU diagnostic decision verified: REUSE_READY(HIGH/MEDIUM), MANUAL_REVIEW(bus-vs-SSD), NEEDS_SERVICE(RAM)", flush=True)
