"""Capture a focused Perfetto trace while replaying the specified native build."""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import time

from measure import DEVICE_DIR, Device, checked_name


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    parser.add_argument("--adb", type=Path, required=True)
    parser.add_argument("--serial", required=True)
    parser.add_argument("--recorder", type=Path, required=True)
    parser.add_argument("--processor", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--scene", default="normal")
    parser.add_argument("--backend", type=int, required=True)
    parser.add_argument("--threads", type=int, default=0)
    args = parser.parse_args()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    name = checked_name(args.output.name.removesuffix(".pftrace"))
    device = Device(args.adb, args.serial)
    device.deploy(name, args.executable, executable=True)
    env = dict(os.environ, PATH=str(args.adb.parent) + os.pathsep + os.environ.get("PATH", ""))
    trace_command = [
        sys.executable, str(args.recorder), "--serial", args.serial, "-n", "-t", "13s",
        "-b", "24mb", "-a", "*", "sched", "freq", "idle", "gfx",
        "-o", str(args.output),
    ]
    with args.output.with_suffix(".recorder.txt").open("w", encoding="utf-8") as log:
        trace = subprocess.Popen(trace_command, env=env, stdout=log, stderr=subprocess.STDOUT)
        try:
            time.sleep(2.0)
            workers = f"OMP_THREAD_LIMIT={args.threads} OMP_NUM_THREADS={args.threads} " if args.threads else ""
            rows = device.shell(f"{workers}{DEVICE_DIR}/{name} {DEVICE_DIR}/{checked_name(args.scene)} 12 {args.backend}")
            args.output.with_suffix(".csv").write_text(rows, encoding="utf-8")
            if trace.wait(timeout=25) or not args.output.is_file():
                raise RuntimeError(f"Trace capture failed. See {args.output.with_suffix('.recorder.txt')}")
        finally:
            if trace.poll() is None:
                trace.terminate()
                trace.wait(timeout=10)
    sql = Path(__file__).with_name("trace.sql")
    traced = subprocess.run(
        [sys.executable, str(args.processor), "--no-agent", "query", str(args.output), "-f", str(sql)],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding="utf-8", check=False,
    )
    args.output.with_suffix(".sql.txt").write_text(traced.stdout, encoding="utf-8")
    if traced.returncode:
        raise RuntimeError(traced.stdout)


if __name__ == "__main__":
    main()
