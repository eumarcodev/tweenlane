#ifndef TWEENLANE_TOOLS_TW_BENCH_BENCH_JSON_H
#define TWEENLANE_TOOLS_TW_BENCH_BENCH_JSON_H

#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>

namespace tw::bench {

// Writes JSON text piece by piece. The caller opens and closes in the right order.
class Json {
 public:
  Json& open(char bracket = '{') {
    separate();
    text_ += bracket;
    first_ = true;
    return *this;
  }
  Json& close(char bracket = '}') {
    text_ += bracket;
    first_ = false;
    return *this;
  }
  Json& key(std::string_view name) {
    separate();
    quote(name);
    text_ += ':';
    first_ = true;  // no comma before the value
    return *this;
  }
  Json& value(std::string_view s) {
    separate();
    quote(s);
    return *this;
  }
  Json& value(const char* s) { return value(std::string_view(s)); }
  Json& value(bool b) { return raw(b ? "true" : "false"); }
  Json& value(double d);  // null if it is not finite
  template <typename T>
    requires(std::is_integral_v<T> && !std::is_same_v<T, bool>)
  Json& value(T n) {
    return raw(std::to_string(n));
  }
  Json& null() { return raw("null"); }
  template <typename T>
  Json& field(std::string_view name, const T& v) {
    return key(name).value(v);
  }
  const std::string& text() const { return text_; }

 private:
  Json& raw(std::string_view s) {
    separate();
    text_ += s;
    return *this;
  }
  void separate() {
    if (!first_) text_ += ',';
    first_ = false;
  }
  void quote(std::string_view s);

  std::string text_;
  bool first_ = true;
};

// Replaces the file with the text, or throws and leaves no file of that name half written.
void write_file(const std::wstring& path, std::string_view text);

// The last part of a path, in UTF-8: what goes into the results, which never hold a full path.
std::string file_name(const std::wstring& path);

}  // namespace tw::bench

#endif  // TWEENLANE_TOOLS_TW_BENCH_BENCH_JSON_H
