"""PSNR, SSIM and block PSNR on 8-bit RGB frames (height, width, 3, uint8).

Definitions (also written in every scores file):
  luma      Y = 0.2126 R + 0.7152 G + 0.0722 B (BT.709 coefficients), full range 0..255, float64,
            no 16..235 scaling and no rounding.
  PSNR-Y    10 log10(255^2 / MSE) over the float64 Y planes. Identical planes give inf.
  PSNR-RGB  the same on the three channels together: MSE is the mean over all H x W x 3 samples.
  SSIM-Y    Wang et al. 2004 on the float64 Y plane: 11x11 gaussian window, sigma 1.5 (normalised),
            K1 = 0.01, K2 = 0.03, L = 255, mean of the map over the valid region (windows fully
            inside the picture), no downsampling.
  block     PSNR-Y of the worst 64x64 block: the Y plane is cut into a grid of 64x64 blocks from
            the top left, partial blocks at the right and bottom edges are ignored (a picture
            smaller than 64 px in a direction uses the whole picture), and the block with the
            largest MSE gives the number.
"""
import math

import numpy as np
from scipy.ndimage import correlate1d

R709 = (0.2126, 0.7152, 0.0722)
PEAK = 255.0
BLOCK = 64
SSIM_SIGMA = 1.5
SSIM_RADIUS = 5  # 11 taps
SSIM_K1 = 0.01
SSIM_K2 = 0.03


def luma(rgb):
    """BT.709 luma of a uint8 RGB frame as float64 (see the module docstring)."""
    r, g, b = (rgb[..., i].astype(np.float64) for i in range(3))
    return R709[0] * r + R709[1] * g + R709[2] * b


def psnr_from_mse(mse):
    """PSNR in dB for a mean squared error; inf when it is exactly 0."""
    if mse <= 0.0:
        return math.inf
    return 10.0 * math.log10(PEAK * PEAK / mse)


def mse_rgb(a, b):
    """Mean squared error over all samples of two uint8 frames, exact (integer sums)."""
    d = a.astype(np.int16) - b.astype(np.int16)
    return float(np.square(d, dtype=np.int32).sum(dtype=np.int64)) / d.size


def psnr_rgb(a, b):
    return psnr_from_mse(mse_rgb(a, b))


def psnr_y(a, b):
    return psnr_from_mse(float(np.mean((luma(a) - luma(b)) ** 2)))


def psnr_plane(y1, y2):
    """PSNR of two 2-D planes (any dtype), for the cross-check against FFmpeg."""
    d = y1.astype(np.float64) - y2.astype(np.float64)
    return psnr_from_mse(float(np.mean(d * d)))


def worst_block_psnr_y(a, b):
    """PSNR-Y of the worst 64x64 block (module docstring)."""
    return worst_block_psnr_plane(luma(a), luma(b))


def worst_block_psnr_plane(y1, y2):
    d2 = (y1 - y2) ** 2
    h, w = d2.shape
    bh, bw = (h // BLOCK, w // BLOCK)
    if bh == 0 or bw == 0:
        return psnr_from_mse(float(d2.mean()))
    blocks = d2[: bh * BLOCK, : bw * BLOCK].reshape(bh, BLOCK, bw, BLOCK)
    return psnr_from_mse(float(blocks.mean(axis=(1, 3)).max()))


def gaussian_kernel():
    x = np.arange(-SSIM_RADIUS, SSIM_RADIUS + 1, dtype=np.float64)
    k = np.exp(-(x * x) / (2.0 * SSIM_SIGMA * SSIM_SIGMA))
    return k / k.sum()


def _filter_valid(img, kernel):
    """Separable gaussian filtering, valid region only (5 samples dropped on every side)."""
    t = correlate1d(img, kernel, axis=0, mode="constant")
    t = correlate1d(t, kernel, axis=1, mode="constant")
    r = SSIM_RADIUS
    return t[r:-r, r:-r]


def ssim_planes(x, y, strip=256):
    """Mean SSIM of two float64 planes in 0..255 (module docstring). Works in strips of rows with
    a halo of 5 rows, so the memory stays small at 4K; the result does not depend on `strip`."""
    h, w = x.shape
    r = SSIM_RADIUS
    if h < 2 * r + 1 or w < 2 * r + 1:
        raise ValueError("the picture is smaller than the 11x11 window")
    kernel = gaussian_kernel()
    c1 = (SSIM_K1 * PEAK) ** 2
    c2 = (SSIM_K2 * PEAK) ** 2
    total = 0.0
    count = 0
    # Window centres run from row r to h - r - 1.
    for a in range(r, h - r, strip):
        b = min(a + strip, h - r)
        xs = x[a - r: b + r]
        ys = y[a - r: b + r]
        mu1 = _filter_valid(xs, kernel)
        mu2 = _filter_valid(ys, kernel)
        s11 = _filter_valid(xs * xs, kernel) - mu1 * mu1
        s22 = _filter_valid(ys * ys, kernel) - mu2 * mu2
        s12 = _filter_valid(xs * ys, kernel) - mu1 * mu2
        m = ((2.0 * mu1 * mu2 + c1) * (2.0 * s12 + c2)) / (
            (mu1 * mu1 + mu2 * mu2 + c1) * (s11 + s22 + c2))
        total += float(m.sum())
        count += m.size
    return total / count


def ssim_y(a, b):
    return ssim_planes(luma(a), luma(b))
