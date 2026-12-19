"""Summarize KAPP_FRAME_PROFILE CSV files. Times are milliseconds, inclusive by default."""
import argparse
import csv
import math
from collections import defaultdict
from statistics import mean, median


def summarize(path, warmup):
    frames = defaultdict(lambda: defaultdict(float))
    roots = defaultdict(set)
    stacks = defaultdict(list)
    with open(path, newline="", encoding="utf-8") as stream:
        for row in csv.DictReader(stream):
            frame = int(row["frame"])
            if frame < warmup:
                continue
            domain, name = row["domain"], row["pass"]
            depth, ms = int(row["depth"]), float(row["ms"])
            stack = stacks[frame]
            if domain == "GPU":
                del stack[depth:]
                if depth != len(stack):
                    raise ValueError("Incomplete GPU marker tree at frame %d" % frame)
                if not depth:
                    roots[frame].add(name)
                elif stack:
                    frames[frame][("GPU self", stack[-1])] -= ms
                stack.append(name)
                frames[frame]["GPU self", name] += ms
            frames[frame][domain, name] += ms

    # Deferred query collection may omit the final in-flight frames.
    required = {"PreGraphicsCommandPool", "ComputeCommandPool",
                "ParallelGraphicsCommandPool", "PostGraphicsCommandPool"}
    complete = [frames[f] for f in sorted(roots) if required <= roots[f]]
    if not complete:
        raise ValueError("No complete renderer frames. Check timestamp support and warmup.")
    keys = dict.fromkeys(k for frame in complete for k in frame if k[0] != "GPU self")
    for domain, name in keys:
        values = sorted(f[domain, name] for f in complete if (domain, name) in f)
        own = [f["GPU self", name] for f in complete if (domain, name) in f]
        yield (domain, name, len(values), mean(values), median(values),
               values[math.ceil(0.95 * len(values)) - 1],
               mean(own) if domain == "GPU" else None)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv")
    parser.add_argument("--warmup", type=int, default=60)
    args = parser.parse_args()
    print("| Domain | Pass | Frames | Mean | P50 | P95 | GPU self mean |")
    print("|---|---|---:|---:|---:|---:|---:|")
    for domain, name, count, avg, p50, p95, own in summarize(args.csv, args.warmup):
        print("| %s | %s | %d | %.4f | %.4f | %.4f | %s |" %
              (domain, name, count, avg, p50, p95, "" if own is None else "%.4f" % own))
