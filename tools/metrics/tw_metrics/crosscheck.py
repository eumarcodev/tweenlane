"""Cross-check of PSNR and SSIM against FFmpeg's psnr and ssim filters on the same Y planes.

FFmpeg works on 8-bit planes, so both pictures are reduced to the 8-bit Y plane (BT.709 luma,
rounded) first and our PSNR is computed on that same plane. The PSNR must agree within 0.01 dB.
FFmpeg's ssim uses another window (8x8 uniform blocks), so its value is reported, not compared.
"""
import os
import re
import subprocess
import tempfile

import numpy as np

from . import image_metrics as im
from .errors import MetricsError
from .video import _tool


def y8(rgb):
    return np.clip(np.rint(im.luma(rgb)), 0, 255).astype(np.uint8)


def _run(a8, b8, graph):
    h, w = a8.shape
    with tempfile.TemporaryDirectory() as d:
        pa, pb = os.path.join(d, "a.raw"), os.path.join(d, "b.raw")
        a8.tofile(pa)
        b8.tofile(pb)
        cmd = [_tool("ffmpeg"), "-v", "info", "-nostdin"]
        for p in (pa, pb):
            cmd += ["-f", "rawvideo", "-pix_fmt", "gray", "-s", "%dx%d" % (w, h), "-i", p]
        cmd += ["-lavfi", graph, "-f", "null", "-"]
        done = subprocess.run(cmd, capture_output=True, text=True)
    if done.returncode != 0:
        raise MetricsError("ffmpeg failed in the cross-check: " + done.stderr.strip()[-300:])
    return done.stderr


def ffmpeg_psnr_y(a8, b8):
    """FFmpeg's PSNR of two gray planes, in dB (the log prints six decimals); inf if identical."""
    text = _run(a8, b8, "[0:v][1:v]psnr")
    m = re.search(r"PSNR y:(\S+)", text)
    if not m:
        raise MetricsError("no PSNR line from ffmpeg")
    return float(m.group(1))


def ffmpeg_ssim_y(a8, b8):
    text = _run(a8, b8, "[0:v][1:v]ssim")
    m = re.search(r"SSIM Y:(\S+)", text)
    if not m:
        raise MetricsError("no SSIM line from ffmpeg")
    return float(m.group(1))


def compare(a_rgb, b_rgb):
    a8, b8 = y8(a_rgb), y8(b_rgb)
    ours_psnr = im.psnr_plane(a8, b8)
    ff_psnr = ffmpeg_psnr_y(a8, b8)
    ours_ssim = im.ssim_planes(a8.astype(np.float64), b8.astype(np.float64))
    ff_ssim = ffmpeg_ssim_y(a8, b8)
    return {"psnr_y_ours": ours_psnr, "psnr_y_ffmpeg": ff_psnr,
            "psnr_y_diff_db": abs(ours_psnr - ff_psnr),
            "ssim_y_ours": ours_ssim, "ssim_y_ffmpeg": ff_ssim,
            "ssim_y_diff": abs(ours_ssim - ff_ssim)}
