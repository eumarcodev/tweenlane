"""The decisions of run_hardware.py, series.py and hardware_watch.py. Every command is a fake one, and
the environment is a dictionary: nothing here starts a program or reads the PC.

usage: run_hardware_test.py WORK_DIR
"""

import contextlib
import io
import json
import os
import re
import shutil
import sys
import types
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "..", "tools", "tw-bench"))
import hardware_watch as hw  # noqa: E402
import run_hardware  # noqa: E402
import series  # noqa: E402

WORK = os.path.abspath(sys.argv[1])
GB = 1_000_000_000
ALLOWED = {"TWEENLANE_ALLOW_GPU": "1"}


def event(channel, provider, number, *data):
    return ('<Event xmlns="http://schemas.microsoft.com/win/2004/08/events/event"><System>'
            '<Provider Name="%s"/><EventID Qualifiers="0">%d</EventID><Channel>%s</Channel></System>'
            '<EventData>%s</EventData></Event>'
            % (provider, number, channel, "".join("<Data>%s</Data>" % d for d in data)))


# The shape of what the event log said after the incident, when a test ended with 242.
CRASH = event("Application", "Application Error", 1000, "some_agent.exe", "1.0.0.0",
              "00000000", "AMDXN64.DLL", "32.0.0.0", "00000000", "c0000005", "0000000000001000")
RECORDED = hw.parse_events(CRASH)
QUIET = hw.parse_events(
    event("Application", "Application Error", 1000, "some.exe", "1", "0", "ntdll.dll",
          r"C:\amd-tools\some.exe", "this is not amd")
    + event("Application", "Application Hang", 1002, "other.exe", "dxgi without a module")
    + event("Application", "Windows Error Reporting", 1001, "amdxn64.dll")
    + event("System", "Service Control Manager", 7036, "amdxn64.dll")
    + event("System", "Microsoft-Windows-DisplaySwitch", 1000, "amdxn64.dll"))


class Decision(unittest.TestCase):
    def test_the_incident(self):
        # Everything together, and each one alone.
        self.assertEqual(hw.decide(242, RECORDED, 10.0 * GB, 15.0 * GB), "exit code 242")
        self.assertEqual(hw.decide(242, [], 10.0 * GB, 10.0 * GB), "exit code 242")
        self.assertIn("amdxn64.dll", hw.decide(0, RECORDED, 10.0 * GB, 10.0 * GB))
        self.assertIn("jumped from 10.0 to 15.0", hw.decide(0, [], 10.0 * GB, 15.0 * GB))

    def test_quiet(self):
        self.assertIsNone(hw.decide(0, [], 12 * GB, 12 * GB))
        self.assertEqual(len(QUIET), 5)
        self.assertIsNone(hw.decide(0, QUIET, 12 * GB, 12 * GB))

    def test_any_code(self):
        for code in (1, 2, 9, 20, 21, 22, 23, 240, 241, 242, 243, -1, 3221225477):
            self.assertIsNotNone(hw.decide(code, [], GB, GB), code)

    def test_events(self):
        for bad in (event("System", "Display", 4101), event("System", "amdkmdag", 43029),
                    event("System", "AMDKMDAP", 1),
                    event("System", "Microsoft-Windows-WHEA-Logger", 18),
                    event("Application", "Application Error", 1000, "x.exe",
                          r"C:\Windows\System32\dxgi.dll"),
                    event("Application", "Application Hang", 1002, "amdrsserv.exe")):
            # Not only the first one is looked at.
            self.assertIsNotNone(hw.decide(0, QUIET + hw.parse_events(bad), GB, GB), bad)

    def test_memory(self):
        self.assertIsNone(hw.decide(0, [], 8 * GB, 8 * GB + (1 << 30)))
        self.assertIsNotNone(hw.decide(0, [], 8 * GB, 8 * GB + (1 << 30) + 1))
        self.assertIsNone(hw.decide(0, [], 12 * GB, 2 * GB))  # less of it is what a test does

    def test_unreadable(self):
        self.assertIsNotNone(hw.decide(0, None, GB, GB))
        self.assertIsNotNone(hw.decide(0, [], None, GB))
        self.assertIsNotNone(hw.decide(0, [], GB, None))

    def test_allowed(self):
        for no in ({}, *({"TWEENLANE_ALLOW_GPU": v} for v in ("", "0", "11", "1 ", " 1", "true"))):
            self.assertFalse(hw.allowed(no))
        self.assertTrue(hw.allowed(ALLOWED))


def done(code, out=b""):
    return types.SimpleNamespace(returncode=code, stdout=out)


