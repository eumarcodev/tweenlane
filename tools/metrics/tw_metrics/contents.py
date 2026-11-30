"""Small procedural pictures for the instrument checks and the LPIPS validation.

All of them are deterministic functions of (kind, seed) and stay inside 12..243, so that offsets of
a few code values never clip. A canvas is wider than the picture so that it can pan.
"""
import numpy as np
from scipy.ndimage import gaussian_filter

KINDS = ("waves", "clouds", "blocks", "stripes", "noise", "checker")


def _scale(plane):
    lo, hi = float(plane.min()), float(plane.max())
    return 12.0 + 231.0 * (plane - lo) / max(hi - lo, 1e-9)


def canvas(kind, width, height, seed):
    """RGB uint8 canvas (height, width, 3)."""
    rng = np.random.default_rng(seed)
    yy, xx = np.mgrid[0:height, 0:width].astype(np.float64)
    planes = []
    for c in range(3):
        if kind == "waves":
            p = np.zeros((height, width))
            for _ in range(6):
                fx, fy = rng.uniform(0.005, 0.08, 2)
                p += rng.uniform(0.3, 1.0) * np.sin(fx * xx + fy * yy + rng.uniform(0, 6.28))
        elif kind == "clouds":
            p = gaussian_filter(rng.standard_normal((height, width)), sigma=rng.uniform(4, 9))
        elif kind == "blocks":
            p = np.zeros((height, width))
            for _ in range(60):
                x0, y0 = rng.integers(0, width), rng.integers(0, height)
                w, h = rng.integers(8, max(9, width // 4)), rng.integers(8, max(9, height // 4))
                p[y0:y0 + h, x0:x0 + w] = rng.uniform(-1, 1)
        elif kind == "stripes":
            period = rng.uniform(5, 14)
            p = np.sign(np.sin(2 * np.pi * (xx + 0.3 * yy) / period)) \
                + 0.3 * gaussian_filter(rng.standard_normal((height, width)), 3)
        elif kind == "noise":
            p = rng.standard_normal((height, width))
        elif kind == "checker":
            n = int(rng.integers(6, 20))
            p = ((xx // n + yy // n) % 2) * 1.0 + 0.002 * xx + 0.1 * rng.standard_normal(
                (height, width))
        else:
            raise ValueError("unknown content " + kind)
        planes.append(_scale(p))
    return np.rint(np.stack(planes, axis=-1)).astype(np.uint8)


def window(cv, x, width):
    """Picture of `width` columns starting at column x of a canvas."""
    return np.ascontiguousarray(cv[:, x:x + width])


def sequence(kind, width, height, frames, speed, seed):
    """Frames of a canvas panning `speed` px per frame, as a list of RGB arrays."""
    cv = canvas(kind, width + speed * frames, height, seed)
    return [window(cv, speed * i, width) for i in range(frames)]
