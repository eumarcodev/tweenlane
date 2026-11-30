#include "sensors.h"

#include <cwchar>

#include <charconv>
#include <string_view>

#include <dxgi.h>
#include <pdhmsg.h>
#include <psapi.h>
#include <wrl/client.h>

#include "win_process.h"

namespace tw::guard {

namespace {

// The hardware adapter with the most dedicated memory.
bool find_main_adapter(DXGI_ADAPTER_DESC1& best) {
  Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
  best = {};
  Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
  for (UINT i = 0; SUCCEEDED(factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf())); ++i) {
    DXGI_ADAPTER_DESC1 desc = {};
    if (FAILED(adapter->GetDesc1(&desc))) return false;
    if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) continue;
    if (desc.DedicatedVideoMemory > best.DedicatedVideoMemory) best = desc;
  }
  return best.DedicatedVideoMemory > 0;
}

uint64_t subtract(uint64_t total, uint64_t used) { return used < total ? total - used : 0; }

}  // namespace

SystemSensors::SystemSensors(bool with_vram) {
  if (!with_vram) return;
  DXGI_ADAPTER_DESC1 adapter;
  if (!find_main_adapter(adapter)) return;  // read_vram() then reports "unreadable"

  wchar_t prefix[64];
  swprintf_s(prefix, L"luid_0x%08lX_0x%08lX_",
             static_cast<unsigned long>(adapter.AdapterLuid.HighPart),
             static_cast<unsigned long>(adapter.AdapterLuid.LowPart));
  instance_prefix_ = prefix;
  vram_total_ = adapter.DedicatedVideoMemory;

  if (PdhOpenQueryW(nullptr, 0, &query_) != ERROR_SUCCESS) {
    query_ = nullptr;
    return;
  }
  if (PdhAddEnglishCounterW(query_, L"\\GPU Adapter Memory(*)\\Dedicated Usage", 0, &counter_) !=
      ERROR_SUCCESS) {
    counter_ = nullptr;
  }
}

SystemSensors::~SystemSensors() {
  if (query_ != nullptr) PdhCloseQuery(query_);
}

std::optional<uint64_t> SystemSensors::read_vram() {
  if (counter_ == nullptr || PdhCollectQueryData(query_) != ERROR_SUCCESS) return std::nullopt;

  // The number of instances may change between two calls, so ask again if it grew.
  for (int attempt = 0; attempt < 3; ++attempt) {
    DWORD size = static_cast<DWORD>(buffer_.size() * sizeof(buffer_[0]));
    DWORD count = 0;
    auto* items = buffer_.empty() ? nullptr
                                  : reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buffer_.data());
    const PDH_STATUS status = PdhGetFormattedCounterArrayW(
        counter_, PDH_FMT_LARGE | PDH_FMT_NOSCALE, &size, &count, items);
    if (status == static_cast<PDH_STATUS>(PDH_MORE_DATA)) {
      buffer_.resize(size / sizeof(buffer_[0]) + 1);
      continue;
    }
    if (status != ERROR_SUCCESS || items == nullptr) return std::nullopt;

    uint64_t used = 0;
    bool found = false;
    for (DWORD i = 0; i < count; ++i) {
      if (_wcsnicmp(items[i].szName, instance_prefix_.c_str(), instance_prefix_.size()) != 0) {
        continue;
      }
      const PDH_FMT_COUNTERVALUE& value = items[i].FmtValue;
      if (value.CStatus != PDH_CSTATUS_VALID_DATA && value.CStatus != PDH_CSTATUS_NEW_DATA) {
        return std::nullopt;
      }
      if (value.largeValue < 0) return std::nullopt;
      used += static_cast<uint64_t>(value.largeValue);
      found = true;
    }
    if (!found) return std::nullopt;
    return subtract(vram_total_, used);
  }
  return std::nullopt;
}

Reading SystemSensors::read() {
  Reading out;
  MEMORYSTATUSEX memory = {};
  memory.dwLength = sizeof(memory);
  if (GlobalMemoryStatusEx(&memory)) out.ram = memory.ullAvailPhys;

  // Not MEMORYSTATUSEX::ullAvailPageFile: that one is also capped by the limits of this process.
  PERFORMANCE_INFORMATION info = {};
  if (GetPerformanceInfo(&info, sizeof(info))) {
    out.committed =
        subtract(info.CommitLimit, info.CommitTotal) * static_cast<uint64_t>(info.PageSize);
  }
  out.vram = read_vram();
  return out;
}

Reading FileSensors::read() {
  const Handle file(CreateFileW(path_.c_str(), GENERIC_READ,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                OPEN_EXISTING, 0, nullptr));
  char text[256];
  DWORD size = 0;
  if (!file || !ReadFile(file.get(), text, sizeof(text), &size, nullptr)) return {};

  std::string_view rest(text, size);
  const auto next = [&rest]() -> std::optional<uint64_t> {
    const size_t begin = rest.find_first_not_of(" \t\r\n");
    if (begin == std::string_view::npos) return std::nullopt;
    rest.remove_prefix(begin);
    const std::string_view token = rest.substr(0, rest.find_first_of(" \t\r\n"));
    rest.remove_prefix(token.size());
    uint32_t mb = 0;
    const auto result = std::from_chars(token.data(), token.data() + token.size(), mb);
    if (result.ec != std::errc() || result.ptr != token.data() + token.size()) return std::nullopt;
    return mb * kMB;
  };
  Reading out;
  out.committed = next();
  out.ram = next();
  out.vram = next();
  return out;
}

}  // namespace tw::guard
