"""Run the standalone Camera2 smoke probe and return the phone to sleep."""
import argparse
import csv
import json
import os
from pathlib import Path
import re
import statistics
import subprocess
import sys
import time

from measure import Device

PACKAGE = "app.flash.rawv020.probe"
COMPONENT = PACKAGE + "/app.flash.filprobe.ProbeActivity"
TAG = "FlashRawV020"


def rows_from_log(log):
    rows = []
    for line in log.splitlines():
        if "FIL run=" in line:
            rows.append(dict(re.findall(r"(\w+)=([^\s]+)", line)))
    return rows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--adb", type=Path, required=True)
    parser.add_argument("--serial", required=True)
    parser.add_argument("--apk", type=Path, required=True)
    parser.add_argument("--runs", type=int, default=8)
    parser.add_argument("--backend", choices=("AUTO", "CPU", "VULKAN_RAW", "VULKAN"), default="AUTO")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--keep-probe", action="store_true")
    parser.add_argument("--recorder", type=Path)
    args = parser.parse_args()
    out = args.output
    out.mkdir(parents=True, exist_ok=True)
    phone = Device(args.adb, args.serial)
    marker = "V020_TEST_" + str(time.time_ns())
    installed = False
    trace = None
    trace_log = None
    try:
        phone.run("install", "-r", "-g", str(args.apk), timeout=45)
        installed = True
        phone.shell(f"am force-stop {PACKAGE}")
        phone.shell("input keyevent KEYCODE_WAKEUP")
        phone.shell("wm dismiss-keyguard")
        phone.shell(f"log -t {TAG} '{marker}'")
        if args.recorder:
            env = dict(os.environ, PATH=str(args.adb.parent) + os.pathsep + os.environ.get("PATH", ""))
            trace_log = (out / "recorder.txt").open("w", encoding="utf-8")
            trace = subprocess.Popen([
                sys.executable, str(args.recorder), "--serial", args.serial, "-n", "-t", "16s",
                "-b", "24mb", "-a", PACKAGE, "sched", "freq", "idle", "camera",
                "-o", str(out / "live.pftrace"),
            ], env=env, stdout=trace_log, stderr=subprocess.STDOUT)
            time.sleep(2.0)
        launched = phone.shell(
            f"am start -W -n {COMPONENT} --ei runs {args.runs} --es backend {args.backend}", timeout=30,
        )
        (out / "launch.txt").write_text(launched, encoding="utf-8")
        grant = f"pm grant --user 0 {PACKAGE} android.permission.CAMERA"
        try:
            phone.shell(grant)
        except RuntimeError:
            phone.shell(f"su -c '{grant}'")
        deadline = time.monotonic() + 35
        logs = ""
        while time.monotonic() < deadline:
            all_logs = phone.run("logcat", "-d", "-s", TAG + ":V", "*:S")
            logs = all_logs.split(marker, 1)[1] if marker in all_logs else ""
            if "DONE" in logs or "FAILED" in logs:
                break
            time.sleep(0.5)
        (out / "live.txt").write_text(logs, encoding="utf-8")
        rows = rows_from_log(logs)
        if len(rows) != args.runs or "DONE" not in logs:
            raise RuntimeError(f"Camera2 did not return {args.runs} frames. See {out / 'live.txt'}")
        with (out / "frames.csv").open("w", encoding="utf-8", newline="") as stream:
            writer = csv.DictWriter(stream, fieldnames=rows[0])
            writer.writeheader()
            writer.writerows(rows)
        warm = rows[1:] if len(rows) > 1 else rows
        summary = {
            "first": rows[0],
            "steadyMedians": {
                key: statistics.median(float(row[key]) for row in warm)
                for key in ("capture_ms", "process_ms", "native_ms", "total_ms", "denoise_ms")
            },
            "warmCount": len(warm), "requested": args.backend,
            "actual": sorted(set(row["backend"] for row in rows)),
        }
        (out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
        print(json.dumps(summary, ensure_ascii=False), flush=True)
    finally:
        try:
            if trace:
                try:
                    if trace.wait(timeout=24):
                        print("Perfetto recorder failed. See recorder.txt.", file=sys.stderr)
                except subprocess.TimeoutExpired:
                    trace.terminate()
                    trace.wait(timeout=5)
        finally:
            if trace_log:
                trace_log.close()
            try:
                if installed:
                    phone.shell(f"am force-stop {PACKAGE}")
                    if not args.keep_probe:
                        phone.run("uninstall", PACKAGE)
            finally:
                phone.shell("input keyevent KEYCODE_SLEEP")
        for _ in range(6):
            power = phone.shell("dumpsys power")
            display = phone.shell("dumpsys display")
            state = [
                line.strip() for line in (power + display).splitlines()
                if any(key in line for key in ("mWakefulness=", "mScreenState=", "mDisplayState="))
            ]
            if "mWakefulness=Asleep" in state:
                break
            time.sleep(0.2)
        (out / "screen.txt").write_text("\n".join(state) + "\n", encoding="utf-8")
        print("\n".join(state), flush=True)


if __name__ == "__main__":
    main()
