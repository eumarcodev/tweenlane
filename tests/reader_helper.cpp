// A fake child program for the reader tests. The first argument is the mode:
//   frames BYTES COUNT [CHUNK]       COUNT frames of BYTES bytes, written CHUNK bytes at a time
//   truncated BYTES COUNT EXTRA      COUNT frames and then EXTRA bytes of one more
//   exit CODE BYTES COUNT            COUNT frames, a message on stderr, then exit with CODE
//   stderr BYTES COUNT KBYTES        KBYTES KiB on stderr first, then COUNT frames
//   hang BYTES COUNT                 COUNT frames, then sleep for 60 s (the tests kill it long before)
//   tree BYTES                       start a hanging child, write its process id as the one
//                                    frame, then sleep for 60 s (the tests kill it long before)
//   file PATH                        copy the file to stdout
//   echo ARG...                      write the arguments, one per line, in UTF-8
//   stdin                            write "N" if stdin is NUL (end of file at once), else "X"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include <windows.h>

#include "reader_pattern.h"

namespace {

HANDLE out() { return GetStdHandle(STD_OUTPUT_HANDLE); }

bool write_all(HANDLE h, const void* data, size_t n, size_t chunk = 0) {
  const auto* p = static_cast<const uint8_t*>(data);
  if (chunk == 0) chunk = n == 0 ? 1 : n;
  while (n > 0) {
    const DWORD want = static_cast<DWORD>(n < chunk ? n : chunk);
    DWORD wrote = 0;
    if (!WriteFile(h, p, want, &wrote, nullptr) || wrote == 0) return false;
    p += wrote;
    n -= wrote;
  }
  return true;
}

unsigned long long number(const wchar_t* s) { return std::wcstoull(s, nullptr, 10); }

std::vector<uint8_t> make_frame(uint64_t index, size_t bytes) {
  std::vector<uint8_t> f(bytes);
  for (size_t j = 0; j < bytes; ++j) f[j] = pattern_byte(index, j);
  return f;
}

bool write_frames(size_t bytes, uint64_t count, size_t chunk) {
  for (uint64_t i = 0; i < count; ++i) {
    const std::vector<uint8_t> f = make_frame(i, bytes);
    if (!write_all(out(), f.data(), f.size(), chunk)) return false;
  }
  return true;
}

std::string to_utf8(const wchar_t* s) {
  const int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
  std::string r(static_cast<size_t>(n > 0 ? n - 1 : 0), '\0');
  if (n > 1) WideCharToMultiByte(CP_UTF8, 0, s, -1, r.data(), n, nullptr, nullptr);
  return r;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc < 2) return 90;
  const std::wstring mode = argv[1];

  if (mode == L"frames" && argc >= 4) {
    const size_t chunk = argc >= 5 ? static_cast<size_t>(number(argv[4])) : 0;
    return write_frames(static_cast<size_t>(number(argv[2])), number(argv[3]), chunk) ? 0 : 91;
  }
  if (mode == L"truncated" && argc >= 5) {
    const size_t bytes = static_cast<size_t>(number(argv[2]));
    const uint64_t count = number(argv[3]);
    if (!write_frames(bytes, count, 0)) return 91;
    const std::vector<uint8_t> f = make_frame(count, bytes);
    return write_all(out(), f.data(), static_cast<size_t>(number(argv[4]))) ? 0 : 91;
  }
  if (mode == L"exit" && argc >= 5) {
    if (!write_frames(static_cast<size_t>(number(argv[3])), number(argv[4]), 0)) return 91;
    std::fprintf(stderr, "fatal: giving up on purpose\n");
    return static_cast<int>(number(argv[2]));
  }
  if (mode == L"stderr" && argc >= 5) {
    const std::string line(1024, 'e');
    const unsigned long long kib = number(argv[4]);
    for (unsigned long long i = 0; i < kib; ++i) {
      if (!write_all(GetStdHandle(STD_ERROR_HANDLE), line.data(), line.size())) return 92;
    }
    const char end[] = "END-OF-STDERR";
    write_all(GetStdHandle(STD_ERROR_HANDLE), end, sizeof(end) - 1);
    return write_frames(static_cast<size_t>(number(argv[2])), number(argv[3]), 0) ? 0 : 91;
  }
  if (mode == L"hang" && argc >= 4) {
    if (!write_frames(static_cast<size_t>(number(argv[2])), number(argv[3]), 0)) return 91;
    Sleep(60000);
    return 0;
  }
  if (mode == L"tree" && argc >= 3) {
    wchar_t self[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, self, static_cast<DWORD>(std::size(self)));
    std::wstring cmd = L"\"" + std::wstring(self) + L"\" hang 1 0";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    // No handle is inherited, so the grandchild does not hold our pipes open.
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                        nullptr, &si, &pi)) {
      return 93;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    std::vector<uint8_t> f(static_cast<size_t>(number(argv[2])), 0);
    const DWORD pid = pi.dwProcessId;
    for (size_t i = 0; i < 4 && i < f.size(); ++i) f[i] = static_cast<uint8_t>(pid >> (8 * i));
    if (!write_all(out(), f.data(), f.size())) return 91;
    Sleep(60000);
    return 0;
  }
  if (mode == L"file" && argc >= 3) {
    HANDLE in = CreateFileW(argv[2], GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
    if (in == INVALID_HANDLE_VALUE) return 94;
    uint8_t buf[4096];
    DWORD got = 0;
    while (ReadFile(in, buf, sizeof(buf), &got, nullptr) && got > 0) {
      if (!write_all(out(), buf, got)) return 91;
    }
    CloseHandle(in);
    return 0;
  }
  if (mode == L"echo") {
    std::string text;
    for (int i = 2; i < argc; ++i) text += to_utf8(argv[i]) + "\n";
    return write_all(out(), text.data(), text.size()) ? 0 : 91;
  }
  if (mode == L"stdin") {
    uint8_t b = 0;
    DWORD got = 1;
    const bool ok = ReadFile(GetStdHandle(STD_INPUT_HANDLE), &b, 1, &got, nullptr) != 0;
    const char answer = (ok && got == 0) ? 'N' : 'X';
    return write_all(out(), &answer, 1) ? 0 : 91;
  }
  return 90;
}
