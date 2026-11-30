// tw-guard: starts a test and ends its whole process tree when memory gets low.

#include <cstdio>
#include <cwchar>

#include <exception>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "decision.h"
#include "win_process.h"
#include "sensors.h"

namespace {

using namespace tw::guard;
using tw::Handle;

// A child may use these codes too: the "result" field of the log says which case it was.
constexpr int kExitRefused = 240;
constexpr int kExitAborted = 241;
constexpr int kExitInternal = 242;
constexpr int kExitKillFailed = 243;  // the GPU is probably hung: start nothing else

constexpr DWORD kPeriodMs = 100;
constexpr uint64_t kKillTimeoutMs = 10000;
constexpr ULONG_PTR kJobKey = 1;
constexpr ULONG_PTR kSampleKey = 2;
constexpr wchar_t kHeartbeatVariable[] = L"TW_GUARD_HEARTBEAT";

constexpr char kUsage[] =
    "usage: tw-guard [options] --log FILE -- program [args...]\n"
    "  Starts program and ends its whole process tree when memory gets low.\n"
    "  --start-committed MB  --abort-committed MB   free committed memory (12288, 6144)\n"
    "  --start-ram MB        --abort-ram MB         available RAM (8192, 3072)\n"
    "  --start-vram MB       --abort-vram MB        free physical VRAM (4096, 1536)\n"
    "  --job MB              memory limit of the process tree (6144)\n"
    "  --heartbeat           abort when the program stops signaling the event named in the\n"
    "                        environment variable TW_GUARD_HEARTBEAT\n"
    "  --hang MS             longest time without a heartbeat (5000); implies --heartbeat\n"
    "  --no-vram             do not watch VRAM\n"
    "  --test-unkillable MS  tests only: pretend that nothing ends the tree, and give up after MS\n"
    "  --sensor-file FILE    tests only: read \"committed ram vram\" in MB from FILE\n"
    "exit code: the program's own, 240 refused to start, 241 aborted, 242 internal error,\n"
    "  243 the process tree could not be ended (the log then says kill_failed).\n"
    "The log says which one it was.\n";

struct Options {
  Limits limits;
  std::wstring log;
  std::wstring sensor_file;
  uint64_t unkillable_ms = 0;
  std::wstring program;
  std::vector<std::wstring> args;
};

bool parse_number(const wchar_t* text, uint64_t& out) {
  // At most 9 digits, so a size in MB cannot overflow when turned into bytes.
  const size_t length = wcslen(text);
  if (length == 0 || length > 9 || wcsspn(text, L"0123456789") != length) return false;
  out = wcstoull(text, nullptr, 10);
  return true;
}

bool parse_options(int argc, wchar_t** argv, Options& out) {
  struct Size {
    const wchar_t* name;
    uint64_t* value;
  };
  Limits& limits = out.limits;
  const Size sizes[] = {
      {L"--start-committed", &limits.committed_start},
      {L"--abort-committed", &limits.committed_abort},
      {L"--start-ram", &limits.ram_start},
      {L"--abort-ram", &limits.ram_abort},
      {L"--start-vram", &limits.vram_start},
      {L"--abort-vram", &limits.vram_abort},
      {L"--job", &limits.job},
  };

  for (int i = 1; i < argc; ++i) {
    const std::wstring_view name = argv[i];
    if (name == L"--") {
      if (i + 1 >= argc) return false;
      out.program = argv[i + 1];
      out.args.assign(argv + i + 2, argv + argc);
      return !out.log.empty() && !out.program.empty() && limits.job > 0;
    }
    if (name == L"--no-vram") {
      limits.watch_vram = false;
      continue;
    }
    if (name == L"--heartbeat") {
      limits.watch_heartbeat = true;
      continue;
    }
    // Every other option takes a value.
    if (++i >= argc) return false;
    if (name == L"--log") {
      out.log = argv[i];
    } else if (name == L"--sensor-file") {
      out.sensor_file = argv[i];
    } else if (name == L"--test-unkillable") {
      if (!parse_number(argv[i], out.unkillable_ms) || out.unkillable_ms == 0) return false;
    } else if (name == L"--hang") {
      if (!parse_number(argv[i], limits.hang_ms) || limits.hang_ms == 0) return false;
      limits.watch_heartbeat = true;
    } else {
      bool known = false;
      for (const Size& size : sizes) {
        if (name != size.name) continue;
        uint64_t mb = 0;
        if (!parse_number(argv[i], mb)) return false;
        *size.value = mb * kMB;
        known = true;
      }
      if (!known) return false;
    }
  }
  return false;  // no "--"
}

std::string json(const std::optional<uint64_t>& value) {
  return value ? std::to_string(*value) : "null";
}

std::string json(const Reading& r, bool with_vram) {
  return "{\"committed\":" + json(r.committed) + ",\"ram\":" + json(r.ram) +
         ",\"vram\":" + (with_vram ? json(r.vram) : "null") + "}";
}

std::string start_line(const Options& options, const Reading& first) {
  const Limits& l = options.limits;
  const Reading start{l.committed_start, l.ram_start, l.vram_start};
  const Reading abort{l.committed_abort, l.ram_abort, l.vram_abort};
  return "{\"event\":\"start\",\"unit\":\"bytes\",\"start_limits\":" + json(start, l.watch_vram) +
         ",\"abort_limits\":" + json(abort, l.watch_vram) +
         ",\"job_limit\":" + std::to_string(l.job) + ",\"hang_ms\":" +
         (l.watch_heartbeat ? std::to_string(l.hang_ms) : "null") +
         ",\"unreadable_ms\":" + std::to_string(l.unreadable_ms) + ",\"sensors\":\"" +
         (options.sensor_file.empty() ? "system" : "file") +
         "\",\"first\":" + json(first, l.watch_vram) + "}\n";
}

// What the last line of the log says.
struct Outcome {
  const char* result = "error";  // "exited", "refused", "aborted", "kill_failed" or "error"
  std::string reason = "none";
  int exit_code = kExitInternal;
  std::optional<uint64_t> child_exit;
  std::optional<uint64_t> run_ms;    // from the start of the child to the end or the decision
  std::optional<uint64_t> abort_ms;  // from the decision to a process tree with nobody left
  Reading minimum;
};

std::string end_line(const Outcome& o, bool with_vram) {
  return std::string("{\"event\":\"end\",\"result\":\"") + o.result + "\",\"reason\":\"" +
         o.reason + "\",\"exit_code\":" + std::to_string(o.exit_code) +
         ",\"child_exit_code\":" + json(o.child_exit) + ",\"run_ms\":" + json(o.run_ms) +
         ",\"abort_ms\":" + json(o.abort_ms) + ",\"minimum\":" + json(o.minimum, with_vram) +
         "}\n";
}

bool write_line(HANDLE file, const std::string& line) {
  DWORD written = 0;
  return WriteFile(file, line.data(), static_cast<DWORD>(line.size()), &written, nullptr) &&
         written == line.size() && FlushFileBuffers(file);
}

// Shared with the sensor thread. Never freed: that thread may be stuck inside a counter.
struct Shared {
  Shared(const Limits& limits, uint64_t now, const Reading& first) : watch(limits, now, first) {}
  std::mutex mutex;
  Watch watch;
  Sensors* sensors = nullptr;
  HANDLE port = nullptr;  // same for this handle
};

// Its own thread, so a counter that stops answering is noticed instead of blocking the guard.
// CreateThread and not std::thread on purpose: this thread is never joined or freed, because it
// may be stuck inside a counter when the guard ends.
DWORD WINAPI read_sensors(void* parameter) {
  Shared* shared = static_cast<Shared*>(parameter);
  for (;;) {
    Sleep(kPeriodMs);
    const uint64_t time = GetTickCount64();
    Reading reading;
    try {
      reading = shared->sensors->read();
    } catch (const std::exception&) {
      reading = {};  // out of memory: unreadable
    }
    {
      const std::lock_guard lock(shared->mutex);
      shared->watch.sample(time, reading);
    }
    PostQueuedCompletionStatus(shared->port, 0, kSampleKey, nullptr);
  }
}

// An inheritable copy of a standard handle, or of NUL if there is none.
Handle inheritable_std_handle(DWORD which) {
  const HANDLE original = GetStdHandle(which);
  HANDLE copy = nullptr;
  if (original != nullptr && original != INVALID_HANDLE_VALUE &&
      DuplicateHandle(GetCurrentProcess(), original, GetCurrentProcess(), &copy, 0, TRUE,
                      DUPLICATE_SAME_ACCESS)) {
    return Handle(copy);
  }
  SECURITY_ATTRIBUTES inherit = {sizeof(inherit), nullptr, TRUE};
  return Handle(CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0,
                            nullptr));
}

