import json
import os
import unittest

from tests import common
from tw_metrics import report, score

GROUPS = ["Synthetic", "Fast motion", "Occlusion", "Text and HUD", "Scene change"]


def make_scores(engine, clip, group, held_out, lpips, psnr, kind="synthetic", cut_info=True):
    records = [{"k": k, "status": "ok", "psnr_y": psnr, "psnr_rgb": psnr, "ssim_y": 0.9,
                "lpips": lpips * (1 + 0.1 * (k % 3)), "worst_block_psnr_y": psnr - 3}
               for k in range(30)]
    return {"schema": 1, "kind": "scores", "engine": engine, "engine_options": {},
            "clip": {"name": clip, "sha256": "ab" * 32}, "group": group, "held_out": held_out,
            "clip_kind": kind, "width": 3840, "height": 2160, "pairs": 30, "cut_info": cut_info,
            "run": {"driver": "x", "adapter": "y", "guard_log": "g.log", "git_commit": "c"},
            "summary": score.summarize_frames(records), "frames": records}


def timing(engine, rate, load, p95, p99, late=0, pairs=1000, vram=500.0):
    return {"engine": engine, "rate": rate, "load": load, "summary": {
        "feed_to_ready_ms": {"p95": p95, "p99": p99}, "late": late, "pairs": pairs},
        "vram": {"peak_mb": vram}}


def fleet(base_lpips, chal_lpips, chal_psnr=40.0, groups=GROUPS):
    out = []
    for i, g in enumerate(groups):
        out.append(make_scores("frc", "held%d" % i, g, True, base_lpips * (1 + 0.05 * i), 40.0))
        out.append(make_scores("rife", "held%d" % i, g, True, chal_lpips * (1 + 0.05 * i),
                               chal_psnr))
        out.append(make_scores("frc", "tune%d" % i, g, False, base_lpips, 40.0))
        out.append(make_scores("rife", "tune%d" % i, g, False, chal_lpips, chal_psnr))
    return out


def status(rep, key, target="1"):
    return rep["verdicts"][0]["targets"][target]["conditions"][key]["status"]


