#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "check.h"
#include "win_process.h"

#include <shellapi.h>  // after windows.h, which win_process.h includes

namespace {

// Parses a command line the way a program started with it would see its arguments.
std::vector<std::wstring> parse(const std::wstring& command_line) {
  int argc = 0;
  wchar_t** argv = CommandLineToArgvW(command_line.c_str(), &argc);
  std::vector<std::wstring> out;
  if (argv == nullptr) return out;
  for (int i = 0; i < argc; ++i) out.emplace_back(argv[i]);
  LocalFree(argv);
  return out;
}

// Builds a command line, parses it back and compares the arguments.
bool round_trips(const std::vector<std::wstring>& args,
                 const wchar_t* program = L"C:\\tools\\app.exe") {
  const std::vector<std::wstring> parsed = parse(tw::build_command_line(program, args));
  if (parsed.size() != args.size() + 1) return false;
  if (parsed[0] != program) return false;
  for (size_t i = 0; i < args.size(); ++i) {
    if (parsed[i + 1] != args[i]) return false;
  }
  return true;
}

void test_quoting() {
  TW_CHECK(tw::quote_argument(L"plain") == L"plain");
  TW_CHECK(tw::quote_argument(L"") == L"\"\"");
  TW_CHECK(tw::quote_argument(L"a b") == L"\"a b\"");

  TW_CHECK(round_trips({}));
  TW_CHECK(round_trips({L"plain"}));
  TW_CHECK(round_trips({L""}));
  TW_CHECK(round_trips({L"", L"", L"x", L""}));
  TW_CHECK(round_trips({L"with space"}));
  TW_CHECK(round_trips({L"tab\there", L"new\nline", L"vtab\vhere"}));
  TW_CHECK(round_trips({L"say \"hi\""}));
  TW_CHECK(round_trips({L"\""}));
  TW_CHECK(round_trips({L"\"\"\""}));
  TW_CHECK(round_trips({L"a\"b"}));
  // Backslashes: only the ones before a quote (or before the closing quote) are special.
  TW_CHECK(round_trips({L"C:\\dir\\file.txt"}));
  TW_CHECK(round_trips({L"C:\\dir with space\\"}));
  TW_CHECK(round_trips({L"C:\\dir with space\\\\"}));
  TW_CHECK(round_trips({L"trailing\\"}));
  TW_CHECK(round_trips({L"trailing\\\\"}));
  TW_CHECK(round_trips({L"\\"}));
  TW_CHECK(round_trips({L"\\\\"}));
  TW_CHECK(round_trips({L"\\\""}));
  TW_CHECK(round_trips({L"\\\\\""}));
  TW_CHECK(round_trips({L"a\\\\\"b c\\"}));
  TW_CHECK(round_trips({L"--flag=value with space", L"\\\\server\\share\\"}));
  // Unicode: accents, CJK, and a character outside the BMP (a surrogate pair).
  TW_CHECK(round_trips({L"caf\u00e9 \u00fcber", L"\u65e5\u672c\u8a9e \u30d5\u30a1\u30a4\u30eb",
                        L"\U0001F600 emoji"}));
  // The program path with spaces.
  TW_CHECK(round_trips({L"x"}, L"C:\\Program Files\\Tweenlane\\tw bench.exe"));
}

void test_utf8() {
  const std::wstring wide = L"caf\u00e9 \u65e5\u672c\u8a9e \U0001F600";
  const std::string utf8 = "caf\xC3\xA9 \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E \xF0\x9F\x98\x80";
  TW_CHECK(tw::wide_to_utf8(wide) == utf8);
  TW_CHECK(tw::utf8_to_wide(utf8) == wide);
  TW_CHECK(tw::utf8_to_wide("").value() == L"");
  TW_CHECK(tw::wide_to_utf8(L"").value() == "");
  // Invalid input is refused, not repaired.
  TW_CHECK(!tw::utf8_to_wide("\xFF\xFE").has_value());
  TW_CHECK(!tw::utf8_to_wide("\xC3").has_value());
  TW_CHECK(!tw::wide_to_utf8(std::wstring(1, static_cast<wchar_t>(0xD800))).has_value());
}

bool is_open(HANDLE h) {
  DWORD flags = 0;
  return GetHandleInformation(h, &flags) != 0;
}

void test_handle() {
  static_assert(!std::is_copy_constructible_v<tw::Handle>);
  static_assert(!std::is_copy_assignable_v<tw::Handle>);
  static_assert(std::is_nothrow_move_constructible_v<tw::Handle>);
  static_assert(std::is_nothrow_move_assignable_v<tw::Handle>);

  TW_CHECK(!tw::Handle());
  TW_CHECK(!tw::Handle(INVALID_HANDLE_VALUE));

  HANDLE raw = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  TW_CHECK(raw != nullptr);
  {
    tw::Handle a(raw);
    TW_CHECK(a.get() == raw);
    TW_CHECK(is_open(raw));

    tw::Handle b(std::move(a));
    TW_CHECK(!a);  // a moved-from handle is empty by contract
    TW_CHECK(b.get() == raw);
    TW_CHECK(is_open(raw));

    tw::Handle c;
    c = std::move(b);
    TW_CHECK(!b);
    TW_CHECK(c.get() == raw);
    TW_CHECK(is_open(raw));
  }
  TW_CHECK(!is_open(raw));  // closed when the owner went out of scope

  // release() gives the handle back without closing it.
  HANDLE raw2 = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  tw::Handle d(raw2);
  TW_CHECK(d.release() == raw2);
  TW_CHECK(!d);
  TW_CHECK(is_open(raw2));
  CloseHandle(raw2);

  // reset() closes the old handle and takes the new one.
  HANDLE first = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  HANDLE second = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  tw::Handle e(first);
  e.reset(second);
  TW_CHECK(!is_open(first));
  TW_CHECK(is_open(second));
  e.reset();
  TW_CHECK(!is_open(second));
}

}  // namespace

int main() {
  test_quoting();
  test_utf8();
  test_handle();
  return TW_CHECK_RESULT();
}
