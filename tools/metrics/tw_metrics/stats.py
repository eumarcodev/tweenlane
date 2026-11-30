"""Summaries and the bootstrap.

PSNR values that are infinite (identical frames) are stored as null with a flag and counted as
PSNR_CAP = 100 dB in every mean, median and worst-5 % number. The cap is a convention to keep the
means finite; a clip with many identical frames is flagged by `n_identical`.
"""
import math

import numpy as np

PSNR_CAP = 100.0
BOOTSTRAP_RESAMPLES = 10000
BOOTSTRAP_SEED = 20261130
MIN_CLIPS = 5

# metric name -> True when a bigger number is better
HIGHER_IS_BETTER = {
    "psnr_y": True,
    "psnr_rgb": True,
    "ssim_y": True,
    "lpips": False,
    "worst_block_psnr_y": True,
}
CAPPED = ("psnr_y", "psnr_rgb", "worst_block_psnr_y")


def capped(values):
    """Floats with null (infinity) replaced by the cap."""
    return np.array([PSNR_CAP if v is None else min(float(v), PSNR_CAP) for v in values],
                    dtype=np.float64)


def worst_count(n):
    """Frames in the worst 5 %: ceil(0.05 n), at least 1."""
    return max(1, math.ceil(0.05 * n))


def summarize(values, higher_is_better):
    """mean, median, mean of the worst 5 % and the single worst value of a list of numbers."""
    v = np.asarray(values, dtype=np.float64)
    if v.size == 0:
        return {"n": 0, "mean": None, "median": None, "worst5_mean": None, "worst": None}
    order = np.sort(v)
    if higher_is_better:
        tail = order[: worst_count(v.size)]
        worst = float(order[0])
    else:
        tail = order[-worst_count(v.size):]
        worst = float(order[-1])
    return {"n": int(v.size), "mean": float(v.mean()), "median": float(np.median(v)),
            "worst5_mean": float(tail.mean()), "worst": worst}


def bootstrap_mean_diff(a_clips, b_clips, resamples=BOOTSTRAP_RESAMPLES, seed=BOOTSTRAP_SEED):
    """Difference of two engines, resampling CLIPS (never frames).

    a_clips, b_clips: lists with one 1-D array of per-frame values per clip, the same clips in the
    same order. The statistic of one resample is the mean over the drawn clips of
    (mean of a on the clip - mean of b on the clip); clips are drawn with replacement. Returns
    {"diff", "low", "high", "clips", "warning"}: the observed difference and the 2.5 / 97.5
    percentiles (percentile interval, 95 %).
    """
    if len(a_clips) != len(b_clips) or not a_clips:
        raise ValueError("need the same, non-empty list of clips for both engines")
    per_clip = np.array([float(np.mean(a)) - float(np.mean(b)) for a, b in zip(a_clips, b_clips)])
    n = per_clip.size
    rng = np.random.default_rng(seed)
    picks = rng.integers(0, n, size=(resamples, n))
    boot = per_clip[picks].mean(axis=1)
    low, high = np.percentile(boot, [2.5, 97.5])
    warning = None
    if n < MIN_CLIPS:
        warning = ("only %d clips: the interval is not reliable (fewer than %d)" % (n, MIN_CLIPS))
    return {"diff": float(per_clip.mean()), "low": float(low), "high": float(high), "clips": n,
            "warning": warning}
