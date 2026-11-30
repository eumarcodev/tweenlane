import copy
import json
import os
import unittest

from tests import common
from tw_metrics import report, score
from tw_metrics.errors import MetricsError

GROUPS = ["Synthetic", "Fast motion", "Occlusion", "Text and HUD", "Scene change"]
NM = "not measured"


def make_scores(engine, clip, group, held_out, lpips, psnr, kind="real", cut_info=True):
    records = [{"k": k, "status": "ok", "psnr_y": psnr, "psnr_rgb": psnr, "ssim_y": 0.9,
                "lpips": lpips * (1 + 0.1 * (k % 3)), "worst_block_psnr_y": psnr - 3}
               for k in range(30)]
    return {"schema": 1, "kind": "scores", "engine": engine, "engine_options": {},
            "clip": {"name": clip, "sha256": "ab" * 32}, "group": group, "held_out": held_out,
            "clip_kind": kind, "width": 3840, "height": 2160, "pairs": 30, "cut_info": cut_info,
            "source_fps": {"num": 60, "den": 1},
            "run": {"driver": "x", "adapter": "y", "guard_log": "g.log", "git_commit": "c"},
            "summary": score.summarize_frames(records), "frames": records}


def timing(engine, rate, load="free", p95=5.0, p99=8.0, expected=1000, late=0, busy=0, full=0,
           missed_feed=0, engine_hold=0, no_result=0, session=500.0, peak=900.0, valid=True,
           includes=True, width=3840, height=2160, fmt="rgba8", seconds=60, mode="paced"):
    delivered = expected - no_result
    return {"engine": engine, "rate": rate, "load": load, "width": width, "height": height,
            "format": fmt, "seconds": seconds, "mode": mode, "valid": valid,
            "reason": "" if valid else "aborted by the guard",
            "summary": {"expected_pairs": expected, "delivered": delivered, "late": late,
                        "busy": busy, "full": full, "missed_feed": missed_feed,
                        "engine_hold": engine_hold, "no_result": no_result,
                        "feed_to_ready_ms": {"p50": 3.0, "p95": p95, "p99": p99, "max": p99 + 1,
                                             "includes_all_pairs": includes}},
            "vram": {"session_mb": session, "process_peak_mb": peak}}


def good_timing(engine="rife", rate=30):
    return [timing(engine, rate, "free"), timing(engine, rate, "60", p95=9.0, p99=14.0)]


def fleet(base_lpips, chal_lpips, chal_psnr=40.0, groups=GROUPS, kind="real"):
    out = []
    for i, g in enumerate(groups):
        out.append(make_scores("amf", "held%d" % i, g, True, base_lpips * (1 + 0.05 * i), 40.0,
                               kind))
        out.append(make_scores("rife", "held%d" % i, g, True, chal_lpips * (1 + 0.05 * i),
                               chal_psnr, kind))
        out.append(make_scores("amf", "tune%d" % i, g, False, base_lpips, 40.0, kind))
        out.append(make_scores("rife", "tune%d" % i, g, False, chal_lpips, chal_psnr, kind))
    return out


def build(scores, timings, **kw):
    kw.setdefault("licensed", ["rife"])
    return report.build(scores, timings, **kw)


def cond(rep, key, target="1"):
    return rep["verdicts"][0]["targets"][target]["conditions"][key]


def tverdict(rep, target="1"):
    return rep["verdicts"][0]["targets"][target]["verdict"]


def quality(rep):
    return rep["verdicts"][0]["quality"]


