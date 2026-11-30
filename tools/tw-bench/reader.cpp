#include "reader.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <set>
#include <stdexcept>

#include "process.h"

namespace tw {

// ---------------------------------------------------------------------------------------------
// FramePool

namespace detail {

struct PoolState {
  size_t frame_bytes = 0;
  size_t capacity = 0;
  std::mutex mutex;
  std::vector<std::unique_ptr<uint8_t[]>> free_buffers;
  size_t created = 0;
  size_t live = 0;
  size_t peak = 0;

  void give_back(uint8_t* p) {
    std::lock_guard<std::mutex> lock(mutex);
    free_buffers.emplace_back(p);
    --live;
  }
};

}  // namespace detail

FramePool::FramePool(size_t frame_bytes, size_t capacity) {
  if (frame_bytes == 0) throw std::invalid_argument("frame size must not be 0");
  if (capacity == 0 || capacity > kMaxCapacity) {
    throw std::invalid_argument("pool capacity must be from 1 to 8");
  }
  state_ = std::make_shared<detail::PoolState>();
  state_->frame_bytes = frame_bytes;
  state_->capacity = capacity;
}

std::optional<Frame> FramePool::acquire() {
  detail::PoolState& s = *state_;
  uint8_t* raw = nullptr;
  {
    std::lock_guard<std::mutex> lock(s.mutex);
    if (s.live >= s.capacity) return std::nullopt;
    if (!s.free_buffers.empty()) {
      raw = s.free_buffers.back().release();
      s.free_buffers.pop_back();
    } else {
      raw = new uint8_t[s.frame_bytes];  // may throw: nothing is counted yet
      ++s.created;
    }
    ++s.live;
    s.peak = std::max(s.peak, s.live);
  }
  Frame f;
  std::shared_ptr<detail::PoolState> owner = state_;
  f.data_ = std::shared_ptr<uint8_t>(raw, [owner](uint8_t* p) { owner->give_back(p); });
  f.size_ = s.frame_bytes;
  return f;
}

size_t FramePool::frame_bytes() const noexcept { return state_->frame_bytes; }
size_t FramePool::capacity() const noexcept { return state_->capacity; }

size_t FramePool::live() const {
  std::lock_guard<std::mutex> lock(state_->mutex);
  return state_->live;
}

size_t FramePool::peak() const {
  std::lock_guard<std::mutex> lock(state_->mutex);
  return state_->peak;
}

size_t rgba_frame_bytes(uint32_t width, uint32_t height) {
  if (width == 0 || height == 0) return 0;
  const uint64_t bytes = static_cast<uint64_t>(width) * height * 4;
  if (bytes > std::numeric_limits<size_t>::max() / 2) return 0;
  return static_cast<size_t>(bytes);
}

// ---------------------------------------------------------------------------------------------
// Child process

namespace detail {

namespace {

std::string win_error(const char* what) {
  return std::string(what) + " failed (Windows error " + std::to_string(GetLastError()) + ")";
}

}  // namespace

enum class IoStatus { kOk, kEof, kTimeout, kError };

// A minimal thread. std::thread is not used: its header includes <process.h>, which the include
// path of the tools resolves to tools/common/process.h.
class Thread {
 public:
  Thread() = default;
  explicit Thread(std::function<void()> fn) : fn_(new std::function<void()>(std::move(fn))) {
    handle_.reset(CreateThread(nullptr, 0, &Thread::entry, fn_.get(), 0, nullptr));
  }
  Thread(const Thread&) = delete;
  Thread& operator=(const Thread&) = delete;
  Thread& operator=(Thread&& other) noexcept {
    join();
    fn_ = std::move(other.fn_);  // the running thread keeps pointing at the same function object
    handle_ = std::move(other.handle_);
    return *this;
  }
  ~Thread() { join(); }
  bool joinable() const noexcept { return static_cast<bool>(handle_); }
  void join() {
    if (!handle_) return;
    WaitForSingleObject(handle_.get(), INFINITE);
    handle_.reset();
  }

 private:
  static DWORD WINAPI entry(void* fn) {
    (*static_cast<std::function<void()>*>(fn))();
    return 0;
  }
  std::unique_ptr<std::function<void()>> fn_;
  Handle handle_;
};

// A child program with stdout and stderr in anonymous pipes, stdin on NUL, in a kill-on-close job.
class Child {
 public:
  static std::unique_ptr<Child> start(const std::wstring& program,
                                      const std::vector<std::wstring>& args,
                                      size_t stderr_tail_max, std::string* error) {
    std::unique_ptr<Child> c(new Child(stderr_tail_max));
    if (!c->spawn(program, args, error)) return nullptr;
    c->worker_ = Thread([p = c.get()] { p->worker_loop(); });
    c->err_thread_ = Thread([p = c.get()] { p->stderr_loop(); });
    if (!c->worker_.joinable() || !c->err_thread_.joinable()) {
      if (error != nullptr) *error = win_error("CreateThread");
      return nullptr;
    }
    return c;
  }

