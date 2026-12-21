"""Replay fixed Bayer fixtures. All summaries use per-process warm runs."""
import argparse
import csv
import hashlib
import io
import json
from pathlib import Path
import re
import statistics
import subprocess
import time

DEVICE_DIR = "/data/local/tmp/flash_raw_v020"
NAME = re.compile(r"^[a-zA-Z0-9_-]+$")


def checked_name(name):
    if not NAME.fullmatch(name):
        raise ValueError(f"Invalid fixture/build name {name!r}")
    return name


class Device:
    def __init__(self, adb, serial):
        self.command = [str(adb), "-s", serial]

    def run(self, *arguments, timeout=100):
        process = subprocess.run(
            self.command + list(arguments), stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            encoding="utf-8", errors="replace", timeout=timeout,
        )
        if process.returncode:
            raise RuntimeError(f"{arguments}: {process.stderr.strip()}\n{process.stdout[-2000:]}")
        return process.stdout

    def shell(self, command, timeout=100):
        return self.run("shell", command, timeout=timeout)

    def deploy(self, name, local, executable=False):
        checked_name(name)
        self.run("push", str(local), f"{DEVICE_DIR}/{name}")
        if executable:
            self.shell(f"chmod 755 {DEVICE_DIR}/{name}")

    def temperature(self):
        battery = self.shell("dumpsys battery")
        thermal = self.shell("dumpsys thermalservice")
        charge = re.search(r"temperature: (\d+)", battery)
        status = re.search(r"Thermal Status: (\d+)", thermal)
        return {
            "batteryC": float(charge.group(1)) / 10 if charge else None,
            "thermalStatus": int(status.group(1)) if status else None,
        }


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def samples(device, name, scene, backend, runs, workers, policy, dump=None, extra_env=()):
    env = list(extra_env)
    if workers:
        env.extend([f"OMP_THREAD_LIMIT={workers}", f"OMP_NUM_THREADS={workers}"])
    if policy:
        env.append(f"OMP_WAIT_POLICY={policy}")
    args = env + [f"{DEVICE_DIR}/{name}", f"{DEVICE_DIR}/{scene}", str(runs), str(backend)]
    if dump:
        args.append(dump)
    results = list(csv.DictReader(io.StringIO(device.shell(" ".join(args)))))
    if len(results) != runs or any(x["backend"] != str(1 if backend == 3 else backend) for x in results):
        raise RuntimeError(f"Unexpected rows or backend in {name}, {scene}, {backend}: {results[:3]}")
    return results


def summarize(rows):
    result = {}
    for key in rows[0]:
        if not key.endswith(("_ms", "_kib")):
            continue
        numbers = [float(row[key]) for row in rows if row.get(key) and float(row[key]) >= 0]
        if not numbers:
            continue
        result[key] = {
            "median": round(statistics.median(numbers), 6),
            "p90": round(statistics.quantiles(numbers, n=10, method="inclusive")[8], 6) if len(numbers) > 1 else numbers[0],
            "max": max(numbers),
        }
    return result