// Creates the program suspended and already inside the job, so there is no moment in which the
// death of the guard would leave it behind. It inherits its standard handles and nothing else.
bool create_suspended(const Options& options, HANDLE job, Handle& process, Handle& thread) {
  const Handle in = inheritable_std_handle(STD_INPUT_HANDLE);
  const Handle out = inheritable_std_handle(STD_OUTPUT_HANDLE);
  const Handle err = inheritable_std_handle(STD_ERROR_HANDLE);
  if (!in || !out || !err) return false;

  SIZE_T size = 0;
  InitializeProcThreadAttributeList(nullptr, 2, 0, &size);
  std::vector<uint64_t> storage(size / sizeof(uint64_t) + 1);
  const auto attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
  if (!InitializeProcThreadAttributeList(attributes, 2, 0, &size)) return false;

  HANDLE inherited[] = {in.get(), out.get(), err.get()};
  STARTUPINFOEXW startup = {};
  startup.StartupInfo.cb = sizeof(startup);
  startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  startup.StartupInfo.hStdInput = in.get();
  startup.StartupInfo.hStdOutput = out.get();
  startup.StartupInfo.hStdError = err.get();
  startup.lpAttributeList = attributes;

  std::wstring command = tw::build_command_line(options.program, options.args);
  PROCESS_INFORMATION info = {};
  const bool created =
      UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited,
                                sizeof(inherited), nullptr, nullptr) &&
      UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &job, sizeof(job),
                                nullptr, nullptr) &&
      CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE,
                     CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                     &startup.StartupInfo, &info);
  const DWORD error = GetLastError();
  DeleteProcThreadAttributeList(attributes);
  if (!created) {
    SetLastError(error);
    return false;
  }
  process.reset(info.hProcess);
  thread.reset(info.hThread);
  BOOL inside = FALSE;
  if (IsProcessInJob(process.get(), job, &inside) && inside) return true;
  TerminateProcess(process.get(), kExitInternal);
  return false;
}

