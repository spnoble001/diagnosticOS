"""Validate Interactive Hardware Checks end-to-end through the production UI in QEMU."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

BUILD = Path("build")


def main():
    ovmf = sys.argv[1]
    with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
        folder = Path(tmp)
        usb = folder / "interactive-usb.img"
        shutil.copyfile(BUILD / "diagnostics-uefi.img", usb)
        log = BUILD / "interactive-smoke.log"
        log.write_bytes(b"")

        cmd = [
            "qemu-system-x86_64", "-machine", "q35", "-cpu", "max", "-m", "256",
            "-nic", "none", "-bios", ovmf,
            "-device", "qemu-xhci", "-device", "usb-kbd", "-device", "usb-mouse",
            "-drive", f"if=none,id=usb,file={usb},format=raw",
            "-device", "usb-storage,drive=usb,bootindex=1",
            "-display", "none", "-monitor", "stdio",
            "-serial", f"file:{log}", "-no-reboot",
        ]

        with subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.DEVNULL,
                              stderr=subprocess.DEVNULL) as vm:
            def wait_for(marker, timeout=45):
                deadline = time.monotonic() + timeout
                while time.monotonic() < deadline:
                    if marker in log.read_text(errors="replace"):
                        return
                    time.sleep(0.15)
                raise RuntimeError(f"Timed out waiting for {marker!r} in {log}")

            def mon(line, pause=0.25):
                vm.stdin.write((line + "\n").encode())
                vm.stdin.flush()
                time.sleep(pause)

            def key(name, pause=0.25):
                mon(f"sendkey {name}", pause)

            try:
                wait_for("Display: framebuffer")
                time.sleep(0.6)
                # Home -> General -> Interactive checks (index 6)
                key("down")
                key("ret")
                for _ in range(6):
                    key("down", 0.15)
                key("ret", 0.5)

                # 1/5 Display: start -> Red -> Green -> Blue -> Pass
                key("ret", 0.35)
                key("spc", 0.25)
                key("spc", 0.25)
                key("p", 0.5)

                # 2/5 Keyboard (real evdev): press 4 keys -> F10 -> Pass
                for k in ("a", "s", "d", "spc"):
                    key(k, 0.18)
                key("f10", 0.45)
                key("p", 0.5)

                # 3/5 Touchpad / Mouse (real evdev): move + left click -> Pass
                mon("mouse_move 40 20", 0.25)
                mon("mouse_button 1", 0.2)
                mon("mouse_button 0", 0.25)
                key("p", 0.5)

                # 4/5 USB / USB-C Ports -> Pass
                key("p", 0.5)

                # 5/5 Webcam (absent in QEMU) -> Skip
                key("s", 0.5)

                wait_for("Interactive summary:")
                time.sleep(0.6)
                key("s", 0.3)
                wait_for("USB export: VERIFIED", 15)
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
        inter = data.get("interactive")
        if (not inter or inter["passed"] != 4 or inter["failed"] != 0 or inter["skipped"] != 1
                or inter["display"]["status"] != "PASS"
                or not inter["display"]["framebuffer"]
                or inter["display"]["patterns"] < 3
                or inter["keyboard"]["status"] != "PASS"
                or not inter["keyboard"]["evdev"]
                or inter["keyboard"]["keys_tested"] < 4
                or inter["pointer"]["status"] != "PASS"
                or not inter["pointer"]["moved"]
                or not inter["pointer"]["left"]
                or inter["ports"]["status"] != "PASS"
                or inter["camera"]["status"] != "N/A"
                or inter["camera"]["found"]):
            raise RuntimeError(f"Unexpected interactive QEMU report: {inter}")
        print(f"QEMU interactive checks verified: display({inter['display']['patterns']} patterns, fb), "
              f"kbd({inter['keyboard']['keys_tested']} evdev keys), pointer(move+click), ports, camera(skip)",
              flush=True)


if __name__ == "__main__":
    main()
