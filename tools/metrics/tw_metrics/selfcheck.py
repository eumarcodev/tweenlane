"""Checks of the instruments themselves (plan section 6.3), on procedural pictures.

Every check uses the same functions as the scoring. A check that fails exits with 1. Some lines
only record a measurement ("info") because the order they show is not a law.
"""
import json
import math
import sys

import numpy as np

from . import contents, crosscheck, image_metrics as im, stats
from .errors import MetricsError
from .lpips_tiled import Lpips

W, H = 320, 180
PSNR_OFFSET1 = 10.0 * math.log10(255.0 * 255.0)  # 48.1308 dB: MSE of a +1 code value offset


def measure(lp, shown, truth):
    """The five frame metrics. Infinite PSNR values come back as math.inf."""
    return {
        "psnr_y": im.psnr_y(shown, truth),
        "psnr_rgb": im.psnr_rgb(shown, truth),
        "ssim_y": im.ssim_y(shown, truth),
        "lpips": lp.distance(shown, truth),
        "worst_block_psnr_y": im.worst_block_psnr_y(shown, truth),
    }


def mean_of(rows):
    out = {}
    for name in stats.HIGHER_IS_BETTER:
        vals = [None if v == math.inf else v for v in (r[name] for r in rows)]
        out[name] = float(stats.capped(vals).mean()) if name in stats.CAPPED else float(
            np.mean(vals))
    return out


def worse(a, b):
    """Metrics for which a is strictly worse than b."""
    return {n: (a[n] < b[n] if stats.HIGHER_IS_BETTER[n] else a[n] > b[n]) for n in a}


def noisy(img, sigma, seed):
    n = np.random.default_rng(seed).normal(0.0, sigma, img.shape)
    return np.clip(np.rint(img.astype(np.float64) + n), 0, 255).astype(np.uint8)


def run_checks(lp, with_ffmpeg=True):
    checks = []

    def add(name, ok, detail):
        checks.append({"name": name, "ok": bool(ok), "detail": detail})

    for kind in contents.KINDS:
        img = contents.canvas(kind, W, H, 1)

        m = measure(lp, img, img)
        add("identical/" + kind,
            m["ssim_y"] == 1.0 and m["lpips"] < 1e-6 and m["psnr_y"] == math.inf
            and m["psnr_rgb"] == math.inf and m["worst_block_psnr_y"] == math.inf,
            {"ssim_y": m["ssim_y"], "lpips": m["lpips"], "psnr_y": "inf"})

        off = np.clip(img.astype(np.int16) + 1, 0, 255).astype(np.uint8)
        p = im.psnr_rgb(off, img)
        add("offset+1/" + kind, abs(p - PSNR_OFFSET1) < 5e-4 and abs(
            im.psnr_y(off, img) - PSNR_OFFSET1) < 5e-4, {"psnr_rgb": p, "expected": PSNR_OFFSET1})

        sigma = 3.0
        nz = noisy(img, sigma, 5)
        expected = 20.0 * math.log10(255.0 / math.sqrt(sigma * sigma + 1.0 / 12.0))
        got = im.psnr_rgb(nz, img)
        add("noise/" + kind, abs(got - expected) < 0.06, {"psnr_rgb": got, "expected": expected})

        swapped = np.ascontiguousarray(img[..., ::-1])
        mse = 2.0 / 3.0 * float(np.mean((img[..., 0].astype(np.float64) - img[..., 2]) ** 2))
        got = im.psnr_rgb(swapped, img)
        add("channel-swap/" + kind, abs(got - im.psnr_from_mse(mse)) < 1e-9 and math.isfinite(got)
            and abs(im.psnr_y(swapped, img) - got) > 1e-6 and lp.distance(swapped, img) > 0,
            {"psnr_rgb": got, "psnr_y": im.psnr_y(swapped, img)})

        # A sequence panning 4 px per frame, 2N+1 reference frames, generated = truth + noise.
        n_pairs = 5
        seq = contents.sequence(kind, W, H, 2 * n_pairs + 2, 4, 3)
        gen = [noisy(seq[2 * k + 1], 2.0, 40 + k) for k in range(n_pairs)]
        ok_rows = [measure(lp, gen[k], seq[2 * k + 1]) for k in range(n_pairs)]
        sh_rows = [measure(lp, gen[k], seq[2 * k + 3]) for k in range(n_pairs)]
        res = worse(mean_of(sh_rows), mean_of(ok_rows))
        add("shifted-by-one-pair/" + kind, all(res.values()), res)

    # Information: a one pixel shift against the blend of the neighbours (not asserted).
    info = {}
    for kind in contents.KINDS:
        cv = contents.canvas(kind, W + 20, H, 9)
        truth = contents.window(cv, 8, W)
        shift1 = contents.window(cv, 9, W)
        before, after = contents.window(cv, 4, W), contents.window(cv, 12, W)
        blend = ((before.astype(np.uint16) + after + 1) >> 1).astype(np.uint8)
        a, b = measure(lp, shift1, truth), measure(lp, blend, truth)
        info[kind] = {"shift1px": a, "blend_of_neighbours": b,
                      "blend_worse": {n: bool(v) for n, v in worse(b, a).items()}}
    checks.append({"name": "info/one-pixel-shift-vs-blend", "ok": True, "detail": info})

    if with_ffmpeg:
        try:
            a = contents.canvas("waves", 512, 288, 2)
            c = crosscheck.compare(a, noisy(a, 4.0, 3))
            add("ffmpeg-psnr-y", c["psnr_y_diff_db"] <= 0.01, c)
        except MetricsError as e:
            add("ffmpeg-psnr-y", False, str(e))
    return checks


def main(args):
    lp = Lpips(threads=args.threads)
    checks = run_checks(lp, with_ffmpeg=not args.no_ffmpeg)
    failed = [c for c in checks if not c["ok"]]
    for c in checks:
        if c["name"].startswith("info/"):
            print("INFO  " + c["name"])
        else:
            print(("PASS  " if c["ok"] else "FAIL  ") + c["name"])
    print("%d checks, %d failed" % (len(checks), len(failed)))
    for c in failed:
        print("FAILED " + c["name"] + ": " + json.dumps(c["detail"], default=str))
    if args.out:
        with open(args.out, "w", encoding="utf-8") as f:
            json.dump({"schema": 1, "kind": "selfcheck", "checks": checks}, f, indent=1,
                      default=str)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main(None))