bool configure_job(HANDLE job, HANDLE port, uint64_t limit) {
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
  limits.BasicLimitInformation.LimitFlags =
      JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_JOB_MEMORY;
  limits.JobMemoryLimit = static_cast<SIZE_T>(limit);
  JOBOBJECT_ASSOCIATE_COMPLETION_PORT association = {};
  association.CompletionKey = reinterpret_cast<void*>(kJobKey);
  association.CompletionPort = port;
  return SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits,
                                 sizeof(limits)) &&
         SetInformationJobObject(job, JobObjectAssociateCompletionPortInformation, &association,
                                 sizeof(association));
}

std::optional<DWORD> active_processes(HANDLE job) {
  JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info = {};
  if (!QueryInformationJobObject(job, JobObjectBasicAccountingInformation, &info, sizeof(info),
                                 nullptr)) {
    return std::nullopt;
  }
  return info.ActiveProcesses;
}

// Ends the whole tree and waits until nobody is left. Not 0: a test wants to see it fail.
bool kill_tree(HANDLE job, HANDLE process, uint64_t unkillable_ms) {
  const uint64_t start = GetTickCount64();
  const uint64_t timeout = unkillable_ms != 0 ? unkillable_ms : kKillTimeoutMs;
  if (unkillable_ms == 0) TerminateJobObject(job, kExitAborted);
  while (GetTickCount64() - start < timeout) {
    if (active_processes(job) == 0u && WaitForSingleObject(process, 0) == WAIT_OBJECT_0) {
      return true;
    }
    Sleep(1);
  }
  return false;
}

Outcome error_outcome(const char* what) {
  Outcome out;
  out.reason = std::string(what) + " (error " + std::to_string(GetLastError()) + ")";
  return out;
}

