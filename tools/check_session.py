"""Boot disposable USB copies. Check the actual TXT and JSON from both stages."""
import concurrent.futures
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

BUILD = Path("build")


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def check(case):
    mode, verdict, evidence, combined, disposition = case
    log = BUILD / f"session-{mode}.log"
    with tempfile.TemporaryDirectory(dir=BUILD) as folder:
        directory = Path(folder)
        image = directory / "session.img"
        shutil.copyfile(BUILD / "diagnostics-uefi.img", image)
        esp, reports = str(image) + "@@1M", str(image) + "@@59M"

        def copy_in(volume, target, data):
            subprocess.run(["mcopy", "-o", "-i", volume, "-", target],
                           input=data, check=True)

        # An older valid-looking failure must never be selected by recency.
        copy_in(reports, "::/reports/memtest-001.json",
                b'{"session_id":"previous","verdict":"FAIL"}')
        if mode != "production":
            copy_in(esp, "::/EFI/BOOT/BOOTX64.EFI", (BUILD / "BOOTX64_TEST.EFI").read_bytes())
            copy_in(esp, "::/EFI/DIAGOS/MEMTEST.CFG", f"mode={mode}\n".encode())

        cmd = ["qemu-system-x86_64", "-machine", "q35", "-cpu", "max",
               "-m", "5120" if mode == "inject_high" else "256",
               "-nic", "none", "-bios", sys.argv[1], "-device", "qemu-xhci",
               "-device", "usb-kbd", "-drive", f"if=none,id=usb,file={image},format=raw",
               "-device", "usb-storage,drive=usb,bootindex=1", "-display", "none",
               "-monitor", "stdio", "-serial", f"file:{log}", "-no-reboot"]
        log.write_bytes(b"")
        with subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.DEVNULL) as vm:
            try:
                deadline = time.monotonic() + 240
                key_sent = False
                while time.monotonic() < deadline:
                    text = log.read_text(errors="replace")
                    if "Diagnostics complete. Automatic power off" in text:
                        break
                    require(vm.poll() is None, f"Unexpected exit: {log}")
                    if not key_sent and mode == "production" and "Collect Evidence" in text:
                        vm.stdin.write(b"sendkey 2\n")
                        vm.stdin.flush()
                        key_sent = True
                    elif not key_sent and "UEFI_MEMTEST HALT:" in text:
                        require(verdict != "PASS", f"Unexpected UEFI halt: {log}")
                        vm.stdin.write(b"sendkey l\n")
                        vm.stdin.flush()
                        key_sent = True
                    time.sleep(0.2)
                else:
                    raise RuntimeError(f"Boot timed out: {log}")
                require(verdict == "PASS" or key_sent, f"Missing manual override: {log}")
            finally:
                if vm.poll() is None:
                    vm.terminate()
                    try:
                        vm.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        vm.kill()

        subprocess.run(["mcopy", "-i", reports, "::/reports/*", str(directory) + "/"], check=True)
        uefi = json.loads((directory / "memtest-002.json").read_text())
        linux_path, = directory.glob("diag-*.json")
        linux = json.loads(linux_path.read_text())
        mem = linux["uefi_memory"]
        sid = linux["session_id"]
        require(len(sid) == 32 and sid == uefi["session_id"] and f"UEFI session: {sid}" in text,
                f"Session ID mismatch: {log}")
        for path in (directory / "memtest-002.txt", linux_path.with_suffix(".txt")):
            require(f"Session: {sid}" in path.read_text(), str(path))
        require(mem["report"] == "memtest-002.json" and mem["evidence"] == evidence
                and mem["verdict"] == uefi["verdict"] == verdict
                and mem["tested_bytes"] == uefi["unique_tested_bytes"]
                and mem["eligible_bytes"] == uefi["initial_eligible_bytes"]
                and mem["errors"] == uefi["total_errors"]
                and mem["passes"] == uefi["completed_passes"], f"Evidence mismatch: {log}")
        require(linux["linux_memory"] == "PASS" and linux["combined_memory"] == combined
                and linux["disposition"] == disposition
                and linux["status"]["memory"] == ("N/A" if combined == "INCOMPLETE" else combined),
                f"Verdict mismatch: {log}")
        if mode == "production":
            require(mem["passes"] == 2 and uefi["policy"] == "CollectEvidence", str(log))
        print(mode, sid, combined, disposition, flush=True)
        return sid


if __name__ == "__main__":
    cases = [
        ("inject_high", "FAIL", "VERIFIED", "FAIL", "NEEDS_SERVICE"),
        ("sim_interrupt", "INCOMPLETE", "VERIFIED", "INCOMPLETE", "MANUAL_REVIEW"),
        ("bad_crc", "PASS", "UNVERIFIED", "INCOMPLETE", "MANUAL_REVIEW"),
        ("production", "PASS", "VERIFIED", "PASS", "MANUAL_REVIEW"),
    ]
    with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
        require(len(set(pool.map(check, cases))) == len(cases), "Duplicate session ID")
