import unittest

import numpy as np

from tw_metrics import stats


class Summaries(unittest.TestCase):
    def test_worst_five_percent_count(self):
        self.assertEqual(stats.worst_count(1), 1)
        self.assertEqual(stats.worst_count(20), 1)
        self.assertEqual(stats.worst_count(21), 2)
        self.assertEqual(stats.worst_count(100), 5)

    def test_higher_is_better_takes_the_lowest(self):
        s = stats.summarize(list(range(1, 101)), True)
        self.assertEqual(s["worst5_mean"], 3.0)  # mean of 1..5
        self.assertEqual(s["worst"], 1.0)
        self.assertEqual(s["median"], 50.5)

    def test_lower_is_better_takes_the_highest(self):
        s = stats.summarize(list(range(1, 101)), False)
        self.assertEqual(s["worst5_mean"], 98.0)  # mean of 96..100
        self.assertEqual(s["worst"], 100.0)

    def test_infinite_psnr_counts_as_100(self):
        v = stats.capped([None, 40.0, 250.0])
        self.assertEqual(list(v), [100.0, 40.0, 100.0])

    def test_empty(self):
        self.assertIsNone(stats.summarize([], True)["mean"])


class Bootstrap(unittest.TestCase):
    def clips(self, values, frames=50):
        return [np.full(frames, v, dtype=float) for v in values]

    def test_fixed_seed_is_reproducible(self):
        a, b = self.clips([1, 2, 3, 4, 5, 6]), self.clips([2, 2, 2, 2, 2, 2])
        self.assertEqual(stats.bootstrap_mean_diff(a, b), stats.bootstrap_mean_diff(a, b))

    def test_constant_difference_has_a_zero_width_interval(self):
        a, b = self.clips([5, 6, 7, 8, 9]), self.clips([4, 5, 6, 7, 8])
        r = stats.bootstrap_mean_diff(a, b)
        self.assertAlmostEqual(r["low"], 1.0)
        self.assertAlmostEqual(r["high"], 1.0)
        self.assertIsNone(r["warning"])

    def test_no_difference_contains_zero(self):
        rng = np.random.default_rng(3)
        a = [rng.normal(c, 1, 40) for c in (1, 2, 3, 4, 5, 6)]
        r = stats.bootstrap_mean_diff(a, [x.copy() for x in a])
        self.assertEqual((r["diff"], r["low"], r["high"]), (0.0, 0.0, 0.0))

    def test_swapping_engines_negates_the_interval(self):
        a, b = self.clips([1, 2, 4, 8, 3]), self.clips([2, 2, 2, 2, 2])
        r1, r2 = stats.bootstrap_mean_diff(a, b), stats.bootstrap_mean_diff(b, a)
        self.assertAlmostEqual(r1["low"], -r2["high"])
        self.assertAlmostEqual(r1["high"], -r2["low"])

    def test_resamples_clips_not_frames(self):
        # Two clips that differ by 0 and by 1 on every frame. Frames resampled freely would give
        # an interval a few hundredths wide around 0.5; clips resampled give 0 to 1.
        a = self.clips([0.0, 1.0], frames=500)
        b = self.clips([0.0, 0.0], frames=500)
        r = stats.bootstrap_mean_diff(a, b)
        self.assertEqual(r["low"], 0.0)
        self.assertEqual(r["high"], 1.0)

    def test_few_clips_warn(self):
        r = stats.bootstrap_mean_diff(self.clips([1, 2, 3]), self.clips([0, 0, 0]))
        self.assertIn("only 3 clips", r["warning"])

    def test_interval_covers_the_observed_difference(self):
        rng = np.random.default_rng(9)
        a = [rng.normal(1.0, 1, 30) for _ in range(8)]
        b = [rng.normal(0.0, 1, 30) for _ in range(8)]
        r = stats.bootstrap_mean_diff(a, b)
        self.assertLess(r["low"], r["diff"])
        self.assertGreater(r["high"], r["diff"])
        self.assertEqual(stats.BOOTSTRAP_RESAMPLES, 10000)


if __name__ == "__main__":
    unittest.main()
