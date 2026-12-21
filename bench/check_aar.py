"""Verify the JVM, Android packaging and exported native ABI of the release AAR."""
import argparse
import hashlib
from pathlib import Path
import subprocess
import tempfile
import zipfile

NATIVE_PATH = "jni/arm64-v8a/librawpipeline.so"


def sha(data):
    return hashlib.sha256(data).hexdigest()


def llvm(tool, *args):
    return subprocess.run([str(tool), *map(str, args)], text=True, encoding="utf-8", check=True,
                          stdout=subprocess.PIPE).stdout


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("release", type=Path)
    parser.add_argument("--llvm", type=Path, required=True)
    parser.add_argument("--serial", action="store_true", help="Allow removal of the compiler's OpenMP reduction lock")
    args = parser.parse_args()
    results = []
    with tempfile.TemporaryDirectory(prefix="raw-aar-abi-") as directory:
        for index, package in enumerate((args.baseline, args.release)):
            print(f"{package.name} {package.stat().st_size} bytes sha256={sha(package.read_bytes())}")
            with zipfile.ZipFile(package) as aar:
                native = Path(directory) / f"pipeline-{index}.so"
                native.write_bytes(aar.read(NATIVE_PATH))
                entries = {x.filename: sha(aar.read(x)) for x in aar.infolist() if x.filename != NATIVE_PATH}
            nm = llvm(args.llvm / "llvm-nm.exe", "-D", "--defined-only", native)
            symbols = {line.split()[-1] for line in nm.splitlines() if line.strip()}
            deps = llvm(args.llvm / "llvm-readelf.exe", "--dynamic", native)
            needed = {line.split("[")[-1].rstrip("]") for line in deps.splitlines() if "(NEEDED)" in line}
            print(f"  Native exported definitions: {len(symbols)}. Dynamic dependencies: {', '.join(sorted(needed))}.")
            print(f"  classes.jar sha256={entries['classes.jar']}")
            print(f"  native sha256={sha(native.read_bytes())}")
            assert "AArch64" in llvm(args.llvm / "llvm-readelf.exe", "--file-header", native)
            results.append((entries, symbols, needed))
    if args.serial:
        compiler_symbol = ".gomp_critical_user_.reduction.var"
        assert compiler_symbol not in results[1][1], "Serial build still exposes an OpenMP reduction lock."
        if compiler_symbol in results[0][1]:
            results[0][1].remove(compiler_symbol)
            print(f"Serial build omits compiler internal symbol {compiler_symbol}.")
    assert results[0] == results[1], "AAR packaging, JVM bytes, dynamic deps or exported ABI differs."
    print("PASS: public native names, shared dependencies and all non-native AAR entries match exactly.")


if __name__ == "__main__":
    main()