  ~Child() {
    kill();
    {
      std::lock_guard<std::mutex> lock(m_);
      quit_ = true;
    }
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
    if (err_thread_.joinable()) err_thread_.join();
    if (process_) WaitForSingleObject(process_.get(), 5000);
  }

  // Reads exactly n bytes, or fewer if the stream ends. On a timeout (no byte for the whole
  // `timeout`) the child is killed.
  IoStatus read_exact(void* dst, size_t n, std::chrono::milliseconds timeout, size_t* got) {
    *got = 0;
    if (n == 0) return IoStatus::kOk;
    std::unique_lock<std::mutex> lock(m_);
    req_dst_ = static_cast<uint8_t*>(dst);
    req_n_ = n;
    has_req_ = true;
    done_ = false;
    cv_.notify_all();
    size_t last = progress_.load();
    while (!cv_.wait_for(lock, timeout, [this] { return done_; })) {
      const size_t now = progress_.load();
      if (now != last) {
        last = now;
        continue;
      }
      lock.unlock();
      kill();
      lock.lock();
      cv_.wait(lock, [this] { return done_; });
      *got = req_got_;
      return IoStatus::kTimeout;
    }
    *got = req_got_;
    if (req_error_) return IoStatus::kError;
    return req_got_ == n ? IoStatus::kOk : IoStatus::kEof;
  }

  // Waits for the process to exit and gives its exit code.
  bool wait_exit(std::chrono::milliseconds timeout, DWORD* code) {
    if (WaitForSingleObject(process_.get(), static_cast<DWORD>(timeout.count())) != WAIT_OBJECT_0) {
      return false;
    }
    return GetExitCodeProcess(process_.get(), code) != 0;
  }

  // Kills the process and everything it started.
  void kill() {
    if (job_) TerminateJobObject(job_.get(), 1);
  }

  std::string stderr_tail() const {
    std::lock_guard<std::mutex> lock(tail_mutex_);
    return tail_;
  }

  DWORD process_id() const noexcept { return pid_; }

 private:
  explicit Child(size_t tail_max) : tail_max_(tail_max) {}

  bool spawn(const std::wstring& program, const std::vector<std::wstring>& args,
             std::string* error) {
    SECURITY_ATTRIBUTES inheritable{};
    inheritable.nLength = sizeof(inheritable);
    inheritable.bInheritHandle = TRUE;

    Handle nul(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inheritable,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!nul) return fail(error, win_error("opening NUL"));

    Handle out_write, err_write;
    {
      HANDLE r = nullptr, w = nullptr;
      if (!CreatePipe(&r, &w, &inheritable, 1u << 20)) return fail(error, win_error("CreatePipe"));
      out_read_.reset(r);
      out_write.reset(w);
      if (!SetHandleInformation(r, HANDLE_FLAG_INHERIT, 0)) {
        return fail(error, win_error("SetHandleInformation"));
      }
      if (!CreatePipe(&r, &w, &inheritable, 64 * 1024)) {
        return fail(error, win_error("CreatePipe"));
      }
      err_read_.reset(r);
      err_write.reset(w);
      if (!SetHandleInformation(r, HANDLE_FLAG_INHERIT, 0)) {
        return fail(error, win_error("SetHandleInformation"));
      }
    }

    job_.reset(CreateJobObjectW(nullptr, nullptr));
    if (!job_) return fail(error, win_error("CreateJobObject"));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job_.get(), JobObjectExtendedLimitInformation, &limits,
                                 sizeof(limits))) {
      return fail(error, win_error("SetInformationJobObject"));
    }

