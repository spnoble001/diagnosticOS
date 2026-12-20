"""Exercise production storage menu on disposable writable raw disks."""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

BUILD = Path("build")
MIB = 1024 ** 2


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def run(cancel):
    label = "cancel" if cancel else "extended"
    log = BUILD / f"storage-{label}.log"
    log.write_bytes(b"")
    with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
        folder = Path(tmp)
        usb = folder / "usb.img"
        shutil.copyfile(BUILD / "diagnostics-uefi.img", usb)
        args = ["qemu-system-x86_64", "-machine", "q35", "-cpu", "max", "-m", "256",
                "-bios", sys.argv[1], "-nic", "none", "-device", "qemu-xhci", "-device", "usb-kbd",
                "-display", "none", "-serial", f"file:{log}", "-monitor", "stdio", "-no-reboot",
                "-drive", f"if=none,id=usb,file={usb},format=raw",
                "-device", "usb-storage,drive=usb,bootindex=1"]
        hashes = {}
        disks = [
            ("sd", 320, "ide-hd,bus=ide.0"),
            ("nv", 64, "nvme,serial=DIAGTEST"),
            ("bad", 32, "nvme,serial=PROTECT,smart_critical_warning=4"),
        ]
        if not cancel:
            disks.append(("eio", 64, "nvme,serial=READERROR"))
        for ident, size, driver in disks:
            path = folder / (ident + ".raw")
            with path.open("wb") as disk:
                disk.truncate(size * MIB)
                for off in range(1, size, 4):
                    disk.seek(off * MIB)
                    disk.write(b"diagnostics-secret" * 512)
            hashes[path] = digest(path)
            throttle = ",bps_rd=33554432" if cancel and ident == "sd" else ""
            backend = str(path)
            if ident == "eio":
                config = folder / "read-error.conf"
                config.write_text('[inject-error]\nevent = "read_aio"\nsector = "32768"\nerrno = "5"\n')
                backend = f"blkdebug:{config}:{path}"
            args += ["-drive", f"if=none,id={ident},file={backend},format=raw{throttle}",
                     "-device", f"{driver},drive={ident}"]
        with subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.DEVNULL) as vm:
            def wait(marker):
                deadline = time.monotonic() + 90
                while vm.poll() is None and time.monotonic() < deadline:
                    if marker in log.read_text(errors="replace"):
                        return
                    time.sleep(.1)
                raise RuntimeError(f"{log}: missing {marker}")

            def key(name):
                vm.stdin.write(f"sendkey {name}\n".encode())
                vm.stdin.flush()
                time.sleep(.45)

            try:
                wait("Collect Evidence")
                key("3")
                wait("Display: framebuffer")
                time.sleep(3)
                for k in ("down", "ret", "down", "down", "down", "right", "ret"):
                    key(k)
                wait("Extended read")
                if cancel:
                    key("q")
                wait("Combined RAM:")
                time.sleep(.5)
                key("s")
                wait("USB export: VERIFIED")
            finally:
                if vm.poll() is None:
                    vm.terminate()
                    vm.wait(timeout=10)
        for path, expected in hashes.items():
            if digest(path) != expected:
                raise RuntimeError(f"Modified disk: {path}")
        subprocess.run(["mcopy", "-i", str(usb) + "@@59M", "::/reports/*", tmp], check=True)
        path, = folder.glob("diag-*.json")
        if any(b"diagnostics-secret" in p.read_bytes() for p in folder.glob("diag-*")):
            raise RuntimeError("Disk content leaked into exported report")
        data = json.loads(path.read_text())
        info = data["storage_integrity"]
        devices = info["devices"]
        if info["mode"] != "extended" or len(devices) != len(disks) or data["status"]["storage"] != "FAIL":
            raise RuntimeError(info)
        protected, = [d for d in devices if d["before"]["critical"] == 4]
        if protected["reason"] != "protection" or protected["read_bytes"] or protected["target_bytes"]:
            raise RuntimeError(protected)
        if not cancel:
            fault, = [d for d in devices if d["reason"] in ("read_error", "short_read")]
            if fault["status"] != "FAIL" or fault["completed"] != 4 or fault["last_offset"] != 16*MIB:
                raise RuntimeError(fault)
        for d in devices:
            if d == protected or (not cancel and d == fault):
                continue
            if cancel:
                if d["reason"] != "cancelled" or d["status"] != "N/A" or d["read_bytes"] >= 320 * MIB:
                    raise RuntimeError(d)
            elif (d["status"] != "PASS" or d["read_bytes"] != d["capacity_bytes"]
                  or d["read_bytes"] not in (320*MIB, 64*MIB) or d["after"]["status"] != "PASS"):
                raise RuntimeError(d)
        print(label, "verified, critical NVMe skipped, all disk hashes unchanged", flush=True)


if __name__ == "__main__":
    run(False)
    run(True)
