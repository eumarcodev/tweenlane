// Unit tests for tw_reader. Usage:
//   reader_test HELPER_EXE                      unit tests with the fake child program
//   reader_test --ffmpeg FFMPEG FFPROBE DIR     one test with the real ffmpeg, files go in DIR

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "check.h"
#include "win_process.h"
#include "reader.h"
#include "reader_pattern.h"
#include "reader_sha256.h"

namespace {

using namespace std::chrono_literals;

std::wstring g_helper;

tw::PipeReaderOptions helper_options(std::vector<std::wstring> args,
                                     std::chrono::milliseconds timeout = 10s) {
  tw::PipeReaderOptions o;
  o.program = g_helper;
  o.args = std::move(args);
  o.timeout = timeout;
  return o;
}

bool frame_matches(const tw::Frame& f, uint64_t index) {
  if (!f) return false;
  for (size_t j = 0; j < f.size(); ++j) {
    if (f.data()[j] != pattern_byte(index, j)) return false;
  }
  return true;
}

// Reads until something other than a frame; checks the frames come in order and are right.
tw::ReadResult read_all(tw::PipeReader& reader, uint64_t* frames_ok) {
  *frames_ok = 0;
  for (;;) {
    tw::Frame f;
    const tw::ReadResult r = reader.read_frame(&f);
    if (r.status != tw::ReadStatus::kFrame) return r;
    if (!frame_matches(f, *frames_ok)) {
      std::fprintf(stderr, "frame %llu has wrong contents\n",
                   static_cast<unsigned long long>(*frames_ok));
      TW_CHECK(false);
    }
    ++*frames_ok;
  }
}

// Whether the process behind the handle has exited.
bool exited(HANDLE h, DWORD wait_ms) { return WaitForSingleObject(h, wait_ms) == WAIT_OBJECT_0; }

void test_pool() {
  tw::FramePool pool(100);
  TW_CHECK(pool.capacity() == 8);
  TW_CHECK(pool.frame_bytes() == 100);
  {
    std::vector<tw::Frame> held;
    for (int i = 0; i < 8; ++i) {
      std::optional<tw::Frame> f = pool.acquire();
      TW_CHECK(f.has_value());
      if (f) {
        TW_CHECK(f->size() == 100);
        held.push_back(*f);
      }
    }
    TW_CHECK(pool.live() == 8);
    TW_CHECK(!pool.acquire().has_value());  // the ninth is an error
    TW_CHECK(pool.live() == 8);
    held.pop_back();
    TW_CHECK(pool.live() == 7);
    TW_CHECK(pool.acquire().has_value());  // temporary, released at once
  }
  TW_CHECK(pool.live() == 0);
  TW_CHECK(pool.peak() == 8);

  // A copy keeps the buffer, and a buffer is reused after release.
  tw::Frame a = *pool.acquire();
  uint8_t* first = a.data();
  tw::Frame copy = a;
  a = tw::Frame{};
  TW_CHECK(pool.live() == 1);
  copy = tw::Frame{};
  TW_CHECK(pool.live() == 0);
  tw::Frame again = *pool.acquire();
  TW_CHECK(again.data() == first);

  // A frame may outlive its pool.
  tw::Frame orphan;
  {
    tw::FramePool short_lived(16, 2);
    orphan = *short_lived.acquire();
  }
  orphan.data()[15] = 1;

  TW_CHECK(tw::FramePool(10, 3).capacity() == 3);
  const auto throws = [](size_t bytes, size_t cap) {
    try {
      tw::FramePool p(bytes, cap);
    } catch (const std::invalid_argument&) {
      return true;
    }
    return false;
  };
  TW_CHECK(throws(0, 4));
  TW_CHECK(throws(10, 0));
  TW_CHECK(throws(10, 9));

  TW_CHECK(tw::rgba_frame_bytes(320, 180) == 320 * 180 * 4);
  TW_CHECK(tw::rgba_frame_bytes(3840, 2160) == 3840u * 2160u * 4u);
  TW_CHECK(tw::rgba_frame_bytes(0, 5) == 0);
  TW_CHECK(tw::rgba_frame_bytes(5, 0) == 0);
}

void test_sha256() {
  tw::Sha256 empty;
  TW_CHECK(empty.finish_hex() ==
           "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  tw::Sha256 abc;
  abc.update("a", 1);
  abc.update("bc", 2);
  TW_CHECK(abc.finish_hex() ==
           "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

void test_exact_frames() {
  tw::FramePool pool(16);
  std::string error;
  auto reader = tw::PipeReader::start(helper_options({L"frames", L"16", L"5"}), pool, &error);
  TW_CHECK(reader != nullptr);
  if (!reader) return;
  uint64_t ok = 0;
  const tw::ReadResult r = read_all(*reader, &ok);
  TW_CHECK(r.status == tw::ReadStatus::kEnd);
  TW_CHECK(ok == 5);
  TW_CHECK(reader->frames_read() == 5);
  TW_CHECK(reader->exit_code() == std::optional<DWORD>(0));
  TW_CHECK(reader->read_frame(nullptr).status == tw::ReadStatus::kEnd);  // sticky
  TW_CHECK(pool.peak() == 1);
}

void test_zero_frames() {
  tw::FramePool pool(16);
  std::string error;
  auto reader = tw::PipeReader::start(helper_options({L"frames", L"16", L"0"}), pool, &error);
  TW_CHECK(reader != nullptr);
  if (!reader) return;
  uint64_t ok = 0;
  TW_CHECK(read_all(*reader, &ok).status == tw::ReadStatus::kEnd);
  TW_CHECK(ok == 0);
}

void test_truncated() {
  tw::FramePool pool(16);
  std::string error;
  auto reader =
      tw::PipeReader::start(helper_options({L"truncated", L"16", L"2", L"5"}), pool, &error);
  TW_CHECK(reader != nullptr);
  if (!reader) return;
  uint64_t ok = 0;
  const tw::ReadResult r = read_all(*reader, &ok);
  TW_CHECK(r.status == tw::ReadStatus::kTruncated);
  TW_CHECK(r.detail.find("5 of 16") != std::string::npos);
  TW_CHECK(ok == 2);

  // Cut at 15 of 16 bytes and at exactly one byte.
  for (const wchar_t* extra : {L"1", L"15"}) {
    tw::FramePool p2(16);
    auto r2 = tw::PipeReader::start(helper_options({L"truncated", L"16", L"0", extra}), p2, &error);
    TW_CHECK(r2 != nullptr);
    if (!r2) continue;
    TW_CHECK(read_all(*r2, &ok).status == tw::ReadStatus::kTruncated);
    TW_CHECK(ok == 0);
  }
}

void test_exit_code_after_data() {
  tw::FramePool pool(16);
  std::string error;
  auto reader =
      tw::PipeReader::start(helper_options({L"exit", L"3", L"16", L"4"}), pool, &error);
  TW_CHECK(reader != nullptr);
  if (!reader) return;
  uint64_t ok = 0;
  const tw::ReadResult r = read_all(*reader, &ok);
  TW_CHECK(r.status == tw::ReadStatus::kChildFailed);
  TW_CHECK(ok == 4);
  TW_CHECK(reader->exit_code() == std::optional<DWORD>(3));
  TW_CHECK(reader->stderr_tail().find("giving up on purpose") != std::string::npos);
}

void test_big_stderr() {
  tw::FramePool pool(16);
  std::string error;
  tw::PipeReaderOptions o = helper_options({L"stderr", L"16", L"3", L"1024"});  // 1 MiB
  o.stderr_tail_bytes = 4096;
  auto reader = tw::PipeReader::start(o, pool, &error);
  TW_CHECK(reader != nullptr);
  if (!reader) return;
  uint64_t ok = 0;
  const auto t0 = std::chrono::steady_clock::now();
  TW_CHECK(read_all(*reader, &ok).status == tw::ReadStatus::kEnd);
  TW_CHECK(std::chrono::steady_clock::now() - t0 < 8s);
  TW_CHECK(ok == 3);
  const std::string tail = reader->stderr_tail();
  TW_CHECK(tail.size() == 4096);
  TW_CHECK(tail.size() >= 13 && tail.compare(tail.size() - 13, 13, "END-OF-STDERR") == 0);
}

void test_chunked_writes() {
  struct Case {
    const wchar_t* bytes;
    const wchar_t* count;
    const wchar_t* chunk;
  };
  for (const Case c : {Case{L"16", L"3", L"1"}, Case{L"16", L"6", L"7"}, Case{L"4096", L"4", L"7"},
                       Case{L"64", L"5", L"63"}}) {
    tw::FramePool pool(static_cast<size_t>(std::wcstoull(c.bytes, nullptr, 10)));
    std::string error;
    auto reader =
        tw::PipeReader::start(helper_options({L"frames", c.bytes, c.count, c.chunk}), pool, &error);
    TW_CHECK(reader != nullptr);
    if (!reader) continue;
    uint64_t ok = 0;
    TW_CHECK(read_all(*reader, &ok).status == tw::ReadStatus::kEnd);
    TW_CHECK(ok == std::wcstoull(c.count, nullptr, 10));
  }
}

void test_timeout() {
  tw::FramePool pool(16);
  std::string error;
  auto reader = tw::PipeReader::start(helper_options({L"hang", L"16", L"2"}, 400ms), pool, &error);
  TW_CHECK(reader != nullptr);
  if (!reader) return;
  const DWORD pid = reader->process_id();
  tw::Handle proc(OpenProcess(SYNCHRONIZE, FALSE, pid));
  TW_CHECK(static_cast<bool>(proc));
  uint64_t ok = 0;
  const auto t0 = std::chrono::steady_clock::now();
  const tw::ReadResult r = read_all(*reader, &ok);
  const auto elapsed = std::chrono::steady_clock::now() - t0;
  TW_CHECK(r.status == tw::ReadStatus::kTimeout);
  TW_CHECK(ok == 2);
  TW_CHECK(elapsed >= 350ms);
  TW_CHECK(elapsed < 6s);
  TW_CHECK(proc && exited(proc.get(), 5000));  // killed by the timeout
  TW_CHECK(reader->read_frame(nullptr).status == tw::ReadStatus::kTimeout);  // sticky

  // A child that says nothing at all.
  tw::FramePool p2(16);
  auto silent = tw::PipeReader::start(helper_options({L"hang", L"16", L"0"}, 300ms), p2, &error);
  TW_CHECK(silent != nullptr);
  if (silent) TW_CHECK(read_all(*silent, &ok).status == tw::ReadStatus::kTimeout);
}

void test_start_failure() {
  tw::FramePool pool(16);
  tw::PipeReaderOptions o;
  o.program = L"C:\\this\\program\\does\\not\\exist.exe";
  std::string error;
  TW_CHECK(tw::PipeReader::start(o, pool, &error) == nullptr);
  TW_CHECK(!error.empty());
  o.program = g_helper;
  o.timeout = 0ms;
  error.clear();
  TW_CHECK(tw::PipeReader::start(o, pool, &error) == nullptr);
  TW_CHECK(!error.empty());
}

void test_unicode_path_and_arguments() {
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() /
                       (L"tw reader \u00fc\u00ef \u65e5\u672c " + std::to_wstring(GetCurrentProcessId()));
  fs::create_directories(dir);
  const fs::path file = dir / L"fr\u00e4mes with spaces.raw";
  {
    std::ofstream out(file, std::ios::binary);
    for (uint64_t i = 0; i < 5; ++i) {
      for (size_t j = 0; j < 16; ++j) out.put(static_cast<char>(pattern_byte(i, j)));
    }
  }
  tw::FramePool pool(16);
  std::string error;
  auto reader = tw::PipeReader::start(helper_options({L"file", file.wstring()}), pool, &error);
  TW_CHECK(reader != nullptr);
  if (reader) {
    uint64_t ok = 0;
    TW_CHECK(read_all(*reader, &ok).status == tw::ReadStatus::kEnd);
    TW_CHECK(ok == 5);
  }
  reader.reset();
  std::error_code ec;
  fs::remove_all(dir, ec);

  // Arguments with spaces, quotes, trailing backslashes, an empty one and non-ASCII text.
  const std::vector<std::wstring> args = {L"a b", L"say \"hi\"", L"dir\\", L"dir with space\\",
                                          L"", L"\u00e9\u65e5\u672c", L"-x"};
  std::string expected;
  std::vector<std::wstring> command = {L"echo"};
  for (const std::wstring& a : args) {
    expected += *tw::wide_to_utf8(a) + "\n";
    command.push_back(a);
  }
  tw::FramePool echo_pool(expected.size());
  auto echo = tw::PipeReader::start(helper_options(command), echo_pool, &error);
  TW_CHECK(echo != nullptr);
  if (echo) {
    tw::Frame f;
    TW_CHECK(echo->read_frame(&f).status == tw::ReadStatus::kFrame);
    TW_CHECK(f && std::string(reinterpret_cast<char*>(f.data()), f.size()) == expected);
    f = tw::Frame{};
    TW_CHECK(echo->read_frame(&f).status == tw::ReadStatus::kEnd);
  }
}

void test_stdin_is_nul() {
  tw::FramePool pool(1);
  std::string error;
  auto reader = tw::PipeReader::start(helper_options({L"stdin"}), pool, &error);
  TW_CHECK(reader != nullptr);
  if (!reader) return;
  tw::Frame f;
  TW_CHECK(reader->read_frame(&f).status == tw::ReadStatus::kFrame);
  TW_CHECK(f && f.data()[0] == 'N');
}

void test_pool_exhausted_in_reader() {
  tw::FramePool pool(16, 2);
  std::string error;
  auto reader = tw::PipeReader::start(helper_options({L"frames", L"16", L"3"}), pool, &error);
  TW_CHECK(reader != nullptr);
  if (!reader) return;
  tw::Frame f0, f1, f2;
  TW_CHECK(reader->read_frame(&f0).status == tw::ReadStatus::kFrame);
  TW_CHECK(reader->read_frame(&f1).status == tw::ReadStatus::kFrame);
  TW_CHECK(reader->read_frame(&f2).status == tw::ReadStatus::kPoolExhausted);
  TW_CHECK(reader->frames_read() == 2);  // nothing was consumed
  f0 = tw::Frame{};
  TW_CHECK(reader->read_frame(&f2).status == tw::ReadStatus::kFrame);
  TW_CHECK(frame_matches(f2, 2));
  TW_CHECK(frame_matches(f1, 1));
  TW_CHECK(pool.peak() == 2);
}

void test_expect_frames() {
  struct Case {
    uint64_t expect;
    tw::ReadStatus want;
  };
  for (const Case c : {Case{5, tw::ReadStatus::kEnd}, Case{4, tw::ReadStatus::kCountMismatch},
                       Case{6, tw::ReadStatus::kCountMismatch},
                       Case{0, tw::ReadStatus::kCountMismatch}}) {
    tw::FramePool pool(16);
    tw::PipeReaderOptions o = helper_options({L"frames", L"16", L"5"});
    o.expect_frames = c.expect;
    std::string error;
    auto reader = tw::PipeReader::start(o, pool, &error);
    TW_CHECK(reader != nullptr);
    if (!reader) continue;
    uint64_t ok = 0;
    TW_CHECK(read_all(*reader, &ok).status == c.want);
  }
  // The mismatch of an empty stream is seen at the end.
  tw::FramePool pool(16);
  tw::PipeReaderOptions o = helper_options({L"frames", L"16", L"0"});
  o.expect_frames = 3;
  std::string error;
  auto reader = tw::PipeReader::start(o, pool, &error);
  TW_CHECK(reader != nullptr);
  uint64_t ok = 0;
  if (reader) TW_CHECK(read_all(*reader, &ok).status == tw::ReadStatus::kCountMismatch);
}

void test_splitter_counts() {
  for (const uint64_t n : {0, 1, 2, 3, 4, 5, 601}) {
    tw::FramePool pool(8);
    std::string error;
    auto reader = tw::PipeReader::start(
        helper_options({L"frames", L"8", std::to_wstring(n)}), pool, &error);
    TW_CHECK(reader != nullptr);
    if (!reader) continue;
    tw::TripletSplitter splitter(*reader);
    std::vector<uint64_t> seen;  // the index of each source frame the observer saw
    splitter.set_observer([&seen](const tw::Frame& f) {
      uint64_t index = 0;
      for (size_t j = 0; j < 8; ++j) index |= static_cast<uint64_t>(f.data()[j]) << (8 * j);
      seen.push_back(index);
    });

    const uint64_t want_triplets = n >= 3 ? (n - 1) / 2 : 0;
    uint64_t got = 0;
    tw::Triplet t;
    const uint8_t* previous_b = nullptr;
    bool contents_ok = true;
    bool shared_ok = true;
    tw::SplitResult r;
    while ((r = splitter.next(&t)).status == tw::SplitStatus::kTriplet) {
      contents_ok = contents_ok && t.index == got && frame_matches(t.a, 2 * got) &&
                    frame_matches(t.truth, 2 * got + 1) && frame_matches(t.b, 2 * got + 2);
      if (previous_b != nullptr) shared_ok = shared_ok && t.a.data() == previous_b;
      previous_b = t.b.data();
      ++got;
    }
    t = tw::Triplet{};
    TW_CHECK(r.status == tw::SplitStatus::kEnd);
    TW_CHECK(contents_ok);
    TW_CHECK(shared_ok);  // B is the next A, not a copy
    TW_CHECK(got == want_triplets);
    TW_CHECK(splitter.triplets() == want_triplets);
    TW_CHECK(splitter.source_frames() == n);
    TW_CHECK(splitter.dropped_truth() == (n >= 2 && n % 2 == 0 ? 1u : 0u));
    TW_CHECK(seen.size() == n);
    for (uint64_t i = 0; i < seen.size(); ++i) TW_CHECK(seen[i] == i);
    TW_CHECK(pool.peak() <= 4);
    TW_CHECK(pool.peak() <= 3);  // a buffer is taken before each read, also the one that finds the end
    TW_CHECK(pool.live() == 0);
    TW_CHECK(splitter.next(&t).status == tw::SplitStatus::kEnd);  // stays ended
  }
}

void test_splitter_failure() {
  tw::FramePool pool(8);
  std::string error;
  auto reader =
      tw::PipeReader::start(helper_options({L"truncated", L"8", L"5", L"3"}), pool, &error);
  TW_CHECK(reader != nullptr);
  if (!reader) return;
  tw::TripletSplitter splitter(*reader);
  tw::Triplet t;
  tw::SplitResult r;
  while ((r = splitter.next(&t)).status == tw::SplitStatus::kTriplet) {
  }
  TW_CHECK(r.status == tw::SplitStatus::kFailed);
  TW_CHECK(r.failure.status == tw::ReadStatus::kTruncated);
  TW_CHECK(splitter.triplets() == 2);
}

void test_splitter_failure_is_sticky() {
  struct Case {
    std::vector<std::wstring> args;
    size_t pool_capacity;
    std::optional<uint64_t> expect;
    tw::ReadStatus want;
  };
  const Case cases[] = {
      {{L"truncated", L"8", L"5", L"3"}, 8, std::nullopt, tw::ReadStatus::kTruncated},
      {{L"exit", L"3", L"8", L"4"}, 8, std::nullopt, tw::ReadStatus::kChildFailed},
      {{L"frames", L"8", L"5"}, 8, 4, tw::ReadStatus::kCountMismatch},
      {{L"frames", L"8", L"5"}, 2, std::nullopt, tw::ReadStatus::kPoolExhausted},
  };
  for (const Case& c : cases) {
    tw::FramePool pool(8, c.pool_capacity);
    tw::PipeReaderOptions o = helper_options(c.args);
    o.expect_frames = c.expect;
    std::string error;
    auto reader = tw::PipeReader::start(o, pool, &error);
    TW_CHECK(reader != nullptr);
    if (!reader) continue;
    tw::TripletSplitter splitter(*reader);
    tw::Triplet t;
    tw::SplitResult r;
    while ((r = splitter.next(&t)).status == tw::SplitStatus::kTriplet) {
    }
    TW_CHECK(r.status == tw::SplitStatus::kFailed);
    TW_CHECK(r.failure.status == c.want);
    for (int i = 0; i < 2; ++i) {
      const tw::SplitResult again = splitter.next(&t);
      TW_CHECK(again.status == tw::SplitStatus::kFailed);
      TW_CHECK(again.failure.status == r.failure.status);
      TW_CHECK(again.failure.detail == r.failure.detail);
    }
  }
}

void test_early_destruction() {
  tw::FramePool pool(16);
  std::string error;
  auto reader = tw::PipeReader::start(helper_options({L"hang", L"16", L"3"}), pool, &error);
  TW_CHECK(reader != nullptr);
  if (!reader) return;
  tw::Frame f;
  TW_CHECK(reader->read_frame(&f).status == tw::ReadStatus::kFrame);
  tw::Handle proc(OpenProcess(SYNCHRONIZE, FALSE, reader->process_id()));
  TW_CHECK(static_cast<bool>(proc));
  TW_CHECK(!exited(proc.get(), 0));  // it is running
  reader.reset();
  TW_CHECK(proc && exited(proc.get(), 0));  // gone as soon as the destructor returns

  // A child with a child of its own: the job kills both.
  tw::FramePool pool2(16);
  auto tree = tw::PipeReader::start(helper_options({L"tree", L"16"}), pool2, &error);
  TW_CHECK(tree != nullptr);
  if (!tree) return;
  tw::Frame pid_frame;
  TW_CHECK(tree->read_frame(&pid_frame).status == tw::ReadStatus::kFrame);
  const DWORD grandchild_pid = pid_frame.data()[0] | (pid_frame.data()[1] << 8) |
                               (pid_frame.data()[2] << 16) |
                               (static_cast<DWORD>(pid_frame.data()[3]) << 24);
  tw::Handle child(OpenProcess(SYNCHRONIZE, FALSE, tree->process_id()));
  tw::Handle grandchild(OpenProcess(SYNCHRONIZE, FALSE, grandchild_pid));
  TW_CHECK(static_cast<bool>(child));
  TW_CHECK(static_cast<bool>(grandchild));
  TW_CHECK(grandchild && !exited(grandchild.get(), 0));
  tree.reset();
  TW_CHECK(child && exited(child.get(), 0));
  TW_CHECK(grandchild && exited(grandchild.get(), 5000));
}

void test_probe_parser() {
  std::string error;
  auto ok = tw::parse_probe_output(
      "width=320\r\nheight=180\r\nr_frame_rate=30000/1001\r\nnb_read_packets=61\r\n", &error);
  TW_CHECK(ok.has_value());
  if (ok) {
    TW_CHECK(ok->width == 320 && ok->height == 180);
    TW_CHECK(ok->fps_num == 30000 && ok->fps_den == 1001);
    TW_CHECK(ok->frames == 61);
  }
  TW_CHECK(tw::parse_probe_output("nb_read_packets=0\nr_frame_rate=24/1\nheight=2\nwidth=4\n\n",
                                  &error)
               .has_value());

  const char* bad[] = {
      "",
      "width=320\nheight=180\nr_frame_rate=30/1\n",                           // missing key
      "width=320\nwidth=320\nheight=180\nr_frame_rate=30/1\nnb_read_packets=1\n",  // repeated
      "width=320\nheight=180\nr_frame_rate=30/1\nnb_read_packets=1\ncodec=x\n",     // unknown
      "width=0\nheight=180\nr_frame_rate=30/1\nnb_read_packets=1\n",
      "width=320\nheight=-1\nr_frame_rate=30/1\nnb_read_packets=1\n",
      "width=320x\nheight=180\nr_frame_rate=30/1\nnb_read_packets=1\n",
      "width=320\nheight=180\nr_frame_rate=30/0\nnb_read_packets=1\n",
      "width=320\nheight=180\nr_frame_rate=0/1\nnb_read_packets=1\n",
      "width=320\nheight=180\nr_frame_rate=30\nnb_read_packets=1\n",
      "width=320\nheight=180\nr_frame_rate=30/1\nnb_read_packets=N/A\n",
      "width=320\nheight=180\nr_frame_rate=30/1\nnb_read_packets=\n",
      "width=320\nheight=180\nr_frame_rate=30/1\nnb_read_packets=99999999999999999999\n",
      "width 320\nheight=180\nr_frame_rate=30/1\nnb_read_packets=1\n",
  };
  for (const char* text : bad) {
    error.clear();
    const bool rejected = !tw::parse_probe_output(text, &error).has_value();
    TW_CHECK(rejected);
    TW_CHECK(!error.empty());
  }
}

// ---------------------------------------------------------------------------------------------
// The test with the real ffmpeg

int run_and_wait(const std::wstring& program, const std::vector<std::wstring>& args) {
  std::wstring command_line = tw::build_command_line(program, args);
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(nullptr, command_line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                      nullptr, nullptr, &si, &pi)) {
    return -1;
  }
  tw::Handle process(pi.hProcess);
  tw::Handle thread(pi.hThread);
  if (WaitForSingleObject(process.get(), 60000) != WAIT_OBJECT_0) {
    TerminateProcess(process.get(), 1);
    return -2;
  }
  DWORD code = 0;
  GetExitCodeProcess(process.get(), &code);
  return static_cast<int>(code);
}

int ffmpeg_test(const std::wstring& ffmpeg, const std::wstring& ffprobe,
                const std::filesystem::path& dir) {
  namespace fs = std::filesystem;
  fs::create_directories(dir);
  const std::wstring video = (dir / L"in.mkv").wstring();
  const std::wstring raw = (dir / L"ref.raw").wstring();

  TW_CHECK(run_and_wait(ffmpeg, {L"-v", L"error", L"-nostdin", L"-y", L"-f", L"lavfi", L"-i",
                                 L"testsrc2=size=320x180:rate=30", L"-frames:v", L"61", L"-c:v",
                                 L"ffv1", video}) == 0);
  // ffmpeg's own raw output is the reference.
  TW_CHECK(run_and_wait(ffmpeg, {L"-v", L"error", L"-nostdin", L"-y", L"-i", video, L"-f",
                                 L"rawvideo", L"-pix_fmt", L"rgba", L"-fps_mode", L"passthrough",
                                 raw}) == 0);
  tw::Sha256 reference;
  uint64_t ref_size = 0;
  {
    std::ifstream in(raw, std::ios::binary);
    std::vector<char> buf(1 << 16);
    while (in.read(buf.data(), static_cast<std::streamsize>(buf.size())) || in.gcount() > 0) {
      reference.update(buf.data(), static_cast<size_t>(in.gcount()));
      ref_size += static_cast<uint64_t>(in.gcount());
    }
  }
  TW_CHECK(ref_size == 61ull * 320 * 180 * 4);

  std::string error;
  const auto info = tw::probe_video(ffprobe, video, 30s, &error);
  TW_CHECK(info.has_value());
  if (!info) {
    std::fprintf(stderr, "probe: %s\n", error.c_str());
    return TW_CHECK_RESULT();
  }
  TW_CHECK(info->width == 320 && info->height == 180);
  TW_CHECK(info->fps_num == 30 && info->fps_den == 1);
  TW_CHECK(info->frames == 61);

  tw::FramePool pool(tw::rgba_frame_bytes(info->width, info->height));
  tw::PipeReaderOptions o;
  o.program = ffmpeg;
  o.args = tw::ffmpeg_rawvideo_args(video);
  o.expect_frames = info->frames;
  auto reader = tw::PipeReader::start(o, pool, &error);
  TW_CHECK(reader != nullptr);
  if (!reader) return TW_CHECK_RESULT();
  tw::Sha256 sha;
  tw::TripletSplitter splitter(*reader);
  splitter.set_observer([&sha](const tw::Frame& f) { sha.update(f.data(), f.size()); });
  tw::Triplet t;
  tw::SplitResult r;
  while ((r = splitter.next(&t)).status == tw::SplitStatus::kTriplet) {
  }
  t = tw::Triplet{};
  TW_CHECK(r.status == tw::SplitStatus::kEnd);
  if (r.status != tw::SplitStatus::kEnd) std::fprintf(stderr, "%s\n", r.failure.detail.c_str());
  TW_CHECK(splitter.source_frames() == 61);
  TW_CHECK(splitter.triplets() == 30);
  TW_CHECK(splitter.dropped_truth() == 0);
  TW_CHECK(pool.peak() <= 4);
  const std::string got = sha.finish_hex();
  TW_CHECK(!got.empty() && got == reference.finish_hex());
  return TW_CHECK_RESULT();
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc == 5 && std::wstring(argv[1]) == L"--ffmpeg") {
    return ffmpeg_test(argv[2], argv[3], argv[4]);
  }
  if (argc != 2) {
    std::fprintf(stderr, "usage: reader_test HELPER_EXE\n");
    return 2;
  }
  g_helper = argv[1];

  test_pool();
  test_sha256();
  test_probe_parser();
  test_exact_frames();
  test_zero_frames();
  test_truncated();
  test_exit_code_after_data();
  test_big_stderr();
  test_chunked_writes();
  test_timeout();
  test_start_failure();
  test_unicode_path_and_arguments();
  test_stdin_is_nul();
  test_pool_exhausted_in_reader();
  test_expect_frames();
  test_splitter_counts();
  test_splitter_failure();
  test_splitter_failure_is_sticky();
  test_early_destruction();
  return TW_CHECK_RESULT();
}
