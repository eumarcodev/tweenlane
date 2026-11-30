"""The report: one JSON and one Markdown (tables only) from scores files and timing files.

Timing files are the JSON of `tw-bench timing`. This module reads them through `timing_view`, which
expects: "engine", "rate" (pairs per second, a number), optional "load" ("free", "60" or "90"),
and "summary" with "feed_to_ready_ms" {"p95", "p99"}, "late" and "pairs" (counts), and optional
"vram" {"peak_mb"}. A file or field that is missing makes the condition "not measured".

The decision rule is plan section 6.6. The challenger is compared with the baseline engine
(default "frc") on the held-out clips only, one target at a time: target 1 is 30 pairs/s
(60 fps output), target 2 is 60 pairs/s (120 fps output).
"""
import json
import os

import numpy as np

from . import SCHEMA, stats
from .errors import MetricsError

PASS, FAIL, NOT_MEASURED = "pass", "fail", "not measured"
TARGETS = {
    1: {"rate": 30, "free_p99": 10.0, "loaded_p95": 10.0, "loaded_p99": 16.0},
    2: {"rate": 60, "free_p99": 8.3, "loaded_p95": 8.3, "loaded_p99": 16.0},
}
METRIC_LABEL = {"lpips": "LPIPS", "psnr_y": "PSNR-Y", "ssim_y": "SSIM-Y",
                "psnr_rgb": "PSNR-RGB", "worst_block_psnr_y": "worst block PSNR-Y"}


def load_json(path):
    with open(path, "r", encoding="utf-8") as f:
        return json.load(f)


def index_scores(scores_list):
    """engine -> clip name -> scores. Two files for the same pair are an error."""
    out = {}
    for s in scores_list:
        if s.get("kind") != "scores" or s.get("schema") != SCHEMA:
            raise MetricsError("not a scores file (schema 1)")
        eng, clip = s["engine"], s["clip"]["name"]
        if clip in out.setdefault(eng, {}):
            raise MetricsError("two scores for engine %s on clip %s" % (eng, clip))
        out[eng][clip] = s
    return out


def clip_mean(s, metric):
    block = s["summary"].get(metric)
    return None if not block else block["mean"]


def group_means(clips, metric, held_out_only=False):
    """group -> mean over its clips of the clip means (equal weight per clip)."""
    groups = {}
    for s in clips.values():
        if held_out_only and not s["held_out"]:
            continue
        v = clip_mean(s, metric)
        if v is not None:
            groups.setdefault(s["group"] or "ungrouped", []).append(v)
    return {g: float(np.mean(v)) for g, v in groups.items()}


def overall(clips, metric, held_out_only):
    vals = [clip_mean(s, metric) for s in clips.values() if (s["held_out"] or not held_out_only)]
    vals = [v for v in vals if v is not None]
    return float(np.mean(vals)) if vals else None


def timing_view(rec):
    try:
        s = rec["summary"]
        return {"engine": rec["engine"], "rate": rec["rate"], "load": str(rec.get("load", "free")),
                "p95": float(s["feed_to_ready_ms"]["p95"]),
                "p99": float(s["feed_to_ready_ms"]["p99"]),
                "late": int(s["late"]), "pairs": int(s["pairs"]),
                "vram_mb": (rec.get("vram") or {}).get("peak_mb")}
    except (KeyError, TypeError, ValueError):
        return None


def frame_values(s, metric):
    vals = [r[metric] for r in s["frames"] if not r.get("cut") and metric in r]
    if metric in stats.CAPPED:
        return stats.capped(vals)
    return np.array([v for v in vals if v is not None], dtype=np.float64)


