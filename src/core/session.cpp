#include "session.h"

#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

#include <cstddef>
#include <new>
#include <utility>

#include "copy.h"
#include "engines/factory.h"
#include "schedule.h"

using Microsoft::WRL::ComPtr;

namespace {

using namespace tw;

constexpr uint64_t kCloseTimeoutMs = 2000;
constexpr int64_t kDefaultMarginNs = 2'000'000;
// Timestamps: two per input (its copy) and two per output (the engine). The list of the pair
// resolves them into four values per output, so they live exactly as long as the output: the next
// pair that uses it starts only after this one ended and its result was taken or dropped.
constexpr UINT kOutputQuery = 2 * kRing;
constexpr UINT kQueries = kOutputQuery + 2 * kOutputs;
constexpr uint32_t kMaxSize = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;

DXGI_FORMAT dxgi_format(uint32_t format) {
  return format == TW_FORMAT_NV12 ? DXGI_FORMAT_NV12 : DXGI_FORMAT_R8G8B8A8_UNORM;
}

D3D12_RESOURCE_BARRIER transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                                  D3D12_RESOURCE_STATES after) {
  D3D12_RESOURCE_BARRIER barrier = {};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
  return barrier;
}

// `deadline` is in GetTickCount64 time. False if the fence did not reach the value in time.
bool wait_until(ID3D12Fence* fence, uint64_t value, uint64_t deadline) {
  if (fence->GetCompletedValue() >= value) return true;
  const HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (event == nullptr) return false;
  if (SUCCEEDED(fence->SetEventOnCompletion(value, event))) {
    const uint64_t now = GetTickCount64();
    const DWORD wait = now < deadline ? static_cast<DWORD>(deadline - now) : 0;
    // On a timeout the fence may still signal the event: it is leaked with the rest.
    if (WaitForSingleObject(event, wait) != WAIT_OBJECT_0) return false;
  }
  CloseHandle(event);
  return fence->GetCompletedValue() >= value;
}

tw_status check_setup(const tw_setup* setup) {
  if (setup == nullptr || setup->size != sizeof(tw_setup) || setup->device == nullptr) {
    return TW_BAD_ARGUMENT;
  }
  const tw_setup& s = *setup;
  const bool known = (s.format == TW_FORMAT_RGBA8 || s.format == TW_FORMAT_NV12) &&
                     (s.color == TW_COLOR_SDR_BT709 || s.color == TW_COLOR_HDR10) &&
                     s.engine >= TW_ENGINE_HOLD && s.engine <= TW_ENGINE_NEURAL;
  if (!known || s.width == 0 || s.height == 0 || s.width > kMaxSize || s.height > kMaxSize ||
      (s.format == TW_FORMAT_NV12 && (s.width % 2 != 0 || s.height % 2 != 0)) ||
      s.interval_ns <= 0 || s.delay_ns < 0 || s.late_margin_ns < 0) {
    return TW_BAD_ARGUMENT;
  }
  return s.color == TW_COLOR_HDR10 ? TW_UNSUPPORTED : TW_OK;
}

}  // namespace

struct tw_session {
  explicit tw_session(const tw_setup& setup)
      : setup_(setup),
        device_(setup.device),
        schedule_(setup.interval_ns, setup.delay_ns,
                  setup.late_margin_ns == 0 ? kDefaultMarginNs : setup.late_margin_ns) {}

  tw_status init(std::unique_ptr<Engine> engine);
  tw_status feed(const tw_picture& picture, tw_release& release);
  tw_status take(int64_t now, tw_tween& out);
  tw_status give_back(const tw_tween& tween, ID3D12Fence* fence, uint64_t value);
  tw_status stats(tw_stats& out);
  tw_status close(bool& may_free);
  bool last_ticks(PairTicks& out) const;
  uint64_t engine_bytes() const { return engine_->vram_bytes(); }
  ID3D12CommandQueue* queue() const { return queue_.Get(); }