def write_rows(path, rows):
    with path.open("w", encoding="utf-8", newline="") as file:
        columns = dict.fromkeys(key for row in rows for key in row)
        writer = csv.DictWriter(file, fieldnames=columns)
        writer.writeheader()
        writer.writerows(rows)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", nargs="+", metavar="NAME=EXECUTABLE")
    parser.add_argument("--adb", type=Path, required=True)
    parser.add_argument("--serial", required=True)
    parser.add_argument("--fixtures", type=Path)
    parser.add_argument("--scenes", nargs="+", default=("normal", "portrait", "extreme"))
    parser.add_argument("--backends", nargs="+", type=int, default=(0, 1, 4))
    parser.add_argument("--threads", nargs="+", type=int, default=(0,))
    parser.add_argument("--policy", choices=("ACTIVE", "PASSIVE"))
    parser.add_argument("--runs", type=int, default=10)
    parser.add_argument("--blocks", type=int, default=2)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--parity", action="store_true")
    parser.add_argument("--no-shading", action="store_true")
    parser.add_argument("--no-highlights", action="store_true")
    parser.add_argument("--rest-ms", type=int, default=40)
    args = parser.parse_args()
    if args.runs < 3 or args.blocks < 1 or args.rest_ms < 0:
        parser.error("Use at least three samples per block and at least one block.")
    env = []
    if args.no_shading:
        env.append("RAW_BENCH_NO_SHADING=1")
    if args.no_highlights:
        env.append("RAW_BENCH_NO_HIGHLIGHTS=1")
    if args.rest_ms != 40:
        env.append(f"RAW_BENCH_REST_MS={args.rest_ms}")
    args.output.mkdir(parents=True, exist_ok=True)
    phone = Device(args.adb, args.serial)
    builds = dict(spec.split("=", 1) for spec in args.build)
    phone.shell(f"mkdir -p {DEVICE_DIR}")
    manifest = {
        "device": phone.shell("getprop ro.product.model").strip(),
        "android": phone.shell("getprop ro.build.version.release").strip(),
        "soc": phone.shell("getprop ro.soc.model").strip(),
        "fixtures": {},
        "builds": {},
        "blocks": args.blocks, "runsPerBlock": args.runs, "discardPerBlock": 2,
        "waitPolicy": args.policy, "restMs": args.rest_ms, "temperatures": [],
        "highlights": not args.no_highlights, "lensShading": not args.no_shading,
    }
    if args.fixtures:
        for scene in args.scenes:
            local = args.fixtures / checked_name(scene)
            phone.shell(f"mkdir -p {DEVICE_DIR}/{scene}")
            hashes = {}
            for name in ("meta.txt", "frame.raw16"):
                phone.run("push", str(local / name), f"{DEVICE_DIR}/{scene}/{name}")
                hashes[name] = sha256(local / name)
            manifest["fixtures"][scene] = hashes
    for name, path in builds.items():
        local = Path(path)
        phone.deploy(name, local, executable=True)
        manifest["builds"][name] = sha256(local)

    if args.parity:
        results = []
        for scene in args.scenes:
            for backend in args.backends:
                for workers in args.threads:
                    for name in builds:
                        path = f"{DEVICE_DIR}/parity.rgb"
                        try:
                            run = samples(phone, name, checked_name(scene), backend, 1, workers, args.policy, path, env)[0]
                            digest = phone.shell(f"sha256sum {path}").split()[0]
                            length = int(phone.shell(f"stat -c %s {path}").strip())
                            results.append({
                                "scene": scene, "backend": backend, "workers": workers,
                                "build": name, "saturated": run["saturated"], "bytes": length, "sha256": digest,
                            })
                        finally:
                            phone.shell(f"rm -f {path}")
        write_rows(args.output / "parity.csv", results)
        reference = {}
        for row in results:
            key = row["scene"], row["backend"]
            signature = row["saturated"], row["bytes"], row["sha256"]
            if reference.setdefault(key, signature) != signature:
                raise RuntimeError(f"Image mismatch: {row}")
    else:
        rows = []
        for scene_index, scene in enumerate(args.scenes):
            for backend in args.backends:
                for block in range(args.blocks):
                    order = [(name, workers) for name in builds for workers in args.threads]
                    if (scene_index + block) % 2:
                        order.reverse()
                    for name, workers in order:
                        group = samples(phone, name, checked_name(scene), backend, args.runs, workers, args.policy, extra_env=env)
                        rows.extend({"build": name, "workers_limit": workers, "block": block, **row} for row in group)
                        print(
                            f"{scene} {backend} {name} threads_limit={workers} block={block} "
                            f"{statistics.median(float(row['wall_ms']) for row in group[2:]):.1f} ms",
                            flush=True,
                        )
                        write_rows(args.output / "runs.csv", rows)
                        time.sleep(0.20)
                    manifest["temperatures"].append({
                        "scene": scene, "backend": backend, "block": block, **phone.temperature(),
                    })
        totals = {}
        for row in rows:
            key = f"{row['scene']}/{row['backend']}/{row['build']}/{row['workers_limit']}"
            totals.setdefault(key, []).append(row)
        report = {
            key: {
                "warmCount": sum(int(x["run"]) >= 2 for x in group),
                "warm": summarize([x for x in group if int(x["run"]) >= 2]),
                "first": summarize([x for x in group if int(x["run"]) == 0]),
            }
            for key, group in totals.items()
        }
        (args.output / "summary.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    metadata = "parity-run-info.json" if args.parity else "run-info.json"
    (args.output / metadata).write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
