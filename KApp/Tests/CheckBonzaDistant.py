"""Measure the 64 frames from KMeshSDFTests --bonza-distant <prefix> native."""
import argparse
from pathlib import Path

import numpy as np
from PIL import Image


def sample(prefix, frame):
    # Camera travels along -X, pauses, returns and holds for nine frames.
    x = 3100 - 38 * max(0, min(frame, 54 - frame, 24))
    with Image.open(f"{prefix}{frame}.png") as image:
        if image.size != (3840, 2040):
            raise ValueError("Expected native 3840 x 2040 captures")
        rgb = np.asarray(image.crop((1680, 920, 2120, 1280)).convert("RGB"))

    def region(plane, left, right, top, bottom):
        # Project the reference rectangle at the depth of each feature.
        scale = 4 * (3100 - plane) / (x - plane)
        l, r = np.rint(240 + scale * np.array([left, right])).astype(int)
        t, b = np.rint(100 + scale * np.array([top, bottom])).astype(int)
        return rgb[t:b, l:r]

    wall = region(210, -16, 1, 2, 16)
    ledge = region(340, -12, 0, 17, 24)
    entry = region(340, -11, -3, 24, 33)
    return wall.mean(), ledge.max(axis=0).mean(), entry.mean(), entry.max(axis=0).mean()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("prefix", type=Path)
    args = parser.parse_args()
    samples = np.array([sample(args.prefix, i) for i in range(64)])
    differences = np.abs(np.diff(samples, axis=0))
    for i, label in enumerate(("wall", "ledge", "entry", "entry highlights")):
        changes = differences[:, i]
        print(f"{label}: mean={samples[:, i].mean():.2f} "
              f"p95={np.percentile(changes, 95):.2f} "
              f"peak={changes.max():.2f} frame={changes.argmax() + 1}")
    # Check both directions, the stationary tail, and that GI is still visible.
    if differences[:, 0].max() > 1.5 or samples[:, 0].mean() < 11:
        raise SystemExit("Distant MeshSDF lighting popped or went dark")
    if differences[:, 1].max() > 6 or samples[:, 1].mean() < 75:
        raise SystemExit("Entrance ledge unstable or missing")
    if differences[:, 3].max() > 16 or samples[:, 3].mean() < 24:
        raise SystemExit("Entrance highlights unstable or missing")


if __name__ == "__main__":
    main()