    // Only these three handles are inherited by the child.
    SIZE_T list_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &list_size);
    std::vector<char> list_storage(list_size);
    auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(list_storage.data());
    if (!InitializeProcThreadAttributeList(list, 1, 0, &list_size)) {
      return fail(error, win_error("InitializeProcThreadAttributeList"));
    }
    HANDLE inherited[3] = {nul.get(), out_write.get(), err_write.get()};
    const BOOL attr_ok = UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                                   inherited, sizeof(inherited), nullptr, nullptr);
    if (!attr_ok) {
      const std::string msg = win_error("UpdateProcThreadAttribute");
      DeleteProcThreadAttributeList(list);
      return fail(error, msg);
    }

    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = nul.get();
    si.StartupInfo.hStdOutput = out_write.get();
    si.StartupInfo.hStdError = err_write.get();
    si.lpAttributeList = list;

    std::wstring command_line = build_command_line(program, args);
    PROCESS_INFORMATION pi{};
    const BOOL created =
        CreateProcessW(nullptr, command_line.data(), nullptr, nullptr, TRUE,
                       EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr,
                       nullptr, &si.StartupInfo, &pi);
    const std::string create_error = created ? std::string() : win_error("CreateProcess");
    DeleteProcThreadAttributeList(list);
    if (!created) return fail(error, create_error);

    process_.reset(pi.hProcess);
    Handle thread(pi.hThread);
    pid_ = pi.dwProcessId;
    // Suspended until it is in the job, so it cannot start anything outside it.
    if (!AssignProcessToJobObject(job_.get(), process_.get())) {
      const std::string msg = win_error("AssignProcessToJobObject");
      TerminateProcess(process_.get(), 1);
      return fail(error, msg);
    }
    if (ResumeThread(thread.get()) == static_cast<DWORD>(-1)) {
      const std::string msg = win_error("ResumeThread");
      kill();
      return fail(error, msg);
    }
    // Our copies of the write ends must go, or the pipes never report the end of the stream.
    nul.reset();
    out_write.reset();
    err_write.reset();
    return true;
  }

  static bool fail(std::string* error, const std::string& message) {
    if (error != nullptr) *error = message;
    return false;
  }

  void worker_loop() {
    for (;;) {
      std::unique_lock<std::mutex> lock(m_);
      cv_.wait(lock, [this] { return has_req_ || quit_; });
      if (quit_) return;
      uint8_t* dst = req_dst_;
      const size_t n = req_n_;
      lock.unlock();

      size_t got = 0;
      bool error = false;
      while (got < n) {
        const DWORD want = static_cast<DWORD>(std::min<size_t>(n - got, 1u << 20));
        DWORD read = 0;
        if (!ReadFile(out_read_.get(), dst + got, want, &read, nullptr)) {
          error = GetLastError() != ERROR_BROKEN_PIPE;
          break;
        }
        if (read == 0) break;
        got += read;
        progress_ += read;
      }

      lock.lock();
      req_got_ = got;
      req_error_ = error;
      has_req_ = false;
      done_ = true;
      cv_.notify_all();
    }
  }

  void stderr_loop() {
    char buf[4096];
    for (;;) {
      DWORD read = 0;
      if (!ReadFile(err_read_.get(), buf, sizeof(buf), &read, nullptr) || read == 0) return;
      std::lock_guard<std::mutex> lock(tail_mutex_);
      tail_.append(buf, read);
      if (tail_.size() > tail_max_) tail_.erase(0, tail_.size() - tail_max_);
    }
  }

  Handle process_, job_, out_read_, err_read_;
  DWORD pid_ = 0;
  Thread worker_, err_thread_;

  std::mutex m_;
  std::condition_variable cv_;
  uint8_t* req_dst_ = nullptr;
  size_t req_n_ = 0;
  size_t req_got_ = 0;
  bool req_error_ = false;
  bool has_req_ = false;
  bool done_ = false;
  bool quit_ = false;
  std::atomic<size_t> progress_{0};

  mutable std::mutex tail_mutex_;
  std::string tail_;
  size_t tail_max_;
};

}  // namespace detail

// ---------------------------------------------------------------------------------------------
// PipeReader

PipeReader::PipeReader(PipeReaderOptions options, FramePool& pool,
                       std::unique_ptr<detail::Child> child)
    : options_(std::move(options)), pool_(pool), child_(std::move(child)) {}

PipeReader::~PipeReader() = default;

std::unique_ptr<PipeReader> PipeReader::start(const PipeReaderOptions& options, FramePool& pool,
                                              std::string* error) {
  if (options.timeout.count() <= 0) {
    if (error != nullptr) *error = "the timeout must be positive";
    return nullptr;
  }
  std::unique_ptr<detail::Child> child =
      detail::Child::start(options.program, options.args, options.stderr_tail_bytes, error);
  if (!child) return nullptr;
  return std::unique_ptr<PipeReader>(new PipeReader(options, pool, std::move(child)));
}

std::string PipeReader::stderr_tail() const { return child_->stderr_tail(); }
DWORD PipeReader::process_id() const noexcept { return child_->process_id(); }