class Readers(unittest.TestCase):
    def test_events(self):
        asked = []

        def run(command, **_):
            asked.append(command)
            text = CRASH.replace("1.0.0.0", "\x01") if command[2] == "Application" else ""
            return done(0, text.encode("utf-16"))

        self.assertEqual(len(hw.read_events(100, 160, run)), 1)
        self.assertEqual([c[:3] for c in asked],
                         [["wevtutil", "qe", "System"], ["wevtutil", "qe", "Application"]])
        self.assertTrue(all("<= 61000]" in c[3] for c in asked))

    def test_events_unreadable(self):
        def broken(*_, **__):
            raise OSError
        for run in (broken, lambda *_, **__: done(5), lambda *_, **__: done(0, b"\xff\xfe<\0"),
                    lambda *_, **__: done(0, "<Event/>".encode("utf-16"))):
            self.assertIsNone(hw.read_events(0, 1, run))

    def test_vram(self):
        log = os.path.join(WORK, "v.log")

        def guard(code, line):
            def run(command, **_):
                self.assertEqual(command[0], "guard")
                self.assertEqual(command[-3:], ["cmd.exe", "/c", "exit 0"])
                if line is not None:
                    with open(log, "w", encoding="utf-8") as f:
                        f.write(line)
                return done(code)
            return run

        good = '{"event":"start","first":{"vram":123}}\n'
        self.assertEqual(hw.read_free_vram("guard", log, guard(0, good)), 123)
        # An old log does not pass for this one.
        self.assertIsNone(hw.read_free_vram("guard", log, guard(0, None)))
        self.assertIsNone(hw.read_free_vram("guard", log, guard(240, good)))
        for bad in ("", "x", "{}", '{"first":{"vram":null}}'):
            self.assertIsNone(hw.read_free_vram("guard", log, guard(0, bad)))


class FakePc:
    """What the event log and the memory say at each check, and a clock."""

    def __init__(self, *checks):
        self.checks, self.time, self.windows, self.slept = list(checks), 1000.0, [], 0

    def watch(self):
        def events(since, now):
            self.windows.append((since, now))
            return self.checks[0][0]

        def sleep(seconds):
            self.slept += seconds
            self.time += seconds

        return hw.Watch(events, lambda: self.checks.pop(0)[1], lambda: self.time, sleep)


OK = ([], 12 * GB)