def compare(scores, baseline, challenger):
    """Quality conditions 1 to 3 of rule 6.6 for one challenger, on the held-out clips."""
    base, chal = scores.get(baseline, {}), scores.get(challenger, {})
    clips = sorted(c for c in base if c in chal and base[c]["held_out"] and chal[c]["held_out"])
    res = {"challenger": challenger, "baseline": baseline, "held_out_clips": clips}
    nm = {"status": NOT_MEASURED}
    if not clips or any(clip_mean(base[c], "lpips") is None or clip_mean(chal[c], "lpips") is None
                        for c in clips):
        res.update(lpips_mean=dict(nm), lpips_groups=dict(nm), psnr_y=dict(nm))
        return res
    mb = overall({c: base[c] for c in clips}, "lpips", True)
    mc = overall({c: chal[c] for c in clips}, "lpips", True)
    boot = stats.bootstrap_mean_diff([frame_values(chal[c], "lpips") for c in clips],
                                     [frame_values(base[c], "lpips") for c in clips])
    reduction = (mb - mc) / mb if mb > 0 else None
    ok1 = reduction is not None and reduction >= 0.10 and boot["high"] < 0.0
    res["lpips_mean"] = {"status": PASS if ok1 else FAIL, "baseline": mb, "challenger": mc,
                         "relative_reduction": reduction, "bootstrap": boot,
                         "tie": bool(boot["low"] <= 0.0 <= boot["high"])}
    gb = group_means({c: base[c] for c in clips}, "lpips", True)
    gc = group_means({c: chal[c] for c in clips}, "lpips", True)
    groups = {}
    for g in sorted(gb):
        rel = (gc[g] - gb[g]) / gb[g] if gb[g] > 0 else None
        groups[g] = {"baseline": gb[g], "challenger": gc[g], "relative_change": rel,
                     "status": PASS if rel is not None and rel <= 0.05 else FAIL}
    res["lpips_groups"] = {"status": FAIL if any(v["status"] == FAIL for v in groups.values())
                           else PASS, "groups": groups}
    pb = overall({c: base[c] for c in clips}, "psnr_y", True)
    pc = overall({c: chal[c] for c in clips}, "psnr_y", True)
    res["psnr_y"] = {"status": PASS if pc >= pb - 0.3 else FAIL, "baseline": pb, "challenger": pc,
                     "difference_db": pc - pb}
    return res


def timing_conditions(timings, engine, target, vram_ceiling_mb, licensed):
    t = TARGETS[target]
    recs = [v for v in timings if v["engine"] == engine and v["rate"] == t["rate"]]
    free = [r for r in recs if r["load"] == "free"]
    loaded = [r for r in recs if r["load"] == "60"]
    out = {}
    out["feed_to_ready_free"] = (
        {"status": NOT_MEASURED} if not free else
        {"status": PASS if max(r["p99"] for r in free) <= t["free_p99"] else FAIL,
         "p99_ms": max(r["p99"] for r in free), "limit_ms": t["free_p99"], "runs": len(free)})
    out["feed_to_ready_load60"] = (
        {"status": NOT_MEASURED} if not loaded else
        {"status": PASS if max(r["p95"] for r in loaded) <= t["loaded_p95"]
         and max(r["p99"] for r in loaded) <= t["loaded_p99"] else FAIL,
         "p95_ms": max(r["p95"] for r in loaded), "p99_ms": max(r["p99"] for r in loaded),
         "limits_ms": [t["loaded_p95"], t["loaded_p99"]], "runs": len(loaded)})
    if recs:
        pairs = sum(r["pairs"] for r in recs)
        late = sum(r["late"] for r in recs)
        out["late_frames"] = {"status": PASS if pairs and late <= 0.01 * pairs else FAIL,
                              "late": late, "pairs": pairs, "limit": "1 %"}
    else:
        out["late_frames"] = {"status": NOT_MEASURED}
    vram = [r["vram_mb"] for r in recs if r["vram_mb"] is not None]
    out["vram"] = ({"status": PASS if max(vram) <= vram_ceiling_mb else FAIL,
                    "peak_mb": max(vram), "ceiling_mb": vram_ceiling_mb}
                   if vram and vram_ceiling_mb is not None else {"status": NOT_MEASURED})
    out["license"] = ({"status": PASS} if engine in licensed else {"status": NOT_MEASURED})
    return out


def verdict(statuses):
    if FAIL in statuses:
        return FAIL
    if NOT_MEASURED in statuses:
        return "undecided"
    return PASS


