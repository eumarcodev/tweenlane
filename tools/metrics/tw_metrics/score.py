"""Scores one run against its reference clip.

Pairing: reference frame 2k+1 is the withheld truth of pair k, generated frame k is what would be
shown for pair k. Reference frames 2k and 2k+2 are A and B. At most four decoded frames are held
at once (A, truth, B, generated).
"""
import hashlib
import json
import os
import time

import numpy as np

from . import SCHEMA, image_metrics as im, stats, video
from .errors import MetricsError
from .memory import peak_memory_mb

DEFINITIONS = {
    "pairing": "generated frame k is compared with reference frame 2k+1; A = 2k, B = 2k+2",
    "luma": "Y = 0.2126 R + 0.7152 G + 0.0722 B (BT.709), full range, float64",
    "psnr_y": "10 log10(255^2 / MSE) on Y; identical -> null (inf), counted as 100 dB in means",
    "psnr_rgb": "same on all three channels, MSE over H*W*3 samples",
    "ssim_y": "Wang 2004 on Y: gaussian 11x11 sigma 1.5, K1 0.01, K2 0.03, valid region, 0-255",
    "lpips": "lpips 0.1.4, AlexNet, version 0.1, inputs x/127.5-1, tiles of 1024 with context",
    "worst_block_psnr_y": "PSNR-Y of the worst 64x64 block of a grid from the top left",
    "worst5_mean": "mean of the worst 5 % of frames (ceil(0.05 n), at least 1)",
    "cut_pair": "pair k with 2k < c <= 2k+2 for a cut frame c; excluded from every average",
    "mixed": "on a cut pair, the shown frame is closer (PSNR RGB) to the blend of A and B than to A "
             "and to B",
}
METRICS = tuple(stats.HIGHER_IS_BETTER)


def _scrub(value):
    """Strings that look like paths keep only their file name."""
    if isinstance(value, str) and ("\\" in value or value[1:3] == ":/" or value.startswith("/")):
        return value.replace("\\", "/").rsplit("/", 1)[-1]
    return value


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def load_run(path):
    with open(path, "r", encoding="utf-8") as f:
        run = json.load(f)
    if run.get("schema") != 1 or run.get("kind") != "quality":
        raise MetricsError("run.json is not schema 1, kind quality")
    for key in ("engine", "width", "height", "pairs", "frames", "clip"):
        if key not in run:
            raise MetricsError("run.json lacks " + key)
    if len(run["frames"]) != run["pairs"]:
        raise MetricsError("run.json lists %d frames for %d pairs" % (len(run["frames"]),
                                                                       run["pairs"]))
    for i, fr in enumerate(run["frames"]):
        if fr.get("k") != i or fr.get("status") not in ("ok", "hold"):
            raise MetricsError("run.json frame %d is malformed" % i)
    return run


def cut_frames(info_path, expect_frames):
    """Reference frame indices flagged `cut` in a tw-synth --info file."""
    with open(info_path, "r", encoding="utf-8") as f:
        info = json.load(f)
    frames = info.get("frames", [])
    if len(frames) != expect_frames:
        raise MetricsError("the info file has %d frames, the reference has %d"
                           % (len(frames), expect_frames))
    return sorted(fr["k"] for fr in frames if fr.get("cut"))


