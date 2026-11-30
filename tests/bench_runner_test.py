"""tw-bench and series.py as programs, on WARP.

usage: bench_runner_test.py CASE WORK_DIR TW_BENCH TW_GUARD SERIES_PY [FFMPEG]
"""

import hashlib
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys

W, H = 320, 180
FRAME = W * H * 4
CASE, WORK, BENCH, GUARD, SERIES = sys.argv[1:6]
FFMPEG = sys.argv[6] if len(sys.argv) > 6 else None


def path(name):
    return os.path.join(WORK, name)


def expect(condition, what):
    if not condition:
        sys.exit("check failed: %s" % what)


def bench(*args):
    return subprocess.run([BENCH, *args], stdin=subprocess.DEVNULL, stderr=subprocess.PIPE,
                          timeout=50)


def load(name):
    with open(path(name), encoding="utf-8") as f:
        text = f.read()
    # Nothing that tells whose PC it was.
    expect(not re.search(r"[A-Za-z]:[\\/]", text), "no absolute path in " + name)
    user = os.environ.get("USERNAME", "")
    expect(len(user) < 4 or user.lower() not in text.lower(), "no user name in " + name)
    return json.loads(text)


def load_series():
    spec = importlib.util.spec_from_file_location("series", SERIES)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


TIMING_KEYS = {
    "schema", "kind", "engine", "engine_options", "format", "width", "height", "rate",
    "comparable_with_paced_runs", "seconds", "warmup_seconds", "interval_ns", "delay_ns",
    "adapter", "mode", "load", "valid", "reason", "summary", "driver", "guard_log", "git_commit", "unit", "percentile_method", "first_measured",
    "counts", "whole_run", "stats", "vram", "gpu_use_percent", "samples",
}
COLUMNS = {"feed_to_ready", "feed_to_gpu_end", "feed_to_copy_begin", "gpu", "copy", "feed_cpu",
           "take_cpu", "feed_lateness"}