  // For failures after the schedule changed, and for exceptions stopped at the C boundary.
  tw_status fail() {
    failed_ = true;
    return alive();
  }

 private:
  struct Input {
    ComPtr<ID3D12Resource> texture;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12Resource> host_texture;  // these two are kept alive until the copy is done
    ComPtr<ID3D12Fence> host_fence;
    uint64_t copy_value = 0;
  };
  struct Output {
    ComPtr<ID3D12Resource> texture;
    ComPtr<ID3D12Fence> consumer_fence;
    uint64_t consumer_value = 0;
  };

  tw_status alive();
  tw_status read_completed(uint64_t& completed);
  bool same_device(ID3D12DeviceChild* object) const;
  bool usable_texture(ID3D12Resource* texture) const;
  HRESULT init_timestamps();
  tw_status submit(uint64_t value);
  tw_status submit_external(const Schedule::Accepted& accepted);
  void resolve_ticks(const Schedule::Accepted& accepted, UINT begin, UINT end);
  void stamp(UINT query) { list_->EndQuery(queries_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query); }

  tw_setup setup_;
  ComPtr<ID3D12Device> device_;
  ComPtr<ID3D12CommandQueue> queue_;
  ComPtr<ID3D12Fence> fence_;
  ComPtr<ID3D12CommandAllocator> pair_allocator_;
  uint64_t external_value_ = 0;  // of the last pair that an external engine submitted work for
  ComPtr<ID3D12GraphicsCommandList> list_;
  ComPtr<ID3D12QueryHeap> queries_;
  ComPtr<ID3D12Resource> ticks_buffer_;
  const PairTicks* ticks_ = nullptr;  // one per output, in ticks_buffer_, which stays mapped
  uint64_t tick_frequency_ = 0;
  PairTicks last_ticks_;
  bool has_last_ticks_ = false;
  std::unique_ptr<Engine> engine_;
  // Alive until the next pair: it was copied by then. After engine_, so that it is released before the
  // engine ends the component it belongs to.
  ComPtr<ID3D12Resource> external_texture_;
  Input inputs_[kRing];
  Output outputs_[kOutputs];
  Schedule schedule_;
  uint64_t vram_bytes_ = 0;
  uint64_t signaled_ = 0;  // last value given to the queue
  bool lost_ = false;
  bool failed_ = false;
  bool untracked_ = false;  // work was given to the GPU and its signal was not
};

tw_status tw_session::alive() {
  if (!lost_ && FAILED(device_->GetDeviceRemovedReason())) lost_ = true;
  if (lost_) return TW_DEVICE_LOST;
  return failed_ ? TW_FAILED : TW_OK;
}

tw_status tw_session::read_completed(uint64_t& completed) {
  completed = fence_->GetCompletedValue();
  if (completed == UINT64_MAX) {  // what a fence answers after the device was removed
    lost_ = true;
    return TW_DEVICE_LOST;
  }
  return TW_OK;
}

bool tw_session::same_device(ID3D12DeviceChild* object) const {
  ComPtr<ID3D12Device> device;
  ComPtr<IUnknown> theirs;
  ComPtr<IUnknown> ours;
  return SUCCEEDED(object->GetDevice(IID_PPV_ARGS(&device))) && SUCCEEDED(device.As(&theirs)) &&
         SUCCEEDED(device_.As(&ours)) && theirs == ours;
}

bool tw_session::usable_texture(ID3D12Resource* texture) const {
  const D3D12_RESOURCE_DESC desc = texture->GetDesc();
  return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.Width == setup_.width &&
         desc.Height == setup_.height && desc.Format == dxgi_format(setup_.format) &&
         desc.DepthOrArraySize == 1 && desc.MipLevels == 1 && desc.SampleDesc.Count == 1 &&
         same_device(texture);
}

