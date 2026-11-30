// The program that guard_process_test runs under tw-guard. It always ends by itself in 20 s.

#include <cstdio>
#include <cwchar>

#include <string>
#include <vector>

#include "win_process.h"

namespace {

constexpr DWORD kLifetimeMs = 20000;

// Written under another name first, so the reader never sees half of it.
bool write_file(const std::wstring& path, const std::string& text) {
  const std::wstring temporary = path + L".tmp";
  {
    const tw::Handle file(CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                      FILE_ATTRIBUTE_NORMAL, nullptr));
    DWORD written = 0;
    if (!file || !WriteFile(file.get(), text.data(), static_cast<DWORD>(text.size()), &written,
                            nullptr)) {
      return false;
    }
  }
  return MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

// Starts a copy of this program that only waits, and writes both process ids to `path`.
int tree(const wchar_t* path) {
  wchar_t self[MAX_PATH];
  if (GetModuleFileNameW(nullptr, self, MAX_PATH) == 0) return 1;
  std::wstring command = tw::build_command_line(self, {L"wait"});
  STARTUPINFOW startup = {};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION info = {};
  if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                      &startup, &info)) {
    return 1;
  }
  if (!write_file(path, std::to_string(GetCurrentProcessId()) + " " +
                            std::to_string(info.dwProcessId))) {
    return 1;
  }
  Sleep(kLifetimeMs);
  return 0;
}

// Commits up to 256 MB, 8 MB at a time. `then_exit`: leaves with code 5 when that fails.
int allocate(bool then_exit) {
  constexpr size_t kBlock = 8 * 1024 * 1024;
  for (int i = 0; i < 32; ++i) {
    void* block = VirtualAlloc(nullptr, kBlock, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (block == nullptr) {
      if (then_exit) return 5;
      Sleep(kLifetimeMs);
      return 0;
    }
    FillMemory(block, kBlock, 1);
  }
  return 0;  // got everything: the limit did not work
}

// Signals the heartbeat for `ms`. Then exits, or stays silent.
int beat(DWORD ms, bool then_exit) {
  wchar_t name[128];
  if (GetEnvironmentVariableW(L"TW_GUARD_HEARTBEAT", name, 128) == 0) return 1;
  const tw::Handle event(OpenEventW(EVENT_MODIFY_STATE, FALSE, name));
  if (!event) return 1;
  const ULONGLONG start = GetTickCount64();
  while (GetTickCount64() - start < ms) {
    SetEvent(event.get());
    Sleep(20);
  }
  if (!then_exit) Sleep(kLifetimeMs);
  return 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  const std::wstring_view command = argc > 1 ? argv[1] : L"";
  if (command == L"wait") {
    Sleep(kLifetimeMs);
    return 0;
  }
  if (command == L"tree" && argc == 3) return tree(argv[2]);
  if (command == L"exit" && argc == 3) return static_cast<int>(wcstoul(argv[2], nullptr, 10));
  if (command == L"allocate") return allocate(false);
  if (command == L"allocate_exit") return allocate(true);
  if (command == L"beat" && argc == 4) {
    return beat(wcstoul(argv[2], nullptr, 10), std::wstring_view(argv[3]) == L"exit");
  }
  // Uses a handle value of the test: must fail here, where that handle was not inherited.
  if (command == L"signal" && argc == 3) {
    SetEvent(reinterpret_cast<HANDLE>(static_cast<uintptr_t>(wcstoull(argv[2], nullptr, 10))));
    return 0;
  }
  // arguments FILE ...: writes every argument after FILE, one per line.
  if (command == L"arguments" && argc >= 3) {
    std::string text;
    for (int i = 3; i < argc; ++i) text += tw::wide_to_utf8(argv[i]).value_or("?") + "\n";
    return write_file(argv[2], text) ? 0 : 1;
  }
  return 1;
}
