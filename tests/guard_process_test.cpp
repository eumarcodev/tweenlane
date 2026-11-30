// Runs tw-guard with a small victim program. Usage: guard_process_test CASE TW_GUARD VICTIM
// Works in the current directory. The sensor readings come from a file, so no case depends on the
// memory of the machine, except the one that reads the real counters with every limit at zero.

#include <cstdio>
#include <cwchar>

#include <algorithm>
#include <string>
#include <vector>

#include "check.h"
#include "win_process.h"

namespace {

using Args = std::vector<std::wstring>;

std::wstring guard_path;
std::wstring victim_path;

constexpr DWORD kRefused = 240;
constexpr DWORD kAborted = 241;
constexpr DWORD kInternal = 242;
constexpr DWORD kKillFailed = 243;

constexpr char kPlenty[] = "90000 90000 90000";

double now_ms() {
  LARGE_INTEGER frequency, value;
  QueryPerformanceFrequency(&frequency);
  QueryPerformanceCounter(&value);
  return 1000.0 * static_cast<double>(value.QuadPart) / static_cast<double>(frequency.QuadPart);
}

std::string read_file(const wchar_t* path) {
  const tw::Handle file(CreateFileW(path, GENERIC_READ,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, 0, nullptr));
  char text[4096];
  DWORD size = 0;
  if (!file || !ReadFile(file.get(), text, sizeof(text), &size, nullptr)) return {};
  return std::string(text, size);
}

// Replaces the sensor file in one step. Retried while the guard has it open.
void write_sensors(const std::string& text) {
  {
    const tw::Handle file(CreateFileW(L"sensors.tmp", GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                      FILE_ATTRIBUTE_NORMAL, nullptr));
    DWORD written = 0;
    TW_CHECK(file && WriteFile(file.get(), text.data(), static_cast<DWORD>(text.size()), &written,
                               nullptr));
  }
  BOOL moved = FALSE;
  for (int i = 0; i < 100 && !moved; ++i) {
    moved = MoveFileExW(L"sensors.tmp", L"sensors.txt", MOVEFILE_REPLACE_EXISTING);
    if (!moved) Sleep(1);
  }
  TW_CHECK(moved);
}

tw::Handle start(const std::wstring& program, const Args& args, bool inherit = false) {
  std::wstring command = tw::build_command_line(program, args);
  STARTUPINFOW startup = {};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION info = {};
  if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, inherit, 0, nullptr, nullptr,
                      &startup, &info)) {
    return {};
  }
  CloseHandle(info.hThread);
  return tw::Handle(info.hProcess);
}

// Starts tw-guard with the sensor file and runs the victim with `victim`.
tw::Handle start_guard(const Args& options, const Args& victim, bool inherit = false) {
  DeleteFileW(L"log.jsonl");
  DeleteFileW(L"pids.txt");
  Args args = {L"--log", L"log.jsonl"};
  args.insert(args.end(), options.begin(), options.end());
  args.push_back(L"--");
  args.push_back(victim_path);
  args.insert(args.end(), victim.begin(), victim.end());
  return start(guard_path, args, inherit);
}

const Args kSensorFile = {L"--sensor-file", L"sensors.txt"};

Args with_sensor_file(Args options) {
  options.insert(options.end(), kSensorFile.begin(), kSensorFile.end());
  return options;
}

DWORD wait_exit(const tw::Handle& process) {
  DWORD code = 0xFFFFFFFF;
  if (WaitForSingleObject(process.get(), 15000) != WAIT_OBJECT_0 ||
      !GetExitCodeProcess(process.get(), &code)) {
    return 0xFFFFFFFF;
  }
  return code;
}

// The last line of the log has this result and reason.
bool log_says(const std::string& result, const std::string& reason) {
  const std::string log = read_file(L"log.jsonl");
  if (log.empty() || log.rfind("{\"event\":\"start\"", 0) != 0) return false;
  const size_t end = log.find("{\"event\":\"end\"");
  return end != std::string::npos &&
         log.find("\"result\":\"" + result + "\",\"reason\":\"" + reason + "\"", end) !=
             std::string::npos;
}

struct Tree {
  tw::Handle child;
  tw::Handle grandchild;
};