ReadResult PipeReader::finish(ReadStatus status, std::string detail) {
  final_ = ReadResult{status, std::move(detail)};
  return *final_;
}

ReadResult PipeReader::read_frame(Frame* out) {
  if (final_) return *final_;
  std::optional<Frame> frame = pool_.acquire();
  if (!frame) {
    return ReadResult{ReadStatus::kPoolExhausted,
                      "no free frame buffer (" + std::to_string(pool_.capacity()) + " in use)"};
  }
  const size_t n = pool_.frame_bytes();
  size_t got = 0;
  const detail::IoStatus io = child_->read_exact(frame->data(), n, options_.timeout, &got);
  const std::string where = "frame " + std::to_string(frames_);

  switch (io) {
    case detail::IoStatus::kOk:
      ++frames_;
      if (options_.expect_frames && frames_ > *options_.expect_frames) {
        return finish(ReadStatus::kCountMismatch,
                      "more than the expected " + std::to_string(*options_.expect_frames) +
                          " frames");
      }
      *out = std::move(*frame);
      return ReadResult{ReadStatus::kFrame, std::string()};
    case detail::IoStatus::kTimeout:
      return finish(ReadStatus::kTimeout,
                    "no data for " + std::to_string(options_.timeout.count()) + " ms at " + where +
                        "; the child was killed");
    case detail::IoStatus::kError:
      return finish(ReadStatus::kError, "reading the pipe failed at " + where);
    case detail::IoStatus::kEof:
      break;
  }

  // The stream ended. The exit code tells a clean end from a crash.
  DWORD code = 0;
  if (!child_->wait_exit(options_.timeout, &code)) {
    child_->kill();
    return finish(ReadStatus::kTimeout, "the child did not exit after closing its output; killed");
  }
  exit_code_ = code;
  if (got > 0) {
    return finish(ReadStatus::kTruncated,
                  where + " has " + std::to_string(got) + " of " + std::to_string(n) +
                      " bytes (exit code " + std::to_string(code) + ")");
  }
  if (code != 0) {
    return finish(ReadStatus::kChildFailed,
                  "the child exited with code " + std::to_string(code) + " after " +
                      std::to_string(frames_) + " frames");
  }
  if (options_.expect_frames && frames_ != *options_.expect_frames) {
    return finish(ReadStatus::kCountMismatch,
                  "read " + std::to_string(frames_) + " frames, expected " +
                      std::to_string(*options_.expect_frames));
  }
  return finish(ReadStatus::kEnd, std::string());
}

// ---------------------------------------------------------------------------------------------
// TripletSplitter

ReadResult TripletSplitter::read(Frame* f) {
  ReadResult r = reader_.read_frame(f);
  if (r.status == ReadStatus::kFrame) {
    ++source_frames_;
    if (observer_) observer_(*f);
  }
  return r;
}

SplitResult TripletSplitter::next(Triplet* out) {
  *out = Triplet{};  // let go of the caller's frames before taking new ones
  if (final_) return *final_;
  SplitResult result;

  Frame a = std::move(carry_);
  Frame truth;
  Frame b;
  ReadResult r;
  bool have_a = static_cast<bool>(a);
  if (!have_a) {
    r = read(&a);
    have_a = r.status == ReadStatus::kFrame;
  }
  if (have_a) {
    r = read(&truth);
    if (r.status == ReadStatus::kFrame) r = read(&b);
    if (r.status == ReadStatus::kEnd && truth) ++dropped_truth_;  // a truth with no B
  }

  if (r.status == ReadStatus::kFrame) {
    carry_ = b;
    out->a = std::move(a);
    out->truth = std::move(truth);
    out->b = std::move(b);
    out->index = triplets_++;
    result.status = SplitStatus::kTriplet;
    return result;
  }
  if (r.status == ReadStatus::kEnd) {
    result.status = SplitStatus::kEnd;
  } else {
    result.status = SplitStatus::kFailed;
    result.failure = r;
  }
  final_ = result;  // terminal: every later call gives the same result
  return result;
}

// ---------------------------------------------------------------------------------------------
// Probe

namespace {

bool parse_uint(std::string_view s, uint64_t max, uint64_t* value) {
  if (s.empty() || s.size() > 19) return false;
  uint64_t v = 0;
  for (const char c : s) {
    if (c < '0' || c > '9') return false;
    v = v * 10 + static_cast<uint64_t>(c - '0');
  }
  if (v > max) return false;
  *value = v;
  return true;
}

bool set_error(std::string* error, std::string message) {
  if (error != nullptr) *error = std::move(message);
  return false;
}

}  // namespace

