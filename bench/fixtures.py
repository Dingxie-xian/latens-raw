"""Generate Bayer fixtures crossing the RCD 176-pixel stride with a partial tail."""
import argparse
from array import array
from pathlib import Path
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    for name, cfa, width, height in (
        ("tile-rggb", (0, 1, 1, 2), 371, 195),
        ("tile-bggr", (2, 1, 1, 0), 354, 539),
        ("tile-grbg", (1, 0, 2, 1), 353, 373),
        ("tile-gbrg", (1, 2, 0, 1), 370, 376),
    ):
        path = args.output / name
        path.mkdir(parents=True, exist_ok=True)
        metadata = [
            f"{width} {height} 640 1023", " ".join(map(str, cfa)), "64 63 66 65", "2.25 1.0 1.7", "3 2",
            " ".join(f"{1+(i%9)*0.043:.3f}" for i in range(24)),
            "1.6 -0.5 -0.1 -0.15 1.3 -0.15 0.02 -0.62 1.6",
        ]
        bytes_out = array("H", (
            1023 if (x // 23 + y // 29) % 5 == 0 and cfa[2 * (y & 1) + (x & 1)] == 0
            else 72 + (x * 41 + y * 17 + (x * y) % 41) % 940
            for y in range(height) for x in range(width)
        ))
        if sys.byteorder != "little":
            bytes_out.byteswap()
        (path / "frame.raw16").write_bytes(bytes_out.tobytes())
        (path / "meta.txt").write_text("\n".join(metadata) + "\n", encoding="ascii")


if __name__ == "__main__":
    main()