def build(scores_list, timing_list, baseline="frc", vram_ceiling_mb=None, licensed=()):
    scores = index_scores(scores_list)
    timings = [t for t in (timing_view(r) for r in timing_list) if t]
    clip_kinds = {s["clip"]["name"]: s.get("clip_kind") for e in scores.values()
                  for s in e.values()}
    has_real = any(k == "real" for k in clip_kinds.values())
    warnings = []
    if not has_real:
        warnings.append("No real clips were scored. Every number below comes from synthetic "
                        "clips only (limits: horizontal panning, artificial textures) and cannot "
                        "decide the replacement rule.")
    held = {c for e in scores.values() for c, s in e.items() if s["held_out"]}
    if len(held) < stats.MIN_CLIPS:
        warnings.append("Only %d held-out clips: the bootstrap interval is wide and unreliable "
                        "(fewer than %d); a tie means FRC stays." % (len(held), stats.MIN_CLIPS))
    for eng, clips in scores.items():
        if any(not s["cut_info"] for s in clips.values() if s.get("group") == "Scene change"):
            warnings.append("Engine %s: a Scene change clip had no info file, cuts were not "
                            "separated." % eng)
    verdicts = []
    for chal in sorted(e for e in scores if e != baseline):
        q = compare(scores, baseline, chal) if baseline in scores else {
            "challenger": chal, "baseline": baseline, "held_out_clips": [],
            "lpips_mean": {"status": NOT_MEASURED}, "lpips_groups": {"status": NOT_MEASURED},
            "psnr_y": {"status": NOT_MEASURED}}
        per_target = {}
        for target in TARGETS:
            tc = timing_conditions(timings, chal, target, vram_ceiling_mb, set(licensed))
            statuses = [q["lpips_mean"]["status"], q["lpips_groups"]["status"],
                        q["psnr_y"]["status"]] + [v["status"] for v in tc.values()]
            per_target[str(target)] = {"conditions": tc, "verdict": verdict(statuses)}
        verdicts.append({"quality": q, "targets": per_target})
    return {"schema": SCHEMA, "kind": "report", "baseline": baseline, "warnings": warnings,
            "engines": {e: {"clips": sorted(c)} for e, c in scores.items()},
            "scores": {e: {c: {"group": s["group"], "held_out": s["held_out"],
                               "clip_kind": s.get("clip_kind"), "sha256": s["clip"].get("sha256"),
                               "pairs": s["pairs"], "summary": s["summary"], "run": s["run"],
                               "engine_options": s["engine_options"]}
                           for c, s in clips.items()} for e, clips in scores.items()},
            "timing": timings, "verdicts": verdicts, "bootstrap": {
                "resamples": stats.BOOTSTRAP_RESAMPLES, "seed": stats.BOOTSTRAP_SEED,
                "unit": "clips", "interval": "percentile 95 %"}}


def f(v, digits=4):
    if v is None:
        return "-"
    return ("%." + str(digits) + "f") % v


def table(headers, rows):
    lines = ["| " + " | ".join(headers) + " |", "|" + "|".join("---" for _ in headers) + "|"]
    lines += ["| " + " | ".join(str(c) for c in r) + " |" for r in rows]
    return "\n".join(lines)


