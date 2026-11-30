"""Helpers for the tests: small clips made with ffmpeg, scratch folders in the build tree."""
import json
import os
import subprocess
import tempfile
import unittest

import numpy as np

from tw_metrics import video


def need(message):
    """Skips a test, or fails it when ctest runs it (TW_METRICS_REQUIRE): a skip must not pass."""
    if os.environ.get("TW_METRICS_REQUIRE"):
        raise AssertionError("required but missing: " + message)
    raise unittest.SkipTest(message)


def scratch():
    """A new temporary folder under TW_METRICS_TMP (the build folder) or the system temp."""
    base = os.environ.get("TW_METRICS_TMP") or None
    if base:
        os.makedirs(base, exist_ok=True)
    return tempfile.TemporaryDirectory(dir=base, prefix="tw_metrics_")


def encode(frames, path, fps=30):
    """Writes RGB uint8 frames as an FFV1 clip in bgr0 (lossless for RGB)."""
    h, w = frames[0].shape[:2]
    cmd = [video._tool("ffmpeg"), "-v", "error", "-y", "-f", "rawvideo", "-pix_fmt", "rgb24",
           "-s", "%dx%d" % (w, h), "-r", str(fps), "-i", "-", "-c:v", "ffv1", "-pix_fmt", "bgr0",
           path]
    p = subprocess.Popen(cmd, stdin=subprocess.PIPE)
    for fr in frames:
        p.stdin.write(np.ascontiguousarray(fr).tobytes())
    p.stdin.close()
    if p.wait() != 0:
        raise RuntimeError("ffmpeg failed to encode " + path)


def synth_frames(scene, width, height, fps, count, speed=960, seed=1):
    """Frames of tw-synth (RGB uint8) and its info dictionary; needs TW_SYNTH."""
    exe = os.environ.get("TW_SYNTH")
    if not exe:
        need("TW_SYNTH is not set")
    with scratch() as d:
        info = os.path.join(d, "info.json")
        out = os.path.join(d, "raw.rgba")
        subprocess.run([exe, "--scene", scene, "--width", str(width), "--height", str(height),
                        "--fps", str(fps), "--frames", str(count), "--speed", str(speed),
                        "--seed", str(seed), "--threads", "1", "--out", out, "--info", info],
                       check=True, capture_output=True)
        raw = np.fromfile(out, dtype=np.uint8).reshape(count, height, width, 4)
        with open(info, "r", encoding="utf-8") as f:
            meta = json.load(f)
    return [np.ascontiguousarray(raw[i, :, :, :3]) for i in range(count)], meta


def sha256_file(path):
    import hashlib
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def write_run(folder, frames_status, width, height, engine="test", name="clip", sha=None):
    run = {"schema": 1, "kind": "quality", "engine": engine, "engine_options": {},
           "width": width, "height": height, "source_fps": {"num": 30, "den": 1},
           "clip": {"name": name, "sha256": sha or "0" * 64}, "pairs": len(frames_status),
           "frames": [{"k": k, "status": s, "reason": "" if s == "ok" else "test"}
                      for k, s in enumerate(frames_status)],
           "driver": "none", "adapter": "none", "guard_log": "guard.log", "git_commit": "test"}
    path = os.path.join(folder, "run.json")
    with open(path, "w", encoding="utf-8") as f:
        json.dump(run, f)
    return path
