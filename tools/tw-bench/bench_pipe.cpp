#include "bench_pipe.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>

#include "bench_gpu.h"

namespace tw::bench {

namespace {

[[noreturn]] void fail(const char* what) {
  throw ExitError(kExitFailed, std::string("the encoder: ") + what + " (Windows error " +
                                   std::to_string(GetLastError()) + ")");
}

}  // namespace

PipeWriter::PipeWriter(const std::wstring& program, const std::vector<std::wstring>& args)
    : job_(CreateJobObjectW(nullptr, nullptr)) {
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if (!job_ || !SetInformationJobObject(job_.get(), JobObjectExtendedLimitInformation, &limits,
                                        sizeof(limits))) {
    fail("no job");
  }
  SECURITY_ATTRIBUTES inherit = {sizeof(inherit), nullptr, TRUE};
  HANDLE read = nullptr;
  HANDLE write = nullptr;
  if (!CreatePipe(&read, &write, &inherit, 1u << 20)) fail("no pipe");
  const Handle child_in(read);
  pipe_.reset(write);
  const Handle nul(CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                               OPEN_EXISTING, 0, nullptr));
  // The messages of the encoder go where ours go.
  HANDLE copy = nullptr;
  const HANDLE std_error = GetStdHandle(STD_ERROR_HANDLE);
  if (std_error != nullptr && std_error != INVALID_HANDLE_VALUE) {
    DuplicateHandle(GetCurrentProcess(), std_error, GetCurrentProcess(), &copy, 0, TRUE,
                    DUPLICATE_SAME_ACCESS);
  }
  const Handle child_error(copy);
  if (!nul || !SetHandleInformation(write, HANDLE_FLAG_INHERIT, 0)) fail("no standard handles");

  // Only these handles are inherited, and the program is born inside the job.
  std::vector<HANDLE> inherited = {child_in.get(), nul.get()};
  if (child_error) inherited.push_back(child_error.get());
  SIZE_T size = 0;
  InitializeProcThreadAttributeList(nullptr, 2, 0, &size);
  std::vector<uint64_t> storage(size / sizeof(uint64_t) + 1);
  const auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
  if (!InitializeProcThreadAttributeList(list, 2, 0, &size)) fail("no attribute list");
  HANDLE job = job_.get();
  STARTUPINFOEXW startup = {};
  startup.StartupInfo.cb = sizeof(startup);
  startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  startup.StartupInfo.hStdInput = child_in.get();
  startup.StartupInfo.hStdOutput = nul.get();
  startup.StartupInfo.hStdError = child_error ? child_error.get() : nul.get();
  startup.lpAttributeList = list;
  std::wstring command = build_command_line(program, args);
  PROCESS_INFORMATION info = {};
  const bool created =
      UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited.data(),
                                inherited.size() * sizeof(HANDLE), nullptr, nullptr) &&
      UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &job, sizeof(job), nullptr,
                                nullptr) &&
      CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE,
                     EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr, nullptr,
                     &startup.StartupInfo, &info);
  const DWORD error = GetLastError();
  DeleteProcThreadAttributeList(list);
  SetLastError(error);
  if (!created) fail("cannot start it");
  process_.reset(info.hProcess);
  CloseHandle(info.hThread);
}

void PipeWriter::write(const void* data, size_t size) {
  const uint8_t* from = static_cast<const uint8_t*>(data);
  while (size > 0) {
    const DWORD chunk = static_cast<DWORD>(std::min<size_t>(size, 1u << 20));
    DWORD written = 0;
    if (!WriteFile(pipe_.get(), from, chunk, &written, nullptr) || written == 0) {
      fail("it closed the pipe");
    }
    from += written;
    size -= written;
  }
}

void PipeWriter::finish(const std::function<void()>& beat) {
  pipe_.reset();
  for (int i = 0; WaitForSingleObject(process_.get(), 100) != WAIT_OBJECT_0; ++i) {
    if (i == 600) fail("it did not end");
    beat();
  }
  DWORD code = 1;
  if (!GetExitCodeProcess(process_.get(), &code) || code != 0) fail("it ended with an error");
}

}  // namespace tw::bench
