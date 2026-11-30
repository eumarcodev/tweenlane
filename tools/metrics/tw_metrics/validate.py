"""Validation of the tiled LPIPS against the whole picture (relative difference, in percent).

Contents: procedural pictures (contents.py) and, with --raw, frames of a tw-synth RGBA8 stream.
For every content the "shown" picture is a damaged copy of the truth: procedural ones are
panned by 3 px with noise of sigma 3; raw ones are the blend of frames 2k and 2k+2 compared with
frame 2k+1 (what a blend engine shows).
"""
import json
import sys
import time

import numpy as np

from . import contents
from .lpips_tiled import Lpips


def procedural_pairs(width, height):
    pairs = []
    for i, kind in enumerate(contents.KINDS):
        cv = contents.canvas(kind, width + 8, height, 100 + i)
        truth = contents.window(cv, 4, width)
        shown = contents.window(cv, 7, width).astype(np.float64)
        shown += np.random.default_rng(7 + i).normal(0, 3, shown.shape)
        pairs.append((kind, truth, np.clip(np.rint(shown), 0, 255).astype(np.uint8)))
    return pairs


def raw_pairs(path, width, height, count):
    size = width * height * 4
    out = []
    with open(path, "rb") as f:
        frames = []
        for _ in range(count * 2 + 1):
            buf = f.read(size)
            if len(buf) != size:
                break
            frames.append(np.frombuffer(buf, np.uint8).reshape(height, width, 4)[..., :3].copy())
    for k in range((len(frames) - 1) // 2):
        a, t, b = frames[2 * k], frames[2 * k + 1], frames[2 * k + 2]
        blend = ((a.astype(np.uint16) + b + 1) >> 1).astype(np.uint8)
        out.append(("raw%d" % k, t, blend))
    return out


def run(width, height, tile, halos, raw=None, raw_count=3, threads=4):
    pairs = procedural_pairs(width, height)
    if raw:
        pairs += raw_pairs(raw, width, height, raw_count)
    rows = []
    models = {h: Lpips(threads=threads, tile=tile, halo=h) for h in halos}
    base = models[halos[0]]
    for name, truth, shown in pairs:
        t0 = time.time()
        whole = base.whole(shown, truth)
        row = {"content": name, "whole": whole, "whole_s": round(time.time() - t0, 2)}
        for h, model in models.items():
            tiled = model.tiled(shown, truth)
            row["halo%d" % h] = {"tiled": tiled, "rel_diff_pct": 100.0 * abs(tiled - whole) / whole}
        rows.append(row)
    worst = {"halo%d" % h: max(r["halo%d" % h]["rel_diff_pct"] for r in rows) for h in halos}
    return {"width": width, "height": height, "tile": tile, "rows": rows, "worst_pct": worst}


def main(args):
    result = run(args.width, args.height, args.tile, args.halos, args.raw, args.raw_count,
                 args.threads)
    json.dump(result, sys.stdout, indent=1)
    sys.stdout.write("\n")
    return 0 if min(result["worst_pct"].values()) <= 1.0 else 1
