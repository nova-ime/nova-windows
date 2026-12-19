#pragma once

#include <bitset>
#include <string_view>

namespace nova {

// Plugin session property: v1,<IBus modifier>,<scope>,<26-bit
// mask>,<hook>,<legacy flag>. Validate the final flag for v1 compatibility.
struct KeyCapture {
  bool valid = false;
  unsigned modifier = 0;
  unsigned scope = 0;
  std::bitset<26> letters;
  bool hook = false;

  unsigned tsfModifier() const {
    return ((modifier & 4) ? 1u : 0u) | ((modifier & 8) ? 2u : 0u);
  }
  bool captures(unsigned letter) const { return scope == 1 || letters[letter]; }
  int letterCount() const { return static_cast<int>(letters.count()); }
};

inline KeyCapture ParseKeyCapture(std::wstring_view text) {
  if (text.substr(0, 3) != L"v1,")
    return {};
  text.remove_prefix(3);
  unsigned values[5]{};
  const unsigned limits[] = {12, 1, (1u << 26) - 1, 1, 1};
  for (unsigned i = 0; i < 5; ++i) {
    const auto comma = text.find(L',');
    if ((i < 4) != (comma != text.npos))
      return {};
    const auto field = text.substr(0, comma);
    if (field.empty())
      return {};
    for (const wchar_t c : field) {
      if (c < L'0' || c > L'9')
        return {};
      const unsigned digit = static_cast<unsigned>(c - L'0');
      if (values[i] > limits[i] / 10 ||
          (values[i] == limits[i] / 10 && digit > limits[i] % 10))
        return {};
      values[i] = values[i] * 10 + digit;
    }
    if (comma != text.npos)
      text.remove_prefix(comma + 1);
  }
  if (values[0] != 4 && values[0] != 8)
    return {};
  return {true, values[0], values[1], values[2], values[3] != 0};
}

}  // namespace nova
