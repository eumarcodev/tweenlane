"""The report: one JSON and one Markdown (tables only) from scores files and timing files.

Timing files are the JSON of `tw-bench timing`; their fields are defined in tools/metrics/schema.md.
A malformed file, or a run marked invalid, is listed and makes the conditions it touches "not
measured". Only paced runs of 3840x2160, one format, 60 s or longer count for the rule.

The decision rule is plan section 6.6. The challenger is compared with the baseline engine
(default "amf") on the held-out clips only, one target at a time: target 1 is 30 pairs/s
(60 fps output), target 2 is 60 pairs/s (120 fps output). The held-out set is the manifest's, or
the baseline's; a clip that the challenger lacks, or that differs, makes conditions 1 to 3 "not
measured". Without a real held-out clip the verdict can never be "pass".
"""
import json
import os

import numpy as np

from . import SCHEMA, stats
from .errors import MetricsError

PASS, FAIL, NOT_MEASURED = "pass", "fail", "not measured"
TIMING_PARAMS = {"width": 3840, "height": 2160, "format": "rgba8", "min_seconds": 60,
                 "mode": "paced"}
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
    """(view, None) for a well-formed timing record, (None, problem) otherwise. Field names are
    in schema.md. Nothing is dropped silently: the caller lists every problem."""
    try:
        s = rec["summary"]
        f2r = s["feed_to_ready_ms"]
        view = {"engine": str(rec["engine"]), "rate": rec["rate"], "load": str(rec["load"]),
                "width": int(rec["width"]), "height": int(rec["height"]),
                "format": str(rec["format"]), "seconds": float(rec["seconds"]),
                "mode": str(rec["mode"]), "valid": bool(rec["valid"]),
                "reason": str(rec.get("reason") or ""),
                "p95": float(f2r["p95"]), "p99": float(f2r["p99"]),
                "includes_all_pairs": f2r.get("includes_all_pairs") is True}
        for k in ("expected_pairs", "delivered", "late", "busy", "full", "missed_feed",
                  "engine_hold", "no_result"):
            view[k] = int(s[k])
        vram = rec.get("vram") or {}
        view["session_mb"] = vram.get("session_mb")
        view["process_peak_mb"] = vram.get("process_peak_mb")
        return view, None
    except (KeyError, TypeError, ValueError, AttributeError) as e:
        return None, "malformed timing record (%s: %s)" % (type(e).__name__, e)


def frame_values(s, metric):
    vals = [r[metric] for r in s["frames"] if not r.get("cut") and metric in r]
    if metric in stats.CAPPED:
        return stats.capped(vals)
    return np.array([v for v in vals if v is not None], dtype=np.float64)


SAME_FIELDS = (("sha256", lambda s: s["clip"].get("sha256")), ("width", lambda s: s["width"]),
               ("height", lambda s: s["height"]), ("source_fps", lambda s: s.get("source_fps")),
               ("pairs", lambda s: s["pairs"]))


def compare(scores, baseline, challenger, held_names=None):
    """Quality conditions 1 to 3 of rule 6.6 for one challenger.

    The held-out set is the baseline's (or the manifest's, `held_names`). Every clip of it must
    exist for both engines with the same sha256, size, source fps and pairs; otherwise the three
    conditions are "not measured" and the problems are listed."""
    base, chal = scores.get(baseline, {}), scores.get(challenger, {})
    for c in set(base) & set(chal):
        if base[c]["held_out"] != chal[c]["held_out"]:
            raise MetricsError("clip %s is held out for one engine and not for the other" % c)
    required = sorted(held_names if held_names is not None
                      else [c for c, s in base.items() if s["held_out"]])
    res = {"challenger": challenger, "baseline": baseline, "held_out_clips": required,
           "problems": []}
    if not required:
        res["problems"].append("no held-out clip is defined")
    for c in required:
        for who, group in ((baseline, base), (challenger, chal)):
            if c not in group:
                res["problems"].append("clip %s has no scores for %s" % (c, who))
        if c in base and c in chal:
            for name, get in SAME_FIELDS:
                if get(base[c]) != get(chal[c]):
                    res["problems"].append("clip %s: %s differs between the engines" % (c, name))
    if not res["problems"] and any(
            clip_mean(s[c], "lpips") is None for c in required for s in (base, chal)):
        res["problems"].append("a held-out clip has no LPIPS")
    nm = {"status": NOT_MEASURED}
    if res["problems"]:
        res.update(lpips_mean=dict(nm), lpips_groups=dict(nm), psnr_y=dict(nm))
        return res
    clips = required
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


