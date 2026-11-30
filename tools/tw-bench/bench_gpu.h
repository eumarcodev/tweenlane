#ifndef TWEENLANE_TOOLS_TW_BENCH_BENCH_GPU_H
#define TWEENLANE_TOOLS_TW_BENCH_BENCH_GPU_H

// What both runners need: exit codes, the device, texture upload and readback, names.

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

#include "bench_json.h"
#include "core/engine.h"
#include "engines/amf.h"
#include "gpu_gate.h"
#include "tweenlane/tweenlane.h"

namespace tw::bench {

using Microsoft::WRL::ComPtr;

enum ExitCode : int {
  kExitOk = 0,
  kExitFailed = 1,
  kExitUsage = 2,
  kExitInput = 3,  // the clip cannot be read, or is damaged
  // Distinct from the codes of tw-guard (240 to 243).
  kExitOverBudget = 20,  // the process went above 90 % of its DXGI budget
  kExitDeviceLost = 21,
  // 23 is tw::kExitGpuNotAllowed.
  kExitHang = 22,  // no progress for 30 s
};

class ExitError : public std::runtime_error {
 public:
  ExitError(int code, const std::string& what) : std::runtime_error(what), code_(code) {}
  int code() const { return code_; }

 private:
  int code_;
};

// Throws ExitError: kExitDeviceLost if the device was removed, kExitFailed otherwise.
void must(HRESULT hr, const char* what, ID3D12Device* device = nullptr);
void must(tw_status status, const char* what, ID3D12Device* device);
[[noreturn]] void throw_failure(const std::string& what, ID3D12Device* device);

int64_t qpc();                    // ticks
int64_t qpc_ns(int64_t ticks);    // a duration, or a time, in ticks

// Waits for the fence on the CPU, calling `beat` (if any) while it does. Throws after 10 s.
void wait_fence(ID3D12Device* device, ID3D12Fence* fence, uint64_t value,
                const std::function<void()>& beat = {});

// Throws ExitError(kExitGpuNotAllowed) unless the environment allows a real GPU (gpu_gate.h).
void require_gpu_allowed();

// The device of the fastest hardware adapter, or of WARP. The former is refused unless the environment
// allows it. Also owns the queue for uploads.
class Gpu {
 public:
  explicit Gpu(bool warp);

  // "Dedicated" memory of the process: what DXGI counts against its budget.
  DXGI_QUERY_VIDEO_MEMORY_INFO memory() const;

  ComPtr<ID3D12Resource> make_texture(uint32_t width, uint32_t height, uint32_t format) const;
  ComPtr<ID3D12Resource> make_buffer(uint64_t size, D3D12_HEAP_TYPE type) const;

  // Both wait for the GPU. `packed`: the rows of each plane without padding, the planes one after
  // the other. The texture is in COMMON before and after.
  void upload(ID3D12Resource* texture, const uint8_t* packed);
  void download(ID3D12Resource* texture, uint8_t* packed);
  std::function<void()> beat;  // called while they wait, like that of wait_fence

  ComPtr<IDXGIAdapter3> adapter;
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12Fence> fence;
  uint64_t fence_value = 0;
  LUID luid = {};
  std::string name;    // of the adapter
  std::string driver;  // version of the user mode driver

 private:
  void copy(ID3D12Resource* texture, uint8_t* packed, bool to_texture);

  ComPtr<ID3D12CommandQueue> queue_;
  ComPtr<ID3D12CommandAllocator> allocator_;
  ComPtr<ID3D12GraphicsCommandList> list_;
  ComPtr<ID3D12Resource> buffers_[2];  // reused: readback, upload
  uint64_t buffer_sizes_[2] = {};
};

using EngineFactory =
    std::function<std::unique_ptr<tw::Engine>(const tw_setup& setup, ID3D12Device* device)>;

// An engine by the name used on the command line, and back.
std::optional<tw_engine> parse_engine(std::wstring_view name);
const char* engine_name(tw_engine engine);
const char* reason_name(uint32_t reason);

// What both kinds of run share.
struct RunOptions {
  tw_engine engine = TW_ENGINE_HOLD;
  tw::AmfOptions amf;  // only with TW_ENGINE_AMF
  bool warp = false;
  std::wstring guard_log;         // only its name goes into the result
  uint64_t test_budget = 0;       // tests only: replaces the DXGI budget, in bytes
  uint64_t test_remove_at = 0;    // tests only, on WARP: removes the device at this picture
};

// tw_open, with the engine and the engine options of the run.
void open_session(const tw_setup& setup, const RunOptions& options, tw_session** session);

// engine_options. Call it after open_session: the version of the AMF runtime is in it.
void write_engine_options(Json& json, const RunOptions& options);

const char* git_commit();  // of the sources this program was built from

// adapter, driver, git_commit, guard_log
void write_origin(Json& json, const Gpu& gpu, const RunOptions& options);

}  // namespace tw::bench

#endif  // TWEENLANE_TOOLS_TW_BENCH_BENCH_GPU_H
