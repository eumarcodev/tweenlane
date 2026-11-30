import json
import math
import os
import unittest

import numpy as np

from tests import common
from tw_metrics import image_metrics as im, score, video
from tw_metrics.errors import MetricsError
from tw_metrics.lpips_tiled import Lpips

W, H, N = 160, 96, 6


class Pipeline(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not os.environ.get("TORCH_HOME"):
            common.need("TORCH_HOME is not set")
        cls.lp = Lpips(threads=2)
        cls.frames, cls.info = common.synth_frames("motion", W, H, 30, 2 * N + 1)
        cls.tmp = common.scratch()
        cls.ref = os.path.join(cls.tmp.name, "ref.mkv")
        common.encode(cls.frames, cls.ref)
        cls.sha = common.sha256_file(cls.ref)
        cls.truth = [cls.frames[2 * k + 1] for k in range(N)]
        cls.a = [cls.frames[2 * k] for k in range(N)]

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_case(self, shown, status=None, manifest=None, info=None, lpips=True, name="case"):
        folder = os.path.join(self.tmp.name, name)
        os.makedirs(folder, exist_ok=True)
        common.encode(shown, os.path.join(folder, "generated.mkv"))
        run = common.write_run(folder, status or ["ok"] * len(shown), W, H, name=name,
                               sha=self.sha)
        out = os.path.join(folder, "scores.json")
        return score.score_run(self.ref, run, out, manifest, info, self.lp if lpips else None)

    def test_decoding_keeps_the_channel_order(self):
        px = np.zeros((4, 4, 3), np.uint8)
        px[...] = (200, 50, 10)
        path = os.path.join(self.tmp.name, "rgb.mkv")
        common.encode([px], path)
        self.assertEqual(tuple(next(video.read_frames(path, 4, 4))[0, 0]), (200, 50, 10))

    def test_perfect_run_is_identical_and_pairs_with_the_odd_frames(self):
        s = self.run_case(self.truth, name="perfect")
        for r in s["frames"]:
            self.assertIsNone(r["psnr_y"])
            self.assertIn("psnr_y", r["inf"])
            self.assertEqual(r["ssim_y"], 1.0)
            self.assertLess(r["lpips"], 1e-6)
        sm = s["summary"]
        self.assertEqual(sm["identical_pairs"], N)
        self.assertEqual(sm["psnr_y"]["mean"], 100.0)
        self.assertEqual(sm["scored_pairs"], N)
        with open(os.path.join(self.tmp.name, "perfect", "scores.json"), "r") as f:
            self.assertEqual(json.load(f)["engine"], "test")

    def test_pairing_shifted_by_one_is_worse_on_every_metric(self):
        good = self.run_case(self.truth, name="good")["summary"]
        shifted = self.truth[1:] + [self.truth[-1]]  # shows truth k+1 for pair k
        bad = self.run_case(shifted, name="shifted")["summary"]
        self.assertLess(bad["psnr_y"]["mean"], good["psnr_y"]["mean"])
        self.assertLess(bad["psnr_rgb"]["mean"], good["psnr_rgb"]["mean"])
        self.assertLess(bad["ssim_y"]["mean"], good["ssim_y"]["mean"])
        self.assertGreater(bad["lpips"]["mean"], good["lpips"]["mean"])
        self.assertLess(bad["worst_block_psnr_y"]["mean"], good["worst_block_psnr_y"]["mean"])

    def test_hold_run_scores_picture_a_against_the_truth(self):
        s = self.run_case(self.a, status=["hold"] * N, name="hold")
        self.assertEqual(s["summary"]["holds"], N)
        for k, r in enumerate(s["frames"]):
            self.assertEqual(r["status"], "hold")
            self.assertAlmostEqual(r["psnr_y"], im.psnr_y(self.a[k], self.truth[k]), places=9)
            self.assertAlmostEqual(r["psnr_rgb"], im.psnr_rgb(self.a[k], self.truth[k]), places=9)

    def test_count_mismatch_is_an_error(self):
        with self.assertRaises(MetricsError):
            self.run_case(self.truth[:-1], name="short")
        folder = os.path.join(self.tmp.name, "short")
        run = common.write_run(folder, ["ok"] * (N - 1), W, H, sha=self.sha)  # pairs says 5, reference has 13
        with self.assertRaises(MetricsError):
            score.score_run(self.ref, run, os.path.join(folder, "s.json"), lpips_model=None)

    def test_size_mismatch_is_an_error(self):
        small = [f[:48, :80].copy() for f in self.truth]
        folder = os.path.join(self.tmp.name, "small")
        os.makedirs(folder, exist_ok=True)
        common.encode(small, os.path.join(folder, "generated.mkv"))
        run = common.write_run(folder, ["ok"] * N, 80, 48, sha=self.sha)
        with self.assertRaises(MetricsError):
            score.score_run(self.ref, run, os.path.join(folder, "s.json"), lpips_model=None)

    def test_truncated_generated_file_is_an_error(self):
        folder = os.path.join(self.tmp.name, "trunc")
        os.makedirs(folder, exist_ok=True)
        gen = os.path.join(folder, "generated.mkv")
        common.encode(self.truth, gen)
        with open(gen, "rb") as f:
            data = f.read()
        with open(gen, "wb") as f:
            f.write(data[: len(data) // 2])
        run = common.write_run(folder, ["ok"] * N, W, H, sha=self.sha)
        with self.assertRaises(MetricsError):
            score.score_run(self.ref, run, os.path.join(folder, "s.json"), lpips_model=None)

    def test_reference_with_another_sha256_is_an_error(self):
        folder = os.path.join(self.tmp.name, "sha")
        os.makedirs(folder, exist_ok=True)
        common.encode(self.truth, os.path.join(folder, "generated.mkv"))
        run = common.write_run(folder, ["ok"] * N, W, H, sha="ab" * 32)
        with self.assertRaisesRegex(MetricsError, "SHA-256"):
            score.score_run(self.ref, run, os.path.join(folder, "s.json"), lpips_model=None)

    def test_no_absolute_path_in_the_output(self):
        s = self.run_case(self.truth, lpips=False, name="paths")
        text = json.dumps(s)
        self.assertNotIn(self.tmp.name.replace("\\", "/"), text.replace("\\\\", "/"))
        self.assertNotIn(":\\\\", text)


class CutPairs(unittest.TestCase):
    def test_pair_that_contains_the_cut(self):
        self.assertEqual(score.cut_pairs([8], 6), {3})   # A=6, truth=7, B=8
        self.assertEqual(score.cut_pairs([7], 6), {3})   # A=6, truth=7 (new scene), B=8
        self.assertEqual(score.cut_pairs([6], 6), {2})   # A=4, truth=5, B=6 (new scene)
        self.assertEqual(score.cut_pairs([0], 6), set())
        self.assertEqual(score.cut_pairs([13], 6), set())

    def test_cut_clip_is_excluded_and_classified(self):
        if not os.environ.get("TORCH_HOME"):
            common.need("TORCH_HOME is not set")
        frames, info = common.synth_frames("cut", W, H, 30, 2 * N + 1)
        cut_k = [f["k"] for f in info["frames"] if f["cut"]]
        self.assertEqual(cut_k, [8])
        with common.scratch() as d:
            ref = os.path.join(d, "ref.mkv")
            common.encode(frames, ref)
            info_path = os.path.join(d, "info.json")
            with open(info_path, "w") as f:
                json.dump(info, f)
            cases = {"hold": lambda a, b: a,
                     "next": lambda a, b: b,
                     "blend": lambda a, b: ((a.astype(np.uint16) + b + 1) >> 1).astype(np.uint8)}
            expect = {"hold": "A", "next": "B", "blend": "mixed"}
            for name, make in cases.items():
                shown = [frames[2 * k + 1] for k in range(N)]
                shown[3] = make(frames[6], frames[8])
                folder = os.path.join(d, name)
                os.makedirs(folder)
                common.encode(shown, os.path.join(folder, "generated.mkv"))
                run = common.write_run(folder, ["ok"] * N, W, H, sha=common.sha256_file(ref))
                s = score.score_run(ref, run, os.path.join(folder, "s.json"), info_path=info_path,
                                    lpips_model=None)
                rec = s["frames"][3]
                self.assertTrue(rec["cut"])
                self.assertEqual(rec["category"], expect[name])
                self.assertNotIn("psnr_y", rec)
                self.assertEqual(s["summary"]["scored_pairs"], N - 1)
                self.assertEqual(s["summary"]["cut_pairs"]["count"], 1)
                self.assertEqual(s["summary"]["cut_pairs"]["mixed"], int(name == "blend"))
                # the cut pair does not enter the averages: every other pair is perfect
                self.assertEqual(s["summary"]["psnr_y"]["mean"], 100.0)


if __name__ == "__main__":
    unittest.main()