tw_status tw_session::init(std::unique_ptr<Engine> engine) {
  engine_ = std::move(engine);
  if (alive() != TW_OK) return TW_DEVICE_LOST;

  D3D12_FEATURE_DATA_FORMAT_SUPPORT support = {};
  support.Format = dxgi_format(setup_.format);
  if (FAILED(device_->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support,
                                          sizeof(support))) ||
      (support.Support1 & D3D12_FORMAT_SUPPORT1_TEXTURE2D) == 0) {
    return TW_UNSUPPORTED;
  }

  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  desc.Width = setup_.width;
  desc.Height = setup_.height;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.Format = dxgi_format(setup_.format);
  desc.SampleDesc.Count = 1;
  D3D12_RESOURCE_DESC out_desc = desc;
  out_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

  // The memory is checked before anything is allocated.
  const uint64_t in_bytes = device_->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
  const uint64_t out_bytes = device_->GetResourceAllocationInfo(0, 1, &out_desc).SizeInBytes;
  if (in_bytes > UINT32_MAX || out_bytes > UINT32_MAX) return TW_NO_MEMORY;
  vram_bytes_ = in_bytes * kRing + out_bytes * kOutputs;
  ComPtr<IDXGIFactory4> factory;
  ComPtr<IDXGIAdapter3> adapter;
  DXGI_QUERY_VIDEO_MEMORY_INFO memory = {};
  if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) ||
      FAILED(factory->EnumAdapterByLuid(device_->GetAdapterLuid(), IID_PPV_ARGS(&adapter))) ||
      FAILED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &memory))) {
    return TW_UNSUPPORTED;
  }
  if (!memory_allowed(vram_bytes_, memory.Budget, memory.CurrentUsage)) return TW_NO_MEMORY;

  D3D12_COMMAND_QUEUE_DESC queue_desc = {};
  queue_desc.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
  HRESULT hr = device_->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue_));
  if (SUCCEEDED(hr)) hr = device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_));
  D3D12_HEAP_PROPERTIES heap = {};
  heap.Type = D3D12_HEAP_TYPE_DEFAULT;
  for (Input& input : inputs_) {
    if (SUCCEEDED(hr)) {
      hr = device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                            D3D12_RESOURCE_STATE_COMMON, nullptr,
                                            IID_PPV_ARGS(&input.texture));
    }
    if (SUCCEEDED(hr)) {
      hr = device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE,
                                           IID_PPV_ARGS(&input.allocator));
    }
  }
  for (Output& output : outputs_) {
    if (SUCCEEDED(hr)) {
      hr = device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &out_desc,
                                            D3D12_RESOURCE_STATE_COMMON, nullptr,
                                            IID_PPV_ARGS(&output.texture));
    }
  }
  if (SUCCEEDED(hr)) {
    hr = device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE,
                                         IID_PPV_ARGS(&pair_allocator_));
  }
  if (SUCCEEDED(hr)) {
    hr = device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COMPUTE, pair_allocator_.Get(),
                                    nullptr, IID_PPV_ARGS(&list_));
  }
  if (SUCCEEDED(hr)) hr = list_->Close();
  if (SUCCEEDED(hr)) hr = init_timestamps();
  if (SUCCEEDED(hr)) return TW_OK;
  if (alive() == TW_DEVICE_LOST) return TW_DEVICE_LOST;
  return hr == E_OUTOFMEMORY ? TW_NO_MEMORY : TW_FAILED;
}

HRESULT tw_session::init_timestamps() {
  HRESULT hr = queue_->GetTimestampFrequency(&tick_frequency_);
  if (FAILED(hr)) return hr;
  D3D12_QUERY_HEAP_DESC heap = {};
  heap.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
  heap.Count = kQueries;
  hr = device_->CreateQueryHeap(&heap, IID_PPV_ARGS(&queries_));
  if (FAILED(hr)) return hr;
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  desc.Width = sizeof(PairTicks) * kOutputs;  // system memory, not counted in vram_bytes
  desc.Height = 1;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.SampleDesc.Count = 1;
  desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  D3D12_HEAP_PROPERTIES readback = {};
  readback.Type = D3D12_HEAP_TYPE_READBACK;
  hr = device_->CreateCommittedResource(&readback, D3D12_HEAP_FLAG_NONE, &desc,
                                        D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                        IID_PPV_ARGS(&ticks_buffer_));
  void* mapped = nullptr;
  if (SUCCEEDED(hr)) hr = ticks_buffer_->Map(0, nullptr, &mapped);
  ticks_ = static_cast<const PairTicks*>(mapped);
  return hr;
}

