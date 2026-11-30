"""Whether it is still safe to start the next case on a hardware GPU. Starts nothing on the GPU.

tw-guard protects memory. A fault of the GPU resets the driver under every program of the PC, and a
test can end well while it happens, so it is looked for where Windows leaves its traces: the event
log, and video memory that suddenly became free (other programs lost theirs). Whatever cannot be
read counts as a reason to stop.
"""

import json
import os
import re
import subprocess
import time
import xml.etree.ElementTree as ElementTree

ALLOW_GPU = "TWEENLANE_ALLOW_GPU"
EXIT_NOT_ALLOWED = 23  # the same as tw::kExitGpuNotAllowed
VRAM_JUMP = 1 << 30
LOOK_BACK_S = 600  # before the first check
SETTLE_S = 5       # Windows writes the report of a crash a little after it
OVERLAP_S = 30

EVENT = "{http://schemas.microsoft.com/win/2004/08/events/event}"


def allowed(env):
    """The person at the PC said so, in this shell. Only exactly "1"."""
    return env.get(ALLOW_GPU) == "1"


def parse_events(text):
    """The output of wevtutil /f:xml, one element after the other, without a root."""
    out = []
    for e in ElementTree.fromstring("<all>%s</all>" % text):
        system = e.find(EVENT + "System")
        out.append({"provider": system.find(EVENT + "Provider").get("Name") or "",
                    "id": int(system.find(EVENT + "EventID").text),
                    "channel": system.find(EVENT + "Channel").text,
                    "data": [d.text or "" for d in e.iter(EVENT + "Data")]})
    return out


def suspicious(event):
    """What this event says about the GPU, or None."""
    provider = event["provider"].lower()
    if event["channel"] == "System":
        if provider == "display" or provider.startswith("amdkmd") or "whea" in provider:
            return "%s %d" % (event["provider"], event["id"])
    if event["channel"] == "Application" and event["id"] in (1000, 1002):
        for text in event["data"]:
            name = re.split(r"[\\/]", text.strip())[-1].lower()
            if re.fullmatch(r"(amd|ati|dxgi).*\.(dll|exe|sys)", name):
                return "%s %d with %s" % (event["provider"], event["id"], name)
    return None


def decide(exit_code, events, before, after):
    """Why to stop, or None. `events`: None when the log was not read. `before` and `after`: free
    video memory of the PC in bytes, None when it was not read."""
    if exit_code != 0:
        return "exit code %s" % exit_code
    if events is None:
        return "the event log cannot be read"
    for event in events:
        what = suspicious(event)
        if what is not None:
            return "event log: %s" % what
    if before is None or after is None:
        return "the free video memory cannot be read"
    if after - before > VRAM_JUMP:
        return "free video memory jumped from %.1f to %.1f GB" % (before / 1e9, after / 1e9)
    return None


def read_events(since, now, run=subprocess.run):
    """The events of both logs after `since` (seconds, as time.time()), or None."""
    age = int(max(0, now - since) * 1000) + 1000
    time_query = "TimeCreated[timediff(@SystemTime) <= %d]" % age
    queries = {"System": "*[System[%s]]" % time_query,
               "Application": "*[System[(EventID=1000 or EventID=1002) and %s]]" % time_query}
    out = []
    try:
        for log, query in queries.items():
            p = run(["wevtutil", "qe", log, "/q:" + query, "/f:xml", "/uni:true"],
                    stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                    timeout=60)
            if p.returncode != 0:
                return None
            text = p.stdout.decode("utf-16").lstrip("﻿")
            # Control characters are not XML, and a crash report may contain them.
            out += parse_events(re.sub(r"[\x00-\x08\x0b\x0c\x0e-\x1f]", "?", text))
    except (OSError, ValueError, AttributeError, TypeError, ElementTree.ParseError,
            subprocess.SubprocessError):
        return None
    return out


def read_free_vram(guard, log, run=subprocess.run):
    """What tw-guard reads before it starts a program that does nothing, or None."""
    try:
        if os.path.exists(log):
            os.remove(log)
        p = run([guard, "--log", log, "--", "cmd.exe", "/c", "exit 0"], stdin=subprocess.DEVNULL,
                timeout=60)
        if p.returncode != 0:
            return None
        with open(log, encoding="utf-8") as f:
            first = json.loads(f.readline())
        value = first["first"]["vram"]
        return value if type(value) is int else None
    except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError):
        return None


class Watch:
    """check() before the first case, and after each one, with its exit code."""

    def __init__(self, events, vram, now=time.time, sleep=time.sleep):
        self.events, self.vram, self.now, self.sleep = events, vram, now, sleep
        self.since = now() - LOOK_BACK_S
        self.last_vram = None

    def check(self, exit_code=None):
        if exit_code is not None:
            self.sleep(SETTLE_S)
        now = self.now()
        events, free = self.events(self.since, now), self.vram()
        before = free if exit_code is None else self.last_vram
        self.since, self.last_vram = now - OVERLAP_S, free
        return decide(0 if exit_code is None else exit_code, events, before, free)


def system_watch(guard, out_dir, run=subprocess.run):
    log = os.path.join(out_dir, "vram.guard.log")
    return Watch(lambda since, now: read_events(since, now, run),
                 lambda: read_free_vram(guard, log, run))
