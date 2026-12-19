"""Check 40 native PNGs from KMeshSDFTests --bonza-rail <prefix> native."""
import argparse
from pathlib import Path

import numpy as np
from PIL import Image


# Screen-space fits for the two horizontal rails on the fixed test path.
# Each column tracks the brightest sample within four pixels of the ridge.
RAILS = {
    "near": (1120, 1680, 1466, -0.083, 1.14),
    "far": (1472, 1888, 920, -0.041, 0.455),
}


def measure(prefix):
    peaks = {name: [] for name in RAILS}
    for frame in range(40):
        with Image.open(f"{prefix}{frame}.png") as image:
            if image.size != (3840, 2040):
                raise ValueError("Use native capture resolution")
            for name, (x0, x1, y0, slope, speed) in RAILS.items():
                x = np.arange(x1 - x0)
                center = 60 + slope * x + speed * min(frame, 31)
                rows = np.rint(center).astype(int) + np.arange(-4, 5)[:, None]
                strip = image.crop((x0, y0 - 60, x1, y0 + 55)).convert("RGB")
                rgb = np.asarray(strip)[rows, x]
                peaks[name].append(rgb.mean(axis=2).max(axis=0))
    return peaks


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("prefix", type=Path)
    failed = False
    for name, samples in measure(parser.parse_args().prefix).items():
        delta = np.abs(np.diff(samples, axis=0))
        p95, p99 = np.percentile(delta, [95, 99])
        stopped = np.percentile(delta[31:], 95)
        brightness = np.mean(samples)
        print(f"{name}: mean peak={brightness:.2f} p95={p95:.2f} "
              f"p99={p99:.2f} stopped p95={stopped:.2f}")
        # Guard against losing highlights or brightening the whole railing.
        if name == "near":
            failed |= not (175 <= brightness <= 230 and p99 < 11 and stopped < 6)
        else:
            failed |= not (45 <= brightness <= 100 and p99 < 45 and stopped < 20)
    if failed:
        raise SystemExit("Check Bonza railing highlights and temporal stability")


if __name__ == "__main__":
    main()