class Runner(unittest.TestCase):
    def go(self, pc, codes, cases, env=ALLOWED, extra=()):
        started, said = [], []

        def run(command, **_):
            started.append(command)
            code = codes[len(started) - 1]
            if isinstance(code, Exception):
                raise code
            return done(code)

        result = run_hardware.main(["--guard", "g.exe", "--test", "t.exe", "--out-dir",
                                    os.path.join(WORK, "out"), *extra, *cases],
                                   env, run, pc.watch() if pc else None, said.append)
        return result, started, said

    def test_not_allowed(self):
        for env in ({}, {"TWEENLANE_ALLOW_GPU": "0"}, {"TWEENLANE_ALLOW_GPU": "11"}):
            result, started, said = self.go(FakePc(OK), [0], ["flat_1000"], env)
            self.assertEqual((result, started), (23, []))
            self.assertIn("TWEENLANE_ALLOW_GPU", said[0])

    def test_dry_run(self):
        # Runs nothing and reads nothing, even where it is allowed.
        for env in ({}, ALLOWED):
            result, started, said = self.go(None, [], ["flat_1000", "motion_nv12_high_off"], env, ["--dry-run"])
            self.assertEqual((result, started, len(said)), (0, [], 2))
            self.assertRegex(said[0], r"g\.exe.* --heartbeat --hang 20000 --log .*flat_1000\.guard"
                                      r"\.log.* -- .*t\.exe.* flat_1000 --adapter hardware$")

    def test_options_of_the_test(self):
        for extra in (["--debug-layer"], ["--trace"], ["--debug-layer", "--trace"]):
            _, _, said = self.go(None, [], ["smoke"], {}, ["--dry-run", *extra])
            self.assertTrue(said[0].endswith(" smoke --adapter hardware " + " ".join(extra)), said)
            _, started, _ = self.go(FakePc(OK, OK), [0], ["smoke"], ALLOWED, extra)
            self.assertEqual(started[0][started[0].index("--") + 2:],
                             ["smoke", "--adapter", "hardware", *extra])

    def test_hang(self):
        # Longer than a wait of the test (10 s), shorter than its own end (100 s).
        self.assertTrue(10000 < run_hardware.HANG_MS < 100000)
        _, started, _ = self.go(FakePc(OK, OK), [0], ["smoke"])
        options = started[0][1:started[0].index("--")]
        self.assertEqual(options[:3], ["--heartbeat", "--hang", "20000"])

    def test_attended(self):
        for case in ("two_sessions", "open_close", "close", "lost", "flat_wrong", "motion_wrong",
                     "pace_60_rgba8", "overwrite_rgba8", "overwrite_4k_nv12"):
            # Nothing runs, the harmless case before it neither; also where the GPU is not allowed.
            for env, extra in ((ALLOWED, ()), ({}, ()), (ALLOWED, ("--dry-run",))):
                result, started, said = self.go(FakePc(OK), [], ["smoke", case], env, extra)
                self.assertEqual((result, started), (24, []), case)
                self.assertIn(case, said[0])
            result, started, _ = self.go(FakePc(OK, OK), [0], [case], ALLOWED, ["--attended"])
            self.assertEqual((result, len(started)), (0, 1), case)
            # It does not replace the other gate.
            self.assertEqual(self.go(FakePc(OK), [], [case], {}, ["--attended"])[:2], (23, []))
        self.assertEqual(len({0, 1, 2, hw.EXIT_NOT_ALLOWED, run_hardware.EXIT_NOT_ATTENDED}), 5)

    def test_order(self):
        _, started, _ = self.go(FakePc(OK, OK, OK, OK, OK), [0, 0, 0, 0],
                                ["lost", "repeat_rgba8", "flat_1000", "smoke"], ALLOWED, ["--attended"])
        self.assertEqual([c[c.index("--") + 2] for c in started],
                         ["smoke", "flat_1000", "repeat_rgba8", "lost"])
        self.assertEqual(run_hardware.CASES[0], "smoke")
        first = run_hardware.CASES.index("pace_30_rgba8")
        self.assertEqual(run_hardware.CASES[first:first + 4],
                         ["pace_30_rgba8", "pace_30_nv12", "pace_30_pending_rgba8", "pace_30_pending_nv12"])
        self.assertEqual(run_hardware.CASES[-2:], ["repeat_rgba8", "repeat_nv12"])

    def test_lists(self):
        # The cases of the program, in its source: none is missing here, and none that makes more than one
        # component runs by itself, except the repeat ones.
        with open(os.path.join(HERE, "amf_alignment_test.cpp"), encoding="utf-8") as f:
            table = re.search(r"kCases\[\] = \{(.*?)\n\};", f.read(), re.S).group(1)
        rows = re.findall(r'^    \{"(\w+)", .*?(?:, (\d+))?\},$', table, re.M)
        self.assertEqual(len(rows), len(re.findall(r'^ *\{"', table, re.M)))
        names = [name for name, _ in rows]
        self.assertEqual(sorted(names),
                         sorted(["unsupported"] + run_hardware.CASES + run_hardware.ATTENDED))
        several = [name for name, n in rows if n and name not in run_hardware.ATTENDED]
        self.assertEqual(several, run_hardware.CASES[-2:])
        counts = dict(rows)
        self.assertEqual((counts["pace_30_pending_rgba8"], counts["pace_30_pending_nv12"]), ("", ""))
        self.assertEqual((counts["open_close"], counts["smoke"], counts["repeat_nv12"]), ("100", "", "2"))

    def test_survey(self):
        cases = run_hardware.CASES
        survey = [case for case in cases if case.startswith("survey_")]
        self.assertEqual((len(survey), len(set(survey))), (65, 65))
        # After the last motion case, before the first one of history, and in one piece.
        at = cases.index(survey[0])
        self.assertEqual(cases[at:at + 65], survey)
        self.assertTrue(cases[at - 1].startswith("motion_"))
        self.assertEqual(cases[at + 65], "history_rgba8_discontinuity_12")
        for name in ("noise8_super_6_0", "noise8_super_m6_0", "noise8_super_6_6", "noise8_super_0_6",
                     "noise8_super_6_2", "sum_super_12_0", "blocks_high_7_0", "noise8_super_7_0_1080"):
            self.assertIn("survey_" + name, survey)
        # Unattended, but not without the other gate, and each one in a process of its own.
        asked = [survey[-1], "motion_speed_6_0", "history_nv12_gap_12", survey[0]]
        result, started, _ = self.go(FakePc(*[OK] * 5), [0] * 4, asked)
        self.assertEqual(result, 0)
        self.assertEqual([c[c.index("--") + 2] for c in started],
                         ["motion_speed_6_0", survey[0], survey[-1], "history_nv12_gap_12"])
        self.assertEqual(self.go(FakePc(OK), [0], [survey[0]], {})[:2], (23, []))
        # A failure of the machine stops it like any other case.
        self.assertEqual(len(self.go(FakePc(OK, OK, OK), [1, 0], survey[:2])[1]), 1)
        for bad in ("survey", "survey_", "survey_noise8_super_11_0", "survey_noise8_super_6", "survey_*",
                    "survey_noise9_super_6_0", "survey_noise8_super_6_0_720", "noise8_super_6_0"):
            with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
                self.go(FakePc(OK), [0], [bad])

    def test_all_good(self):
        pc = FakePc(OK, OK, OK)
        result, started, _ = self.go(pc, [0, 0], ["flat_1000", "motion_nv12_high_off"])
        self.assertEqual(result, 0)
        self.assertEqual([c[c.index("--") + 2] for c in started], ["flat_1000", "motion_nv12_high_off"])  # a process for each
        self.assertEqual(pc.slept, 2 * hw.SETTLE_S)
        # The first window looks back, and the others leave no hole.
        self.assertEqual(pc.windows[0], (400, 1000))
        for (_, end), (start, _) in zip(pc.windows, pc.windows[1:]):
            self.assertLess(start, end)

    def test_stops_at_the_first(self):
        for first in (1, 2, 21, 23, 240, 241, 242, 243, OSError()):
            result, started, said = self.go(FakePc(OK, OK, OK), [first, 0], ["flat_1000", "motion_nv12_high_off"])
            self.assertEqual((result, len(started)), (1, 1), first)
            self.assertIn("stopped after flat_1000", said[-1])

    def test_stops_at_a_trace(self):
        for check in ((RECORDED, 12 * GB), (None, 12 * GB), ([], 14 * GB), ([], None)):
            result, started, _ = self.go(FakePc(OK, check, OK), [0, 0], ["flat_1000", "motion_nv12_high_off"])
            self.assertEqual((result, len(started)), (1, 1), check)
            if check[1] == 14 * GB:
                continue
            result, started, said = self.go(FakePc(check), [], ["flat_1000"])  # before the first
            self.assertEqual((result, len(started)), (1, 0), check)
            self.assertIn("before the first case", said[-1])

    def test_the_incident(self):
        pc = FakePc(([], int(10.0 * GB)), (RECORDED, 16 * GB), OK)
        result, started, said = self.go(pc, [242, 0], ["flat_1000", "motion_nv12_high_off"])
        self.assertEqual((result, len(started)), (1, 1))
        self.assertIn("242", said[-1])

    def test_case_names(self):
        for bad in ("--adapter", "a b", "..\\x", "", "flat", "unsupported"):
            with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
                self.go(FakePc(OK), [0], ["--", bad])


