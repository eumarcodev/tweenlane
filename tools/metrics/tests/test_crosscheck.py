import unittest

import numpy as np

from tw_metrics import contents, crosscheck


class FfmpegCrossCheck(unittest.TestCase):
    def test_psnr_y_agrees_within_a_hundredth_of_a_db_and_ssim_is_reported(self):
        a = contents.canvas("waves", 256, 144, 4)
        for sigma in (1.0, 4.0, 12.0):
            n = np.clip(np.rint(a + np.random.default_rng(1).normal(0, sigma, a.shape)), 0, 255)
            c = crosscheck.compare(a, n.astype(np.uint8))
            self.assertLessEqual(c["psnr_y_diff_db"], 0.01, c)
            self.assertLess(c["ssim_y_diff"], 0.1, c)  # different window: informative only


if __name__ == "__main__":
    unittest.main()
