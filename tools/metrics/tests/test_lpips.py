import os
import tempfile
import unittest

import numpy as np

from tests import common
from tw_metrics import contents
from tw_metrics import lpips_tiled as lt
from tw_metrics.errors import MetricsError


def need_weights():
    if not os.environ.get("TORCH_HOME"):
        common.need("TORCH_HOME is not set")


def damaged(kind, w, h, seed):
    cv = contents.canvas(kind, w + 8, h, seed)
    truth = contents.window(cv, 4, w)
    shown = contents.window(cv, 7, w).astype(float)
    shown += np.random.default_rng(seed).normal(0, 3, shown.shape)
    return truth, np.clip(np.rint(shown), 0, 255).astype(np.uint8)


class Offline(unittest.TestCase):
    def test_missing_weights_fail_instead_of_downloading(self):
        old = os.environ.get("TORCH_HOME")
        with tempfile.TemporaryDirectory() as d:
            os.environ["TORCH_HOME"] = d
            try:
                with self.assertRaises(MetricsError):
                    lt.check_weights()
            finally:
                if old is None:
                    del os.environ["TORCH_HOME"]
                else:
                    os.environ["TORCH_HOME"] = old

    def test_no_torch_home_fails(self):
        old = os.environ.pop("TORCH_HOME", None)
        try:
            with self.assertRaises(MetricsError):
                lt.check_weights()
        finally:
            if old is not None:
                os.environ["TORCH_HOME"] = old

    def test_layer_sizes(self):
        self.assertEqual(lt.layer_size(1080), (269, 134, 66, 66, 66))
        self.assertEqual(lt.layer_size(64)[0], 15)


class Lpips(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        need_weights()
        cls.lp = lt.Lpips(threads=2, tile=256, halo=64)

    def test_whole_equals_the_lpips_package(self):
        import torch
        t, s = damaged("waves", 160, 96, 1)

        def to(x):
            return torch.from_numpy(x).permute(2, 0, 1)[None].float() / 127.5 - 1.0

        with torch.no_grad():
            ref = float(self.lp.model(to(s), to(t)))
        self.assertAlmostEqual(self.lp.whole(s, t), ref, places=6)

    def test_identical_is_zero(self):
        t, _ = damaged("blocks", 160, 96, 1)
        self.assertLess(self.lp.whole(t, t), 1e-6)

    def test_tiled_matches_whole_within_one_percent_on_six_contents(self):
        for i, kind in enumerate(contents.KINDS):
            t, s = damaged(kind, 640, 400, 10 + i)
            whole, tiled = self.lp.whole(s, t), self.lp.tiled(s, t)
            self.assertGreater(whole, 0.0)
            self.assertLessEqual(abs(tiled - whole) / whole, 0.01, kind)

    def test_tiling_without_the_layer_division_would_be_caught(self):
        # With one tile covering the picture the tiled scheme must give the whole-picture value.
        t, s = damaged("clouds", 200, 120, 3)
        self.assertAlmostEqual(self.lp.tiled(s, t), self.lp.whole(s, t), places=6)


if __name__ == "__main__":
    unittest.main()
