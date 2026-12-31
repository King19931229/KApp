#!/usr/bin/env python3
"""Exercise the production Vulkan backend with Sponza. Requires Windows, Vulkan validation, Pillow and NumPy."""
import argparse
import csv
import os
import re
import subprocess
import tempfile
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
SWITCHES = ("PIPELINE_CACHE", "HIZ_FUSION", "HIZ_DYNAMIC_RENDERING", "COMPUTE_BARRIER_PRUNING",
            "COMPUTE_DESCRIPTOR_CACHE", "SDFGI_SPECIALIZE", "SSR_SPECIALIZE", "RTAO_SPECIALIZE")
diagnostics = set()
BEST_PRACTICES = "VK_VALIDATION_FEATURE_ENABLE_BEST_PRACTICES_EXT"


def require(ok, message):
    if not ok:
        raise AssertionError(message)


def run(exe, work, cache, label, enabled=True, size=(3840, 2160), frames=24, capture=False):
    env = os.environ.copy()
    env.update({"KAPP_" + key: str(int(enabled)) for key in SWITCHES})
    profile = work / (label + ".csv")
    env.update(LOCALAPPDATA=str(cache), KAPP_FRAME_PROFILE=str(profile), KAPP_VULKAN_VALIDATION="1")
    args = [exe, "--headless", "--scene", ROOT / "Product/Scenes/Sponza.scene", "--frames", str(frames),
            "--width", str(size[0]), "--height", str(size[1])]
    if capture:
        args.extend(["--output", work / (label + ".png")])
    log = work / (label + ".log")
    with log.open("wb") as output:
        result = subprocess.run(args, cwd=exe.parent, env=env, stdout=output, stderr=output, timeout=180)
    text = log.read_text(errors="replace")
    require(result.returncode == 0 and f"Headless completed {frames} frames" in text, log)
    require("validation layer picked" in text, f"Validation layer not enabled: {log}")
    require(not re.search(r"\[Vulkan\].*?\[Error\]|SYNC-HAZARD|\[ERROR\] \[RENDER\]", text), log)
    if BEST_PRACTICES in env.get("VK_LAYER_ENABLES", ""):
        # Clean runs may emit no messages, including verbose fence-status messages.
        if "[BestPractices-" in text:
            diagnostics.add(label)
        for warning in ("BestPractices-vkCmdDispatch-group-count-zero", "BestPractices-ImageBarrierAccessLayout",
                        "BestPractices-ClearValueWithoutLoadOpClear", "WARNING-Shader-OutputNotConsumed",
                        "BestPractices-ImageMemoryBarrier-TransitionUndefinedToReadOnly",
                        "BestPractices-pipeline-stage-flags-compute", "BestPractices-pipeline-stage-flags-graphics",
                        "BestPractices-deprecated-extension", "BestPractices-specialuse-extension"):
            require(f"[{warning}]" not in text, f"{warning} in {log}")
    with profile.open() as f:
        samples = [row for row in csv.DictReader(f) if row["domain"] == "GPU"]
    names = {r["pass"] for r in samples}
    for prefix in ("HiZMinBuild_", "HiZMaxBuild_"):
        require(prefix + "5" in names, f"No Hi-Z pass: {profile}")
        fused = enabled and all(n % 16 == 0 for n in size)
        for level in range(1, 5):
            require((prefix + str(level) in names) != fused, f"Unexpected Hi-Z path: {profile}")
    require({"SDFGI_Trace", "Reflection_SSRTrace", "RTAO_ComputeAO"} <= names, profile)
    counters = re.search(r"descriptor updates skipped (\d+)/(\d+), input barriers skipped (\d+)/(\d+)", text)
    require(counters, f"Missing compute profile: {log}")
    reused, updates, skipped, inputs = map(int, counters.groups())
    require(0 <= reused <= updates and 0 <= skipped <= inputs, log)
    require((reused > 0) == enabled and (skipped > 0) == enabled, log)
    initial = re.search(r"pipeline cache initial bytes: (\d+)", text)
    print(label, counters[0], "cache bytes", initial[1] if initial else "disabled", flush=True)
    return int(initial[1]) if initial else None


def compare(work):
    def pixels(name):
        with Image.open(work / (name + ".png")) as image:
            return np.asarray(image.convert("RGB"), dtype=np.int16)

    reference = pixels("baseline")
    # Exclude the time-varying menu and the right-side inspector.
    scene = reference[48:, :3200]
    require(scene.std() > 5, "Blank Sponza capture")
    diff = np.abs(scene - pixels("enabled")[48:, :3200])
    print("Scene RGB MAE", float(diff.mean()), "peak", int(diff.max()))
    require(diff.mean() < 0.25 and np.mean(diff > 8) < 0.0005, "Scene changed beyond temporal noise")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=ROOT / "Product/Binaries/x64/Release/KApp.exe")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--best-practices", action="store_true", help="Check Vulkan Best Practices regressions")
    args = parser.parse_args()
    if args.best_practices:
        diagnostics.clear()
        os.environ["KAPP_CUSTOM_BORDER_COLOR"] = "0"
        options = os.environ.get("VK_LAYER_ENABLES", "").split(",")
        if BEST_PRACTICES not in options:
            os.environ["VK_LAYER_ENABLES"] = ",".join(filter(None, options + [BEST_PRACTICES]))
    work = args.output.resolve()
    work.mkdir(parents=True, exist_ok=True)
    exe = args.exe.resolve()
    with tempfile.TemporaryDirectory(dir=work) as folder:
        cache = Path(folder)
        require(run(exe, work, cache, "baseline", False, capture=True) is None, "Disabled cache used")
        require(run(exe, work, cache, "enabled", capture=True) == 0, "Expected an empty cache")
        compare(work)
        blob, = (cache / "KApp").glob("vk-*.bin")
        # 16-byte KApp envelope plus driver data. A disconnected cache only returned 36 bytes here.
        saved = blob.stat().st_size - 16
        require(saved > 36, "No populated pipeline cache")
        require(run(exe, work, cache, "warm", size=(1920, 1080)) == saved, "Cache was not loaded")
        for label, corrupt in (("truncated", lambda data: data[:20]),
                               ("corrupt", lambda data: data[:-1] + bytes([data[-1] ^ 1]))):
            blob.write_bytes(corrupt(blob.read_bytes()))
            require(run(exe, work, cache, label, size=(1279, 719), frames=8) == 0, label)
            require(blob.stat().st_size > 52, "Cache was not repaired")
        repaired = blob.stat().st_size - 16
        require(run(exe, work, cache, "recovered", frames=8) == repaired, "Repaired cache was unusable")


    if args.best_practices:
        require(diagnostics, "Could not confirm Best Practices activity in any run")


if __name__ == "__main__":
    main()
