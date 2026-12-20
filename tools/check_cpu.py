"""Run the production CPU menu with USB keyboard input and verify exported evidence."""
from pathlib import Path
import json
import shutil
import subprocess
import sys
import tempfile
import time

BUILD = Path("build")


def check(cpu, isa, cancel=False):
    label = "cancel" if cancel else isa.lower()
    log = BUILD / f"cpu-{label}.log"
    log.write_bytes(b"")
    topology = "4,sockets=1,cores=2,threads=2" if isa == "AVX" else "4,sockets=1,cores=4,threads=1"
    with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
        image = Path(tmp) / "cpu.img"
        shutil.copyfile(BUILD / "diagnostics-uefi.img", image)
        command = ["qemu-system-x86_64", "-machine", "q35", "-cpu", cpu,
                   "-smp", topology, "-m", "256", "-nic", "none",
                   "-bios", sys.argv[1], "-device", "qemu-xhci", "-device", "usb-kbd",
                   "-drive", f"if=none,id=usb,file={image},format=raw",
                   "-device", "usb-storage,drive=usb,bootindex=1", "-display", "none",
                   "-monitor", "stdio", "-serial", f"file:{log}", "-no-reboot"]
        with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.DEVNULL) as vm:
            def wait_for(marker, limit=80):
                end = time.monotonic() + limit
                while vm.poll() is None and time.monotonic() < end:
                    if marker in log.read_text(errors="replace"):
                        return
                    time.sleep(0.1)
                raise RuntimeError(f"{log}: missing {marker}")

            def key(name):
                vm.stdin.write(f"sendkey {name}\n".encode())
                vm.stdin.flush()
                time.sleep(0.4)

            try:
                wait_for("Collect Evidence")
                key("3")
                wait_for("Display: framebuffer")
                time.sleep(3)
                for k in ("down", "ret", "down", "ret"):
                    key(k)
                wait_for("CPU integrity |")
                if cancel:
                    key("q")
                wait_for(" | integrity=")
                time.sleep(0.6)
                key("s")
                wait_for("USB export: VERIFIED", 10)
            finally:
                if vm.poll() is None:
                    vm.terminate()
                    try:
                        vm.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        vm.kill()
        subprocess.run(["mcopy", "-i", str(image) + "@@59M", "::/reports/*", tmp], check=True)
        path, = Path(tmp).glob("diag-*.json")
        data = json.loads(path.read_text())
        info = data["cpu_integrity"]
        rows = info["logical_cpus"]
        if (info["eligible"] != 4 or info["mode"] != "continuous" or info["requested_s"] != 6
                or info["cancelled"] != cancel or info["thermal_stop"]
                or {r["id"] for r in rows} != {0, 1, 2, 3}
                or data["status"]["cpu"] != ("N/A" if cancel else "PASS")
                or info["passed"] != (0 if cancel else 4)):
            raise RuntimeError(info)
        if not cancel and (info["elapsed_ms"] < 6000 or any(
                r["status"] != "PASS" or not r["rounds"] or r["simd"] != isa for r in rows)):
            raise RuntimeError(info)
        print(label, "verified", info["elapsed_ms"], "ms", flush=True)


def fault_test():
    # An external, test-only initramfs replaces /init for this VM exclusively.
    log = BUILD / "cpu-fault.log"
    log.write_bytes(b"")
    cmd = ["qemu-system-x86_64", "-machine", "q35", "-cpu", "max", "-smp", "4",
           "-m", "256", "-nic", "none", "-kernel", str(BUILD / "LINUX.EFI"),
           "-initrd", str(BUILD / "cpu-fault.cpio"), "-append", "console=ttyS0 quiet rdinit=/init",
           "-display", "none", "-monitor", "none", "-serial", f"file:{log}", "-no-reboot"]
    with subprocess.Popen(cmd) as vm:
        try:
            deadline = time.monotonic() + 90
            while vm.poll() is None and time.monotonic() < deadline:
                text = log.read_text(errors="replace")
                if "Diagnostics complete." in text:
                    break
                time.sleep(0.2)
            else:
                raise RuntimeError(f"Fault test timed out: {log}")
        finally:
            if vm.poll() is None:
                vm.terminate()
    for marker in ("Mismatch CPU 2 at ", "integer expected=", "CPU FAIL |", "Disposition: NEEDS_SERVICE"):
        if marker not in text:
            raise RuntimeError(f"{log}: missing {marker}")
    if "Multicore load:" in text:
        raise RuntimeError("Throughput benchmark ran after a confirmed mismatch")
    print("Injected integer mismatch on CPU 2 verified", flush=True)


if __name__ == "__main__":
    fault_test()
    check("max", "AVX2")
    check("SandyBridge,-tsc-deadline", "AVX")
    check("qemu64", "SSE2")
    check("max", "AVX2", cancel=True)