class Verdict(unittest.TestCase):
    def test_clear_win_passes_the_quality_conditions(self):
        t = [timing("rife", 30, "free", 6, 8), timing("rife", 30, "60", 9, 14)]
        rep = report.build(fleet(0.10, 0.07), t, licensed=["rife"], vram_ceiling_mb=2000)
        q = rep["verdicts"][0]["quality"]
        self.assertEqual(q["lpips_mean"]["status"], "pass")
        self.assertEqual(q["lpips_groups"]["status"], "pass")
        self.assertEqual(q["psnr_y"]["status"], "pass")
        self.assertEqual(rep["verdicts"][0]["targets"]["1"]["verdict"], "pass")
        # target 2 has no timing at 60 pairs/s: not decided, not passed
        self.assertEqual(rep["verdicts"][0]["targets"]["2"]["verdict"], "undecided")

    def test_only_nine_percent_better_fails_condition_one(self):
        rep = report.build(fleet(0.10, 0.091), [])
        self.assertEqual(rep["verdicts"][0]["quality"]["lpips_mean"]["status"], "fail")

    def test_exactly_ten_percent_passes_condition_one(self):
        rep = report.build(fleet(0.10, 0.08999), [])
        self.assertEqual(rep["verdicts"][0]["quality"]["lpips_mean"]["status"], "pass")

    def test_a_group_five_percent_worse_fails(self):
        scores = fleet(0.10, 0.05)
        for s in scores:
            if s["engine"] == "rife" and s["group"] == "Occlusion":
                for r in s["frames"]:
                    r["lpips"] = 0.10 * 1.1 * 1.1 * 1.06
                s["summary"] = score.summarize_frames(s["frames"])
        rep = report.build(scores, [])
        q = rep["verdicts"][0]["quality"]
        self.assertEqual(q["lpips_groups"]["status"], "fail")
        self.assertEqual(q["lpips_groups"]["groups"]["Occlusion"]["status"], "fail")

    def test_psnr_lower_by_more_than_0_3_fails(self):
        rep = report.build(fleet(0.10, 0.05, chal_psnr=39.69), [])
        self.assertEqual(rep["verdicts"][0]["quality"]["psnr_y"]["status"], "fail")
        rep = report.build(fleet(0.10, 0.05, chal_psnr=39.71), [])
        self.assertEqual(rep["verdicts"][0]["quality"]["psnr_y"]["status"], "pass")

    def test_timing_limits_per_target(self):
        t = [timing("rife", 30, "free", 6, 10.5)]
        rep = report.build(fleet(0.10, 0.05), t)
        self.assertEqual(status(rep, "feed_to_ready_free"), "fail")
        t = [timing("rife", 30, "free", 6, 9.9), timing("rife", 60, "free", 6, 9.0)]
        rep = report.build(fleet(0.10, 0.05), t)
        self.assertEqual(status(rep, "feed_to_ready_free", "1"), "pass")
        self.assertEqual(status(rep, "feed_to_ready_free", "2"), "fail")  # 8.3 ms limit
        self.assertEqual(status(rep, "feed_to_ready_load60", "1"), "not measured")

    def test_late_frames_over_one_percent_fail(self):
        rep = report.build(fleet(0.10, 0.05), [timing("rife", 30, "free", 1, 2, late=11)])
        self.assertEqual(status(rep, "late_frames"), "fail")
        rep = report.build(fleet(0.10, 0.05), [timing("rife", 30, "free", 1, 2, late=10)])
        self.assertEqual(status(rep, "late_frames"), "pass")

    def test_missing_pieces_are_not_measured_never_pass(self):
        rep = report.build(fleet(0.10, 0.05), [])
        for key in ("feed_to_ready_free", "feed_to_ready_load60", "late_frames", "vram", "license"):
            self.assertEqual(status(rep, key), "not measured")
        self.assertEqual(rep["verdicts"][0]["targets"]["1"]["verdict"], "undecided")

    def test_a_failure_wins_over_not_measured(self):
        rep = report.build(fleet(0.10, 0.091), [])
        self.assertEqual(rep["verdicts"][0]["targets"]["1"]["verdict"], "fail")

    def test_interval_that_crosses_zero_is_a_tie(self):
        scores = fleet(0.10, 0.05)
        for s in scores:  # alternate: the challenger wins on some clips and loses on others
            if s["engine"] == "rife" and s["held_out"]:
                for r in s["frames"]:
                    r["lpips"] = 0.02 if s["clip"]["name"] in ("held0", "held1") else 0.2
        rep = report.build(scores, [])
        lm = rep["verdicts"][0]["quality"]["lpips_mean"]
        self.assertTrue(lm["tie"])
        self.assertEqual(lm["status"], "fail")

    def test_synthetic_only_and_few_clips_warnings(self):
        rep = report.build(fleet(0.10, 0.05, groups=GROUPS[:3]), [])
        text = " ".join(rep["warnings"])
        self.assertIn("No real clips", text)
        self.assertIn("Only 3 held-out clips", text)
        rep = report.build([make_scores("frc", "r", "Easy", True, 0.1, 40.0, kind="real")], [])
        self.assertNotIn("No real clips", " ".join(rep["warnings"]))

    def test_baseline_missing(self):
        scores = [s for s in fleet(0.10, 0.05) if s["engine"] == "rife"]
        rep = report.build(scores, [])
        self.assertEqual(rep["verdicts"][0]["targets"]["1"]["verdict"], "undecided")

    def test_two_scores_for_the_same_clip_are_an_error(self):
        s = make_scores("frc", "a", "Easy", True, 0.1, 40.0)
        with self.assertRaises(Exception):
            report.build([s, s], [])


class Output(unittest.TestCase):
    def test_files_have_tables_and_no_paths(self):
        scores = fleet(0.10, 0.05)
        with common.scratch() as d:
            paths = []
            for i, s in enumerate(scores):
                p = os.path.join(d, "s%d.json" % i)
                with open(p, "w") as f:
                    json.dump(s, f)
                paths.append(p)
            tp = os.path.join(d, "t.json")
            with open(tp, "w") as f:
                json.dump(timing("rife", 30, "free", 6, 8), f)

            class Args:
                runs, timing, out = paths, [tp], os.path.join(d, "out")
                baseline, vram_ceiling_mb, licensed = "frc", 2000.0, "rife"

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
