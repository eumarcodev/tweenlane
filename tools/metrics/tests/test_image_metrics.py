import math
import unittest

import numpy as np

from tests import common  # noqa: F401
from tw_metrics import contents, image_metrics as im


def naive_ssim(x, y):
    """Direct loops over every valid window, no separable filter."""
    x1 = np.arange(-5, 6, dtype=np.float64)  # 11 taps, sigma 1.5, written out here on purpose
    k = np.exp(-x1 * x1 / (2 * 1.5 ** 2))
    k /= k.sum()
    w2 = np.outer(k, k)
    c1, c2 = (0.01 * 255) ** 2, (0.03 * 255) ** 2
    h, w = x.shape
    vals = []
    for i in range(h - 10):
        for j in range(w - 10):
            a, b = x[i:i + 11, j:j + 11], y[i:i + 11, j:j + 11]
            ma, mb = (w2 * a).sum(), (w2 * b).sum()
            va, vb = (w2 * a * a).sum() - ma * ma, (w2 * b * b).sum() - mb * mb
            cov = (w2 * a * b).sum() - ma * mb
            vals.append((2 * ma * mb + c1) * (2 * cov + c2) / ((ma * ma + mb * mb + c1) * (va + vb + c2)))
    return float(np.mean(vals))


class ImageMetrics(unittest.TestCase):
    def setUp(self):
        self.a = contents.canvas("waves", 96, 80, 1)
        self.b = contents.canvas("clouds", 96, 80, 2)

    def test_offset_one_is_exactly_48_13_db(self):
        off = (self.a.astype(np.int16) + 1).astype(np.uint8)
        expected = 10 * math.log10(255 ** 2)
        self.assertAlmostEqual(im.psnr_rgb(off, self.a), expected, places=9)
        self.assertAlmostEqual(im.psnr_y(off, self.a), expected, places=9)
        self.assertAlmostEqual(expected, 48.1308, places=4)

    def test_identical_is_infinite(self):
        self.assertEqual(im.psnr_rgb(self.a, self.a), math.inf)
        self.assertEqual(im.psnr_y(self.a, self.a), math.inf)
        self.assertEqual(im.worst_block_psnr_y(self.a, self.a), math.inf)
        self.assertEqual(im.ssim_y(self.a, self.a), 1.0)

    def test_luma_uses_bt709_in_rgb_order(self):
        px = np.zeros((1, 3, 3), np.uint8)
        px[0, 0] = (255, 0, 0)
        px[0, 1] = (0, 255, 0)
        px[0, 2] = (0, 0, 255)
        y = im.luma(px)[0]
        np.testing.assert_allclose(y, [0.2126 * 255, 0.7152 * 255, 0.0722 * 255])

    def test_channel_swap_changes_rgb_psnr(self):
        swapped = np.ascontiguousarray(self.a[..., ::-1])
        mse = 2 / 3 * np.mean((self.a[..., 0].astype(float) - self.a[..., 2]) ** 2)
        self.assertAlmostEqual(im.psnr_rgb(swapped, self.a), im.psnr_from_mse(mse), places=9)

    def test_window_is_normalised_11_taps_with_sigma_1_5(self):
        k = im.gaussian_kernel()
        self.assertEqual(k.size, 11)
        self.assertAlmostEqual(float(k.sum()), 1.0, places=14)
        self.assertAlmostEqual(float(k[6] / k[5]), math.exp(-1 / (2 * 1.5 ** 2)), places=12)

    def test_ssim_constants(self):
        self.assertEqual((im.SSIM_K1, im.SSIM_K2, im.PEAK), (0.01, 0.03, 255.0))

    def test_ssim_matches_direct_windows(self):
        x, y = im.luma(self.a)[:40, :48], im.luma(self.b)[:40, :48]
        self.assertAlmostEqual(im.ssim_planes(x, y), naive_ssim(x, y), places=10)

    def test_ssim_does_not_depend_on_the_strip(self):
        x, y = im.luma(self.a), im.luma(self.b)
        self.assertAlmostEqual(im.ssim_planes(x, y, strip=7), im.ssim_planes(x, y, strip=1000),
                               places=12)

    def test_ssim_known_constant_planes(self):
        x = np.full((30, 30), 100.0)
        y = np.full((30, 30), 110.0)
        c1 = (0.01 * 255) ** 2
        self.assertAlmostEqual(im.ssim_planes(x, y), (2 * 100 * 110 + c1) / (100 ** 2 + 110 ** 2 + c1),
                               places=12)

    def test_worst_block_finds_the_damaged_block(self):
        big = contents.canvas("waves", 192, 192, 3)
        dam = big.copy()
        dam[64:128, 0:64] = 0  # only the block in row 1, column 0
        mse = np.mean(im.luma(big)[64:128, 0:64] ** 2)
        self.assertAlmostEqual(im.worst_block_psnr_y(dam, big), im.psnr_from_mse(mse), places=9)
        self.assertGreater(im.psnr_y(dam, big), im.worst_block_psnr_y(dam, big))

    def test_worst_block_ignores_partial_edge_blocks(self):
        big = contents.canvas("waves", 130, 130, 3)
        dam = big.copy()
        dam[128:, :] = 0  # the 2 bottom rows are a partial block row
        self.assertEqual(im.worst_block_psnr_y(dam, big), math.inf)


if __name__ == "__main__":
    unittest.main()
