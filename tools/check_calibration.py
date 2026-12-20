"""Exercise the JSON to profile pipeline with synthetic lab reports."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

tools = Path(__file__).resolve().parent
with tempfile.TemporaryDirectory() as tmp:
    folder = Path(tmp)
    def generate():
        raw = subprocess.check_output([sys.executable, tools/"collect_reports.py",
                                       "--calibration", folder], text=True)
        (folder/"raw.tsv").write_text(raw)
        result = subprocess.check_output([sys.executable, tools/"mkprofiles.py",
                                          folder/"raw.tsv"], text=True)
        return [row.split("\t") for row in result.splitlines() if not row.startswith("#")]

    def sample(i, serial, failure=False, changes=0, null_trace=False, cal_eligible=True):
        status = dict(cpu="PASS", memory="PASS", storage="PASS", thermal="FAIL" if failure else "PASS")
        bench = dict(ac_state="ac", version="diag-mc-v2", workers=8, duration_s=8,
                     elapsed_ms=8001, requested_s=8, completed=True, has_temp_sensor=True,
                     peak_temp_mc=78000, sustained_rate=5000, retention_pct=95, has_retention=True)
        telemetry = None if null_trace else dict(
            ac_changes=changes, ac_gap=False, power_warning=False,
            cancelled=False, aborted=False, incomplete=False,
            missing_cpu_temperature=False)
        report = dict(vendor="Example", model="Lab", board="Test", cpu_model="Example CPU",
                      serial=serial, status=status, benchmark=bench,
                      telemetry=telemetry,
                      decision=dict(calibration_eligible=cal_eligible),
                      disposition="NEEDS_SERVICE" if failure else "REUSE_READY")
        (folder/f"diag-{i}.json").write_text(json.dumps(report))

    for n in range(5):
        sample(n, "duplicate")
        sample(n+5, f"bad{n}", True)
        sample(n+20, f"changed{n}", changes=2)
    sample(98, "ineligible", cal_eligible=False)
    sample(99, "nulltrace", null_trace=True)
    assert not generate()
    for n in range(4):
        sample(10+n, f"unit{n}")
    rows = generate()
    assert len(rows) == 1 and rows[0][8] == "5"
    print("Calibration: five distinct eligible systems, duplicates collapsed, failures and AC transitions excluded")
