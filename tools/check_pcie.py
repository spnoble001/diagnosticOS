"""Validate PCIe & Bus Integrity Engine: synthetic fault scenarios + real QEMU Root Port."""
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time

BUILD = Path("build")


def check_synthetic():
    log = BUILD / "pcie-fixture.log"
    with log.open("wb") as f:
        subprocess.run(
            ["qemu-system-x86_64", "-machine", "q35", "-cpu", "max", "-smp", "2",
             "-m", "256", "-nic", "none", "-display", "none", "-monitor", "none",
             "-kernel", str(BUILD / "LINUX.EFI"), "-initrd", str(BUILD / "pcie-test.cpio"),
             "-append", "console=ttyS0 quiet rdinit=/init", "-serial", "stdio", "-no-reboot"],
            check=True, timeout=90, stdout=f,
        )
    blocks = re.findall(r"BEGIN-BUS\n(.*?)END-BUS", log.read_text(errors="replace"), re.S)
    if len(blocks) != 7:
        raise RuntimeError(f"Expected 7 synthetic PCIe scenarios in {log}, got {len(blocks)}")
    healthy, degraded, fatal, lost, no_up, rp_only, aer_lost = map(json.loads, blocks)

    # 0. Healthy ASPM (Gen1 idle -> Gen4 load -> Gen1 final, x4 steady, 0 AER)
    d0 = healthy["bus_integrity"]["devices"][0]
    if (healthy["status"]["pcie"] != "PASS" or healthy["disposition"] != "REUSE_READY"
            or d0["initial_speed_gts"] != 25 or d0["loaded_max_speed_gts"] != 160
            or d0["final_speed_gts"] != 25 or d0["width_changes"] != 0):
        raise RuntimeError(f"Healthy ASPM scenario failed: {healthy}")

    # 1. Width downgrade + 184 correctable AER under load
    d1 = degraded["bus_integrity"]["devices"][0]
    ev1 = {e["type"] for e in degraded["events"]["items"]}
    if (degraded["status"]["pcie"] != "WARN" or degraded["disposition"] != "MANUAL_REVIEW"
            or d1["loaded_min_width"] != 2 or d1["width_changes"] < 1
            or d1["aer_correctable_delta"] != 184 or d1["aer_rx_err_delta"] != 120
            or not {"pcie_width_change", "pcie_aer_correctable", "pcie_width_degraded"}.issubset(ev1)):
        raise RuntimeError(f"Degraded link scenario failed: {degraded}")

    # 2. Fatal AER error -> FAIL / NEEDS_SERVICE
    d2 = fatal["bus_integrity"]["devices"][0]
    ev2 = {e["type"] for e in fatal["events"]["items"]}
    if (fatal["status"]["pcie"] != "FAIL" or fatal["disposition"] != "NEEDS_SERVICE"
            or d2["aer_fatal_delta"] != 1 or d2["aer_dlp_delta"] != 1
            or "pcie_aer_fatal" not in ev2):
        raise RuntimeError(f"Fatal AER scenario failed: {fatal}")

    # 3. Device lost -> FAIL / NEEDS_SERVICE
    d3 = lost["bus_integrity"]["devices"][0]
    ev3 = {e["type"] for e in lost["events"]["items"]}
    if (lost["status"]["pcie"] != "FAIL" or lost["disposition"] != "NEEDS_SERVICE"
            or not d3["lost"] or "pcie_device_lost" not in ev3):
        raise RuntimeError(f"Lost device scenario failed: {lost}")

    # 4. Missing upstream caps must NOT cause false-positive WARN
    d4 = no_up["bus_integrity"]["devices"][0]
    if no_up["status"]["pcie"] != "PASS" or d4["upstream_caps"]:
        raise RuntimeError(f"Missing upstream caps scenario failed: {no_up}")

    # 5. Root Port-only fatal AER (endpoint counters remain 0) -> FAIL / NEEDS_SERVICE
    d5 = rp_only["bus_integrity"]["devices"][0]
    ev5 = {e["type"] for e in rp_only["events"]["items"]}
    if (rp_only["status"]["pcie"] != "FAIL" or rp_only["disposition"] != "NEEDS_SERVICE"
            or d5["aer_fatal_delta"] != 0 or d5["upstream_aer_fatal_delta"] != 1
            or "pcie_aer_fatal" not in ev5):
        raise RuntimeError(f"Root Port-only AER scenario failed: {rp_only}")

    # 6. AER counter disappearing between reads -> N/A / MANUAL_REVIEW (never PASS / REUSE_READY)
    d6 = aer_lost["bus_integrity"]["devices"][0]
    ev6 = {e["type"] for e in aer_lost["events"]["items"]}
    if (aer_lost["status"]["pcie"] != "N/A" or aer_lost["disposition"] != "MANUAL_REVIEW"
            or not d6["aer_lost"] or d6["reason"] != "aer_telemetry_lost"
            or "pcie_aer_lost" not in ev6):
        raise RuntimeError(f"Lost AER telemetry scenario failed: {aer_lost}")

    print("Synthetic PCIe scenarios verified: ASPM, width+AER_cor, AER_fatal, device_lost, no_upstream, rp_only, aer_lost", flush=True)