def markdown(rep):
    out = ["# Tweenlane quality report", ""]
    for w in rep["warnings"]:
        out += ["> **Warning:** " + w, ""]
    out += ["Higher is better for PSNR and SSIM, lower for LPIPS. Hard-cut pairs are excluded from "
            "every average and counted apart. PSNR of identical frames counts as 100 dB.", ""]
    for eng, clips in rep["scores"].items():
        out += ["## Engine `%s`" % eng, ""]
        rows = []
        for c, s in sorted(clips.items()):
            sm = s["summary"]
            lp, py, ss = sm.get("lpips"), sm["psnr_y"], sm["ssim_y"]
            cp = sm["cut_pairs"]
            rows.append([c, s["group"] or "-", "yes" if s["held_out"] else "no", sm["pairs"],
                         sm["holds"], f(lp and lp["mean"]), f(lp and lp["worst5_mean"]),
                         f(py["mean"], 2), f(py["worst5_mean"], 2), f(ss["mean"]),
                         f(sm["worst_block_psnr_y"]["worst"], 2), cp["count"], cp["mixed"]])
        out += [table(["clip", "group", "held out", "pairs", "holds", "LPIPS mean",
                       "LPIPS worst 5 %", "PSNR-Y mean", "PSNR-Y worst 5 %", "SSIM-Y mean",
                       "worst block PSNR-Y", "cut pairs", "mixed"], rows), ""]
        groups = {}
        for s in clips.values():
            groups.setdefault(s["group"] or "ungrouped", []).append(s)
        grow = []
        for g, items in sorted(groups.items()):
            def avg(metric, key="mean"):
                v = [s["summary"][metric][key] for s in items if s["summary"].get(metric)]
                return float(np.mean(v)) if v else None
            grow.append([g, len(items), sum(1 for s in items if s["held_out"]),
                         sum(s["summary"]["holds"] for s in items), f(avg("lpips")),
                         f(avg("lpips", "worst5_mean")), f(avg("psnr_y"), 2),
                         f(avg("ssim_y")), sum(s["summary"]["cut_pairs"]["mixed"] for s in items)])
        out += ["Per group (mean of the clip numbers, one vote per clip):", "",
                table(["group", "clips", "held out", "holds", "LPIPS mean", "LPIPS worst 5 %",
                       "PSNR-Y mean", "SSIM-Y mean", "mixed-scene frames"], grow), ""]
    out += ["## Timing", ""]
    if rep["timing"]:
        out += [table(["engine", "pairs/s", "load", "p95 ms", "p99 ms", "late", "pairs", "VRAM MB"],
                      [[t["engine"], t["rate"], t["load"], f(t["p95"], 2), f(t["p99"], 2),
                        t["late"], t["pairs"], f(t["vram_mb"], 0)] for t in rep["timing"]]), ""]
    else:
        out += ["No timing file was given: every timing condition is not measured.", ""]
    out += ["## Decision rule (plan 6.6), baseline `%s`, held-out clips" % rep["baseline"], ""]
    if not rep["verdicts"]:
        out += ["No challenger engine in the inputs.", ""]
    for v in rep["verdicts"]:
        q = v["quality"]
        out += ["### `%s` against `%s`" % (q["challenger"], q["baseline"]), "",
                "Held-out clips compared: %s" % (", ".join(q["held_out_clips"]) or "none"), ""]
        rows = []
        lm = q["lpips_mean"]
        if lm["status"] == NOT_MEASURED:
            rows.append(["1. LPIPS at least 10 % lower, interval below zero", NOT_MEASURED, ""])
        else:
            b = lm["bootstrap"]
            rows.append(["1. LPIPS at least 10 % lower, interval below zero", lm["status"],
                         "%s vs %s (%.1f %% lower); diff %s, 95 %% [%s, %s]%s%s" % (
                             f(lm["challenger"]), f(lm["baseline"]),
                             100 * (lm["relative_reduction"] or 0), f(b["diff"]), f(b["low"]),
                             f(b["high"]), "; tie, baseline stays" if lm["tie"] else "",
                             "; " + b["warning"] if b["warning"] else "")])
        lg = q["lpips_groups"]
        if lg["status"] == NOT_MEASURED:
            rows.append(["2. no group more than 5 % worse in LPIPS", NOT_MEASURED, ""])
        else:
            rows.append(["2. no group more than 5 % worse in LPIPS", lg["status"], "; ".join(
                "%s %+.1f %%" % (g, 100 * (x["relative_change"] or 0))
                for g, x in lg["groups"].items())])
        py = q["psnr_y"]
        rows.append(["3. PSNR-Y at most 0.3 dB lower", py["status"], "" if py["status"] ==
                     NOT_MEASURED else "%+.2f dB" % py["difference_db"]])
        out += [table(["condition", "result", "numbers"], rows), ""]
        for tgt, tv in v["targets"].items():
            t = TARGETS[int(tgt)]
            trows = []
            for name, c in tv["conditions"].items():
                detail = {k: val for k, val in c.items() if k != "status"}
                trows.append([name.replace("_", " "), c["status"],
                              ", ".join("%s=%s" % (k, val) for k, val in detail.items())])
            out += ["Target %s (%d pairs/s): **%s**" % (tgt, t["rate"], tv["verdict"]), "",
                    table(["condition", "result", "numbers"], trows), ""]
    out += ["Verdict values: pass (every condition passes), fail (one fails), undecided (none "
            "fails but some are not measured).", ""]
    return "\n".join(out)


def main(args):
    scores_list = [load_json(p) for p in args.runs]
    timing_list = [load_json(p) for p in (args.timing or [])]
    rep = build(scores_list, timing_list, args.baseline, args.vram_ceiling_mb,
                [x for x in (args.licensed or "").split(",") if x])
    rep["inputs"] = {"scores": [os.path.basename(p) for p in args.runs],
                     "timing": [os.path.basename(p) for p in (args.timing or [])]}
    os.makedirs(args.out, exist_ok=True)
    with open(os.path.join(args.out, "report.json"), "w", encoding="utf-8") as fh:
        json.dump(rep, fh, indent=1)
    with open(os.path.join(args.out, "report.md"), "w", encoding="utf-8") as fh:
        fh.write(markdown(rep))
    return 0
