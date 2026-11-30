// tw-bench: measures an engine (timing) or writes what it would show (quality).

#include <windows.h>

#include <cstdio>
#include <cwchar>

#include <limits>
#include <string>
#include <string_view>

#include "bench_quality.h"
#include "timing.h"

namespace {

using namespace tw::bench;

constexpr char kUsage[] =
    "usage: tw-bench timing --engine E --format rgba8|nv12 --width W --height H\n"
    "                --rate 30|60|max --seconds S [--warmup S] --out FILE [--delay-us N]\n"
    "       tw-bench quality --clip FILE --engine E --out-dir DIR [--fps N/D]\n"
    "                [--discontinuity PAIR]...\n"
    "both: [--adapter hardware|warp] [--guard-log FILE]\n"
    "      [--amf-profile super|high] [--amf-fallback on|off]\n"
    "  --engine    hold | blend | amf (the two options above are for it)\n"
    "  --rate      pairs per second; a \"max\" run is not comparable with the paced ones\n"
    "  --delay-us  presentation delay (half an interval plus 10 ms, or 8.3 ms above 30 pairs/s)\n"
    "  --fps       rate of the pictures that are fed, after dropping the odd frames of the clip\n"
    "              (half of the rate of the clip)\n"
    "  --discontinuity  the host marks picture B of this pair; may be repeated\n"
    "  --guard-log the log of tw-guard, whose name goes into the result\n"
    "tests only: --test-budget-mb N, --test-remove-device K (on WARP)\n"
    "The hardware adapter (the default) is meant to run under tw-guard --heartbeat.\n"
    "exit code: 0 ok, 1 failed, 2 usage, 3 the clip cannot be read or is damaged,\n"
    "  20 above 90 % of the DXGI budget, 21 device removed, 22 no progress for 30 s,\n"
    "  23 the hardware adapter without TWEENLANE_ALLOW_GPU=1.\n";

[[noreturn]] void usage(const std::string& what) { throw ExitError(kExitUsage, what); }

uint64_t parse_number(const std::wstring& text, uint64_t min, uint64_t max) {
  if (text.empty() || text.size() > 9 || text.find_first_not_of(L"0123456789") != text.npos) {
    usage("bad number");
  }
  const uint64_t value = std::wcstoull(text.c_str(), nullptr, 10);
  if (value < min || value > max) usage("number out of range");
  return value;
}

double parse_seconds(const std::wstring& text) {
  wchar_t* end = nullptr;
  const double value = std::wcstod(text.c_str(), &end);
  if (text.empty() || *end != L'\0' || !(value >= 0 && value <= 3600)) usage("bad time");
  return value;
}

// The options of both kinds. False if `name` is not one of them.
bool parse_common(std::wstring_view name, const std::wstring& value, RunOptions& o) {
  if (name == L"--engine") {
    const auto engine = parse_engine(value);
    if (!engine) usage("unknown engine");
    o.engine = *engine;
  } else if (name == L"--adapter") {
    if (value != L"hardware" && value != L"warp") usage("unknown adapter");
    o.warp = value == L"warp";
  } else if (name == L"--amf-profile") {
    if (value != L"super" && value != L"high") usage("unknown profile");
    o.amf.high = value == L"high";
  } else if (name == L"--amf-fallback") {
    if (value != L"on" && value != L"off") usage("--amf-fallback is on or off");
    o.amf.fallback = value == L"on";
  } else if (name == L"--guard-log") {
    o.guard_log = value;
  } else if (name == L"--test-budget-mb") {
    o.test_budget = parse_number(value, 1, 1'000'000) * 1024 * 1024;
  } else if (name == L"--test-remove-device") {
    o.test_remove_at = parse_number(value, 1, 999'999'999);
  } else {
    return false;
  }
  return true;
}

void run(int argc, wchar_t** argv) {
  const std::wstring_view kind = argc > 1 ? argv[1] : L"";
  if (kind != L"timing" && kind != L"quality") usage("timing or quality?");
  const bool is_timing = kind == L"timing";
  TimingOptions t;
  QualityOptions q;
  RunOptions& common = is_timing ? static_cast<RunOptions&>(t) : q;
  std::wstring out;
  bool have_engine = false, have_rate = false, have_format = false;
  for (int i = 2; i < argc; i += 2) {
    const std::wstring_view name = argv[i];
    if (i + 1 >= argc) usage("an option without its value");
    const std::wstring value = argv[i + 1];
    if (value.empty()) usage("an empty value");
    have_engine = have_engine || name == L"--engine";
    if (parse_common(name, value, common)) continue;
    if (is_timing && name == L"--format") {
      if (value != L"rgba8" && value != L"nv12") usage("unknown format");
      t.format = value == L"nv12" ? TW_FORMAT_NV12 : TW_FORMAT_RGBA8;
      have_format = true;
    } else if (is_timing && name == L"--width") {
      t.width = static_cast<uint32_t>(parse_number(value, 1, 16384));
    } else if (is_timing && name == L"--height") {
      t.height = static_cast<uint32_t>(parse_number(value, 1, 16384));
    } else if (is_timing && name == L"--rate") {
      if (value != L"30" && value != L"60" && value != L"max") usage("unknown rate");
      t.rate = value == L"max" ? 0 : value == L"30" ? 30 : 60;
      have_rate = true;
    } else if (is_timing && name == L"--seconds") {
      t.seconds = parse_seconds(value);
    } else if (is_timing && name == L"--warmup") {
      t.warmup = parse_seconds(value);
    } else if (is_timing && name == L"--delay-us") {
      t.delay_ns = static_cast<int64_t>(parse_number(value, 0, 100'000'000)) * 1000;
    } else if (is_timing && name == L"--out") {
      out = value;
    } else if (!is_timing && name == L"--clip") {
      q.clip = value;
    } else if (!is_timing && name == L"--out-dir") {
      q.out_dir = value;
    } else if (!is_timing && name == L"--fps") {
      const size_t slash = value.find(L'/');
      if (slash == value.npos) usage("--fps needs N/D");
      q.fps_num = static_cast<uint32_t>(parse_number(value.substr(0, slash), 1, 10'000'000));
      q.fps_den = static_cast<uint32_t>(parse_number(value.substr(slash + 1), 1, 10'000'000));
    } else if (!is_timing && name == L"--discontinuity") {
      q.discontinuities.insert(parse_number(value, 0, 999'999'999));
    } else {
      usage("unknown option");
    }
  }
  if (!have_engine) usage("--engine is required");
  if (common.test_remove_at != 0 && !common.warp) usage("--test-remove-device is for WARP only");
  if (!is_timing) {
    if (q.clip.empty() || q.out_dir.empty()) usage("--clip and --out-dir are required");
    if (!q.warp) require_gpu_allowed();
    run_quality(q);
    return;
  }
  if (!have_rate || !have_format || out.empty() || t.width == 0 || t.height == 0 ||
      t.seconds == 0) {
    usage("an option is missing");
  }
  if (t.format == TW_FORMAT_NV12 && (t.width % 2 != 0 || t.height % 2 != 0)) {
    usage("NV12 needs an even size");
  }
  if (!t.warp) require_gpu_allowed();
  // What an earlier run left must not pass for the result of this one.
  if (!DeleteFileW(out.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND) {
    throw ExitError(kExitFailed, "cannot replace the result file");
  }
  TimingResult result;
  write_file(out, run_timing(t, result));
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  int code = kExitOk;
  try {
    run(argc, argv);
  } catch (const ExitError& e) {
    code = e.code();
    std::fprintf(stderr, "tw-bench: %s\n%s", e.what(), code == kExitUsage ? kUsage : "");
  } catch (const std::exception& e) {
    code = kExitFailed;
    std::fprintf(stderr, "tw-bench: %s\n", e.what());
  }
  std::fflush(nullptr);
  // Not a plain return: after a failure, GPU objects may still be in use.
  TerminateProcess(GetCurrentProcess(), static_cast<UINT>(code));
  return code;
}