// Executes the closed list, then signals `value`.
tw_status tw_session::submit(uint64_t value) {
  ID3D12CommandList* lists[] = {list_.Get()};
  queue_->ExecuteCommandLists(1, lists);
  if (FAILED(queue_->Signal(fence_.Get(), value))) {
    untracked_ = true;
    return fail();
  }
  signaled_ = value;
  return TW_OK;
}

tw_status tw_session::feed(const tw_picture& picture, tw_release& release) {
  release.fence = nullptr;
  release.value = 0;
  if (const tw_status status = alive(); status != TW_OK) return status;
  constexpr uint32_t kFlags = TW_PICTURE_DISCONTINUITY | TW_PICTURE_REPEAT;
  if (picture.texture == nullptr || picture.ready_fence == nullptr ||
      (picture.flags & ~kFlags) != 0 || picture.flags == kFlags ||
      !usable_texture(picture.texture) || !same_device(picture.ready_fence)) {
    return TW_BAD_ARGUMENT;
  }
  uint64_t completed = 0;
  if (const tw_status status = read_completed(completed); status != TW_OK) return status;

  for (Input& input : inputs_) {
    if (input.copy_value <= completed) {
      input.host_texture.Reset();
      input.host_fence.Reset();
    }
  }
  uint32_t consumer_done = 0;
  for (int i = 0; i < kOutputs; ++i) {
    const Output& output = outputs_[i];
    if (output.consumer_fence == nullptr ||
        output.consumer_fence->GetCompletedValue() >= output.consumer_value) {
      consumer_done |= 1u << i;
    }
  }

  const Schedule::Accepted accepted = schedule_.accept(
      picture.time_ns, picture.id, (picture.flags & TW_PICTURE_DISCONTINUITY) != 0,
      (picture.flags & TW_PICTURE_REPEAT) != 0, completed, consumer_done);
  if (accepted.slot < 0) return accepted.status;

  // From here on the schedule has changed, so a failure ends the session.
  Input& input = inputs_[accepted.slot];
  if (FAILED(input.allocator->Reset()) || FAILED(list_->Reset(input.allocator.Get(), nullptr))) {
    return fail();
  }
  D3D12_RESOURCE_BARRIER barriers[] = {
      transition(picture.texture, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE),
      transition(input.texture.Get(), D3D12_RESOURCE_STATE_COMMON,
                 D3D12_RESOURCE_STATE_COPY_DEST)};
  const UINT copy_query = 2 * static_cast<UINT>(accepted.slot);
  stamp(copy_query);
  list_->ResourceBarrier(2, barriers);
  record_copy(list_.Get(), input.texture.Get(), picture.texture);
  for (D3D12_RESOURCE_BARRIER& barrier : barriers) {
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
  }
  list_->ResourceBarrier(2, barriers);
  stamp(copy_query + 1);
  if (FAILED(list_->Close())) return fail();

  input.host_texture = picture.texture;
  input.host_fence = picture.ready_fence;
  input.copy_value = accepted.copy_value;
  if (FAILED(queue_->Wait(picture.ready_fence, picture.ready_value))) return fail();
  if (const tw_status status = submit(accepted.copy_value); status != TW_OK) return status;
  release.fence = fence_.Get();
  release.value = accepted.copy_value;
  if (!accepted.pair) return TW_OK;

  // No pair is in flight, so this allocator is not in use.
  if (FAILED(pair_allocator_->Reset()) || FAILED(list_->Reset(pair_allocator_.Get(), nullptr))) {
    return fail();
  }
  if (engine_->external() != nullptr) return submit_external(accepted);
  Output& output = outputs_[accepted.output];
  const UINT pair_query = kOutputQuery + 2 * static_cast<UINT>(accepted.output);
  stamp(pair_query);
  const bool generate = engine_->record(list_.Get(), inputs_[accepted.a_slot].texture.Get(),
                                        input.texture.Get(), output.texture.Get());
  stamp(pair_query + 1);
  resolve_ticks(accepted, pair_query, pair_query + 1);
  if (FAILED(list_->Close())) return fail();
  if (!generate) {
    schedule_.engine_hold();
    return TW_OK;
  }
  const uint64_t value = schedule_.start_pair();
  if (output.consumer_fence != nullptr &&
      FAILED(queue_->Wait(output.consumer_fence.Get(), output.consumer_value))) {
    return fail();
  }
  return submit(value);
}