bool wait_tree(Tree& out) {
  for (int i = 0; i < 1000; ++i) {
    unsigned long child = 0;
    unsigned long grandchild = 0;
    if (sscanf_s(read_file(L"pids.txt").c_str(), "%lu %lu", &child, &grandchild) == 2) {
      out.child.reset(OpenProcess(SYNCHRONIZE, FALSE, child));
      out.grandchild.reset(OpenProcess(SYNCHRONIZE, FALSE, grandchild));
      return out.child && out.grandchild;
    }
    Sleep(10);
  }
  return false;
}

bool both_dead(const Tree& tree, DWORD timeout) {
  const HANDLE handles[] = {tree.child.get(), tree.grandchild.get()};
  const DWORD result = WaitForMultipleObjects(2, handles, TRUE, timeout);
  return result < WAIT_OBJECT_0 + 2;
}

// The contract is 300 ms. A shared CI machine can stall for longer than that, so there (the CI
// variable is set) the bound is 2000 ms. The measured times are printed in both cases.
double abort_bound_ms() { return GetEnvironmentVariableW(L"CI", nullptr, 0) > 0 ? 2000.0 : 300.0; }

void test_abort() {
  const struct {
    const char* sensors;
    const char* reason;
  } kinds[] = {
      {"6143 90000 90000", "committed_low"},
      {"90000 3071 90000", "ram_low"},
      {"90000 90000 1535", "vram_low"},
  };
  double worst = 0;
  for (int i = 0; i < 10; ++i) {
    write_sensors(kPlenty);
    const tw::Handle guard = start_guard(kSensorFile, {L"tree", L"pids.txt"});
    Tree tree;
    if (!wait_tree(tree)) {
      TW_CHECK(!"the victim did not start");
      continue;
    }
    // Every round crosses at another point of the 100 ms period.
    Sleep(150 + 37 * static_cast<DWORD>(i));
    TW_CHECK(WaitForSingleObject(tree.child.get(), 0) == WAIT_TIMEOUT);
    TW_CHECK(WaitForSingleObject(tree.grandchild.get(), 0) == WAIT_TIMEOUT);

    const auto& kind = kinds[i % 3];
    const double crossing = now_ms();
    write_sensors(kind.sensors);
    TW_CHECK(both_dead(tree, 10000));
    const double elapsed = now_ms() - crossing;
    worst = std::max(worst, elapsed);
    std::printf("round %d, %s: both dead %.1f ms after the crossing\n", i + 1, kind.reason,
                elapsed);
    TW_CHECK(elapsed <= abort_bound_ms());
    TW_CHECK(wait_exit(guard) == kAborted);
    TW_CHECK(log_says("aborted", kind.reason));
  }
  std::printf("worst of 10: %.1f ms (bound %.0f ms)\n", worst, abort_bound_ms());
}

void test_refused() {
  const struct {
    const char* sensors;
    const char* reason;
  } kinds[] = {
      {"12287 90000 90000", "committed_low"},  {"90000 8191 90000", "ram_low"},
      {"90000 90000 4095", "vram_low"},        {"x 90000 90000", "committed_unreadable"},
      {"90000 x 90000", "ram_unreadable"},     {"90000 90000 x", "vram_unreadable"},
      {"90000 90000", "vram_unreadable"},      {"", "committed_unreadable"},
      {"90000 -5 90000", "ram_unreadable"},
  };
  for (const auto& kind : kinds) {
    write_sensors(kind.sensors);
    TW_CHECK(wait_exit(start_guard(kSensorFile, {L"arguments", L"pids.txt"})) == kRefused);
    TW_CHECK(log_says("refused", kind.reason));
    TW_CHECK(GetFileAttributesW(L"pids.txt") == INVALID_FILE_ATTRIBUTES);  // the victim never ran
  }
  // The same check sees a victim that does run, with the readings exactly at the gate.
  write_sensors("12288 8192 4096");
  TW_CHECK(wait_exit(start_guard(kSensorFile, {L"arguments", L"pids.txt"})) == 0);
  TW_CHECK(GetFileAttributesW(L"pids.txt") != INVALID_FILE_ATTRIBUTES);

  DeleteFileW(L"sensors.txt");
  TW_CHECK(wait_exit(start_guard(kSensorFile, {L"exit", L"0"})) == kRefused);
  TW_CHECK(log_says("refused", "committed_unreadable"));

  // An option replaces the limit. From the file: with the real counters, too little free committed
  // memory would be the reason instead.
  write_sensors(kPlenty);
  TW_CHECK(wait_exit(start_guard(with_sensor_file({L"--no-vram", L"--start-ram", L"90001"}),
                                 {L"exit", L"0"})) == kRefused);
  TW_CHECK(log_says("refused", "ram_low"));
}