def vram_ceiling_for(engine):
    """Plan: 1.0 GB per session, 2.0 GB for the neural engine (RIFE)."""
    return 2048.0 if engine.lower().startswith("rife") else 1024.0


def missed_count(r):
    """Every expected pair that was not delivered in time. engine_hold is the engine's own
    choice and is not a miss."""
    return r["late"] + r["busy"] + r["full"] + r["missed_feed"] + r["no_result"]


def timing_conditions(counted, problems, engine, target, vram_ceiling_mb, licensed):
    t = TARGETS[target]
    blocked = [p for p in problems
               if p["engine"] in (None, engine) and p["rate"] in (None, t["rate"])]
    recs = [r for r in counted if r["engine"] == engine and r["rate"] == t["rate"]]
    free = [r for r in recs if r["load"] == "free"]
    loaded = [r for r in recs if r["load"] == "60"]

    def nm(reason):
        return {"status": NOT_MEASURED, "reason": reason}

    def gate(runs, what):
        if blocked:
            return nm("an invalid or malformed timing file affects this engine and rate")
        if not runs:
            return nm("no %s run" % what)
        if not all(r["includes_all_pairs"] for r in runs):
            return nm("percentiles do not include every pair (includes_all_pairs is not true)")
        return None

    out = {}
    out["feed_to_ready_free"] = gate(free, "free") or {
        "status": PASS if max(r["p99"] for r in free) <= t["free_p99"] else FAIL,
        "p99_ms": max(r["p99"] for r in free), "limit_ms": t["free_p99"], "runs": len(free)}
    out["feed_to_ready_load60"] = gate(loaded, "60 % load") or {
        "status": PASS if max(r["p95"] for r in loaded) <= t["loaded_p95"]
        and max(r["p99"] for r in loaded) <= t["loaded_p99"] else FAIL,
        "p95_ms": max(r["p95"] for r in loaded), "p99_ms": max(r["p99"] for r in loaded),
        "limits_ms": [t["loaded_p95"], t["loaded_p99"]], "runs": len(loaded)}
    both = recs if free and loaded else []
    if blocked or not both or any(r["expected_pairs"] <= 0 for r in both):
        out["missed_frames"] = nm("needs valid free and 60 % load runs with expected pairs")
    else:
        worst, wr = max(((missed_count(r) / r["expected_pairs"], r) for r in both),
                        key=lambda x: x[0])
        out["missed_frames"] = {
            "status": PASS if worst <= 0.01 else FAIL, "worst_fraction": worst, "limit": 0.01,
            "worst_run": {"load": wr["load"], "missed": missed_count(wr),
                          "expected_pairs": wr["expected_pairs"]},
            "runs": len(both), "engine_hold": sum(r["engine_hold"] for r in both)}
    ceiling = vram_ceiling_mb if vram_ceiling_mb is not None else vram_ceiling_for(engine)
    sess = [r["session_mb"] for r in recs]
    if blocked or not recs or any(v is None for v in sess):
        out["vram"] = nm("no session_mb in the valid runs")
    else:
        out["vram"] = {"status": PASS if max(sess) <= ceiling else FAIL,
                       "session_mb": float(max(sess)),
                       "process_peak_mb": max(r["process_peak_mb"] or 0 for r in recs),
                       "ceiling_mb": float(ceiling)}
    out["license"] = ({"status": PASS} if engine in licensed else {"status": NOT_MEASURED})
    return out


def verdict(statuses):
    if FAIL in statuses:
        return FAIL
    if NOT_MEASURED in statuses:
        return "undecided"
    return PASS