void tw_session::resolve_ticks(const Schedule::Accepted& accepted, UINT begin, UINT end) {
  const uint64_t at = sizeof(PairTicks) * static_cast<uint64_t>(accepted.output);
  const auto resolve = [&](UINT query, UINT count, uint64_t offset) {
    list_->ResolveQueryData(queries_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query, count,
                            ticks_buffer_.Get(), at + offset);
  };
  resolve(2 * static_cast<UINT>(accepted.slot), 2, offsetof(PairTicks, copy_begin));
  resolve(begin, 1, offsetof(PairTicks, begin));
  resolve(end, 1, offsetof(PairTicks, end));
}

// The engine submits its work to a queue of its own. Ours then waits for it, copies the result and
// signals the value of the pair, as with the other engines. `list_` is open when this is called.
tw_status tw_session::submit_external(const Schedule::Accepted& accepted) {
  ExternalPair pair;
  pair.a = inputs_[accepted.a_slot].texture.Get();
  pair.b = inputs_[accepted.slot].texture.Get();
  pair.contiguous = accepted.contiguous;
  pair.fence = fence_.Get();
  pair.value = accepted.copy_value;
  pair.previous = external_value_;
  external_texture_.Reset();
  ExternalResult result;
  untracked_ = true;  // until our queue waits for it; also if this throws
  if (!engine_->external()->process(pair, result)) {
    untracked_ = result.submitted;
    return fail();
  }
  if (!result.submitted) {
    untracked_ = false;
    if (result.texture != nullptr || FAILED(list_->Close())) return fail();
    schedule_.engine_hold();
    return TW_OK;
  }

  external_texture_ = result.texture;
  const auto to_common = [&](ID3D12Resource* texture, D3D12_RESOURCE_STATES state) {
    if (state == D3D12_RESOURCE_STATE_COMMON) return;
    const D3D12_RESOURCE_BARRIER barrier = transition(texture, state, D3D12_RESOURCE_STATE_COMMON);
    list_->ResourceBarrier(1, &barrier);
  };
  to_common(pair.a, result.a_state);
  to_common(pair.b, result.b_state);
  if (result.texture != nullptr) {
    ID3D12Resource* output = outputs_[accepted.output].texture.Get();
    D3D12_RESOURCE_BARRIER barriers[] = {
        transition(output, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST),
        transition(result.texture, result.texture_state, D3D12_RESOURCE_STATE_COPY_SOURCE)};
    const UINT count = result.texture_state == D3D12_RESOURCE_STATE_COPY_SOURCE ? 1 : 2;
    list_->ResourceBarrier(count, barriers);
    record_copy(list_.Get(), output, result.texture);
    for (D3D12_RESOURCE_BARRIER& barrier : barriers) {
      std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    }
    list_->ResourceBarrier(count, barriers);
    // The engine has no begin: both are the end, so that gpu_ns is 0, "not available".
    const UINT query = kOutputQuery + 2 * static_cast<UINT>(accepted.output);
    stamp(query);
    resolve_ticks(accepted, query, query);
  }
  if (FAILED(list_->Close())) return fail();
  for (const ExternalResult::Wait& wait : result.waits) {
    if (wait.fence != nullptr && FAILED(queue_->Wait(wait.fence, wait.value))) return fail();
  }
  uint64_t value = 0;
  if (result.texture != nullptr) {
    const Output& output = outputs_[accepted.output];
    if (output.consumer_fence != nullptr &&
        FAILED(queue_->Wait(output.consumer_fence.Get(), output.consumer_value))) {
      return fail();
    }
    value = schedule_.start_pair();
  } else {
    value = schedule_.engine_hold_submitted();
  }
  const tw_status status = submit(value);
  if (status == TW_OK) {
    untracked_ = false;
    external_value_ = value;
  }
  return status;
}