std::optional<VideoInfo> parse_probe_output(std::string_view text, std::string* error) {
  VideoInfo info;
  std::set<std::string> seen;
  size_t pos = 0;
  while (pos < text.size()) {
    size_t end = text.find('\n', pos);
    if (end == std::string_view::npos) end = text.size();
    std::string_view line = text.substr(pos, end - pos);
    pos = end + 1;
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (line.empty()) continue;

    const size_t eq = line.find('=');
    if (eq == std::string_view::npos) {
      set_error(error, "unexpected line in the ffprobe output: " + std::string(line));
      return std::nullopt;
    }
    const std::string key(line.substr(0, eq));
    const std::string_view value = line.substr(eq + 1);
    if (!seen.insert(key).second) {
      set_error(error, "repeated key in the ffprobe output: " + key);
      return std::nullopt;
    }

    uint64_t v = 0;
    bool ok = false;
    if (key == "width" || key == "height") {
      ok = parse_uint(value, 1u << 20, &v) && v > 0;
      (key == "width" ? info.width : info.height) = static_cast<uint32_t>(v);
    } else if (key == "nb_read_packets") {
      ok = parse_uint(value, std::numeric_limits<uint64_t>::max() / 2, &v);
      info.frames = v;
    } else if (key == "r_frame_rate") {
      const size_t slash = value.find('/');
      uint64_t num = 0, den = 0;
      ok = slash != std::string_view::npos && parse_uint(value.substr(0, slash), 1u << 30, &num) &&
           parse_uint(value.substr(slash + 1), 1u << 30, &den) && num > 0 && den > 0;
      info.fps_num = static_cast<uint32_t>(num);
      info.fps_den = static_cast<uint32_t>(den);
    } else {
      set_error(error, "unknown key in the ffprobe output: " + key);
      return std::nullopt;
    }
    if (!ok) {
      set_error(error, "bad value for " + key + " in the ffprobe output: " + std::string(value));
      return std::nullopt;
    }
  }
  for (const char* key : {"width", "height", "r_frame_rate", "nb_read_packets"}) {
    if (seen.count(key) == 0) {
      set_error(error, std::string("missing key in the ffprobe output: ") + key);
      return std::nullopt;
    }
  }
  return info;
}

std::optional<VideoInfo> probe_video(const std::wstring& ffprobe, const std::wstring& file,
                                     std::chrono::milliseconds timeout, std::string* error) {
  const std::vector<std::wstring> args = {
      L"-v",
      L"error",
      L"-select_streams",
      L"v:0",
      L"-count_packets",
      L"-show_entries",
      L"stream=width,height,r_frame_rate,nb_read_packets",
      L"-of",
      L"default=noprint_wrappers=1",
      file};
  std::unique_ptr<detail::Child> child = detail::Child::start(ffprobe, args, 2048, error);
  if (!child) return std::nullopt;

  std::string output;
  for (;;) {
    char buf[1024];
    size_t got = 0;
    const detail::IoStatus io = child->read_exact(buf, sizeof(buf), timeout, &got);
    output.append(buf, got);
    if (output.size() > (1u << 16)) {
      set_error(error, "the ffprobe output is too long");
      return std::nullopt;
    }
    if (io == detail::IoStatus::kOk) continue;
    if (io == detail::IoStatus::kTimeout) {
      set_error(error, "ffprobe timed out");
      return std::nullopt;
    }
    if (io == detail::IoStatus::kError) {
      set_error(error, "reading the ffprobe output failed");
      return std::nullopt;
    }
    break;
  }
  DWORD code = 0;
  if (!child->wait_exit(timeout, &code)) {
    set_error(error, "ffprobe did not exit");
    return std::nullopt;
  }
  if (code != 0) {
    set_error(error, "ffprobe exited with code " + std::to_string(code) + ": " + child->stderr_tail());
    return std::nullopt;
  }
  return parse_probe_output(output, error);
}

std::vector<std::wstring> ffmpeg_rawvideo_args(const std::wstring& file) {
  return {L"-v",       L"error",  L"-nostdin", L"-i",        file,  L"-f",
          L"rawvideo", L"-pix_fmt", L"rgba",   L"-fps_mode", L"passthrough", L"-"};
}

std::optional<std::wstring> find_executable(const wchar_t* name) {
  wchar_t buf[MAX_PATH * 4];
  const DWORD n = SearchPathW(nullptr, name, L".exe", static_cast<DWORD>(std::size(buf)), buf,
                              nullptr);
  if (n == 0 || n >= std::size(buf)) return std::nullopt;
  return std::wstring(buf, n);
}

}  // namespace tw