// Runs the program, which passed the gate, until the tree ends or has to be ended.
Outcome run(const Options& options, Sensors* sensors, const Reading& first) {
  const Limits& limits = options.limits;
  const HANDLE port = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 1);
  const Handle job(CreateJobObjectW(nullptr, nullptr));
  if (port == nullptr || !job || !configure_job(job.get(), port, limits.job)) {
    return error_outcome("cannot create the job");
  }

  Handle heartbeat;
  std::wstring name;
  if (limits.watch_heartbeat) {
    name = L"Local\\tw-guard-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
           std::to_wstring(GetTickCount64());
    heartbeat.reset(CreateEventW(nullptr, FALSE, FALSE, name.c_str()));
    if (!heartbeat || GetLastError() == ERROR_ALREADY_EXISTS) {
      return error_outcome("cannot create the heartbeat event");
    }
  }
  // Without a heartbeat the variable is removed: one from an outer guard is not for this program.
  SetEnvironmentVariableW(kHeartbeatVariable, name.empty() ? nullptr : name.c_str());

  Handle process;
  Handle thread;
  if (!create_suspended(options, job.get(), process, thread)) {
    return error_outcome("cannot start the program");
  }

  const uint64_t start = GetTickCount64();
  Shared* shared = new Shared(limits, start, first);
  shared->sensors = sensors;
  shared->port = port;

  Outcome out;
  bool over_job_limit = false;
  bool ended = false;
  Reason reason = Reason::none;
  const char* failure = nullptr;
  const Handle reader(CreateThread(nullptr, 0, read_sensors, shared, 0, nullptr));
  if (!reader) {
    failure = "cannot start the sensor thread";
  } else if (ResumeThread(thread.get()) == static_cast<DWORD>(-1)) {
    failure = "cannot resume the program";
  }

  while (failure == nullptr && !ended && reason == Reason::none) {
    // Counted before the port is drained: the messages of a tree that ended are already there.
    const std::optional<DWORD> active = active_processes(job.get());
    if (!active) {
      failure = "cannot query the job";
      break;
    }
    ended = *active == 0;

    // Both a job message and a new sample wake the guard up at once.
    DWORD message = 0;
    ULONG_PTR key = 0;
    OVERLAPPED* unused = nullptr;
    DWORD wait = ended ? 0 : kPeriodMs / 2;
    while (GetQueuedCompletionStatus(port, &message, &key, &unused, wait)) {
      if (key == kJobKey && message == JOB_OBJECT_MSG_JOB_MEMORY_LIMIT) over_job_limit = true;
      wait = 0;
    }

    const uint64_t now = GetTickCount64();
    const bool beat = heartbeat && WaitForSingleObject(heartbeat.get(), 0) == WAIT_OBJECT_0;
    const std::lock_guard lock(shared->mutex);
    if (beat) shared->watch.beat(now);
    reason = over_job_limit ? Reason::job_limit : shared->watch.check(now);
  }

  const DWORD last_error = GetLastError();
  const uint64_t decided = GetTickCount64();
  out.run_ms = decided - start;
  const bool stopping = failure != nullptr || reason != Reason::none;
  bool tree_ended = true;
  if (stopping) {
    tree_ended = kill_tree(job.get(), process.get(), options.unkillable_ms);
    out.abort_ms = GetTickCount64() - decided;
  }
  {
    const std::lock_guard lock(shared->mutex);
    out.minimum = shared->watch.minimum();
  }
  DWORD code = 0;
  if (WaitForSingleObject(process.get(), 1000) == WAIT_OBJECT_0 &&
      GetExitCodeProcess(process.get(), &code)) {
    out.child_exit = code;
  }

  if (!tree_ended) {
    out.result = "kill_failed";
    out.reason = failure != nullptr ? failure : reason_name(reason);
    out.exit_code = kExitKillFailed;
  } else if (failure != nullptr) {
    out.reason = std::string(failure) + " (error " + std::to_string(last_error) + ")";
  } else if (reason != Reason::none) {
    out.result = "aborted";
    out.reason = reason_name(reason);
    out.exit_code = kExitAborted;
  } else if (!out.child_exit) {
    out.reason = "cannot read the exit code of the program";
  } else {
    out.result = "exited";
    out.exit_code = static_cast<int>(code);
  }
  return out;
}

int guard_main(int argc, wchar_t** argv) {
  Options options;
  if (!parse_options(argc, argv, options)) {
    std::fputs(kUsage, stderr);
    return kExitInternal;
  }
  // Leaked on purpose, like Shared. Not inheritable: the log is not for the program.
  const HANDLE log = CreateFileW(options.log.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                 CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (log == INVALID_HANDLE_VALUE) {
    std::fputs("tw-guard: cannot create the log file\n", stderr);
    return kExitInternal;
  }
  // The guard must keep its pace when the test uses every core. The program does not inherit this.
  SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);

  const Limits& limits = options.limits;
  Outcome out;
  try {
    Sensors* sensors = nullptr;
    if (options.sensor_file.empty()) {
      sensors = new SystemSensors(limits.watch_vram);
    } else {
      sensors = new FileSensors(options.sensor_file);
    }
    const Reading first = sensors->read();
    if (!write_line(log, start_line(options, first))) {
      std::fputs("tw-guard: cannot write the log file\n", stderr);
      return kExitInternal;
    }
    const Reason refusal = gate(limits, first);
    if (refusal != Reason::none) {
      out.result = "refused";
      out.reason = reason_name(refusal);
      out.exit_code = kExitRefused;
      out.minimum = first;
    } else {
      out = run(options, sensors, first);
    }
  } catch (const std::exception&) {
    // Leaving run() closed the job, which ended the tree.
    out = Outcome{};
    out.reason = "exception";
  }

  const std::string line = end_line(out, limits.watch_vram);
  if (std::string_view(out.result) != "exited") std::fprintf(stderr, "tw-guard: %s", line.c_str());
  if (!write_line(log, line)) {
    std::fputs("tw-guard: cannot write the log file\n", stderr);
    return kExitInternal;
  }
  return out.exit_code;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  const int code = guard_main(argc, argv);
  // Not a plain return: the sensor thread may be stuck, and must not delay or corrupt the end.
  TerminateProcess(GetCurrentProcess(), static_cast<UINT>(code));
  return code;
}