void test_unreadable() {
  write_sensors(kPlenty);
  tw::Handle guard = start_guard(kSensorFile, {L"tree", L"pids.txt"});
  Tree tree;
  TW_CHECK(wait_tree(tree));
  const double lost = now_ms();
  write_sensors("90000 x 90000");
  TW_CHECK(both_dead(tree, 10000));
  // Not before the 500 ms, minus one period: the last good reading may be that old.
  TW_CHECK(now_ms() - lost >= 350);
  TW_CHECK(wait_exit(guard) == kAborted);
  TW_CHECK(log_says("aborted", "ram_unreadable"));

  // Without VRAM a lost VRAM sensor changes nothing.
  write_sensors("90000 90000 x");
  guard = start_guard(with_sensor_file({L"--no-vram", L"--hang", L"5000"}),
                      {L"beat", L"1000", L"exit"});
  TW_CHECK(wait_exit(guard) == 0);
  TW_CHECK(log_says("exited", "none"));
}

void test_job_limit() {
  write_sensors(kPlenty);
  for (const wchar_t* victim : {L"allocate", L"allocate_exit"}) {
    const double begin = now_ms();
    TW_CHECK(wait_exit(start_guard(with_sensor_file({L"--job", L"128"}), {victim})) == kAborted);
    TW_CHECK(now_ms() - begin < 10000);
    TW_CHECK(log_says("aborted", "job_limit"));
  }
  // The same victim fits in a larger limit.
  TW_CHECK(wait_exit(start_guard(with_sensor_file({L"--job", L"400"}), {L"allocate"})) == 0);
  TW_CHECK(log_says("exited", "none"));
}

void test_hang() {
  write_sensors(kPlenty);
  const Args options = with_sensor_file({L"--hang", L"1000"});
  // Beats for longer than the hang time, then goes silent.
  double begin = now_ms();
  TW_CHECK(wait_exit(start_guard(options, {L"beat", L"2000", L"stay"})) == kAborted);
  TW_CHECK(now_ms() - begin >= 2900);
  TW_CHECK(log_says("aborted", "hang"));

  // Never beats.
  begin = now_ms();
  TW_CHECK(wait_exit(start_guard(options, {L"wait"})) == kAborted);
  TW_CHECK(now_ms() - begin < 10000);
  TW_CHECK(log_says("aborted", "hang"));

  TW_CHECK(wait_exit(start_guard(options, {L"beat", L"1500", L"exit"})) == 0);
  TW_CHECK(log_says("exited", "none"));
}

void test_kill_failed() {
  write_sensors(kPlenty);
  tw::Handle guard =
      start_guard(with_sensor_file({L"--test-unkillable", L"400"}), {L"tree", L"pids.txt"});
  Tree tree;
  TW_CHECK(wait_tree(tree));
  const double crossing = now_ms();
  write_sensors("90000 90000 1535");
  TW_CHECK(wait_exit(guard) == kKillFailed);
  TW_CHECK(now_ms() - crossing >= 400);
  TW_CHECK(log_says("kill_failed", "vram_low"));
  TW_CHECK(both_dead(tree, 5000));  // the end of the guard closes the job

  write_sensors(kPlenty);
  TW_CHECK(wait_exit(start_guard(with_sensor_file({L"--test-unkillable", L"400", L"--hang", L"500"}),
                                 {L"wait"})) == kKillFailed);
  TW_CHECK(log_says("kill_failed", "hang"));

  // A tree that does end is aborted, and one that ends by itself is not touched.
  TW_CHECK(wait_exit(start_guard(with_sensor_file({L"--hang", L"500"}), {L"wait"})) == kAborted);
  TW_CHECK(log_says("aborted", "hang"));
  TW_CHECK(wait_exit(start_guard(with_sensor_file({L"--test-unkillable", L"400"}),
                                 {L"exit", L"3"})) == 3);
  TW_CHECK(log_says("exited", "none"));
}

void test_guard_killed() {
  write_sensors(kPlenty);
  const tw::Handle guard = start_guard(kSensorFile, {L"tree", L"pids.txt"});
  Tree tree;
  TW_CHECK(wait_tree(tree));
  TW_CHECK(WaitForSingleObject(tree.child.get(), 0) == WAIT_TIMEOUT);
  TW_CHECK(WaitForSingleObject(tree.grandchild.get(), 0) == WAIT_TIMEOUT);
  TerminateProcess(guard.get(), 1);
  TW_CHECK(both_dead(tree, 5000));
}

