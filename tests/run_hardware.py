"""Runs cases of amf_alignment_test on the hardware GPU, one process per case, under tw-guard.

usage: python run_hardware.py --guard tw-guard.exe --test amf_alignment_test.exe --out-dir DIR
                              [--debug-layer] [--trace] [--attended] [--dry-run] CASE...

Starts no case unless TWEENLANE_ALLOW_GPU is already exactly 1 in its environment: the person at the
PC sets it, nothing here does. Reads the event log and the free video memory before the first case
and after each one (see hardware_watch.py), and stops at the first case that ends with anything but
0, and at the first trace of a fault of the GPU. The cases run in the order of CASES, whatever the order
on the command line. --debug-layer and --trace go to the test. --dry-run prints the commands and runs
nothing. The cases of ATTENDED are refused, with everything else asked for, unless --attended says that
somebody is watching.
exit code: 0 every case ended well, 1 stopped, 2 usage, 23 not allowed, 24 not attended.
"""

import argparse
import os
import subprocess
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools",
                                "tw-bench"))
import hardware_watch  # noqa: E402


EXIT_NOT_ATTENDED = 24
# The first component of a process compiles shaders, for longer than the 5 s of tw-guard perhaps, and
# there is no beat inside a call into AMF. Above the 10 s after which the test gives up a wait, and far
# below the 100 s after which it ends itself. A real hang is still seen.
HANG_MS = 20000

_COMBINATIONS = ["%s_%s_%s" % (f, p, b) for f in ("rgba8", "nv12") for p in ("super", "high")
                 for b in ("on", "off")]
_SPEEDS = ["4_0", "16_0", "32_0", "m12_8", "2_0", "6_0", "m6_0", "10_0", "3_0", "m5_0", "7_3"]
_BREAKS = ["%s_%s%s" % (how, scenes, gated) for how in ("discontinuity", "gap", "busy")
           for scenes in ("12", "21") for gated in ("", "_gated")]
_FORMATS = ("rgba8", "nv12")
# Information only: where FRC puts each kind of content. Their quality stops nothing.
_SURVEY = (["noise8_super_%s" % d for d in ("1_0", "2_0", "3_0", "4_0", "5_0", "6_0", "7_0", "8_0", "9_0",
                                            "10_0", "12_0", "14_0", "m6_0", "6_6", "0_6", "6_2")]
           + ["%s_super_%d_0" % (content, d)
              for content in ("noise12", "noise16", "noise5", "blocks", "gradient", "sum")
              for d in (3, 5, 6, 7, 9, 12)]
           + ["%s_high_%d_0" % (content, d) for content in ("noise8", "noise12", "blocks") for d in (5, 6, 7)]
           + ["noise8_super_%d_0_1080" % d for d in (3, 5, 6, 7)])
# One component per process. Unknown names are refused, so a new case has to be put in a list.
CASES = (["smoke"]
         + ["flat_" + c for c in _COMBINATIONS] + ["flat_1000"]
         + ["motion_" + c for c in _COMBINATIONS] + ["motion_speed_" + s for s in _SPEEDS]
         + ["survey_" + s for s in _SURVEY]
         + ["history_%s_%s" % (f, b) for f in _FORMATS for b in _BREAKS]
         + ["%s_%s" % (what, f) for what in ("history_4k", "feed_cpu", "pace_30", "pace_30_pending")
            for f in _FORMATS]
         # Last: two components in the process. Each one is drained before the other has work.
         + ["repeat_" + f for f in _FORMATS])
# Several components in a process, work that is cut short, a removed device, or a pace that may not fit.
ATTENDED = (["pace_60_rgba8"]
            + ["overwrite_" + f for f in _FORMATS] + ["overwrite_4k_" + f for f in _FORMATS]
            + ["flat_wrong", "motion_wrong", "two_sessions", "open_close", "close", "lost"])


def command_of(guard, test, out_dir, case, extra=()):
    return [guard, "--heartbeat", "--hang", str(HANG_MS), "--log",
            os.path.join(out_dir, case + ".guard.log"), "--", test, case, "--adapter", "hardware",
            *extra]


def run_cases(cases, start, watch, say=print):
    """True when every case ended with 0 and nothing happened to the GPU."""
    reason = watch.check()
    if reason is not None:
        say("stopped before the first case: %s" % reason)
        return False
    for number, case in enumerate(cases, 1):
        try:
            code = start(case)
        except (OSError, subprocess.SubprocessError):
            code = "unknown: it did not start"
        say("%d of %d, %s: exit code %s" % (number, len(cases), case, code))
        reason = watch.check(code)
        if reason is not None:
            say("stopped after %s: %s" % (case, reason))
            return False
    return True


def main(argv, env=None, run=subprocess.run, watch=None, say=print):
    env = os.environ if env is None else env
    parser = argparse.ArgumentParser(allow_abbrev=False)
    parser.add_argument("--guard", required=True)
    parser.add_argument("--test", required=True)
    parser.add_argument("--out-dir", required=True)
    parser.add_argument("--debug-layer", action="store_true")
    parser.add_argument("--trace", action="store_true")
    parser.add_argument("--attended", action="store_true")
    parser.add_argument("--dry-run", action="store_true")
    parser.add_argument("cases", nargs="+", metavar="CASE")
    options = parser.parse_args(argv)
    order = CASES + ATTENDED
    for case in options.cases:
        if case not in order:
            parser.error("unknown case")
    cases = sorted(options.cases, key=order.index)
    watched = [case for case in cases if case in ATTENDED]
    if watched and not options.attended:
        say("refused: only with --attended: %s" % " ".join(watched))
        return EXIT_NOT_ATTENDED
    extra = [name for name, on in (("--debug-layer", options.debug_layer), ("--trace", options.trace))
             if on]
    guard, test, out_dir = map(os.path.abspath, (options.guard, options.test, options.out_dir))
    commands = {case: command_of(guard, test, out_dir, case, extra) for case in cases}
    if options.dry_run:
        for case in cases:
            say(subprocess.list2cmdline(commands[case]))
        return 0
    if not hardware_watch.allowed(env):
        say("refused: %s is not exactly 1" % hardware_watch.ALLOW_GPU)
        return hardware_watch.EXIT_NOT_ALLOWED
    os.makedirs(out_dir, exist_ok=True)
    watch = watch or hardware_watch.system_watch(guard, out_dir, run)

    def start(case):
        return run(commands[case], stdin=subprocess.DEVNULL).returncode

    return 0 if run_cases(cases, start, watch, say) else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