tw_status tw_session::take(int64_t now, tw_tween& out) {
  out = {};
  out.size = sizeof(out);
  if (const tw_status status = alive(); status != TW_OK) return status;
  uint64_t completed = 0;
  if (const tw_status status = read_completed(completed); status != TW_OK) return status;
  Result result;
  const tw_status status = schedule_.take(now, completed, result);
  if (status != TW_OK && status != TW_HOLD) return status;
  out.reason = result.reason;
  out.a_id = result.a_id;
  out.b_id = result.b_id;
  out.target_ns = result.target;
  if (status == TW_OK || result.reason == TW_REASON_LATE) {
    out.ready_fence = fence_.Get();
    out.ready_value = result.value;
  }
  has_last_ticks_ = result.timed >= 0;
  if (has_last_ticks_) {
    // The fence has passed the value of this pair, so the GPU has finished writing these.
    last_ticks_ = ticks_[result.timed];
    out.gpu_ns = ticks_to_ns(last_ticks_.begin, last_ticks_.end, tick_frequency_);
  }
  if (status == TW_OK) {
    out.texture = outputs_[result.output].texture.Get();
    out.token = result.token;
  }
  return status;
}

bool tw_session::last_ticks(PairTicks& out) const {
  out = has_last_ticks_ ? last_ticks_ : PairTicks{};
  return has_last_ticks_;
}

tw_status tw_session::give_back(const tw_tween& tween, ID3D12Fence* fence, uint64_t value) {
  if (const tw_status status = alive(); status != TW_OK) return status;
  if (fence != nullptr && !same_device(fence)) return TW_BAD_ARGUMENT;
  const int index = schedule_.give_back(tween.token);
  if (index < 0) return TW_BAD_ARGUMENT;
  // The wait on the previous fence of this output, if any, is over: the pair after it was taken.
  outputs_[index].consumer_fence = fence;
  outputs_[index].consumer_value = value;
  return TW_OK;
}

tw_status tw_session::stats(tw_stats& out) {
  if (const tw_status status = alive(); status != TW_OK) return status;
  out = schedule_.stats();
  out.vram_bytes = vram_bytes_;
  return TW_OK;
}

// `may_free` false: the GPU, or the host, may still be using the objects.
tw_status tw_session::close(bool& may_free) {
  may_free = true;
  if (alive() == TW_DEVICE_LOST) return TW_OK;  // the GPU runs nothing of this device any more
  may_free = false;
  // A failed session does not accept tw_give_back, so it cannot ask for it.
  if (schedule_.any_taken()) return failed_ ? TW_FAILED : TW_OUTPUT_HELD;
  if (untracked_) return TW_FAILED;
  const uint64_t deadline = GetTickCount64() + kCloseTimeoutMs;
  if (!wait_until(fence_.Get(), signaled_, deadline)) return TW_TIMEOUT;
  for (const Output& output : outputs_) {
    if (output.consumer_fence != nullptr &&
        !wait_until(output.consumer_fence.Get(), output.consumer_value, deadline)) {
      return TW_TIMEOUT;
    }
  }
  may_free = true;
  return TW_OK;
}

