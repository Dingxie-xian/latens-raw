"""Compare and render saved little-endian RGB32F for visual review."""
import argparse
import json
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont


def read(path, width, height):
    if path.stat().st_size != width * height * 3 * 4:
        raise ValueError(f"Incorrect RGB32F byte count in {path}")
    return np.memmap(path, mode="r", dtype="<f4", shape=(height, width, 3))


def display(rgb):
    # This display-only preview is downstream of the verified linear output.
    sample = np.maximum(np.asarray(rgb[::4, ::4, :]), 0)
    compressed = sample / (1 + sample)
    encoded = np.where(
        compressed <= 0.0031308, 12.92 * compressed, 1.055 * compressed ** (1 / 2.4) - 0.055,
    )
    image = Image.fromarray(np.rint(encoded * 255).astype(np.uint8))
    return image.resize((624, 468), Image.Resampling.LANCZOS)


def statistics(rgb):
    return {
        "values": rgb.size,
        "minimum": float(np.min(rgb)),
        "maximum": float(np.max(rgb)),
        "negative": int(np.count_nonzero(rgb < 0)),
        "aboveOne": int(np.count_nonzero(rgb > 1)),
        "nonfinite": int(np.count_nonzero(~np.isfinite(rgb))),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("result", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--width", type=int, default=4096)
    parser.add_argument("--height", type=int, default=3072)
    args = parser.parse_args()
    a, b = (read(path, args.width, args.height) for path in (args.baseline, args.result))
    changed = int(np.count_nonzero(a.view("<u4") != b.view("<u4")))
    evidence = {"baseline": statistics(a), "result": statistics(b), "changedBits": changed}
    if evidence["baseline"]["nonfinite"] or evidence["result"]["nonfinite"] or changed:
        raise RuntimeError(evidence)
    evidence["maxAbsoluteError"] = 0
    evidence["meanAbsoluteError"] = 0
    args.output.with_suffix(".json").write_text(json.dumps(evidence, indent=2) + "\n", encoding="utf-8")

    canvas = Image.new("RGB", (1320, 592), "#181c23")
    draw = ImageDraw.Draw(canvas)
    try:
        title = ImageFont.truetype("C:/Windows/Fonts/segoeuib.ttf", 25)
        label = ImageFont.truetype("C:/Windows/Fonts/segoeui.ttf", 18)
    except OSError:
        title, label = ImageFont.load_default(size=24), ImageFont.load_default(size=18)
    draw.text((24, 17), "Same 4096 x 3072 RAW / CPU development", font=title, fill="#f0f3f8")
    for offset, data, name in ((24, a, "v0.1.0"), (672, b, "v0.2.0")):
        draw.text((offset, 58), name, font=label, fill="#b3c8e4")
        canvas.paste(display(data), (offset, 86))
    draw.text((24, 562), "37.7M Float32 components, bit-for-bit equal. Both previews use the same display transform.",
              font=label, fill="#cdd6e3")
    canvas.save(args.output)


if __name__ == "__main__":
    main()
