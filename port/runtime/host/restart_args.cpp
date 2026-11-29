#include "restart_args.h"

#include <cwctype>
#include <filesystem>

namespace source_port::restart_args {
namespace {

struct Token {
  std::wstring raw;     // as written, quotes included
  std::wstring value;   // as the program reads it
};

// Windows command-line rules (CommandLineToArgvW): whitespace separates, a double quote toggles
// quoting, 2n backslashes before a quote are n backslashes, 2n+1 are n and a literal quote.
std::vector<Token> split(const std::wstring& s) {
  std::vector<Token> out;
  size_t i = 0;
  while (i < s.size()) {
    while (i < s.size() && (s[i] == L' ' || s[i] == L'\t')) ++i;
    if (i >= s.size()) break;
    const size_t start = i;
    Token t;
    bool quoted = false;
    while (i < s.size() && (quoted || (s[i] != L' ' && s[i] != L'\t'))) {
      if (s[i] == L'\\') {
        size_t n = 0;
        while (i < s.size() && s[i] == L'\\') { ++n; ++i; }
        if (i < s.size() && s[i] == L'"') {
          t.value.append(n / 2, L'\\');
          if (n % 2) { t.value += L'"'; ++i; }
        } else {
          t.value.append(n, L'\\');
        }
      } else if (s[i] == L'"') {
        quoted = !quoted;
        ++i;
      } else {
        t.value += s[i++];
      }
    }
    t.raw = s.substr(start, i - start);
    out.push_back(std::move(t));
  }
  return out;
}

std::wstring normal(const std::wstring& p, const std::wstring& base) {
  std::wstring text = p;
  for (auto& c : text) if (c == L'/') c = L'\\';
  std::filesystem::path path(text);
  if (path.is_relative() && !base.empty()) path = std::filesystem::path(base) / path;
  std::wstring out = path.lexically_normal().wstring();
  for (auto& c : out) c = (wchar_t)std::towlower(c);
  while (out.size() > 3 && out.back() == L'\\') out.pop_back();
  return out;
}

}  // namespace

bool same_path(const std::wstring& a, const std::wstring& b, const std::wstring& base) {
  if (a.empty() || b.empty()) return false;
  return normal(a, base) == normal(b, base);
}

std::wstring without_pairs(const std::wstring& command_line, const std::vector<Pair>& without,
                           const std::wstring& base) {
  const std::vector<Token> tokens = split(command_line);
  std::wstring out;
  for (size_t i = 0; i < tokens.size(); ++i) {
    bool drop = false;
    if (i > 0 && i + 1 < tokens.size()) {
      for (const auto& pair : without) {
        if (tokens[i].value == pair.first && same_path(tokens[i + 1].value, pair.second, base)) {
          drop = true;
          break;
        }
      }
    }
    if (drop) { ++i; continue; }
    if (!out.empty()) out += L' ';
    out += tokens[i].raw;
  }
  return out;
}

}  // namespace source_port::restart_args