class Series(unittest.TestCase):
    """The same rule for the timing series, when a case of it is on the hardware GPU."""

    def go(self, adapter, pc, codes, env):
        started = []

        def run(command, **_):
            started.append(command)
            return done(codes[len(started) - 1])

        args = ["--engine", "hold", *(["--adapter", adapter] if adapter else [])]
        cases = os.path.join(WORK, "cases.json")
        with open(cases, "w", encoding="utf-8") as f:
            json.dump([{"name": "a", "args": args}, {"name": "b", "args": args}], f)
        real, series.subprocess = series.subprocess, types.SimpleNamespace(run=run, DEVNULL=None)
        try:
            with contextlib.redirect_stdout(io.StringIO()) as said:
                code = series.main(["--bench", "b", "--guard", "g", "--cases", cases, "--repeats",
                                    "2", "--out-dir", os.path.join(WORK, "series")], env,
                                   pc.watch() if pc else None)
        finally:
            series.subprocess = real
        return code, len(started), said.getvalue()

    def test_not_allowed(self):
        for adapter in (None, "hardware", "WARP"):  # only exactly "warp" is not the hardware
            self.assertEqual(self.go(adapter, FakePc(OK), [0], {})[:2], (23, 0))

    def test_stops_before(self):
        self.assertEqual(self.go(None, FakePc((RECORDED, GB)), [0], ALLOWED)[:2], (1, 0))

    def test_stops_after(self):
        code, started, said = self.go("hardware", FakePc(OK, OK), [242, 0], ALLOWED)
        self.assertEqual((code, started), (1, 1))
        self.assertIn("stopped", said)

    def test_stops_on_a_trace(self):
        # The run itself ended with 0.
        self.assertEqual(self.go(None, FakePc(OK, ([], 16 * GB)), [0], ALLOWED)[:2], (1, 1))

    def test_warp(self):
        self.assertEqual(self.go("warp", None, [21], {})[:2], (1, 1))  # stops all the same


shutil.rmtree(WORK, ignore_errors=True)
os.makedirs(WORK)
unittest.main(argv=sys.argv[:1], verbosity=1)