void test_exit_code() {
  write_sensors(kPlenty);
  // 241 is the guard's own code for "aborted": the log tells the two apart.
  for (const wchar_t* code : {L"0", L"7", L"241", L"3221225477"}) {
    TW_CHECK(wait_exit(start_guard(kSensorFile, {L"exit", code})) == wcstoul(code, nullptr, 10));
    TW_CHECK(log_says("exited", "none"));
  }

  // The real counters, with every limit at zero.
  const Args real = {L"--no-vram",         L"--start-committed", L"0", L"--abort-committed", L"0",
                     L"--start-ram", L"0", L"--abort-ram",       L"0"};
  TW_CHECK(wait_exit(start_guard(real, {L"exit", L"9"})) == 9);
  TW_CHECK(log_says("exited", "none"));
  TW_CHECK(read_file(L"log.jsonl").find("\"sensors\":\"system\"") != std::string::npos);

  // Internal errors: no such program, no log, bad options.
  TW_CHECK(wait_exit(start(guard_path, {L"--log", L"log.jsonl", L"--sensor-file", L"sensors.txt",
                                        L"--", L"no-such-program.exe"})) == kInternal);
  TW_CHECK(read_file(L"log.jsonl").find("\"result\":\"error\"") != std::string::npos);
  const Args bad[] = {
      {L"--log", L"no-such-dir\\log", L"--", victim_path, L"exit", L"0"},
      {L"--", victim_path, L"exit", L"0"},
      {L"--log", L"log.jsonl", L"--"},
      {L"--log", L"log.jsonl", L"--typo", L"1", L"--", victim_path, L"exit", L"0"},
      {L"--log", L"log.jsonl", L"--job", L"-1", L"--", victim_path, L"exit", L"0"},
      {L"--log", L"log.jsonl", L"--job", L"0", L"--", victim_path, L"exit", L"0"},
  };
  for (const Args& args : bad) TW_CHECK(wait_exit(start(guard_path, args)) == kInternal);

  // The guard inherits a handle from us. The victim must not.
  SECURITY_ATTRIBUTES inherit = {sizeof(inherit), nullptr, TRUE};
  const tw::Handle event(CreateEventW(&inherit, TRUE, FALSE, nullptr));
  const std::wstring value = std::to_wstring(reinterpret_cast<uintptr_t>(event.get()));
  TW_CHECK(wait_exit(start_guard(kSensorFile, {L"signal", value}, true)) == 0);
  TW_CHECK(WaitForSingleObject(event.get(), 0) == WAIT_TIMEOUT);
  // The same victim does reach it when it inherits the handle.
  TW_CHECK(wait_exit(start(victim_path, {L"signal", value}, true)) == 0);
  TW_CHECK(WaitForSingleObject(event.get(), 0) == WAIT_OBJECT_0);
}

void test_arguments() {
  write_sensors(kPlenty);
  const Args tricky = {L"with space", L"say \"hi\"", L"",          L"C:\\dir with space\\",
                       L"a\\\"b",     L"--log",      L"caf\u00e9", L"--"};
  Args victim = {L"arguments", L"pids.txt"};
  victim.insert(victim.end(), tricky.begin(), tricky.end());
  TW_CHECK(wait_exit(start_guard(kSensorFile, victim)) == 0);
  std::string expected;
  for (const std::wstring& arg : tricky) expected += tw::wide_to_utf8(arg).value() + "\n";
  TW_CHECK(read_file(L"pids.txt") == expected);
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc != 4) return 2;
  const std::wstring name = argv[1];
  guard_path = argv[2];
  victim_path = argv[3];

  // Whatever happens to this test, nothing it started outlives it.
  const HANDLE job = CreateJobObjectW(nullptr, nullptr);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) ||
      !AssignProcessToJobObject(job, GetCurrentProcess())) {
    return 2;
  }

  const struct {
    const wchar_t* name;
    void (*run)();
  } cases[] = {
      {L"abort", test_abort},           {L"refused", test_refused},
      {L"unreadable", test_unreadable}, {L"job_limit", test_job_limit},
      {L"hang", test_hang},             {L"guard_killed", test_guard_killed},
      {L"exit_code", test_exit_code},   {L"arguments", test_arguments},
      {L"kill_failed", test_kill_failed},
  };
  for (const auto& test : cases) {
    if (name != test.name) continue;
    test.run();
    return TW_CHECK_RESULT();
  }
  return 2;
}
