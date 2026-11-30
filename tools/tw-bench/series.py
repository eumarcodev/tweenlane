"""Runs timing cases alternated (A B C A B C ...), each run a new process under tw-guard.

usage: python series.py --bench tw-bench.exe --guard tw-guard.exe --cases CASES.json
                        --repeats N --out-dir DIR

CASES.json: [{"name": "blend-4k", "args": ["--engine", "blend", "--format", "rgba8", ...]}, ...]
The arguments are those of "tw-bench timing" without --out and --guard-log.

Writes DIR/<name>.<run>.json and DIR/<name>.<run>.guard.log for each run, and DIR/summary.json. A
run that the guard refused or aborted, or that failed in any way, is listed there as invalid, with
the reason, and is left out of the pooled numbers. The exit code is 0 only if every run is valid.
The limits of the guard are always its defaults.

The series stops at the first run that ended with anything but 0. With a case on the hardware adapter
it starts nothing unless TWEENLANE_ALLOW_GPU is exactly 1 (exit code 23), and it also stops at the
first trace of a fault of the GPU (hardware_watch.py), before the first run and after each one.
"""

import argparse
import json
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hardware_watch  # noqa: E402

SCHEMA = 1


def percentile(ordered, percent):
    """Nearest rank: the same definition as bench_stats.h."""
    return ordered[(len(ordered) * percent + 99) // 100 - 1]


def summarize(values):
    ordered = sorted(v for v in values if v is not None)
    if not ordered:
        return None
    return {
        "count": len(ordered),
        "mean": sum(ordered) / len(ordered),
        "p50": percentile(ordered, 50),
        "p95": percentile(ordered, 95),
        "p99": percentile(ordered, 99),
        "max": ordered[-1],
    }


def measured(result, name):
    return result["samples"][name][result["first_measured"]:]


def read_guard_result(path):
    """The last line of the log of the guard, or None."""
    try:
        with open(path, encoding="utf-8") as log:
            last = json.loads(log.read().splitlines()[-1])
        return last if isinstance(last, dict) and last.get("event") == "end" else None
    except (OSError, ValueError, IndexError):
        return None


def check(exit_code, guard, result_path):
    """(result, None) for a valid run, (None, reason) for an invalid one."""
    if guard is None:
        return None, "the log of the guard has no end (exit code %d)" % exit_code
    if guard.get("result") != "exited":
        return None, "guard: %s, %s" % (guard.get("result"), guard.get("reason"))
    if exit_code != 0:
        return None, "exit code %d" % exit_code
    try:
        with open(result_path, encoding="utf-8") as f:
            result = json.load(f)
        if result["schema"] != SCHEMA or result["kind"] != "timing":
            return None, "the result has another schema or kind"
        if result["valid"] is not True:
            return None, str(result["reason"])
        pairs = result["counts"]["pairs"]
        if pairs < 1 or any(len(measured(result, n)) != pairs for n in result["samples"]):
            return None, "the result does not have every pair"
        return result, None
    except (OSError, ValueError, KeyError, TypeError) as e:
        return None, "unreadable result: %s" % type(e).__name__


def write_invalid(case, result_path, log_path, reason):
    """The file of a run that could not write its own: it was refused, aborted or it failed."""
    option = dict(zip(case["args"][::2], case["args"][1::2]))
    number = lambda text: float(text) if text and re.fullmatch(r"[0-9.]+", text) else None
    rate = option.get("--rate")
    record = {
        "schema": SCHEMA, "kind": "timing", "valid": False, "reason": reason,
        "engine": option.get("--engine"), "format": option.get("--format"),
        "width": number(option.get("--width")), "height": number(option.get("--height")),
        "rate": number(rate), "mode": "max" if rate == "max" else "paced", "load": "free",
        "seconds": number(option.get("--seconds")), "guard_log": os.path.basename(log_path),
    }
    for name in ("width", "height", "rate"):
        record[name] = int(record[name]) if record[name] is not None else None
    with open(result_path, "w", encoding="utf-8", newline="\n") as f:
        json.dump(record, f)


def on_hardware(case):
    """The hardware adapter is the default of tw-bench. Only exactly "--adapter warp" is not it."""
    adapters = [value for name, value in zip(case["args"], case["args"][1:] + [""])
                if name == "--adapter"]
    return adapters != ["warp"]


def run_one(bench, guard, case, number, out_dir):
    stem = "%s.%d" % (case["name"], number)
    result_path = os.path.join(out_dir, stem + ".json")
    log_path = os.path.join(out_dir, stem + ".guard.log")
    for path in (result_path, log_path):  # an old one must not pass for this run's
        if os.path.exists(path):
            os.remove(path)
    command = [guard, "--heartbeat", "--log", log_path, "--", bench, "timing", *case["args"],
               "--out", result_path, "--guard-log", log_path]
    try:
        exit_code = subprocess.run(command, stdin=subprocess.DEVNULL).returncode
    except OSError:
        reason = "the guard did not start"
        write_invalid(case, result_path, log_path, reason)
        return None, {"file": stem + ".json", "reason": reason, "guard": None,
                      "exit_code": -1}
    end = read_guard_result(log_path)
    result, reason = check(exit_code, end, result_path)
    if reason is not None and not os.path.exists(result_path):
        write_invalid(case, result_path, log_path, reason)
    return result, {"file": stem + ".json", "reason": reason, "guard": end,
                    "exit_code": exit_code}


def summarize_case(case, runs):
    """`runs`: (number, result or None, info) for each run, in order."""
    valid = [(n, r) for n, r, _ in runs if r is not None]
    out = {
        "name": case["name"],
        "args": case["args"],
        "runs": [],
        "invalid": [{"run": n, "file": i["file"], "reason": i["reason"], "guard": i["guard"]}
                    for n, r, i in runs if r is None],
        "pooled": None,
    }
    for number, result, info in runs:
        if result is None:
            continue
        out["runs"].append({
            "run": number,
            "file": info["file"],
            "guard": info["guard"],
            **{k: result[k] for k in ("git_commit", "driver", "adapter", "summary", "counts", "stats",
                                      "vram", "gpu_use_percent",
                                      "comparable_with_paced_runs")},
        })
    if not valid:
        return out
    results = [r for _, r in valid]
    names = [n for n in results[0]["samples"] if n != "result"]
    stats = {n: summarize([v for r in results for v in measured(r, n)]) for n in names}
    # The difference between runs of the same case: what a comparison cannot see below.
    spread = {}
    for n in names:
        rows = [r["stats"][n] for r in results]
        if any(row is None for row in rows):
            continue
        spread[n] = {}
        for key in ("mean", "p50", "p99"):
            low, high = min(row[key] for row in rows), max(row[key] for row in rows)
            spread[n][key] = {"min": low, "max": high,
                              "percent": 100.0 * (high - low) / low if low > 0 else None}
    counts = {}
    for r in results:
        for key, value in r["counts"].items():
            if key != "missed_threshold_ns" and isinstance(value, int):
                counts[key] = counts.get(key, 0) + value
    out["pooled"] = {"runs": len(results), "counts": counts, "stats": stats,
                     "spread_between_runs": spread,
                     "same_build_and_driver": len({(r["git_commit"], r["driver"], r["adapter"])
                                                   for r in results}) == 1}
    return out


def load_cases(path):
    with open(path, encoding="utf-8") as f:
        cases = json.load(f)
    if not isinstance(cases, list) or not cases:
        raise ValueError("no cases")
    seen = set()
    for case in cases:
        name, args = case["name"], case["args"]
        if not re.fullmatch(r"[A-Za-z0-9_-]+", name) or name.lower() in seen:
            raise ValueError("bad or repeated name: %s" % name)
        seen.add(name.lower())
        if not all(isinstance(a, str) for a in args) or {"--out", "--guard-log"} & set(args):
            raise ValueError("bad arguments in %s" % name)
    return cases


def main(argv, env=None, watch=None):
    env = os.environ if env is None else env
    parser = argparse.ArgumentParser(allow_abbrev=False)
    parser.add_argument("--bench", required=True)
    parser.add_argument("--guard", required=True)
    parser.add_argument("--cases", required=True)
    parser.add_argument("--repeats", required=True, type=int)
    parser.add_argument("--out-dir", required=True)
    options = parser.parse_args(argv)
    if options.repeats < 1:
        parser.error("--repeats must be at least 1")
    try:
        cases = load_cases(options.cases)
    except (OSError, ValueError, KeyError, TypeError) as e:
        parser.error("cases: %s" % e)
    out_dir = os.path.abspath(options.out_dir)
    os.makedirs(out_dir, exist_ok=True)
    summary_path = os.path.join(out_dir, "summary.json")
    if os.path.exists(summary_path):
        os.remove(summary_path)

    if any(on_hardware(case) for case in cases):
        if not hardware_watch.allowed(env):
            print("refused: %s is not exactly 1" % hardware_watch.ALLOW_GPU)
            return hardware_watch.EXIT_NOT_ALLOWED
        watch = watch or hardware_watch.system_watch(os.path.abspath(options.guard), out_dir)
        stopped = watch.check()
        if stopped is not None:
            print("stopped before the first run: %s" % stopped)
            return 1
    else:
        watch = None

    runs = {case["name"]: [] for case in cases}
    order = []
    for number in range(1, options.repeats + 1):
        for case in cases:
            result, info = run_one(os.path.abspath(options.bench), os.path.abspath(options.guard),
                                   case, number, out_dir)
            runs[case["name"]].append((number, result, info))
            order.append("%s.%d" % (case["name"], number))
            print("%s.%d: %s" % (case["name"], number, info["reason"] or "ok"), flush=True)
            # Written after every run, so that a series which is stopped keeps what it has.
            summary = {
                "schema": SCHEMA, "kind": "timing_series", "repeats": options.repeats,
                "complete": len(order) == options.repeats * len(cases), "order": order,
                "percentile_method": "nearest rank, ceil(p * n / 100)", "unit": "ns",
                "cases": [summarize_case(c, runs[c["name"]]) for c in cases],
            }
            with open(summary_path + ".tmp", "w", encoding="utf-8", newline="\n") as f:
                json.dump(summary, f, indent=1)
            os.replace(summary_path + ".tmp", summary_path)
            code = info["exit_code"]
            if watch is not None:
                stopped = watch.check(code)
            else:
                stopped = "exit code %d" % code if code != 0 else None
            if stopped is not None:
                print("stopped after %s.%d: %s" % (case["name"], number, stopped), flush=True)
                return 1
    return 1 if any(r is None for rs in runs.values() for _, r, _ in rs) else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