def check_summary(r):
    s, first = r["summary"], r["first_measured"]
    part = r["samples"]["result"][first:]
    classes = {"delivered": "ok", "late": "late", "busy": "busy", "full": "full",
               "engine_hold": "engine", "no_result": "gap"}
    for name, word in classes.items():
        expect(s[name] == part.count(word), "summary %s" % name)
    expect(s["expected_pairs"] == sum(s[n] for n in classes) + s["missed_feed"], "they add up")
    # Every pair that had GPU work, delivered or not, and no other.
    ready = r["samples"]["feed_to_ready"][first:]
    expect([v is not None for v in ready] == [w in ("ok", "late") for w in part], "every pair")
    values = sorted(v for v in ready if v is not None)
    rank = lambda p: values[-(-p * len(values) // 100) - 1]
    ms = s["feed_to_ready_ms"]
    expect(ms["includes_all_pairs"] is True and len(values) == s["delivered"] + s["late"], "all")
    want = [sum(values) / len(values), rank(50), rank(95), rank(99), values[-1]]
    for name, ns in zip(("mean", "p50", "p95", "p99", "max"), want):
        expect(abs(ms[name] * 1e6 - ns) < 0.001, "summary " + name)
    v = r["vram"]
    for name in ("session", "process_peak", "process_steady"):
        in_bytes = v[name.replace("process_", "") + "_bytes"]
        expect(abs(v[name + "_mb"] * 1e6 - in_bytes) < 1, name + "_mb")


def check_timing(r, engine, fmt, rate, seconds, warmup):
    expect(set(r) == TIMING_KEYS, "keys: %s" % (set(r) ^ TIMING_KEYS))
    expect(r["schema"] == 1 and r["kind"] == "timing", "schema")
    expect(r["engine"] == engine and r["format"] == fmt and r["rate"] == (None if rate == "max" else rate), "the case")
    expect(r["mode"] == ("max" if rate == "max" else "paced") and r["load"] == "free", "mode")
    expect(r["valid"] is True and r["reason"] is None, "valid: %s" % r["reason"])
    expect((r["width"], r["height"]) == (W, H), "size")
    expect(r["comparable_with_paced_runs"] == (rate != "max"), "label")
    expect(re.fullmatch(r"unknown|[0-9a-f]{40}(-dirty|-unknown)?", r["git_commit"]), "commit")
    expect(r["adapter"] and r["driver"], "adapter and driver")
    samples, first = r["samples"], r["first_measured"]
    expect(set(samples) == COLUMNS | {"result"}, "columns")
    total = len(samples["result"])
    expect(all(len(c) == total for c in samples.values()), "same length")
    if rate != "max":
        expect(total == round((seconds + warmup) * rate) + 1, "number of pictures: %d" % total)
        expect(first == round(warmup * rate) + 1, "warm-up: %d" % first)
        expect(r["counts"]["pairs"] == round(seconds * rate), "pairs")
    expect(r["counts"]["pairs"] == total - first, "pairs")
    expect(samples["result"][0] == "first", "the first picture")

    # Every number again, from the raw samples.
    part = samples["result"][first:]
    counts = r["counts"]
    expect(counts["ok"] == part.count("ok") and counts["full"] == part.count("full"), "counts")
    expect(counts["late"] == counts["holds"]["late"], "late")
    for reason, n in counts["holds"].items():
        expect(n == part.count(reason), reason)
    expect(counts["ok"] + counts["full"] + sum(counts["holds"].values()) == counts["pairs"], "sum")
    check_summary(r)
    late_feeds = [v for v in samples["feed_lateness"][first:] if v is not None and v > 1000000]
    expect(counts["missed_feed_deadlines"] == len(late_feeds), "missed deadlines")
    whole = r["whole_run"]
    expect(whole["accepted"] + whole["full"] == total, "accepted")
    expect(whole["ok"] == samples["result"].count("ok"), "ok, whole run")
    for name in COLUMNS:
        values = sorted(v for v in samples[name][first:] if v is not None)
        s = r["stats"][name]
        if not values:
            expect(s is None, name)
            continue
        n = len(values)
        rank = lambda p: values[-(-p * n // 100) - 1]
        expect(s["count"] == n and s["max"] == values[-1], name)
        expect((s["p50"], s["p95"], s["p99"]) == (rank(50), rank(95), rank(99)), name)
        expect(abs(s["mean"] - sum(values) / n) <= 1e-9 * abs(s["mean"]), name)

    for k in range(1, total):
        row = {n: samples[n][k] for n in COLUMNS}
        expect(row["feed_cpu"] is not None, "feed_cpu")
        expect((row["feed_lateness"] is None) == (rate == "max"), "lateness")
        if samples["result"][k] not in ("ok", "late"):
            continue
        expect(all(row[n] is not None for n in COLUMNS - {"feed_lateness"}), "pair %d" % k)
        expect(row["gpu"] > 0 and row["copy"] > 0, "GPU times")
        # The engine and the copy are inside the interval that ends with the GPU's last timestamp.
        # 0.2 ms: the error of the conversion between the two clocks.
        expect(row["gpu"] + row["copy"] <= row["feed_to_gpu_end"] + 200000, "pair %d" % k)
        expect(row["feed_to_gpu_end"] <= row["feed_to_ready"] + 200000, "pair %d" % k)
    expect(counts["ok"] > 0, "at least one tween")
    if rate != "max":
        expect(r["summary"]["expected_pairs"] == round(seconds * rate), "expected pairs")
    vram = r["vram"]
    expect(vram["peak_bytes"] >= vram["steady_bytes"] > 0 or vram["peak_bytes"] == 0, "VRAM")
    expect(vram["session_bytes"] > 0, "VRAM of the session")
    expect(set(r["gpu_use_percent"]) == {"source", "before", "during"}, "GPU use")


def test_timing():
    size = ["--width", str(W), "--height", str(H), "--adapter", "warp"]
    for engine, fmt, rate, seconds, warmup in (
            ("blend", "rgba8", 30, 1, 0.5), ("hold", "nv12", 60, 1, 0.5),
            ("blend", "nv12", "max", 1, 0.5)):
        p = bench("timing", "--engine", engine, "--format", fmt, "--rate", str(rate), "--seconds",
                  str(seconds), "--warmup", str(warmup), "--out", path("t.json"), "--guard-log",
                  path("some.log"), "--delay-us", "1000000", *size)
        expect(p.returncode == 0, "exit %d: %s" % (p.returncode, p.stderr))
        r = load("t.json")
        expect(r["guard_log"] == "some.log", "the name of the log")
        check_timing(r, engine, fmt, rate, seconds, warmup)
    # Late tweens: no delay at all. They are counted, and their times are still there.
    p = bench("timing", "--engine", "blend", "--format", "rgba8", "--rate", "30", "--seconds", "1",
              "--warmup", "0.2", "--out", path("t.json"), "--delay-us", "0", *size)
    expect(p.returncode == 0, "exit %d: %s" % (p.returncode, p.stderr))
    r = load("t.json")
    part = r["samples"]["result"][r["first_measured"]:]
    expect(part.count("late") == len(part), "every tween is late")
    expect(r["counts"]["late"] == len(part) and r["stats"]["gpu"]["count"] == len(part), "late")
    expect(r["valid"], "valid")
    check_summary(r)
    expect(r["summary"]["late"] == 30 and r["summary"]["delivered"] == 0, "summary of late ones")
    # No warm-up: written, but not valid.
    p = bench("timing", "--engine", "hold", "--format", "rgba8", "--rate", "30", "--seconds",
              "0.5", "--out", path("t.json"), *size)
    r = load("t.json")
    expect(p.returncode == 0 and r["valid"] is False and "warm-up" in r["reason"], "no warm-up")


def test_errors():
    good = {"--engine": "hold", "--format": "rgba8", "--width": "64", "--height": "64",
            "--rate": "30", "--seconds": "5", "--adapter": "warp", "--out": path("e.json")}

    def run(**changes):
        args = dict(good)
        for key, value in changes.items():
            args["--" + key.replace("_", "-")] = value
        # An old result must not pass for the new one.
        with open(path("e.json"), "w", encoding="utf-8") as f:
            f.write("old")
        p = bench("timing", *[a for pair in args.items() if pair[1] for a in pair])
        return p.returncode, p.stderr.decode("utf-8", "replace")

    for bad in ({"engine": "magic"}, {"format": "rgb"}, {"rate": "45"}, {"seconds": "0"},
                {"seconds": "x"}, {"width": "0"}, {"width": None}, {"rate": None},
                {"format": "nv12", "width": "65"}, {"engine": None}, {"wrong": "1"},
                {"adapter": "x"}, {"adapter": "hardware", "test_remove_device": "3"},
                {"amf_profile": "low"}, {"amf_fallback": "1"}):
        expect(run(**bad)[0] == 2, "usage: %s" % bad)
    expect(run(engine="flow")[0] == 1, "an engine that does not exist yet")
    expect(run(engine="amf")[0] == 1, "the AMF engine on WARP")
    expect(not os.path.exists(path("e.json")), "no result after a failure")
    code, text = run(test_budget_mb="1")
    expect(code == 20 and "DXGI budget" in text, "over budget: %d %s" % (code, text))
    expect(not os.path.exists(path("e.json")), "no result after the budget")
    code, text = run(test_remove_device="20")
    expect(code == 21 and "reason 0x" in text, "device removed: %d %s" % (code, text))
    expect(not os.path.exists(path("e.json")), "no result after a lost device")


def decode(name):
    p = subprocess.run([FFMPEG, "-v", "error", "-nostdin", "-i", path(name), "-f", "rawvideo",
                        "-pix_fmt", "rgba", "-fps_mode", "passthrough", "-"],
                       stdout=subprocess.PIPE, check=True)
    expect(len(p.stdout) % FRAME == 0, "whole frames")
    return [p.stdout[i:i + FRAME] for i in range(0, len(p.stdout), FRAME)]


def blend(a, b):
    return bytes((x + y + 1) >> 1 for x, y in zip(a, b))


def make_clip(name, frames):
    subprocess.run([FFMPEG, "-v", "error", "-y", "-nostdin", "-f", "lavfi", "-i",
                    "testsrc2=size=%dx%d:rate=60" % (W, H), "-frames:v", str(frames), "-c:v",
                    "ffv1", "-g", "1", "-pix_fmt", "bgra", path(name)], check=True)


def quality(clip, out, *args):
    return bench("quality", "--clip", path(clip), "--out-dir", path(out), "--adapter", "warp",
                 *args)


def check_run(name, engine, pairs, held, fps, clip):
    r = load(os.path.join(name, "run.json"))
    expect(set(r) == {"schema", "kind", "engine", "engine_options", "width", "height",
                      "source_fps", "clip", "pairs", "frames", "driver", "adapter", "guard_log",
                      "git_commit"}, "keys: %s" % set(r))
    expect((r["schema"], r["kind"], r["engine"]) == (1, "quality", engine), "kind")
    expect((r["width"], r["height"], r["pairs"]) == (W, H, pairs), "size")
    expect(r["source_fps"] == {"num": fps[0], "den": fps[1]}, "fps: %s" % r["source_fps"])
    with open(path(clip), "rb") as f:
        sha = hashlib.sha256(f.read()).hexdigest()
    expect(r["clip"] == {"name": clip, "sha256": sha}, "clip")
    expect([f["k"] for f in r["frames"]] == list(range(pairs)), "k")
    for f in r["frames"]:
        want = ("hold", "discontinuity") if f["k"] in held else ("ok", "none")
        expect((f["status"], f["reason"]) == want, "frame %s" % f)


def test_quality():
    make_clip("clip.mkv", 21)
    source = decode("clip.mkv")
    expect(len(source) == 21 and len(set(source)) == 21, "the clip moves in every frame")
    blends = [blend(source[2 * k], source[2 * k + 2]) for k in range(10)]
    expect(all(blends[k] != source[2 * k] for k in range(10)), "the check can fail")

    p = quality("clip.mkv", "out", "--engine", "blend", "--guard-log", path("g.log"))
    expect(p.returncode == 0, "exit %d: %s" % (p.returncode, p.stderr))
    check_run("out", "blend", 10, set(), (30, 1), "clip.mkv")
    generated = decode("out/generated.mkv")
    expect(len(generated) == 10, "%d frames" % len(generated))
    for k in range(10):
        expect(generated[k] == blends[k], "frame %d is the blend of %d and %d" % (k, 2 * k, 2 * k + 2))

    # A hold shows A, and the pair after it starts from the same B. The rate is the one of the
    # pictures that are fed.
    p = quality("clip.mkv", "out", "--engine", "blend", "--discontinuity", "0", "--discontinuity",
                "4", "--fps", "60000/2002")
    expect(p.returncode == 0, "exit %d: %s" % (p.returncode, p.stderr))
    check_run("out", "blend", 10, {0, 4}, (30000, 1001), "clip.mkv")
    generated = decode("out/generated.mkv")
    for k in range(10):
        want = source[2 * k] if k in (0, 4) else blends[k]
        expect(generated[k] == want, "frame %d with holds" % k)

    p = quality("clip.mkv", "out", "--engine", "hold")
    expect(p.returncode == 0, "exit %d: %s" % (p.returncode, p.stderr))
    expect(decode("out/generated.mkv") == source[0:20:2], "hold")

    # A failure leaves nothing, not even what an earlier run wrote.
    def fails(clip, code, what, *args):
        os.makedirs(path("out"), exist_ok=True)
        for old in ("run.json", "generated.mkv"):
            with open(path("out/" + old), "w", encoding="utf-8") as f:
                f.write("old")
        p = quality(clip, "out", "--engine", "blend", *args)
        expect(p.returncode == code, "%s: exit %d: %s" % (what, p.returncode, p.stderr))
        expect(not os.path.exists(path("out/run.json")), what + ": no run.json")
        return p.stderr

    with open(path("clip.mkv"), "rb") as f:
        data = f.read()
    # 10 to 99 % of the file: some of these keep an odd number of whole frames.
    for percent in (10, 35, 50, 60, 65, 75, 85, 99):
        with open(path("cut.mkv"), "wb") as f:
            f.write(data[:len(data) * percent // 100])
        fails("cut.mkv", 3, "truncated at %d %%" % percent)
    # Damage inside, with the size and the header intact.
    bad = bytearray(data)
    middle = len(bad) // 2
    bad[middle:middle + 2000] = bytes(2000)
    with open(path("bad.mkv"), "wb") as f:
        f.write(bad)
    fails("bad.mkv", 3, "damaged")
    make_clip("even.mkv", 20)
    fails("even.mkv", 3, "even number of frames")
    fails("missing.mkv", 3, "no clip")
    expect(quality("clip.mkv", "out", "--engine", "blend", "--fps", "30").returncode == 2, "bad rate")
    expect(b"reason 0x" in fails("clip.mkv", 21, "device removed", "--test-remove-device", "4"),
           "the reason")
    fails("clip.mkv", 20, "budget", "--test-budget-mb", "1")
    # A clip that would be overwritten.
    shutil.copy(path("clip.mkv"), path("out/generated.mkv"))
    p = quality("out/generated.mkv", "out", "--engine", "blend")
    expect(p.returncode == 2 and decode("out/generated.mkv") == source, "the clip is not touched")


def test_series():
    series = load_series()
    expect([series.percentile(list(range(1, 101)), p) for p in (50, 95, 99)] == [50, 95, 99], "rank")
    expect(series.percentile([10, 20, 30], 50) == 20 and series.percentile([10, 20], 50) == 10, "rank")
    expect(series.summarize([None]) is None, "no samples")
    expect(series.check(0, None, "")[0] is None, "no log")

    # The whole thing with the real guard and bench. The second case always fails, and ends the series.
    args = ["--engine", "hold", "--format", "rgba8", "--width", "64", "--height", "64", "--rate",
            "30", "--seconds", "0.5", "--adapter", "warp"]
    cold = list(args)
    args = args + ["--warmup", "0.2"]
    cases = [{"name": "good", "args": args},
             {"name": "lost", "args": args + ["--test-remove-device", "5"]}]
    with open(path("cases.json"), "w", encoding="utf-8") as f:
        json.dump(cases, f)
    guard = GUARD
    sensors = path("sensors.txt")
    with open(sensors, "w", encoding="utf-8") as f:
        f.write("60000 60000 60000")
    # A series uses the default limits and the sensors of the machine, which a test must not depend
    # on: the command is taken from run_one and only the sensors are replaced.
    real_run = subprocess.run

    def with_sensors(command, **kwargs):
        expect(command[:3] == [os.path.abspath(guard), "--heartbeat", "--log"], "the command")
        return real_run([command[0], "--sensor-file", sensors, *command[1:]], **kwargs)

    out = path("series")
    series.subprocess.run = with_sensors
    main_args = ["--bench", BENCH, "--guard", guard, "--cases", path("cases.json"), "--repeats",
                 "2", "--out-dir", out]
    try:
        code = series.main(main_args)
        expect(code == 1, "a series with an invalid run does not end well")
        s = load("series/summary.json")
        expect(s["order"] == ["good.1", "lost.1"], "stopped at the first failure")
        expect(not s["complete"] and s["kind"] == "timing_series", "not complete")
        good, lost = s["cases"]
        expect(len(good["runs"]) == 1 and not good["invalid"], "good")
        expect([i["run"] for i in lost["invalid"]] == [1] and not lost["runs"], "lost")
        r = load("series/lost.1.json")
        expect(r["valid"] is False and r["reason"] == "exit code 21" and r["rate"] == 30, "stub")
        expect(series.run_one(os.path.abspath(BENCH), os.path.abspath(guard),
                              {"name": "cold", "args": cold}, 1, out)[0] is None, "no warm-up")
        expect(lost["pooled"] is None and lost["invalid"][0]["reason"] == "exit code 21", "why")

        with open(path("cases.json"), "w", encoding="utf-8") as f:
            json.dump([cases[0], dict(cases[0], name="other")], f)
        expect(series.main(main_args) == 0, "good")
        s = load("series/summary.json")
        expect(s["order"] == ["good.1", "other.1", "good.2", "other.2"], "alternated")
        good = s["cases"][0]
        expect(s["complete"] and len(good["runs"]) == 2 and not good["invalid"], "complete")
        pooled = good["pooled"]
        raw = []
        for run in good["runs"]:
            r = load("series/" + run["file"])
            raw += r["samples"]["feed_to_ready"][r["first_measured"]:]
            expect(r["guard_log"] == run["file"].replace(".json", ".guard.log"), "guard log")
        expect(pooled["runs"] == 2 and pooled["counts"]["pairs"] == len(raw) == 30, "pooled")
        expect(pooled["stats"]["feed_to_ready"] == series.summarize(raw), "pooled numbers")
        means = [run["stats"]["gpu"]["mean"] for run in good["runs"]]
        spread = pooled["spread_between_runs"]["gpu"]["mean"]
        expect((spread["min"], spread["max"]) == (min(means), max(means)), "spread")

        # Refused by the guard, with old results in the folder that look fine.
        with open(sensors, "w", encoding="utf-8") as f:
            f.write("100 100 100")
        expect(series.main(main_args) == 1, "refused")
        good = load("series/summary.json")["cases"][0]
        expect(not good["runs"] and len(good["invalid"]) == 1, "refused runs are invalid")
        expect(good["invalid"][0]["reason"].startswith("guard: refused"), "and say why")
        r = load("series/good.1.json")
        expect(r["valid"] is False and r["reason"].startswith("guard: refused"), "written")
    finally:
        series.subprocess.run = real_run


def test_heartbeat():
    """A run that takes longer than the limit of the guard survives because it signals."""
    sensors = path("sensors.txt")
    with open(sensors, "w", encoding="utf-8") as f:
        f.write("60000 60000 60000")
    p = subprocess.run([GUARD, "--hang", "2000", "--sensor-file", sensors, "--log", path("g.log"),
                        "--", BENCH, "timing", "--engine", "hold", "--format", "rgba8", "--width",
                        "64", "--height", "64", "--rate", "30", "--seconds", "4", "--adapter",
                        "warp", "--out", path("h.json")])
    expect(p.returncode == 0, "exit %d" % p.returncode)


shutil.rmtree(WORK, ignore_errors=True)
os.makedirs(WORK)
{"timing": test_timing, "errors": test_errors, "quality": test_quality, "series": test_series,
 "heartbeat": test_heartbeat}[CASE]()
print("ok")
