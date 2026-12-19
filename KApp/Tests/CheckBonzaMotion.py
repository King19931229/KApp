"""Check PNGs from KMeshSDFTests --bonza-motion <prefix> [native]."""
import argparse
import math
from pathlib import Path
from statistics import mean

from PIL import Image, ImageStat


def sample_wall(prefix, frame):
    # Match the +X camera path in AtlasSwitch. Reproject the same exterior
    # surface at x=1028 each frame, keeping the foreground ledge out of the ROI.
    distance = 2060 + 30 * min(frame, 74) - 1028
    with Image.open(f"{prefix}{frame}.png") as image:
        w, h = image.size
        pixels = h / (2 * math.tan(math.radians(22.5)) * distance)
        x = w // 2
        y = int(h / 2 + 30 * pixels)
        half = int(330 * pixels)
        wall = image.crop((x - half, y - int(90 * pixels),
                           x + half, y - int(14 * pixels))).convert("RGB")
        strip = wall.crop((0, wall.height - max(1, int(25 * pixels)), wall.width, wall.height))
        return mean(ImageStat.Stat(wall).mean), mean(ImageStat.Stat(strip).mean)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("prefix", type=Path)
    args = parser.parse_args()
    wall, strip = zip(*(sample_wall(args.prefix, i) for i in range(87)))
    failed = False
    # These limits apply to the fixed Bonza fixture and its default exposure.
    # A dark or missing signal must not pass just because it is constant.
    for label, values, limit in (("wall", wall, 2.5), ("strip", strip, 3.5)):
        steps = [abs(b - a) for a, b in zip(values, values[1:])]
        peak = max(steps)
        print(f"{label}: average={mean(values):.2f} peak={peak:.2f} frame={steps.index(peak)+1}")
        failed |= peak > limit or mean(values) < 30
    if failed:
        raise SystemExit("Check exterior GI stability and brightness")


if __name__ == "__main__":
    main()