def check_real_root_port(ovmf):
    log = BUILD / "pcie-rootport.log"
    log.write_bytes(b"")
    with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
        folder = Path(tmp)
        usb = folder / "usb.img"
        shutil.copyfile(BUILD / "diagnostics-uefi.img", usb)
        cmd = [
            "qemu-system-x86_64", "-machine", "q35", "-cpu", "max", "-m", "256",
            "-nic", "none", "-bios", ovmf, "-device", "qemu-xhci", "-device", "usb-kbd",
            "-drive", f"if=none,id=usb,file={usb},format=raw",
            "-device", "usb-storage,drive=usb,bootindex=1",
            "-device", "pcie-root-port,id=rp0,slot=1,chassis=1",
            "-blockdev", "driver=null-co,node-name=nv,size=67108864,read-zeroes=on",
            "-device", "nvme,serial=PCIEBUS,drive=nv,bus=rp0",
            "-display", "none", "-monitor", "none", "-serial", f"file:{log}", "-no-reboot",
        ]
        with subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) as vm:
            deadline = time.monotonic() + 100
            try:
                while vm.poll() is None and time.monotonic() < deadline:
                    text = log.read_text(errors="replace")
                    if "USB export: VERIFIED" in text:
                        break
                    time.sleep(0.2)
                else:
                    raise RuntimeError(f"Timed out waiting for USB export in {log}")
            finally:
                if vm.poll() is None:
                    vm.terminate()
                    try:
                        vm.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        vm.kill()

        subprocess.run(["mcopy", "-i", str(usb) + "@@59M", "::/reports/*", tmp], check=True)
        path, = folder.glob("diag-*.json")
        data = json.loads(path.read_text())
        bus = data.get("bus_integrity")
        if not bus or not bus.get("monitored_under_load") or bus.get("status") != "PASS":
            raise RuntimeError(f"Unexpected real Root Port bus_integrity: {bus}")
        nvmes = [d for d in bus["devices"] if d["class"] == "NVMe"]
        if (len(nvmes) != 1 or not nvmes[0]["upstream"] or not nvmes[0]["upstream_caps"]
                or not nvmes[0]["loaded_observed"] or nvmes[0]["status"] != "PASS"
                or nvmes[0]["lost"] or data["status"]["pcie"] != "PASS"):
            raise RuntimeError(f"Unexpected NVMe Root Port topology: {nvmes}")
        print(f"Real QEMU Root Port verified: {nvmes[0]['upstream']} -> {nvmes[0]['address']} "
              f"({nvmes[0]['loaded_max_speed_gts']/10:.1f} GT/s x{nvmes[0]['loaded_min_width']}, "
              f"AER={nvmes[0]['aer_available']})", flush=True)


if __name__ == "__main__":
    check_synthetic()
    if len(sys.argv) > 1 and sys.argv[1]:
        check_real_root_port(sys.argv[1])
