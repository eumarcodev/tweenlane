#ifndef TWEENLANE_TOOLS_COMMON_WIN_PROCESS_H
#define TWEENLANE_TOOLS_COMMON_WIN_PROCESS_H

// Windows helpers shared by the tools: command-line quoting, UTF-8 <-> UTF-16 and an owning HANDLE.

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <windows.h>

namespace tw {

// UTF-8 to UTF-16. Returns nothing if the input is not valid UTF-8.
std::optional<std::wstring> utf8_to_wide(std::string_view utf8);

// UTF-16 to UTF-8. Returns nothing if the input has an unpaired surrogate.
std::optional<std::string> wide_to_utf8(std::wstring_view wide);

// Quotes one argument so that CommandLineToArgvW (and the Microsoft C runtime) read back exactly
// the same text. An empty argument becomes "". Only for arguments after the program name.
std::wstring quote_argument(std::wstring_view arg);

// Builds a command line for CreateProcessW: the program path in quotes (a path cannot contain a
// quote, and the first token is parsed without escapes), then each argument quoted.
std::wstring build_command_line(std::wstring_view program, const std::vector<std::wstring>& args);

// Owns a HANDLE and closes it. Move-only. Both nullptr and INVALID_HANDLE_VALUE mean "no handle".
class Handle {
 public:
  Handle() noexcept = default;
  explicit Handle(HANDLE h) noexcept : h_(normalize(h)) {}
  Handle(const Handle&) = delete;
  Handle& operator=(const Handle&) = delete;
  Handle(Handle&& other) noexcept : h_(other.release()) {}
  Handle& operator=(Handle&& other) noexcept {
    if (this != &other) reset(other.release());
    return *this;
  }
  ~Handle() { reset(); }

  HANDLE get() const noexcept { return h_; }
  explicit operator bool() const noexcept { return h_ != nullptr; }

  // Gives up ownership without closing.
  HANDLE release() noexcept {
    HANDLE h = h_;
    h_ = nullptr;
    return h;
  }

  // Closes the current handle, if any, and takes `h`.
  void reset(HANDLE h = nullptr) noexcept {
    h = normalize(h);
    if (h_ != nullptr && h_ != h) CloseHandle(h_);
    h_ = h;
  }

 private:
  static HANDLE normalize(HANDLE h) noexcept { return h == INVALID_HANDLE_VALUE ? nullptr : h; }
  HANDLE h_ = nullptr;
};

}  // namespace tw

#endif  // TWEENLANE_TOOLS_COMMON_WIN_PROCESS_H
