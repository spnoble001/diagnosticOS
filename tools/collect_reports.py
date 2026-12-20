#!/usr/bin/env python3
"""Collect DiagnosticsOS JSON reports from the USB DIAGREP/reports directory.

Modes:
  --matrix       Print a Markdown Hardware Compatibility Matrix for 1.0 validation.
  --calibration  Emit raw calibration TSV rows compatible with tools/mkprofiles.py.
"""

import glob
from collections import defaultdict
from statistics import median
import json
import os
import sys


def load_reports(paths):
    items = []
    for p in paths:
        if os.path.isdir(p):
            files = sorted(glob.glob(os.path.join(p, "diag-*.json")))
        else:
            files = [p]
        for fp in files:
            with open(fp, "r", encoding="utf-8") as f:
                items.append((os.path.basename(fp), json.load(f)))
    return items


def emit_matrix(reports):
    print("| Vendor | Model | BIOS | CPU | Storage | Battery | Thermal | PCIe | Interactive | Disposition | Confidence |")
    print("| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |")
    for _, r in reports:
        st = r.get("status", {})
        inter = r.get("interactive", {}).get("status", "N/A")
        conf = r.get("decision", {}).get("confidence", "N/A")
        print(f"| {r.get('vendor','N/A')} | {r.get('model','N/A')} | {r.get('bios','N/A')} | "
              f"{r.get('cpu_model','N/A')} | {st.get('storage','N/A')} | "
              f"{st.get('battery','N/A')} | {st.get('thermal','N/A')} | "
              f"{st.get('pcie','N/A')} | {inter} | {r.get('disposition','N/A')} | {conf} |")


def emit_calibration(reports, provenance):
    print("profile_id\tbench_version\tcpu_substr\tvendor_substr\tboard_substr\t"
          "ac_state\tworkers\tduration_s\tprovenance\tsustained_rate\tretention_pct")
    devices = defaultdict(list)
    for _, r in reports:
        b = r.get("benchmark", {})
        st = r.get("status", {})
        serial = str(r.get("serial", "")).strip().casefold()
        if serial in ("", "n/a", "none", "unknown", "default string", "to be filled by o.e.m."):
            continue
        if r.get("disposition") != "REUSE_READY" or any(
                st.get(k) != "PASS" for k in ("cpu", "memory", "storage", "thermal")):
            continue
        dec = r.get("decision")
        if isinstance(dec, dict) and dec.get("calibration_eligible") is False:
            continue
        if not b.get("completed") or b.get("abort_reason") or not b.get("has_temp_sensor"):
            continue
        trace = r.get("telemetry")
        if b.get("version") == "diag-mc-v2":
            required = ("ac_gap", "power_warning", "cancelled", "aborted", "incomplete",
                        "missing_cpu_temperature")
            if (not isinstance(trace, dict) or trace.get("ac_changes") != 0
                    or any(trace.get(k) is not False for k in required)):
                continue
        if isinstance(trace, dict) and any(
                trace.get(k) for k in ("ac_changes", "ac_gap", "power_warning", "cancelled", "aborted", "incomplete")):
            continue
        duration = b.get("duration_s", 0)
        if not (6 <= duration <= 300 and duration == b.get("requested_s")
                and 1 <= b.get("workers", 0) <= 64 and b.get("version")
                and b.get("elapsed_ms", 0) >= duration * 1000
                and 0 < b.get("peak_temp_mc", 0) < 98000):
            continue
        if any(r.get(k, "") in ("", "N/A", "*") for k in ("model", "board", "vendor", "cpu_model")):
            continue
        if not b.get("sustained_rate") or not b.get("has_retention"):
            continue
        vendor = r.get("vendor", "*")
        model = r.get("model", "unknown").replace(" ", "-").lower()
        ac = b.get("ac_state", "unknown")
        if ac not in ("ac", "battery"):
            continue
        pid = f"{vendor.lower()}-{model}-{ac}"
        key = (
            pid,
            b.get("version", "diag-mc-v1"),
            r.get("cpu_model", ""),
            vendor,
            r.get("board", "*"),
            ac,
            b.get("workers", 0),
            b.get("duration_s", 0),
            provenance,
        )
        devices[key, serial].append((b["sustained_rate"], b["retention_pct"]))
    # Give each physical unit one vote per comparable configuration.
    for (key, _), runs in sorted(devices.items()):
        values = [round(median(col)) for col in zip(*runs)]
        print("\t".join(map(str, (*key, *values))))


def main():
    if len(sys.argv) < 3 or sys.argv[1] not in ("--matrix", "--calibration"):
        sys.stderr.write("Usage: collect_reports.py (--matrix | --calibration) <dir-or-json...>\n")
        return 2
    mode = sys.argv[1]
    reports = load_reports(sys.argv[2:])
    if not reports:
        sys.stderr.write("No diag-*.json files found.\n")
        return 1
    if mode == "--matrix":
        emit_matrix(reports)
    else:
        emit_calibration(reports, "physical-usb-2026")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
