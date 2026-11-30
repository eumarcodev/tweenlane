#ifndef TWEENLANE_TOOLS_TW_BENCH_READER_H
#define TWEENLANE_TOOLS_TW_BENCH_READER_H

// Reads raw RGBA8 video frames from the standard output of a child program (normally ffmpeg) and
// cuts them into (A, truth, B) triplets. At most a handful of frames are ever alive.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <windows.h>

namespace tw {

namespace detail {
struct PoolState;
class Child;
}  // namespace detail

// A frame buffer handed out by a FramePool. Copies share the same buffer; the buffer goes back to
// the pool when the last copy is gone. The pool's memory stays valid while any frame is alive.
class Frame {
 public:
  Frame() = default;
  uint8_t* data() const noexcept { return data_.get(); }
  size_t size() const noexcept { return size_; }
  explicit operator bool() const noexcept { return data_ != nullptr; }

 private:
  friend class FramePool;
  std::shared_ptr<uint8_t> data_;
  size_t size_ = 0;
};

// A fixed set of equally sized buffers. Asking for one more than the capacity is an error
// (acquire() returns an empty optional), never an allocation. Buffers are created on first use.
class FramePool {
 public:
  static constexpr size_t kMaxCapacity = 8;

  // Throws std::invalid_argument if frame_bytes is 0 or capacity is 0 or above kMaxCapacity.
  explicit FramePool(size_t frame_bytes, size_t capacity = kMaxCapacity);

  std::optional<Frame> acquire();

  size_t frame_bytes() const noexcept;
  size_t capacity() const noexcept;
  size_t live() const;  // frames handed out and not yet released
  size_t peak() const;  // the largest value live() has had

 private:
  std::shared_ptr<detail::PoolState> state_;
};

// Bytes of one RGBA8 frame, or 0 if width or height is 0 or the size does not fit.
size_t rgba_frame_bytes(uint32_t width, uint32_t height);

enum class ReadStatus {
  kFrame,          // a frame was read
  kEnd,            // clean end at a frame boundary, and the child exited with code 0
  kTruncated,      // the stream ended in the middle of a frame
  kChildFailed,    // the child exited with a non-zero code
  kTimeout,        // no data for the whole timeout (or no exit after the output closed): killed
  kCountMismatch,  // the number of frames is not the expected one
  kPoolExhausted,  // no free frame buffer
  kError,          // an I/O error
};

struct ReadResult {
  ReadStatus status = ReadStatus::kError;
  std::string detail;  // human readable, empty for kFrame and kEnd
};

struct PipeReaderOptions {
  std::wstring program;            // path or name of the executable
  std::vector<std::wstring> args;  // arguments after the program name, not quoted
  std::chrono::milliseconds timeout{10000};  // longest wait without any data
  size_t stderr_tail_bytes = 4096;           // how much of the end of stderr is kept
  std::optional<uint64_t> expect_frames;     // exact number of frames, if known
};

// Runs the program with stdout in an anonymous pipe and reads whole frames from it. The child has
// stdin on NUL, stderr captured, and runs in a kill-on-close job: destroying the reader (even
// early) leaves no process behind.
class PipeReader {
 public:
  // Returns nothing and fills `error` if the program cannot be started. The pool sets the frame
  // size and must outlive the reader.
  static std::unique_ptr<PipeReader> start(const PipeReaderOptions& options, FramePool& pool,
                                           std::string* error);
  ~PipeReader();
  PipeReader(const PipeReader&) = delete;
  PipeReader& operator=(const PipeReader&) = delete;

  // Reads the next frame into *out. After a result other than kFrame and kPoolExhausted the same
  // result is returned for every later call.
  ReadResult read_frame(Frame* out);

  uint64_t frames_read() const noexcept { return frames_; }
  std::optional<DWORD> exit_code() const noexcept { return exit_code_; }
  std::string stderr_tail() const;
  DWORD process_id() const noexcept;

 private:
  PipeReader(PipeReaderOptions options, FramePool& pool, std::unique_ptr<detail::Child> child);
  ReadResult finish(ReadStatus status, std::string detail);

  PipeReaderOptions options_;
  FramePool& pool_;
  std::unique_ptr<detail::Child> child_;
  uint64_t frames_ = 0;
  std::optional<DWORD> exit_code_;
  std::optional<ReadResult> final_;
};

// One triplet: A = source frame 2k, truth = 2k+1, B = 2k+2. B is the same buffer as the next A.
struct Triplet {
  Frame a;
  Frame truth;
  Frame b;
  uint64_t index = 0;
};

enum class SplitStatus {
  kTriplet,  // *out holds the next triplet
  kEnd,      // clean end of the stream
  kFailed,   // the reader failed; see `failure`
};

struct SplitResult {
  SplitStatus status = SplitStatus::kFailed;
  ReadResult failure;
};

// Turns the frames of a PipeReader into triplets. The caller must not hold more than the triplet
// it passes to next(): next() releases that one first, so at most 4 frames are alive in this path
// (3 in practice). With an even number of source frames the last truth has no B: it is dropped
// and counted in dropped_truth().
// The end or the first failure is terminal: every later next() returns the same result. That
// includes kPoolExhausted, which the splitter reports as kFailed and does not retry.
class TripletSplitter {
 public:
  explicit TripletSplitter(PipeReader& reader) : reader_(reader) {}

  // Called once for every source frame, in order (including a dropped last truth).
  void set_observer(std::function<void(const Frame&)> observer) { observer_ = std::move(observer); }

  SplitResult next(Triplet* out);

  uint64_t source_frames() const noexcept { return source_frames_; }
  uint64_t triplets() const noexcept { return triplets_; }
  uint64_t dropped_truth() const noexcept { return dropped_truth_; }

 private:
  ReadResult read(Frame* f);

  PipeReader& reader_;
  std::function<void(const Frame&)> observer_;
  Frame carry_;  // the B of the last triplet, which is the A of the next one
  uint64_t source_frames_ = 0;
  uint64_t triplets_ = 0;
  uint64_t dropped_truth_ = 0;
  std::optional<SplitResult> final_;
};

struct VideoInfo {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t fps_num = 0;  // frame rate as the rational fps_num / fps_den
  uint32_t fps_den = 0;
  uint64_t frames = 0;   // packets in the first video stream (one per frame for the formats used)
};

// Parses the `key=value` lines of ffprobe's default flat output for exactly the keys width,
// height, r_frame_rate and nb_read_packets. Anything else (missing, repeated, unknown or
// malformed keys, a zero size or a zero denominator) is an error.
std::optional<VideoInfo> parse_probe_output(std::string_view text, std::string* error);

// Runs ffprobe on the file and parses its output.
std::optional<VideoInfo> probe_video(const std::wstring& ffprobe, const std::wstring& file,
                                     std::chrono::milliseconds timeout, std::string* error);

// The ffmpeg command line arguments that write the file as RGBA8 frames to stdout.
// Note: YUV input without color tags is converted by swscale with its default matrix, so real
// clips must carry BT.709 tags.
std::vector<std::wstring> ffmpeg_rawvideo_args(const std::wstring& file);

// Full path of an executable found on PATH (".exe" is added), if any.
std::optional<std::wstring> find_executable(const wchar_t* name);

}  // namespace tw

#endif  // TWEENLANE_TOOLS_TW_BENCH_READER_H