class Verdict(unittest.TestCase):
    def test_clear_win_passes_target_one(self):
        rep = build(fleet(0.10, 0.07), good_timing())
        q = quality(rep)
        self.assertEqual([q[k]["status"] for k in ("lpips_mean", "lpips_groups", "psnr_y")],
                         ["pass"] * 3)
        self.assertEqual(tverdict(rep), "pass")
        self.assertEqual(tverdict(rep, "2"), "undecided")  # no 60 pairs/s runs

    def test_default_baseline_is_amf(self):
        self.assertEqual(build(fleet(0.10, 0.07), good_timing())["baseline"], "amf")

    def test_no_real_clips_never_pass(self):
        rep = build(fleet(0.10, 0.07, kind="synthetic"), good_timing())
        self.assertEqual(tverdict(rep), "undecided")
        self.assertIn("real held-out clip", rep["verdicts"][0]["targets"]["1"]["reason"])
        self.assertIn("No real clips", " ".join(rep["warnings"]))

    def test_no_real_clips_a_fail_stays_a_fail(self):
        rep = build(fleet(0.10, 0.091, kind="synthetic"), good_timing())
        self.assertEqual(tverdict(rep), "fail")

    def test_nine_percent_fails_condition_one_and_ten_passes(self):
        self.assertEqual(quality(build(fleet(0.10, 0.091), []))["lpips_mean"]["status"], "fail")
        self.assertEqual(quality(build(fleet(0.10, 0.08999), []))["lpips_mean"]["status"], "pass")

    def test_a_group_more_than_five_percent_worse_fails(self):
        scores = fleet(0.10, 0.05)
        for s in scores:
            if s["engine"] == "rife" and s["group"] == "Occlusion":
                for r in s["frames"]:
                    r["lpips"] = 0.10 * 1.1 * 1.1 * 1.06
                s["summary"] = score.summarize_frames(s["frames"])
        q = quality(build(scores, []))
        self.assertEqual(q["lpips_groups"]["groups"]["Occlusion"]["status"], "fail")
        self.assertEqual(q["lpips_groups"]["status"], "fail")

    def test_psnr_limit(self):
        self.assertEqual(quality(build(fleet(0.10, 0.05, chal_psnr=39.69), []))["psnr_y"]["status"],
                         "fail")
        self.assertEqual(quality(build(fleet(0.10, 0.05, chal_psnr=39.71), []))["psnr_y"]["status"],
                         "pass")

    def test_interval_crossing_zero_is_a_tie(self):
        scores = fleet(0.10, 0.05)
        for s in scores:
            if s["engine"] == "rife" and s["held_out"]:
                for r in s["frames"]:
                    r["lpips"] = 0.02 if s["clip"]["name"] in ("held0", "held1") else 0.2
        lm = quality(build(scores, []))["lpips_mean"]
        self.assertTrue(lm["tie"])
        self.assertEqual(lm["status"], "fail")

    def test_warnings(self):
        rep = build(fleet(0.10, 0.05, groups=GROUPS[:3]), [])
        self.assertIn("Only 3 held-out clips", " ".join(rep["warnings"]))

    def test_baseline_missing_is_not_decided(self):
        scores = [s for s in fleet(0.10, 0.05) if s["engine"] == "rife"]
        self.assertEqual(tverdict(build(scores, [])), "undecided")

    def test_two_scores_for_the_same_clip_are_an_error(self):
        s = make_scores("amf", "a", "Easy", True, 0.1, 40.0)
        with self.assertRaises(MetricsError):
            build([s, s], [])


class SameClips(unittest.TestCase):
    def test_challenger_missing_a_held_out_clip_is_not_measured(self):
        scores = [s for s in fleet(0.10, 0.05)
                  if not (s["engine"] == "rife" and s["clip"]["name"] == "held3")]
        q = quality(build(scores, good_timing()))
        for k in ("lpips_mean", "lpips_groups", "psnr_y"):
            self.assertEqual(q[k]["status"], NM)
        self.assertIn("held3", " ".join(q["problems"]))
        self.assertEqual(tverdict(build(scores, good_timing())), "undecided")

    def test_different_sha256_size_fps_or_pairs_is_not_measured(self):
        for key, value in (("sha", "cd" * 32), ("width", 1920), ("height", 1080),
                           ("source_fps", {"num": 120, "den": 1}), ("pairs", 31)):
            scores = fleet(0.10, 0.05)
            for s in scores:
                if s["engine"] == "rife" and s["clip"]["name"] == "held2":
                    if key == "sha":
                        s["clip"]["sha256"] = value
                    else:
                        s[key] = value
            q = quality(build(scores, good_timing()))
            self.assertEqual(q["lpips_mean"]["status"], NM, key)
            self.assertIn("held2", " ".join(q["problems"]), key)

    def test_held_out_flag_that_differs_is_an_error(self):
        scores = fleet(0.10, 0.05)
        for s in scores:
            if s["engine"] == "rife" and s["clip"]["name"] == "held1":
                s["held_out"] = False
        with self.assertRaises(MetricsError):
            build(scores, [])

    def test_the_manifest_defines_the_held_out_set(self):
        manifest = {"clips": {"held%d" % i: {"held_out": True} for i in range(5)}}
        manifest["clips"].update({"extra": {"held_out": True}})  # nobody scored it
        q = quality(build(fleet(0.10, 0.05), good_timing(), manifest=manifest))
        self.assertEqual(q["lpips_mean"]["status"], NM)
        self.assertIn("extra", " ".join(q["problems"]))
        manifest["clips"].pop("extra")
        self.assertEqual(quality(build(fleet(0.10, 0.05), [], manifest=manifest))
                         ["lpips_mean"]["status"], "pass")

    def test_manifest_and_scores_disagree_is_an_error(self):
        manifest = {"clips": {"held%d" % i: {"held_out": i != 2} for i in range(5)}}
        with self.assertRaises(MetricsError):
            build(fleet(0.10, 0.05), [], manifest=manifest)