def classify_timing(timing_list, timing_names, fmt):
    """Splits the timing records into counted runs, problems and excluded runs."""
    params = dict(TIMING_PARAMS, format=fmt)
    counted, problems, excluded = [], [], []
    for i, rec in enumerate(timing_list):
        name = timing_names[i] if timing_names else "timing #%d" % i
        v, prob = timing_view(rec)
        if v is None:
            problems.append({"file": name, "engine": None, "rate": None, "problem": prob})
            continue
        ident = {"file": name, "engine": v["engine"], "rate": v["rate"], "load": v["load"]}
        if v["mode"] == "max":
            excluded.append(dict(ident, reason="max mode is not comparable with paced runs"))
        elif not v["valid"]:
            problems.append(dict(ident, problem="invalid run: " + (v["reason"] or "no reason")))
        else:
            why = [k + " " + str(v[k]) for k in ("width", "height", "format") if v[k] != params[k]]
            if v["seconds"] < params["min_seconds"]:
                why.append("seconds %g" % v["seconds"])
            if v["mode"] != params["mode"]:
                why.append("mode " + v["mode"])
            if why:
                excluded.append(dict(ident,
                                     reason="outside the rule parameters: " + ", ".join(why)))
            else:
                counted.append(v)
    return counted, problems, excluded, params


def check_manifest(scores, manifest):
    for eng, clips in scores.items():
        for c, s in clips.items():
            m = manifest["clips"].get(c)
            if m is not None and bool(m.get("held_out")) != s["held_out"]:
                raise MetricsError("clip %s: held_out of %s disagrees with the manifest"
                                   % (c, eng))


