"""Validate Peripheral, Network & External Firmware Engine in QEMU."""
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

BUILD = Path("build")


def run_synthetic():
    log = BUILD / "periph-fixture.log"
    with log.open("wb") as f:
        subprocess.run(
            ["qemu-system-x86_64", "-machine", "q35", "-cpu", "max", "-smp", "2",
             "-m", "256", "-nic", "none", "-display", "none", "-monitor", "none",
             "-kernel", str(BUILD / "LINUX.EFI"), "-initrd", str(BUILD / "periph-test.cpio"),
             "-append", "console=ttyS0 quiet rdinit=/init", "-serial", "stdio", "-no-reboot"],
            check=True, timeout=90, stdout=f,
        )

    blocks = re.findall(r"BEGIN-PERIPH\n(.*?)END-PERIPH", log.read_text(errors="replace"), re.S)
    if len(blocks) != 4:
        raise RuntimeError(f"Expected 4 peripheral scenarios in {log}, got {len(blocks)}")

    s0, s1, s2, s3 = map(json.loads, blocks)

    p0 = s0["peripherals"]
    if (p0["status"] != "N/A" or p0["gpu_count"] != 1 or p0["wifi_count"] != 1
            or p0["firmware_missing"] != 1 or p0["usb_camera_count"] != 1
            or p0["usb_bt_count"] != 1 or s0["disposition"] != "REUSE_READY"
            or not any("stage_firmware.sh" in act for act in s0["decision"]["actions"])):
        raise RuntimeError(f"Scenario 0 failed: {s0}")

    p1 = s1["peripherals"]
    if (p1["status"] != "PASS" or p1["wifi_ready"] != 1 or p1["eth_ready"] != 1
            or not p1["firmware_staged"] or p1["firmware_profile"] != "wide"
            or s1["disposition"] != "REUSE_READY"):
        raise RuntimeError(f"Scenario 1 failed: {s1}")

    p2 = s2["peripherals"]
    if (p2["status"] != "WARN" or p2["rfkill_hard_blocked"] != 1
            or s2["disposition"] != "MANUAL_REVIEW"
            or not any(r["code"] == "PERIPH_RFKILL_HARD" for r in s2["decision"]["reasons"])):
        raise RuntimeError(f"Scenario 2 failed: {s2}")

    p3 = s3["peripherals"]
    corr3 = {f["code"] for f in s3["correlation"]["findings"]}
    if (p3["status"] != "WARN" or p3["init_failed"] != 1
            or "PERIPH_PCIE_LINK_INSTABILITY" not in corr3
            or s3["disposition"] != "MANUAL_REVIEW"
            or not any(r["code"] == "PERIPH_WIFI_INIT_FAIL" for r in s3["decision"]["reasons"])):
        raise RuntimeError(f"Scenario 3 failed: {s3}")

    print("Synthetic peripheral scenarios verified: fw-missing, ready, rfkill, PCIe+Wi-Fi correlation", flush=True)


def run_real_qemu_e1000e(ovmf):
    with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
        folder = Path(tmp)
        usb = folder / "periph-usb.img"
        shutil.copyfile(BUILD / "diagnostics-uefi.img", usb)
        log = BUILD / "periph-real.log"
        with log.open("wb") as f:
            subprocess.run(
                ["qemu-system-x86_64", "-machine", "q35", "-cpu", "max", "-m", "256",
                 "-bios", ovmf, "-device", "qemu-xhci", "-device", "usb-kbd",
                 "-netdev", "hubport,id=n0,hubid=0",
                 "-device", "e1000e,netdev=n0",
                 "-drive", f"if=none,id=usb,file={usb},format=raw",
                 "-device", "usb-storage,drive=usb,bootindex=1",
                 "-blockdev", "driver=null-co,node-name=nv,size=67108864,read-zeroes=on",
                 "-device", "nvme,serial=diagtest,drive=nv",
                 "-display", "none", "-monitor", "none", "-serial", "stdio", "-no-reboot"],
                check=True, timeout=110, stdout=f,
            )
        subprocess.run(["mcopy", "-i", str(usb) + "@@59M", "::/reports/*", tmp], check=True)
        path, = folder.glob("diag-*.json")
        data = json.loads(path.read_text())
        periph = data.get("peripherals")
        if not periph or periph["status"] != "PASS" or periph["eth_ready"] < 1 or periph["gpu_count"] < 1:
            raise RuntimeError(f"Unexpected real QEMU peripherals: {periph}")
        e1000 = [d for d in periph["pci"] if d["category"] == "ethernet" and d["driver"] == "e1000e"]
        if len(e1000) != 1 or e1000[0]["status"] != "PASS" or not e1000[0]["iface"] or not e1000[0]["mac"]:
            raise RuntimeError(f"Expected live e1000e Ethernet binding, got: {periph['pci']}")
        print(f"Real QEMU production image verified: e1000e ({e1000[0]['iface']} {e1000[0]['mac']}), "
              f"gpus={periph['gpu_count']}", flush=True)


if __name__ == "__main__":
    run_synthetic()
    if len(sys.argv) > 1 and sys.argv[1]:
        run_real_qemu_e1000e(sys.argv[1])
