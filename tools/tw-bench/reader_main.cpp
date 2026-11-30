// tw-read --in FILE [--expect N]
// Decodes FILE with ffmpeg to RGBA8 frames, cuts them into (A, truth, B) triplets and prints the
// counts, the peak number of live frames and the SHA-256 of all pixel data.

#include <cstdio>
#include <cstdlib>
#include <string>

#include "win_process.h"
#include "reader.h"
#include "reader_sha256.h"

namespace {

enum ExitCode : int {
  kOk = 0,
  kUsage = 2,
  kNoTool = 3,
  kProbeFailed = 4,
  kStartFailed = 5,
  kTruncated = 6,
  kChildFailed = 7,
  kTimeout = 8,
  kCountMismatch = 9,
  kOtherError = 10,
};

int exit_code_for(tw::ReadStatus status) {
  switch (status) {
    case tw::ReadStatus::kTruncated:
      return kTruncated;
    case tw::ReadStatus::kChildFailed:
      return kChildFailed;
    case tw::ReadStatus::kTimeout:
      return kTimeout;
    case tw::ReadStatus::kCountMismatch:
      return kCountMismatch;
    default:
      return kOtherError;
  }
}

void print_usage() {
  std::fprintf(stderr,
               "usage: tw-read --in FILE [--expect N]\n"
               "exit codes: 0 ok, 2 usage, 3 ffmpeg or ffprobe not found, 4 probe failed,\n"
               "  5 ffmpeg did not start, 6 truncated last frame, 7 ffmpeg failed, 8 timeout,\n"
               "  9 frame count mismatch, 10 other error\n");
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  std::wstring input;
  std::optional<uint64_t> expect;
  for (int i = 1; i < argc; ++i) {
    const std::wstring arg = argv[i];
    if (arg == L"--in" && i + 1 < argc) {
      input = argv[++i];
    } else if (arg == L"--expect" && i + 1 < argc) {
      wchar_t* end = nullptr;
      const std::wstring text = argv[++i];
      const unsigned long long v = std::wcstoull(text.c_str(), &end, 10);
      if (text.empty() || text[0] == L'-' || *end != L'\0') {
        print_usage();
        return kUsage;
      }
      expect = v;
    } else {
      print_usage();
      return kUsage;
    }
  }
  if (input.empty()) {
    print_usage();
    return kUsage;
  }

  const auto ffmpeg = tw::find_executable(L"ffmpeg");
  const auto ffprobe = tw::find_executable(L"ffprobe");
  if (!ffmpeg || !ffprobe) {
    std::fprintf(stderr, "error: ffmpeg and ffprobe must be on PATH\n");
    return kNoTool;
  }

  std::string error;
  const auto info = tw::probe_video(*ffprobe, input, std::chrono::seconds(60), &error);
  if (!info) {
    std::fprintf(stderr, "error: probe failed: %s\n", error.c_str());
    return kProbeFailed;
  }
  const size_t frame_bytes = tw::rgba_frame_bytes(info->width, info->height);
  if (frame_bytes == 0) {
    std::fprintf(stderr, "error: bad frame size %ux%u\n", info->width, info->height);
    return kProbeFailed;
  }
  std::printf("size=%ux%u fps=%u/%u probe_frames=%llu\n", info->width, info->height, info->fps_num,
              info->fps_den, static_cast<unsigned long long>(info->frames));

  tw::FramePool pool(frame_bytes);
  tw::PipeReaderOptions options;
  options.program = *ffmpeg;
  options.args = tw::ffmpeg_rawvideo_args(input);
  options.expect_frames = expect;
  auto reader = tw::PipeReader::start(options, pool, &error);
  if (!reader) {
    std::fprintf(stderr, "error: cannot start ffmpeg: %s\n", error.c_str());
    return kStartFailed;
  }

  tw::Sha256 sha;
  tw::TripletSplitter splitter(*reader);
  splitter.set_observer([&sha](const tw::Frame& f) { sha.update(f.data(), f.size()); });

  int exit_code = kOk;
  tw::Triplet triplet;
  for (;;) {
    const tw::SplitResult r = splitter.next(&triplet);
    if (r.status == tw::SplitStatus::kTriplet) continue;
    if (r.status == tw::SplitStatus::kFailed) {
      std::fprintf(stderr, "error: %s\n", r.failure.detail.c_str());
      const std::string tail = reader->stderr_tail();
      if (!tail.empty()) std::fprintf(stderr, "ffmpeg said: %s\n", tail.c_str());
      exit_code = exit_code_for(r.failure.status);
    }
    break;
  }
  triplet = tw::Triplet{};

  std::printf("source_frames=%llu\ntriplets=%llu\ndropped_truth=%llu\npeak_frames=%zu\n",
              static_cast<unsigned long long>(splitter.source_frames()),
              static_cast<unsigned long long>(splitter.triplets()),
              static_cast<unsigned long long>(splitter.dropped_truth()), pool.peak());
  std::printf("sha256=%s\n", sha.finish_hex().c_str());
  return exit_code;
}