def build(scores_list, timing_list, baseline="amf", vram_ceiling_mb=None, licensed=(),
          manifest=None, fmt=TIMING_PARAMS["format"], timing_names=None):
    scores = index_scores(scores_list)
    held_names = None
    if manifest is not None:
        check_manifest(scores, manifest)
        held_names = sorted(c for c, m in manifest["clips"].items() if m.get("held_out"))
    counted, problems, excluded, params = classify_timing(timing_list, timing_names, fmt)
    clip_kinds = {s["clip"]["name"]: s.get("clip_kind") for e in scores.values()
                  for s in e.values()}
    warnings = []
    if not any(k == "real" for k in clip_kinds.values()):
        warnings.append("No real clips were scored. Every number below comes from synthetic "
                        "clips only (limits: horizontal panning, artificial textures) and cannot "
                        "decide the replacement rule.")
    held = set(held_names) if held_names is not None else {
        c for c, s in scores.get(baseline, {}).items() if s["held_out"]}
    if len(held) < stats.MIN_CLIPS:
        warnings.append("Only %d held-out clips: the bootstrap interval is wide and unreliable "
                        "(fewer than %d); a tie means the baseline stays." % (len(held),
                                                                              stats.MIN_CLIPS))
    for eng, clips in scores.items():
        if any(not s["cut_info"] for s in clips.values() if s.get("group") == "Scene change"):
            warnings.append("Engine %s: a Scene change clip had no info file, cuts were not "
                            "separated." % eng)
    if problems:
        warnings.append("%d timing file(s) are invalid or malformed: the conditions they touch "
                        "are not measured." % len(problems))
    verdicts = []
    for chal in sorted(e for e in scores if e != baseline):
        if baseline in scores:
            q = compare(scores, baseline, chal, held_names)
        else:
            q = {"challenger": chal, "baseline": baseline, "held_out_clips": [],
                 "problems": ["no scores for the baseline engine " + baseline],
                 "lpips_mean": {"status": NOT_MEASURED}, "lpips_groups": {"status": NOT_MEASURED},
                 "psnr_y": {"status": NOT_MEASURED}}
        real_held = any(scores.get(chal, {}).get(c, {}).get("clip_kind") == "real"
                        for c in q["held_out_clips"])
        per_target = {}
        for target in TARGETS:
            tc = timing_conditions(counted, problems, chal, target, vram_ceiling_mb,
                                   set(licensed))
            statuses = [q["lpips_mean"]["status"], q["lpips_groups"]["status"],
                        q["psnr_y"]["status"]] + [v["status"] for v in tc.values()]
            entry = {"conditions": tc, "verdict": verdict(statuses)}
            if entry["verdict"] == PASS and not real_held:
                entry["verdict"] = "undecided"
                entry["reason"] = ("no real held-out clip was scored: synthetic clips alone "
                                   "cannot pass the rule")
            per_target[str(target)] = entry
        verdicts.append({"quality": q, "targets": per_target})
    return {"schema": SCHEMA, "kind": "report", "baseline": baseline, "warnings": warnings,
            "engines": {e: {"clips": sorted(c)} for e, c in scores.items()},
            "scores": {e: {c: {"group": s["group"], "held_out": s["held_out"],
                               "clip_kind": s.get("clip_kind"), "sha256": s["clip"].get("sha256"),
                               "pairs": s["pairs"], "summary": s["summary"], "run": s["run"],
                               "engine_options": s["engine_options"]}
                           for c, s in clips.items()} for e, clips in scores.items()},
            "timing": counted, "timing_problems": problems, "timing_excluded": excluded,
            "timing_parameters": params, "verdicts": verdicts, "bootstrap": {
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
    tp = rep["timing_parameters"]
    out += ["Runs that count for the rule: paced, %dx%d, %s, at least %g s." % (
        tp["width"], tp["height"], tp["format"], tp["min_seconds"]), ""]
    if rep["timing"]:
        out += [table(["engine", "pairs/s", "load", "p95 ms", "p99 ms", "expected", "missed",
                       "engine hold", "session MB", "process peak MB"],
                      [[t["engine"], t["rate"], t["load"], f(t["p95"], 2), f(t["p99"], 2),
                        t["expected_pairs"], missed_count(t), t["engine_hold"],
                        f(t["session_mb"], 0), f(t["process_peak_mb"], 0)]
                       for t in rep["timing"]]), ""]
    else:
        out += ["No usable timing run: every timing condition is not measured.", ""]
    if rep["timing_problems"]:
        out += ["Invalid or malformed timing files (they make conditions not measured):", "",
                table(["file", "engine", "pairs/s", "problem"],
                      [[p["file"], p["engine"] or "-", p["rate"] or "-", p["problem"]]
                       for p in rep["timing_problems"]]), ""]
    if rep["timing_excluded"]:
        out += ["Runs not used for the rule:", "",
                table(["file", "engine", "pairs/s", "load", "why"],
                      [[p["file"], p["engine"], p["rate"], p["load"], p["reason"]]
                       for p in rep["timing_excluded"]]), ""]
    out += ["## Decision rule (plan 6.6), baseline `%s`, held-out clips" % rep["baseline"], ""]
    if not rep["verdicts"]:
        out += ["No challenger engine in the inputs.", ""]
    for v in rep["verdicts"]:
        q = v["quality"]
        out += ["### `%s` against `%s`" % (q["challenger"], q["baseline"]), "",
                "Held-out clips compared: %s" % (", ".join(q["held_out_clips"]) or "none"), ""]
        if q["problems"]:
            out += ["Quality conditions are not measured because:", ""] + [
                "- " + x for x in q["problems"]] + [""]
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
            out += ["Target %s (%d pairs/s): **%s**%s" % (
                tgt, t["rate"], tv["verdict"], " (" + tv["reason"] + ")" if "reason" in tv else ""),
                "",
                    table(["condition", "result", "numbers"], trows), ""]
    out += ["Verdict values: pass (every condition passes), fail (one fails), undecided (none "
            "fails but some are not measured).", ""]
    return "\n".join(out)


def main(args):
    scores_list = [load_json(p) for p in args.runs]
    names = [os.path.basename(p) for p in (args.timing or [])]
    timing_list = []
    for p in (args.timing or []):
        try:
            timing_list.append(load_json(p))
        except (OSError, ValueError):
            timing_list.append(None)  # listed as malformed, never dropped
    manifest = load_json(args.manifest) if args.manifest else None
    rep = build(scores_list, timing_list, args.baseline, args.vram_ceiling_mb,
                [x for x in (args.licensed or "").split(",") if x], manifest, args.format, names)
    rep["inputs"] = {"scores": [os.path.basename(p) for p in args.runs],
                     "timing": [os.path.basename(p) for p in (args.timing or [])]}
    os.makedirs(args.out, exist_ok=True)
    with open(os.path.join(args.out, "report.json"), "w", encoding="utf-8") as fh:
        json.dump(rep, fh, indent=1)
    with open(os.path.join(args.out, "report.md"), "w", encoding="utf-8") as fh:
        fh.write(markdown(rep))
    return 0
