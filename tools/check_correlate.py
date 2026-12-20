"""Validate Cross-component Correlation Engine inside an isolated QEMU VM."""
import json
from pathlib import Path
import re
import subprocess

BUILD = Path("build")
log = BUILD / "correlate-fixture.log"
with log.open("wb") as f:
    subprocess.run(
        ["qemu-system-x86_64", "-machine", "q35", "-cpu", "max", "-smp", "2",
         "-m", "256", "-nic", "none", "-display", "none", "-monitor", "none",
         "-kernel", str(BUILD / "LINUX.EFI"), "-initrd", str(BUILD / "correlate-test.cpio"),
         "-append", "console=ttyS0 quiet rdinit=/init", "-serial", "stdio", "-no-reboot"],
        check=True, timeout=90, stdout=f,
    )

blocks = re.findall(r"BEGIN-CORR\n(.*?)END-CORR", log.read_text(errors="replace"), re.S)
if len(blocks) != 4:
    raise RuntimeError(f"Expected 4 correlation scenarios in {log}, got {len(blocks)}")

bus_ssd, media_clean, power_load, mem_sys = map(json.loads, blocks)

def codes(doc):
    return {f["code"]: f for f in doc["correlation"]["findings"]}

c0 = codes(bus_ssd)
if ("PCIE_BUS_INSTABILITY_HEALTHY_SSD" not in c0
        or c0["PCIE_BUS_INSTABILITY_HEALTHY_SSD"]["confidence"] != "HIGH"
        or bus_ssd["disposition"] != "MANUAL_REVIEW"):
    raise RuntimeError(f"Scenario 0 failed: {bus_ssd}")

c1 = codes(media_clean)
if ("STORAGE_MEDIA_FAULT_CLEAN_BUS" not in c1
        or c1["STORAGE_MEDIA_FAULT_CLEAN_BUS"]["severity"] != "FAIL"
        or media_clean["disposition"] != "NEEDS_SERVICE"):
    raise RuntimeError(f"Scenario 1 failed: {media_clean}")

c2 = codes(power_load)
if ("POWER_DELIVERY_UNDER_LOAD" not in c2
        or c2["POWER_DELIVERY_UNDER_LOAD"]["confidence"] != "HIGH"
        or power_load["disposition"] != "MANUAL_REVIEW"):
    raise RuntimeError(f"Scenario 2 failed: {power_load}")

c3 = codes(mem_sys)
if ("MEMORY_FAULT_SYSTEMIC_RISK" not in c3
        or c3["MEMORY_FAULT_SYSTEMIC_RISK"]["severity"] != "FAIL"
        or mem_sys["disposition"] != "NEEDS_SERVICE"):
    raise RuntimeError(f"Scenario 3 failed: {mem_sys}")

print("QEMU cross-component correlation verified: bus-vs-SSD, media-vs-bus, power-load, RAM-systemic", flush=True)
