"""Check KMeshSDFTests --sponza-reflection <prefix> [native] with SPONZA_RTR=1."""
import argparse

import numpy as np
from PIL import Image


def check(prefix):
    edges, centers = [], []
    for frame in range(48):
        with Image.open(f"{prefix}{frame}.png") as image:
            scale = {(960, 510): 1, (3840, 2040): 4}[image.size]
            box = tuple(x * scale for x in (396, 110, 596, 390))
            floor = np.asarray(image.crop(box).convert("RGB")).mean(axis=2)
        # Average across tiles so the grout does not split the skylight.
        lit = np.flatnonzero(floor.mean(axis=0) > 51)
        if not lit.size or lit[-1] + 1 - lit[0] < 42 * scale:
            raise SystemExit(f"Missing skylight at frame {frame}")
        edges.append((lit[0], lit[-1]))
        centers.append(floor[:, lit[0] + 12 * scale:lit[0] + 42 * scale].copy())

    edges = np.array(edges)
    centers = np.array(centers)
    widths = edges[:, 1] - edges[:, 0]
    drift = abs(edges[32] - edges[0]).max()
    flicker = np.abs(np.diff(centers[40:], axis=0)).mean()
    variation = np.diff(centers[:32].mean(axis=(1, 2))).std()
    print("Start, turn, return, settled edges", edges[[0, 16, 32, 47]] + 396 * scale)
    print(f"Return error {drift}px, mean {centers.mean():.2f}, "
          f"motion variation {variation:.3f}, stopped difference {flicker:.3f}")
    # Bound lag and loss of width separately, guard against dimming or freezing.
    if (drift > 6 * scale or abs(edges[47] - edges[0]).max() > 6 * scale
            or not 0.87 < widths[16] / widths[0] < 1.13
            or not 22 * scale < edges[16, 0] - edges[0, 0] < 38 * scale
            or not 60 < centers.mean() < 85 or flicker > 0.6 or variation > 0.6):
        raise SystemExit("Sponza reflection stability regression")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("prefix")
    check(parser.parse_args().prefix)