class Missed(unittest.TestCase):
    def run_with(self, **kw):
        rep = build(fleet(0.10, 0.05), [timing("rife", 30, "free", **kw),
                                        timing("rife", 30, "60", p95=9, p99=14)])
        return cond(rep, "missed_frames")

    def test_every_kind_of_miss_counts(self):
        for key in ("late", "busy", "full", "missed_feed", "no_result"):
            self.assertEqual(self.run_with(**{key: 10})["status"], "pass", key)
            self.assertEqual(self.run_with(**{key: 11})["status"], "fail", key)

    def test_engine_hold_is_reported_apart_not_missed(self):
        c = self.run_with(engine_hold=500)
        self.assertEqual(c["status"], "pass")
        self.assertEqual(c["engine_hold"], 500)

    def test_a_bad_loaded_run_is_not_hidden_by_good_free_runs(self):
        rep = build(fleet(0.10, 0.05), [timing("rife", 30, "free"), timing("rife", 30, "free"),
                                        timing("rife", 30, "60", p95=9, p99=14, busy=50)])
        c = cond(rep, "missed_frames")
        self.assertEqual(c["status"], "fail")
        self.assertAlmostEqual(c["worst_fraction"], 0.05)
        self.assertEqual(c["worst_run"]["load"], "60")

    def test_it_needs_both_free_and_loaded_runs(self):
        rep = build(fleet(0.10, 0.05), [timing("rife", 30, "free")])
        self.assertEqual(cond(rep, "missed_frames")["status"], NM)


class TimingRuns(unittest.TestCase):
    def status(self, timings, key="feed_to_ready_free", target="1"):
        return cond(build(fleet(0.10, 0.05), timings), key, target)["status"]

    def test_limits_per_target(self):
        self.assertEqual(self.status([timing("rife", 30, p99=10.5)]), "fail")
        self.assertEqual(self.status([timing("rife", 30, p99=9.9)]), "pass")
        self.assertEqual(self.status([timing("rife", 60, p99=9.0)], target="2"), "fail")  # 8.3

    def test_percentiles_are_checked_in_the_worst_run(self):
        self.assertEqual(self.status([timing("rife", 30, p99=5), timing("rife", 30, p99=12)]),
                         "fail")

    def test_invalid_run_makes_conditions_not_measured_and_is_listed(self):
        ts = good_timing() + [timing("rife", 30, "free", valid=False)]
        rep = build(fleet(0.10, 0.05), ts)
        for key in ("feed_to_ready_free", "feed_to_ready_load60", "missed_frames"):
            self.assertEqual(cond(rep, key)["status"], NM, key)
        self.assertEqual(len(rep["timing_problems"]), 1)
        self.assertIn("aborted", rep["timing_problems"][0]["problem"])
        self.assertEqual(tverdict(rep), "undecided")

    def test_malformed_file_is_listed_and_blocks_everything(self):
        rep = build(fleet(0.10, 0.05), good_timing() + [{"nonsense": 1}])
        self.assertEqual(len(rep["timing_problems"]), 1)
        self.assertEqual(cond(rep, "feed_to_ready_free")["status"], NM)

    def test_unusable_runs_are_excluded_and_listed_not_counted(self):
        bad = [timing("rife", 30, p99=99, width=1920, height=1080),
               timing("rife", 30, p99=99, fmt="nv12"),
               timing("rife", 30, p99=99, mode="max"),
               timing("rife", 30, p99=99, seconds=20)]
        rep = build(fleet(0.10, 0.05), good_timing() + bad)
        self.assertEqual(cond(rep, "feed_to_ready_free")["status"], "pass")
        self.assertEqual(len(rep["timing_excluded"]), 4)
        self.assertEqual(rep["timing_parameters"]["width"], 3840)
        self.assertEqual(tverdict(rep), "pass")

    def test_percentiles_must_include_all_pairs(self):
        ts = [timing("rife", 30, "free", includes=False), timing("rife", 30, "60", p99=14)]
        rep = build(fleet(0.10, 0.05), ts)
        self.assertEqual(cond(rep, "feed_to_ready_free")["status"], NM)
        self.assertEqual(tverdict(rep), "undecided")


