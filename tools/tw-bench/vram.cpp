#include "vram.h"

#include <pdhmsg.h>

#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <cwctype>

#include "bench_stats.h"

namespace tw::bench {

namespace {

constexpr DWORD kPeriodMs = 50;
constexpr int kUseEvery = 10;  // periods between two samples of the GPU use
constexpr uint64_t kHangMs = 30000;

// Not exit(): the GPU and other threads may be in the middle of anything. The programs that a run
// starts are in jobs that die with it.
[[noreturn]] void die(int code, const char* why, uint64_t a = 0, uint64_t b = 0) {
  std::fprintf(stderr, "tw-bench: aborted: %s (%llu, %llu)\n", why, a, b);
  std::fflush(nullptr);
  TerminateProcess(GetCurrentProcess(), static_cast<UINT>(code));
  for (;;) Sleep(INFINITE);
}

}  // namespace

bool over_budget(uint64_t usage, uint64_t budget) {
  // usage > 9/10 budget, without overflow.
  return usage > budget / 10 * 9 + budget % 10 * 9 / 10;
}

EngineId parse_engine_instance(std::wstring_view instance, const LUID& luid) {
  wchar_t adapter[64];
  swprintf_s(adapter, L"_luid_0x%08lX_0x%08lX_", static_cast<unsigned long>(luid.HighPart),
             static_cast<unsigned long>(luid.LowPart));
  constexpr std::wstring_view kEng = L"_eng_";
  constexpr std::wstring_view kType = L"_engtype_";
  // The case of the hexadecimal digits is not documented.
  std::wstring upper(instance);
  std::wstring wanted(adapter);
  for (std::wstring* s : {&upper, &wanted}) {
    std::transform(s->begin(), s->end(), s->begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(std::towupper(c)); });
  }
  const size_t eng = instance.find(kEng);
  const size_t type = instance.find(kType);
  if (upper.find(wanted) == std::wstring::npos || eng == std::wstring_view::npos ||
      type == std::wstring_view::npos || type < eng + kEng.size()) {
    return {};
  }
  EngineId out;
  out.number = instance.substr(eng + kEng.size(), type - eng - kEng.size());
  out.type = instance.substr(type + kType.size());
  if (out.type.empty()) out.type = L"unnamed";
  return out;
}

GpuUse::GpuUse(const LUID& luid) : luid_(luid) {
  if (PdhOpenQueryW(nullptr, 0, &query_) != ERROR_SUCCESS) {
    query_ = nullptr;
    return;
  }
  if (PdhAddEnglishCounterW(query_, L"\\GPU Engine(*)\\Utilization Percentage", 0, &counter_) !=
      ERROR_SUCCESS) {
    counter_ = nullptr;
  }
}

GpuUse::~GpuUse() {
  if (query_ != nullptr) PdhCloseQuery(query_);
}

void GpuUse::restart() {
  sums_.clear();
  samples_ = 0;
  collect();
}

void GpuUse::sample() {
  if (!collect()) return;
  for (int attempt = 0; attempt < 3; ++attempt) {
    DWORD size = static_cast<DWORD>(buffer_.size() * sizeof(buffer_[0]));
    DWORD count = 0;
    auto* items = buffer_.empty() ? nullptr
                                  : reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buffer_.data());
    const PDH_STATUS status = PdhGetFormattedCounterArrayW(
        counter_, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &size, &count, items);
    if (status == static_cast<PDH_STATUS>(PDH_MORE_DATA)) {
      buffer_.resize(size / sizeof(buffer_[0]) + 1);
      continue;
    }
    if (status != ERROR_SUCCESS || items == nullptr) return;
    for (DWORD i = 0; i < count; ++i) {
      const PDH_FMT_COUNTERVALUE& value = items[i].FmtValue;
      // A process that has just started has no first value yet.
      if (value.CStatus != PDH_CSTATUS_VALID_DATA && value.CStatus != PDH_CSTATUS_NEW_DATA) continue;
      const EngineId id = parse_engine_instance(items[i].szName, luid_);
      if (id.type.empty()) continue;
      sums_[wide_to_utf8(id.type + L"/" + id.number).value_or("?")] += value.doubleValue;
    }
    ++samples_;
    return;
  }
}

void GpuUse::write(Json& json) const {
  json.open().field("samples", samples_).key("engines").open();
  std::map<std::string, double> by_type;
  for (const auto& [name, sum] : sums_) {
    const double average = sum / std::max(samples_, 1);
    json.field(name, average);
    double& busiest = by_type[name.substr(0, name.find('/'))];
    busiest = std::max(busiest, average);
  }
  json.close().key("by_type").open();
  for (const auto& [type, average] : by_type) json.field(type, average);
  json.close().close();
}

