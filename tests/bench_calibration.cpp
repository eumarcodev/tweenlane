// Runs the timing runner with an engine that does work of a known shape (bench_work.hlsl).
//   bench_calibration STEPS RATE SECONDS WARMUP OUT [--adapter hardware]
// RATE: 30, 60 or max. Writes the same JSON as tw-bench timing; bench_calibration.py compares the
// runs. Without the option it runs on WARP, only to see that it works: WARP times mean nothing.

#include <d3d12.h>
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>

#include "bench_work_cs.h"  // DXIL made at build time
#include "timing.h"
#include "win_process.h"

namespace {

using namespace tw::bench;

constexpr UINT kOutputs = 3;

class WorkEngine : public tw::Engine {
 public:
  WorkEngine(ID3D12Device* device, UINT steps, UINT width, UINT height)
      : device_(device), steps_(steps), width_(width), height_(height) {
    D3D12_DESCRIPTOR_RANGE range = {};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    range.NumDescriptors = 1;
    D3D12_ROOT_PARAMETER parameters[2] = {};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[0].Constants = {0, 0, 1};
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[1].DescriptorTable = {1, &range};
    D3D12_ROOT_SIGNATURE_DESC root = {};
    root.NumParameters = 2;
    root.pParameters = parameters;
    ComPtr<ID3DBlob> blob;
    ComPtr<ID3DBlob> error;
    must(D3D12SerializeRootSignature(&root, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error),
         "D3D12SerializeRootSignature");
    must(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                     IID_PPV_ARGS(&root_)),
         "CreateRootSignature");
    D3D12_COMPUTE_PIPELINE_STATE_DESC pso = {};
    pso.pRootSignature = root_.Get();
    pso.CS = {tw_bench_work_cs, sizeof(tw_bench_work_cs)};
    must(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&pipeline_)),
         "CreateComputePipelineState");
    D3D12_DESCRIPTOR_HEAP_DESC heap = {};
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap.NumDescriptors = kOutputs;
    heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    must(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&heap_)), "CreateDescriptorHeap");
  }

  bool record(ID3D12GraphicsCommandList* list, ID3D12Resource*, ID3D12Resource*,
              ID3D12Resource* out) override {
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {out, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON,
                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
    list->ResourceBarrier(1, &barrier);
    ID3D12DescriptorHeap* heaps[] = {heap_.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(root_.Get());
    list->SetPipelineState(pipeline_.Get());
    list->SetComputeRoot32BitConstant(0, steps_, 0);
    list->SetComputeRootDescriptorTable(1, view(out));
    list->Dispatch((width_ + 7) / 8, (height_ + 7) / 8, 1);
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    list->ResourceBarrier(1, &barrier);
    return true;
  }

 private:
  D3D12_GPU_DESCRIPTOR_HANDLE view(ID3D12Resource* out) {
    const UINT increment =
        device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    UINT i = 0;
    while (i < used_ && known_[i] != out) ++i;
    if (i == used_) {
      if (used_ == kOutputs) throw std::runtime_error("too many outputs");
      known_[used_++] = out;
      D3D12_UNORDERED_ACCESS_VIEW_DESC desc = {};
      desc.Format = DXGI_FORMAT_R8G8B8A8_UINT;
      desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
      D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap_->GetCPUDescriptorHandleForHeapStart();
      cpu.ptr += static_cast<SIZE_T>(i) * increment;
      device_->CreateUnorderedAccessView(out, nullptr, &desc, cpu);
    }
    D3D12_GPU_DESCRIPTOR_HANDLE gpu = heap_->GetGPUDescriptorHandleForHeapStart();
    gpu.ptr += static_cast<UINT64>(i) * increment;
    return gpu;
  }

  ID3D12Device* device_;
  UINT steps_, width_, height_;
  ComPtr<ID3D12RootSignature> root_;
  ComPtr<ID3D12PipelineState> pipeline_;
  ComPtr<ID3D12DescriptorHeap> heap_;
  ID3D12Resource* known_[kOutputs] = {};
  UINT used_ = 0;
};

}  // namespace

int wmain(int argc, wchar_t** argv) {
  int code = kExitOk;
  try {
    const bool hardware =
        argc == 8 && std::wstring_view(argv[6]) == L"--adapter" &&
        std::wstring_view(argv[7]) == L"hardware";
    if (argc != 6 && !hardware) {
      throw ExitError(kExitUsage, "STEPS RATE SECONDS WARMUP OUT [--adapter hardware]");
    }
    if (hardware) tw::bench::require_gpu_allowed();
    const std::wstring_view rate = argv[2];
    TimingOptions o;
    o.width = hardware ? 1920 : 320;
    o.height = hardware ? 1080 : 180;
    o.warp = !hardware;
    o.rate = rate == L"max" ? 0 : rate == L"30" ? 30 : 60;
    o.seconds = std::wcstod(argv[3], nullptr);
    o.warmup = std::wcstod(argv[4], nullptr);
    o.delay_ns = 1'000'000'000;  // nothing is late
    const UINT steps = static_cast<UINT>(std::wcstoul(argv[1], nullptr, 10));
    o.engine_factory = [steps](const tw_setup& s, ID3D12Device* device) {
      return std::make_unique<WorkEngine>(device, steps, s.width, s.height);
    };
    if (o.seconds <= 0 || steps == 0) throw ExitError(kExitUsage, "a number is not valid");
    TimingResult result;
    write_file(argv[5], run_timing(o, result));
  } catch (const ExitError& e) {
    code = e.code();
    std::fprintf(stderr, "%s\n", e.what());
  } catch (const std::exception& e) {
    code = kExitFailed;
    std::fprintf(stderr, "%s\n", e.what());
  }
  std::fflush(nullptr);
  TerminateProcess(GetCurrentProcess(), static_cast<UINT>(code));
  return code;
}
