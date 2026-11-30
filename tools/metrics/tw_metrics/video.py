"""Frame-by-frame decoding through FFmpeg pipes. The caller holds a handful of frames at most."""
import json
import os
import shutil
import subprocess

import numpy as np

from .errors import MetricsError


def _tool(name):
    override = os.environ.get("TW_" + name.upper())
    found = override or shutil.which(name)
    if not found:
        raise MetricsError(name + " was not found on PATH (set TW_" + name.upper() + ")")
    return found


def probe(path):
    """(width, height, frame count) of the first video stream, counting packets (no decode)."""
    cmd = [_tool("ffprobe"), "-v", "error", "-select_streams", "v:0", "-count_packets",
           "-show_entries", "stream=width,height,nb_read_packets", "-of", "json", str(path)]
    done = subprocess.run(cmd, capture_output=True, text=True)
    if done.returncode != 0:
        raise MetricsError("cannot read " + os.path.basename(str(path)) + ": " + done.stderr.strip())
    streams = json.loads(done.stdout).get("streams", [])
    if not streams:
        raise MetricsError(os.path.basename(str(path)) + " has no video stream")
    s = streams[0]
    return int(s["width"]), int(s["height"]), int(s["nb_read_packets"])


def read_frames(path, width, height):
    """Yields each frame as a new (height, width, 3) uint8 RGB array.

    A truncated or damaged file raises MetricsError after the last good frame. Decoding to rgb24
    is exact for RGB sources (FFV1 bgr0/bgra); YUV sources go through FFmpeg's default conversion,
    so real clips must carry their BT.709 tags.
    """
    cmd = [_tool("ffmpeg"), "-v", "error", "-nostdin", "-i", str(path), "-map", "0:v:0",
           "-f", "rawvideo", "-pix_fmt", "rgb24", "-"]
    size = width * height * 3
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    ok = False
    try:
        while True:
            buf = bytearray(size)
            view = memoryview(buf)
            got = 0
            while got < size:
                n = proc.stdout.readinto(view[got:])
                if not n:
                    break
                got += n
            if got == 0:
                break
            if got != size:
                raise MetricsError(os.path.basename(str(path)) + " ends inside a frame")
            yield np.frombuffer(buf, dtype=np.uint8).reshape(height, width, 3)
        ok = True
    finally:
        if not ok:
            proc.kill()
        proc.stdout.close()
        err = proc.stderr.read().decode("utf-8", "replace").strip()
        proc.stderr.close()
        code = proc.wait()
    if code != 0 or err:
        raise MetricsError("ffmpeg failed on " + os.path.basename(str(path)) + ": " + err)