Monitor::Monitor(const Gpu& gpu, const RunOptions& options)
    : gpu_(gpu),
      test_budget_(options.test_budget),
      stop_event_(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
      last_beat_(GetTickCount64()),
      before_(gpu.luid),
      during_(gpu.luid) {
  wchar_t name[128] = {};
  const DWORD size = GetEnvironmentVariableW(L"TW_GUARD_HEARTBEAT", name, 128);
  if (size > 0 && size < 128) guard_event_.reset(OpenEventW(EVENT_MODIFY_STATE, FALSE, name));
  thread_ = std::thread([this] { loop(); });
}

Monitor::~Monitor() { stop(); }

void Monitor::beat() {
  last_beat_ = GetTickCount64();
  if (guard_event_) SetEvent(guard_event_.get());
}

void Monitor::check_budget(uint64_t extra) const {
  const DXGI_QUERY_VIDEO_MEMORY_INFO info = gpu_.memory();
  const uint64_t budget = test_budget_ != 0 ? test_budget_ : info.Budget;
  if (over_budget(info.CurrentUsage + extra, budget)) {
    die(kExitOverBudget, "the run would go above 90 % of the DXGI budget",
        info.CurrentUsage + extra, budget);
  }
}

void Monitor::measure_before() {
  before_.restart();
  for (int i = 0; i < 2; ++i) {
    Sleep(500);
    beat();
    before_.sample();
  }
}

void Monitor::loop() {
  bool was_measuring = false;
  int until_use = kUseEvery;
  while (WaitForSingleObject(stop_event_.get(), kPeriodMs) == WAIT_TIMEOUT) {
    if (const HRESULT reason = gpu_.device->GetDeviceRemovedReason(); FAILED(reason)) {
      std::fprintf(stderr, "tw-bench: device removed, reason 0x%08lx\n",
                   static_cast<unsigned long>(reason));
      die(kExitDeviceLost, "device removed");
    }
    const uint64_t quiet = GetTickCount64() - last_beat_;
    if (quiet > kHangMs) die(kExitHang, "no progress, in ms", quiet, kHangMs);

    DXGI_QUERY_VIDEO_MEMORY_INFO info = {};
    if (FAILED(gpu_.adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) {
      die(kExitFailed, "the memory of the process cannot be read");
    }
    const uint64_t budget = test_budget_ != 0 ? test_budget_ : info.Budget;
    if (over_budget(info.CurrentUsage, budget)) {
      die(kExitOverBudget, "above 90 % of the DXGI budget", info.CurrentUsage, budget);
    }
    peak_ = std::max(peak_.load(), static_cast<uint64_t>(info.CurrentUsage));
    if (budget_ == 0 || budget < budget_) budget_ = budget;

    const bool measuring = measuring_;
    if (measuring) steady_.push_back(static_cast<int64_t>(info.CurrentUsage));
    if (measuring && !was_measuring) {
      during_.restart();
      until_use = kUseEvery;
    } else if (measuring && --until_use == 0) {
      during_.sample();
      until_use = kUseEvery;
    }
    was_measuring = measuring;
  }
}

void Monitor::stop() {
  SetEvent(stop_event_.get());
  if (thread_.joinable()) thread_.join();
}

void Monitor::write_vram(Json& json, uint64_t session_bytes) const {
  const Summary steady = summarize(steady_);
  json.open().field("source", "QueryVideoMemoryInfo, local segment, sampled every 50 ms");
  json.field("budget_bytes", budget_).field("peak_bytes", peak_.load()).key("steady_bytes");
  if (steady.count > 0) {
    json.value(steady.p50);
  } else {
    json.null();
  }
  json.field("steady_samples", steady.count).field("session_bytes", session_bytes);
  const auto mb = [](uint64_t bytes) { return static_cast<double>(bytes) / 1e6; };
  json.field("mb", "10^6 bytes").field("session_mb", mb(session_bytes));
  json.field("process_peak_mb", mb(peak_)).key("process_steady_mb");
  if (steady.count > 0) {
    json.value(mb(static_cast<uint64_t>(steady.p50)));
  } else {
    json.null();
  }
  json.close();
}

void Monitor::write_gpu_use(Json& json) const {
  json.open().field("source",
                    "PDH GPU Engine, all processes, one adapter, every 500 ms; by_type is the "
                    "busiest engine of the type");
  json.key("before");
  before_.write(json);
  json.key("during");
  during_.write(json);
  json.close();
}

}  // namespace tw::bench