class Vram(unittest.TestCase):
    def test_session_not_process_peak_and_both_shown(self):
        rep = build(fleet(0.10, 0.05), [timing("rife", 30, session=900, peak=5000),
                                        timing("rife", 30, "60", session=900, peak=5000)])
        c = cond(rep, "vram")
        self.assertEqual(c["status"], "pass")
        self.assertEqual((c["session_mb"], c["process_peak_mb"], c["ceiling_mb"]),
                         (900.0, 5000.0, 2048.0))

    def test_default_ceilings_come_from_the_engine_name(self):
        for eng, ceiling in (("rife", 2048.0), ("rife-4.25-lite", 2048.0), ("blend", 1024.0)):
            scores = [s for s in fleet(0.10, 0.05) if s["engine"] != "rife"]
            for s in list(scores):
                if s["engine"] == "amf":
                    c = copy.deepcopy(s)
                    c["engine"] = eng
                    scores.append(c)
            rep = build(scores, [timing(eng, 30, session=1500)])
            c = [v for v in rep["verdicts"] if v["quality"]["challenger"] == eng][0]
            vr = c["targets"]["1"]["conditions"]["vram"]
            self.assertEqual(vr["ceiling_mb"], ceiling)
            self.assertEqual(vr["status"], "pass" if ceiling > 1500 else "fail")

    def test_missing_session_value_is_not_measured(self):
        t = timing("rife", 30)
        del t["vram"]["session_mb"]
        self.assertEqual(cond(build(fleet(0.10, 0.05), [t]), "vram")["status"], NM)


class Output(unittest.TestCase):
    def test_files_have_tables_and_no_paths(self):
        scores = fleet(0.10, 0.05, kind="synthetic")
        with common.scratch() as d:
            paths = []
            for i, s in enumerate(scores):
                p = os.path.join(d, "s%d.json" % i)
                with open(p, "w") as f:
                    json.dump(s, f)
                paths.append(p)
            tp = os.path.join(d, "t.json")
            with open(tp, "w") as f:
                json.dump(timing("rife", 30, "free"), f)

            class Args:
                runs, timing, out = paths, [tp], os.path.join(d, "out")
                baseline, vram_ceiling_mb, licensed = "amf", None, "rife"
                manifest, format = None, "rgba8"

            self.assertEqual(report.main(Args), 0)
            with open(os.path.join(d, "out", "report.md"), encoding="utf-8") as f:
                md = f.read()
            with open(os.path.join(d, "out", "report.json"), encoding="utf-8") as f:
                js = f.read()
        for text in (md, js):
            self.assertNotIn(d.replace("\\", "/"), text.replace("\\\\", "/").replace("\\", "/"))
        self.assertIn("| clip | group |", md)
        self.assertIn("Decision rule", md)
        self.assertIn("No real clips were scored", md)
        self.assertIn("not measured", md)
        self.assertNotIn("C:", md)


if __name__ == "__main__":
    unittest.main()