namespace tw {

bool last_ticks(const tw_session* session, PairTicks& out) { return session->last_ticks(out); }

uint64_t engine_bytes(const tw_session* session) { return session->engine_bytes(); }

ID3D12CommandQueue* session_queue(const tw_session* session) { return session->queue(); }

uint64_t ticks_to_ns(uint64_t begin, uint64_t end, uint64_t frequency) {
  if (frequency == 0 || end < begin) return 0;
  // In two parts, so that nothing overflows for any real frequency.
  constexpr uint64_t kSecond = 1'000'000'000;
  const uint64_t ticks = end - begin;
  return ticks / frequency * kSecond + ticks % frequency * kSecond / frequency;
}

tw_status open_session(const tw_setup* setup, std::unique_ptr<Engine> engine, tw_session** out) {
  if (out == nullptr) return TW_BAD_ARGUMENT;
  *out = nullptr;
  if (const tw_status status = check_setup(setup); status != TW_OK) return status;
  if (engine == nullptr) return TW_UNSUPPORTED;
  std::unique_ptr<tw_session> session(new (std::nothrow) tw_session(*setup));
  if (session == nullptr) return TW_NO_MEMORY;
  const tw_status status = session->init(std::move(engine));
  if (status == TW_OK) *out = session.release();
  return status;
}

}  // namespace tw

namespace {

// Nothing thrown inside (by an engine, mainly) may cross the C boundary.
template <typename F>
tw_status guarded(tw_session* session, F&& call) {
  try {
    return call();
  } catch (...) {
    return session->fail();
  }
}

}  // namespace

extern "C" tw_status tw_open(const tw_setup* setup, tw_session** session) {
  try {
    if (session == nullptr) return TW_BAD_ARGUMENT;
    *session = nullptr;
    if (const tw_status status = check_setup(setup); status != TW_OK) return status;
    std::unique_ptr<Engine> engine;
    if (const tw_status status = tw::make_engine(*setup, engine); status != TW_OK) return status;
    return tw::open_session(setup, std::move(engine), session);
  } catch (...) {
    return TW_FAILED;
  }
}

extern "C" tw_status tw_feed(tw_session* session, const tw_picture* picture, tw_release* release) {
  if (session == nullptr || picture == nullptr || picture->size != sizeof(tw_picture) ||
      release == nullptr || release->size != sizeof(tw_release)) {
    return TW_BAD_ARGUMENT;
  }
  return guarded(session, [&] { return session->feed(*picture, *release); });
}

extern "C" tw_status tw_take(tw_session* session, int64_t now_ns, tw_tween* out) {
  if (session == nullptr || out == nullptr || out->size != sizeof(tw_tween)) {
    return TW_BAD_ARGUMENT;
  }
  return guarded(session, [&] { return session->take(now_ns, *out); });
}

extern "C" tw_status tw_give_back(tw_session* session, const tw_tween* tween, ID3D12Fence* fence,
                                  uint64_t value) {
  if (session == nullptr || tween == nullptr || tween->size != sizeof(tw_tween)) {
    return TW_BAD_ARGUMENT;
  }
  return guarded(session, [&] { return session->give_back(*tween, fence, value); });
}

extern "C" tw_status tw_stats_read(tw_session* session, tw_stats* stats) {
  if (session == nullptr || stats == nullptr || stats->size != sizeof(tw_stats)) {
    return TW_BAD_ARGUMENT;
  }
  return guarded(session, [&] { return session->stats(*stats); });
}

extern "C" tw_status tw_close(tw_session* session) {
  if (session == nullptr) return TW_BAD_ARGUMENT;
  bool may_free = false;
  const tw_status status = guarded(session, [&] { return session->close(may_free); });
  if (may_free) delete session;
  return status;
}
