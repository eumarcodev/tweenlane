#include "bench_json.h"

#include <cmath>
#include <cstdio>
#include <stdexcept>

#include "win_process.h"

namespace tw::bench {

Json& Json::value(double d) {
  if (!std::isfinite(d)) return null();
  char text[40];
  std::snprintf(text, sizeof(text), "%.17g", d);
  return raw(text);
}

void Json::quote(std::string_view s) {
  text_ += '"';
  for (const char c : s) {
    if (c == '"' || c == '\\') {
      text_ += '\\';
      text_ += c;
    } else if (static_cast<unsigned char>(c) < 0x20) {
      char escape[8];
      std::snprintf(escape, sizeof(escape), "\\u%04x", static_cast<unsigned>(c));
      text_ += escape;
    } else {
      text_ += c;
    }
  }
  text_ += '"';
}

void write_file(const std::wstring& path, std::string_view text) {
  const std::wstring temporary = path + L".tmp";
  bool ok = false;
  {
    const Handle file(CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, nullptr));
    DWORD written = 0;
    ok = file && text.size() <= MAXDWORD &&
         WriteFile(file.get(), text.data(), static_cast<DWORD>(text.size()), &written, nullptr) &&
         written == text.size();
  }
  if (ok) ok = MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
  if (!ok) {
    DeleteFileW(temporary.c_str());
    throw std::runtime_error("cannot write the result file");
  }
}

std::string file_name(const std::wstring& path) {
  const size_t slash = path.find_last_of(L"\\/:");
  return wide_to_utf8(slash == std::wstring::npos ? path : path.substr(slash + 1)).value_or("?");
}

}  // namespace tw::bench