def cut_pairs(cuts, pairs):
    """Pairs that contain a cut: 2k < c <= 2k+2."""
    return {(c - 1) // 2 for c in cuts if 0 <= (c - 1) // 2 < pairs}


def classify_cut(shown, a, b):
    """'A', 'B' or 'mixed' (see DEFINITIONS)."""
    blend = ((a.astype(np.uint16) + b.astype(np.uint16) + 1) >> 1).astype(np.uint8)
    pa, pb, pm = im.psnr_rgb(shown, a), im.psnr_rgb(shown, b), im.psnr_rgb(shown, blend)
    if pm > pa and pm > pb:
        return "mixed"
    return "A" if pa >= pb else "B"


def _number(v):
    return None if v == float("inf") else float(v)


def score_pairs(ref_frames, gen_frames, run_frames, pairs, cut_set, lpips_model):
    """Yields one record per pair. ref_frames has 2*pairs+1 frames, gen_frames has pairs."""
    ref = iter(ref_frames)
    gen = iter(gen_frames)
    a = next(ref, None)
    for k in range(pairs):
        truth = next(ref, None)
        b = next(ref, None)
        shown = next(gen, None)
        if a is None or truth is None or b is None or shown is None:
            raise MetricsError("a clip ended early at pair %d" % k)
        rec = {"k": k, "status": run_frames[k]["status"]}
        if run_frames[k].get("reason"):
            rec["reason"] = run_frames[k]["reason"]
        if k in cut_set:
            rec["cut"] = True
            rec["category"] = classify_cut(shown, a, b)
        else:
            inf = []
            values = {
                "psnr_y": im.psnr_y(shown, truth),
                "psnr_rgb": im.psnr_rgb(shown, truth),
                "worst_block_psnr_y": im.worst_block_psnr_y(shown, truth),
            }
            rec["ssim_y"] = im.ssim_y(shown, truth)
            rec["lpips"] = lpips_model.distance(shown, truth) if lpips_model else None
            for name, v in values.items():
                rec[name] = _number(v)
                if v == float("inf"):
                    inf.append(name)
            if inf:
                rec["inf"] = inf
        yield rec
        a = b


def summarize_frames(records):
    """Summary of one clip from its per-pair records."""
    scored = [r for r in records if not r.get("cut")]
    out = {"pairs": len(records), "scored_pairs": len(scored),
           "holds": sum(1 for r in records if r["status"] == "hold"),
           "holds_scored": sum(1 for r in scored if r["status"] == "hold"),
           "identical_pairs": sum(1 for r in scored if r.get("inf"))}
    for name in METRICS:
        vals = [r[name] for r in scored if name in r and not (name == "lpips" and r[name] is None)]
        if name in stats.CAPPED:
            vals = stats.capped(vals)
        if name == "lpips" and not vals:
            out[name] = None
            continue
        out[name] = stats.summarize(vals, stats.HIGHER_IS_BETTER[name])
    cuts = [r for r in records if r.get("cut")]
    out["cut_pairs"] = {"count": len(cuts),
                        "mixed": sum(1 for r in cuts if r["category"] == "mixed"),
                        "shows_A": sum(1 for r in cuts if r["category"] == "A"),
                        "shows_B": sum(1 for r in cuts if r["category"] == "B")}
    return out


def load_manifest(path):
    with open(path, "r", encoding="utf-8") as f:
        m = json.load(f)
    if not isinstance(m.get("clips"), dict):
        raise MetricsError("the manifest needs a 'clips' object")
    return m


def score_run(reference, run_path, out_path, manifest_path=None, info_path=None, lpips_model=None,
              progress=None):
    """Scores a run and writes scores.json. Returns the scores dictionary."""
    t0 = time.time()
    run = load_run(run_path)
    pairs, w, h = run["pairs"], run["width"], run["height"]
    if sha256_file(reference).lower() != str(run["clip"].get("sha256", "")).lower():
        raise MetricsError("the SHA-256 of the reference file differs from run.json clip.sha256")
    rw, rh, rn = video.probe(reference)
    gen_path = os.path.join(os.path.dirname(os.path.abspath(run_path)), "generated.mkv")
    gw, gh, gn = video.probe(gen_path)
    if (rw, rh) != (w, h) or (gw, gh) != (w, h):
        raise MetricsError("size mismatch: run %dx%d, reference %dx%d, generated %dx%d"
                           % (w, h, rw, rh, gw, gh))
    if rn != 2 * pairs + 1:
        raise MetricsError("the reference has %d frames, %d pairs need %d" % (rn, pairs,
                                                                               2 * pairs + 1))
    if gn != pairs:
        raise MetricsError("generated.mkv has %d frames for %d pairs" % (gn, pairs))
    name = run["clip"]["name"]
    meta = {}
    if manifest_path:
        manifest = load_manifest(manifest_path)
        meta = manifest["clips"].get(name)
        if meta is None:
            raise MetricsError("clip %s is not in the manifest" % name)
        if not info_path and meta.get("info"):
            info_path = os.path.join(os.path.dirname(os.path.abspath(manifest_path)), meta["info"])
    cuts = cut_frames(info_path, rn) if info_path else []
    cut_set = cut_pairs(cuts, pairs)
    records = []
    for rec in score_pairs(video.read_frames(reference, w, h), video.read_frames(gen_path, w, h),
                           run["frames"], pairs, cut_set, lpips_model):
        records.append(rec)
        if progress:
            progress(rec["k"] + 1, pairs)
    mem = peak_memory_mb()
    scores = {
        "schema": SCHEMA, "kind": "scores", "engine": run["engine"],
        "engine_options": run.get("engine_options", {}), "clip": run["clip"],
        "group": meta.get("group"), "held_out": bool(meta.get("held_out", False)),
        "clip_kind": meta.get("kind"), "width": w, "height": h,
        "source_fps": run.get("source_fps"), "pairs": pairs,
        "cut_info": bool(info_path), "cut_frames": cuts,
        "run": {k: _scrub(run.get(k)) for k in ("driver", "adapter", "guard_log", "git_commit")},
        "definitions": DEFINITIONS,
        "summary": summarize_frames(records),
        "frames": records,
        "cost": {"seconds": round(time.time() - t0, 1),
                 "peak_working_set_mb": None if mem is None else round(mem[0]),
                 "peak_commit_mb": None if mem is None else round(mem[1])},
    }
    with open(out_path, "w", encoding="utf-8") as f:
        json.dump(scores, f, indent=1)
    return scores
