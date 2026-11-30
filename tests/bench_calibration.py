"""Calibrates the timing runner on the real GPU. Run by hand, alone on the PC.

usage: bench_calibration.py BENCH_CALIBRATION TW_GUARD WORK_DIR STEPS [REPEATS]

Runs work of STEPS, 2 STEPS and 4 STEPS loops, alternated, each in a new process under tw-guard
with its default limits. It checks, on the medians, that
  - the GPU time doubles with the work, with the GPU always busy (max mode): error <= 5 %;
  - feed-to-ready agrees with the copy plus the GPU time, at 30 pairs/s, for the 2 STEPS work: difference
    <= 5 %. STEPS must be chosen so that this work takes 15 to 25 ms at that pace, where the GPU
    lowers its clocks and needs longer than in max mode. Nothing may be skipped.
All the runs are printed, whatever they say. Exit code 0 only if every check passed.
"""

import json
import os
import subprocess
import sys

EXE, GUARD, WORK = (os.path.abspath(a) for a in sys.argv[1:4])
STEPS = int(sys.argv[4])
REPEATS = int(sys.argv[5]) if len(sys.argv) > 5 else 3
LIMIT = 0.05


def run(name, steps, rate, seconds, warmup):
    out, log = (os.path.join(WORK, name + end) for end in (".json", ".guard.log"))
    if os.path.exists(out):
        os.remove(out)
    code = subprocess.run([GUARD, "--heartbeat", "--log", log, "--", EXE, str(steps), rate,
                           str(seconds), str(warmup), out, "--adapter", "hardware"]).returncode
    if code != 0:
        sys.exit("%s: exit code %d" % (name, code))
    with open(out, encoding="utf-8") as f:
        r = json.load(f)
    first, s = r["first_measured"], r["samples"]
    rows = [i for i in range(first, len(s["result"])) if s["result"][i] == "ok"]
    med = lambda values: sorted(values)[(len(values) + 1) // 2 - 1]
    ms = {n: med([s[n][i] for i in rows]) / 1e6 for n in
          ("gpu", "copy", "feed_to_ready", "feed_to_gpu_end", "feed_to_copy_begin")}
    # Pair by pair, not a difference of medians.
    ms["extra"] = med([s["feed_to_ready"][i] - s["gpu"][i] - s["copy"][i] for i in rows]) / 1e6
    ms["wake"] = med([s["feed_to_ready"][i] - s["feed_to_gpu_end"][i] for i in rows]) / 1e6
    print("%-10s %5d pairs  " % (name, len(rows)) +
          "  ".join("%s %.4f" % item for item in ms.items()), flush=True)
    ms["pairs"] = len(rows)
    return ms


os.makedirs(WORK, exist_ok=True)
ok = True
for n in range(1, REPEATS + 1):
    m = [run("max-%dK.%d" % (f, n), STEPS * f, "max", 3, 2) for f in (1, 2, 4)]
    for low, high in ((0, 1), (1, 2)):
        ratio = m[high]["gpu"] / m[low]["gpu"]
        error = ratio / 2 - 1
        ok = ok and abs(error) <= LIMIT
        print("  ratio %dK/%dK: %.4f, error %+.2f %%" % (2 ** high, 2 ** low, ratio, 100 * error))
    p = run("paced-2K.%d" % n, STEPS * 2, "30", 4, 2)
    share = p["extra"] / p["feed_to_ready"]
    ok = ok and 0 <= share <= LIMIT and 15 <= p["gpu"] <= 25 and p["pairs"] == 4 * 30
    print("  feed-to-ready is %+.2f %% above gpu + copy" % (100 * share))
print("passed" if ok else "FAILED")
sys.exit(0 if ok else 1)
