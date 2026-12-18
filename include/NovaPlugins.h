#pragma once
// 插件（nova-macos docs/plugins.md）：读
// manifest、校验、列出、装进用户目录。插件只是数据：双拼方案（keys.tsv）、
// 辅助码（codes.tsv）。内置插件在
// <安装目录>\data\plugins\<id>\，用户插件在用户目录的 plugins\<id>\，id
// 相同时用户的优先。
//
// 移植自 Mac 版 sources/NovaPlugins.swift，校验规则和报错文字一样；nova-macos
// 的 scripts/novaplugin.py （nova-plugins 仓库的 CI
// 用）也是同一套规则，改一边要改另外两边。nova/tests/plugins/run.sh
// 拿同一批插件 分别跑 Python 和这里的校验，比对结果。
//
// 只用标准库（头文件里全是 inline），不带 Windows
// 头：设置窗口（WeaselDeployer）、服务（RimeWithWeasel，
// 解析选中双拼插件的文件夹）都用它，Mac 上也能单独编译测试：
//   clang++ -std=c++17 nova/tests/plugins/novaplugin_check.cpp -Iinclude
// 字符串一律 UTF-8。
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include "NovaVersion.h"

namespace nova_plugins {

namespace fs = std::filesystem;

// min_nova 和它比。可通过编译宏 NOVA_APP_VERSION 覆盖，发版时与 novaplugin.py
// 的 NOVA_VERSION 保持一致。
inline constexpr const char* kFallbackNovaVersion = "1.0.6.3";

inline constexpr bool is_valid_nova_version(const char* raw) {
  if (!raw || raw[0] == '\0')
    return false;
  bool expect_digit = true;
  for (const char* p = raw; *p != '\0'; ++p) {
    if (*p >= '0' && *p <= '9') {
      expect_digit = false;
    } else if (*p == '.' && !expect_digit) {
      expect_digit = true;
    } else {
      return false;
    }
  }
  return !expect_digit;
}

inline constexpr const char* resolve_nova_version(const char* raw) {
  return is_valid_nova_version(raw) ? raw : kFallbackNovaVersion;
}

#ifdef NOVA_APP_VERSION
inline constexpr const char* kRawNovaVersion = NOVA_APP_VERSION;
#else
inline constexpr const char* kRawNovaVersion = kFallbackNovaVersion;
#endif

#ifdef NOVA_STRICT_APP_VERSION
static_assert(is_valid_nova_version(kRawNovaVersion),
              "NOVA_APP_VERSION must be a valid numeric version (e.g. 1.0.6)");
#endif

inline constexpr const char* kNovaVersion =
    resolve_nova_version(kRawNovaVersion);

// MARK: - 字符串小工具

inline bool is_space(char c) {
  return c == ' ' || c == '\t';
}

inline std::string trim(const std::string& s) {
  size_t a = 0, b = s.size();
  while (a < b && is_space(s[a]))
    ++a;
  while (b > a && is_space(s[b - 1]))
    --b;
  return s.substr(a, b - a);
}

inline bool starts_with(const std::string& s, const std::string& p) {
  return s.size() >= p.size() && s.compare(0, p.size(), p) == 0;
}

inline bool ends_with(const std::string& s, const std::string& p) {
  return s.size() >= p.size() &&
         s.compare(s.size() - p.size(), p.size(), p) == 0;
}

inline std::vector<std::string> split(const std::string& s, char sep) {
  std::vector<std::string> out;
  size_t start = 0;
  for (;;) {
    const size_t at = s.find(sep, start);
    if (at == std::string::npos) {
      out.push_back(s.substr(start));
      return out;
    }
    out.push_back(s.substr(start, at - start));
    start = at + 1;
  }
}

inline std::string join(const std::vector<std::string>& parts,
                        const std::string& sep) {
  std::string out;
  for (size_t i = 0; i < parts.size(); ++i) {
    if (i)
      out += sep;
    out += parts[i];
  }
  return out;
}

inline std::string lower(std::string s) {
  for (auto& c : s)
    if (c >= 'A' && c <= 'Z')
      c = char(c - 'A' + 'a');
  return s;
}

// 严格的 UTF-8 校验（和 Swift 的 String(data:encoding:.utf8)
// 一样：超长编码、代理区、超过 U+10FFFF 都不算）。
inline bool valid_utf8(const std::string& s) {
  const auto* p = reinterpret_cast<const unsigned char*>(s.data());
  const auto* end = p + s.size();
  while (p < end) {
    const unsigned c = *p;
    if (c < 0x80) {
      ++p;
      continue;
    }
    int n;
    uint32_t v;
    if (c >= 0xC2 && c <= 0xDF) {
      n = 1;
      v = c & 0x1F;
    } else if (c >= 0xE0 && c <= 0xEF) {
      n = 2;
      v = c & 0x0F;
    } else if (c >= 0xF0 && c <= 0xF4) {
      n = 3;
      v = c & 0x07;
    } else {
      return false;
    }
    if (end - p <= n)
      return false;
    for (int i = 1; i <= n; ++i) {
      if ((p[i] & 0xC0) != 0x80)
        return false;
      v = (v << 6) | (p[i] & 0x3F);
    }
    if ((n == 2 && v < 0x800) || (n == 3 && (v < 0x10000 || v > 0x10FFFF)) ||
        (v >= 0xD800 && v <= 0xDFFF))
      return false;
    p += n + 1;
  }
  return true;
}

// 解码成码位。坏字节当成 U+FFFD（和 Swift 的 String(decoding:as:)
// 一样，只用在已经是 UTF-8 的数据上）。
inline std::vector<uint32_t> scalars(const char* begin, const char* end) {
  std::vector<uint32_t> out;
  const auto* p = reinterpret_cast<const unsigned char*>(begin);
  const auto* e = reinterpret_cast<const unsigned char*>(end);
  while (p < e) {
    const unsigned c = *p;
    int n = 0;
    uint32_t v = c;
    if (c >= 0xF0 && c <= 0xF4) {
      n = 3;
      v = c & 0x07;
    } else if (c >= 0xE0) {
      n = 2;
      v = c & 0x0F;
    } else if (c >= 0xC2 && c <= 0xDF) {
      n = 1;
      v = c & 0x1F;
    } else if (c >= 0x80) {
      out.push_back(0xFFFD);
      ++p;
      continue;
    }
    if (e - p <= n && n > 0) {
      out.push_back(0xFFFD);
      ++p;
      continue;
    }
    bool ok = true;
    for (int i = 1; i <= n; ++i) {
      if ((p[i] & 0xC0) != 0x80) {
        ok = false;
        break;
      }
      v = (v << 6) | (p[i] & 0x3F);
    }
    if (!ok) {
      out.push_back(0xFFFD);
      ++p;
      continue;
    }
    out.push_back(v);
    p += n + 1;
  }
  return out;
}

inline std::vector<uint32_t> scalars(const std::string& s) {
  return scalars(s.data(), s.data() + s.size());
}

inline bool is_non_ascii_whitespace(uint32_t v) {
  return v == 0x0085 || v == 0x00A0 || v == 0x1680 ||
         (v >= 0x2000 && v <= 0x200A) || v == 0x2028 || v == 0x2029 ||
         v == 0x202F || v == 0x205F || v == 0x3000;
}

inline bool has_non_ascii_whitespace(const std::string& s) {
  for (uint32_t v : scalars(s))
    if (is_non_ascii_whitespace(v))
      return true;
  return false;
}

inline std::string encode(uint32_t v) {
  std::string out;
  if (v < 0x80) {
    out += char(v);
  } else if (v < 0x800) {
    out += char(0xC0 | (v >> 6));
    out += char(0x80 | (v & 0x3F));
  } else if (v < 0x10000) {
    out += char(0xE0 | (v >> 12));
    out += char(0x80 | ((v >> 6) & 0x3F));
    out += char(0x80 | (v & 0x3F));
  } else {
    out += char(0xF0 | (v >> 18));
    out += char(0x80 | ((v >> 12) & 0x3F));
    out += char(0x80 | ((v >> 6) & 0x3F));
    out += char(0x80 | (v & 0x3F));
  }
  return out;
}

inline bool read_file(const fs::path& path, std::string* out) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    return false;
  out->assign(std::istreambuf_iterator<char>(in),
              std::istreambuf_iterator<char>());
  return !in.bad();
}

inline bool write_file(const fs::path& path, const std::string& data) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out)
    return false;
  out.write(data.data(), (std::streamsize)data.size());
  return bool(out);
}

inline std::string u8name(const fs::path& p) {
  return p.filename().u8string();
}

// MARK: - SHA-256

class Sha256Hasher {
 public:
  void update(const void* data, size_t len) {
    const auto* p = static_cast<const unsigned char*>(data);
    total_ += len;
    while (len > 0) {
      if (buf_len_ == 0 && len >= 64) {
        compress(p);
        p += 64;
        len -= 64;
      } else {
        const size_t take = (std::min)(len, 64 - buf_len_);
        std::memcpy(buf_ + buf_len_, p, take);
        buf_len_ += take;
        p += take;
        len -= take;
        if (buf_len_ == 64) {
          compress(buf_);
          buf_len_ = 0;
        }
      }
    }
  }

  std::string final_hex() {
    const uint64_t bits = total_ * 8;
    unsigned char pad = 0x80;
    update(&pad, 1);
    unsigned char zero = 0;
    while (buf_len_ != 56)
      update(&zero, 1);
    unsigned char len_be[8];
    for (int i = 0; i < 8; ++i)
      len_be[i] = static_cast<unsigned char>((bits >> ((7 - i) * 8)) & 0xFF);
    update(len_be, 8);
    static const char* hex = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (uint32_t v : h_)
      for (int i = 28; i >= 0; i -= 4)
        out += hex[(v >> i) & 0xF];
    return out;
  }

 private:
  static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

  void compress(const unsigned char* b) {
    static const uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
        0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
        0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
        0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
        0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
        0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
        0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
        0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
        0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t w[64];
    for (int i = 0; i < 16; ++i)
      w[i] = (uint32_t(b[4 * i]) << 24) | (uint32_t(b[4 * i + 1]) << 16) |
             (uint32_t(b[4 * i + 2]) << 8) | uint32_t(b[4 * i + 3]);
    for (int i = 16; i < 64; ++i) {
      const uint32_t s0 =
          rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
      const uint32_t s1 =
          rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h_[0], bb = h_[1], c = h_[2], d = h_[3], e = h_[4], f = h_[5],
             g = h_[6], hh = h_[7];
    for (int i = 0; i < 64; ++i) {
      const uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
      const uint32_t ch = (e & f) ^ (~e & g);
      const uint32_t t1 = hh + S1 + ch + k[i] + w[i];
      const uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
      const uint32_t mj = (a & bb) ^ (a & c) ^ (bb & c);
      const uint32_t t2 = S0 + mj;
      hh = g;
      g = f;
      f = e;
      e = d + t1;
      d = c;
      c = bb;
      bb = a;
      a = t1 + t2;
    }
    h_[0] += a;
    h_[1] += bb;
    h_[2] += c;
    h_[3] += d;
    h_[4] += e;
    h_[5] += f;
    h_[6] += g;
    h_[7] += hh;
  }

  uint32_t h_[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                    0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  unsigned char buf_[64] = {};
  size_t buf_len_ = 0;
  uint64_t total_ = 0;
};

inline std::string sha256(const std::string& data) {
  Sha256Hasher h;
  h.update(data.data(), data.size());
  return h.final_hex();
}

// 64 KB 流式 SHA-256（同时可选返回文件前 4 字节魔数与总字节数），避免把
// 数百 MB 模型整份读进内存。
inline bool sha256_file(const fs::path& p,
                        std::string* hex_out,
                        std::string* head4_out = nullptr,
                        int64_t* size_out = nullptr) {
  std::ifstream in(p, std::ios::binary);
  if (!in)
    return false;
  Sha256Hasher h;
  char buf[65536];
  int64_t total = 0;
  std::string head;
  while (in) {
    in.read(buf, sizeof(buf));
    const std::streamsize n = in.gcount();
    if (n > 0) {
      if (head.size() < 4) {
        const size_t need = (std::min)(size_t(4 - head.size()), size_t(n));
        head.append(buf, need);
      }
      h.update(buf, static_cast<size_t>(n));
      total += n;
    }
  }
  if (!in.eof())
    return false;
  if (hex_out)
    *hex_out = h.final_hex();
  if (head4_out)
    *head4_out = head;
  if (size_out)
    *size_out = total;
  return true;
}

// MARK: - manifest.yaml

// manifest.yaml 只用 YAML 的一个子集：顶层「键: 值」，值可以是标量、[a, b] 或
// {a: b}； 「键:」后面没有值时，下一层缩进两个空格，是「名: 值」的映射或「-
// 项」的列表。# 后面是注释。
struct Manifest {
  std::map<std::string, std::string> scalars;
  std::map<std::string, std::vector<std::string>> lists;
  std::map<std::string, std::map<std::string, std::string>> maps;
  std::map<std::string, std::vector<std::string>> map_keys;
  std::vector<std::string> keys;

  const std::string* get(const std::string& key) const {
    auto it = scalars.find(key);
    return it == scalars.end() ? nullptr : &it->second;
  }
  std::string str(const std::string& key,
                  const std::string& fallback = "") const {
    const auto* v = get(key);
    return v ? *v : fallback;
  }
  bool has(const std::string& key) const {
    return std::find(keys.begin(), keys.end(), key) != keys.end();
  }
};

namespace detail {

inline std::string strip_comment(const std::string& line) {
  std::string out;
  char quote = 0;
  char previous = ' ';
  for (char c : line) {
    if (quote) {
      if (c == quote)
        quote = 0;
    } else if (c == '"' || c == '\'') {
      quote = c;
    } else if (c == '#' && (previous == ' ' || previous == '\t')) {
      break;
    }
    out += c;
    previous = c;
  }
  while (!out.empty() && is_space(out.back()))
    out.pop_back();
  return out;
}

inline std::string scalar(const std::string& s) {
  const std::string t = trim(s);
  if (t.size() >= 2 && t.front() == t.back() &&
      (t.front() == '"' || t.front() == '\''))
    return t.substr(1, t.size() - 2);
  return t;
}

enum class FlowKind { kScalar, kList, kMap, kBad };

inline std::vector<std::string> split_flow_items(const std::string& s) {
  std::vector<std::string> out;
  std::string buf;
  char quote = 0;
  for (char c : s) {
    if (quote) {
      if (c == quote)
        quote = 0;
      buf += c;
    } else if (c == '"' || c == '\'') {
      quote = c;
      buf += c;
    } else if (c == ',') {
      out.push_back(buf);
      buf.clear();
    } else {
      buf += c;
    }
  }
  out.push_back(buf);
  return out;
}

inline FlowKind flow(const std::string& s,
                     std::string* sc,
                     std::vector<std::string>* list,
                     std::map<std::string, std::string>* map) {
  const std::string t = trim(s);
  if (starts_with(t, "[") && ends_with(t, "]") && t.size() >= 2) {
    const std::string inner = trim(t.substr(1, t.size() - 2));
    list->clear();
    if (!inner.empty())
      for (const auto& part : split_flow_items(inner))
        list->push_back(scalar(part));
    return FlowKind::kList;
  }
  if (starts_with(t, "{") && ends_with(t, "}") && t.size() >= 2) {
    const std::string inner = trim(t.substr(1, t.size() - 2));
    map->clear();
    if (!inner.empty()) {
      for (const auto& part : split_flow_items(inner)) {
        const size_t colon = part.find(':');
        if (colon == std::string::npos)
          return FlowKind::kBad;
        (*map)[scalar(part.substr(0, colon))] = scalar(part.substr(colon + 1));
      }
    }
    return FlowKind::kMap;
  }
  *sc = scalar(t);
  return FlowKind::kScalar;
}

inline std::optional<std::map<std::string, std::string>> inline_map(
    const std::string& s) {
  std::string sc;
  std::vector<std::string> list;
  std::map<std::string, std::string> map;
  if (flow(s, &sc, &list, &map) == FlowKind::kMap)
    return map;
  return std::nullopt;
}

inline std::optional<double> parse_finite_number(const std::string& s) {
  if (s.empty())
    return std::nullopt;
  size_t i = 0;
  if (s[i] == '-')
    ++i;
  if (i >= s.size() || s[i] < '0' || s[i] > '9')
    return std::nullopt;
  while (i < s.size() && s[i] >= '0' && s[i] <= '9')
    ++i;
  if (i < s.size()) {
    if (s[i] != '.')
      return std::nullopt;
    ++i;
    if (i >= s.size() || s[i] < '0' || s[i] > '9')
      return std::nullopt;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9')
      ++i;
  }
  if (i != s.size())
    return std::nullopt;
  try {
    return std::stod(s);
  } catch (...) {
    return std::nullopt;
  }
}

}  // namespace detail

inline Manifest parse_manifest(const std::string& input,
                               std::vector<std::string>* errors) {
  Manifest m;
  const size_t bom_offset = starts_with(input, "\xEF\xBB\xBF") ? 3 : 0;
  std::string text;
  for (size_t i = bom_offset; i < input.size(); ++i)
    if (input[i] != '\r')
      text += input[i];
  std::optional<std::string> parent;
  std::set<std::string> pending;  // 「键:」后面还没有内容的
  const auto lines = split(text, '\n');
  for (size_t index = 0; index < lines.size(); ++index) {
    const std::string n = std::to_string(index + 1);
    const std::string line = detail::strip_comment(lines[index]);
    if (trim(line).empty())
      continue;
    if (has_non_ascii_whitespace(line))
      errors->push_back(u8"manifest.yaml 第 " + n +
                        u8" 行：不能包含非 ASCII 空白字符");
    size_t lead = 0;
    bool tab = false;
    while (lead < line.size() && is_space(line[lead])) {
      if (line[lead] == '\t')
        tab = true;
      ++lead;
    }
    if (tab) {
      errors->push_back(u8"manifest.yaml 第 " + n + u8" 行：缩进不能用 Tab");
      continue;
    }
    const std::string body = trim(line);
    if (lead == 0) {
      const size_t colon = body.find(':');
      if (colon == std::string::npos || trim(body.substr(0, colon)).empty()) {
        errors->push_back(u8"manifest.yaml 第 " + n + u8" 行：应为「键: 值」");
        parent.reset();
        continue;
      }
      const std::string key = detail::scalar(body.substr(0, colon));
      const std::string value = body.substr(colon + 1);
      if (m.has(key))
        errors->push_back(u8"manifest.yaml 第 " + n + u8" 行：" + key +
                          u8" 重复");
      m.keys.push_back(key);
      if (trim(value).empty()) {
        parent = key;
        pending.insert(key);
        continue;
      }
      parent.reset();
      std::string sc;
      std::vector<std::string> list;
      std::map<std::string, std::string> map;
      switch (detail::flow(value, &sc, &list, &map)) {
        case detail::FlowKind::kScalar:
          m.scalars[key] = sc;
          break;
        case detail::FlowKind::kList:
          m.lists[key] = list;
          break;
        case detail::FlowKind::kMap:
          m.maps[key] = map;
          break;
        case detail::FlowKind::kBad:
          errors->push_back(u8"manifest.yaml 第 " + n + u8" 行：看不懂 " +
                            value);
          break;
      }
      continue;
    }
    if (lead != 2 || !parent) {
      errors->push_back(u8"manifest.yaml 第 " + n +
                        u8" 行：缩进只能是 0 或 2 个空格，且要跟在「键:」后面");
      continue;
    }
    const std::string& p = *parent;
    if (body == "-" || starts_with(body, "- ")) {
      if (pending.erase(p))
        m.lists[p] = {};
      auto it = m.lists.find(p);
      if (it == m.lists.end()) {
        errors->push_back(u8"manifest.yaml 第 " + n + u8" 行：" + p +
                          u8" 下混了列表和映射");
        continue;
      }
      it->second.push_back(detail::scalar(body.substr(1)));
      continue;
    }
    const size_t colon = body.find(':');
    if (colon == std::string::npos || trim(body.substr(0, colon)).empty()) {
      errors->push_back(u8"manifest.yaml 第 " + n + u8" 行：应为「键: 值」");
      continue;
    }
    if (pending.erase(p)) {
      m.maps[p] = {};
      m.map_keys[p] = {};
    }
    auto it = m.maps.find(p);
    if (it == m.maps.end()) {
      errors->push_back(u8"manifest.yaml 第 " + n + u8" 行：" + p +
                        u8" 下混了列表和映射");
      continue;
    }
    // 映射的值原样记成字符串（keymap 里的 {zh: v} 只给键位图用，这里不展开）。
    const std::string sub_key = detail::scalar(body.substr(0, colon));
    if (!it->second.count(sub_key))
      m.map_keys[p].push_back(sub_key);
    it->second[sub_key] = detail::scalar(body.substr(colon + 1));
  }
  for (const auto& key : pending)
    m.scalars[key] = "";
  return m;
}

// MARK: - 校验

// 词条表里每个字出现的次数（辅助码覆盖率按它算）和按词频加权的次数（列缺码的常用字）。
struct BaseChars {
  std::unordered_map<uint32_t, long long> occurrences;
  std::unordered_map<uint32_t, long long> frequency;

  // nova_wx.base.txt：词\t音节连写\t词频。
  explicit BaseChars(const std::string& base) {
    const char* bytes = base.data();
    const size_t total = base.size();
    size_t start = 0;
    while (start < total) {
      size_t end = start;
      while (end < total && bytes[end] != '\n')
        ++end;
      size_t tab = start;
      while (tab < end && bytes[tab] != '\t')
        ++tab;
      size_t weight_start = end;
      while (weight_start > tab && bytes[weight_start - 1] != '\t')
        --weight_start;
      long long weight = 0;
      for (size_t i = weight_start;
           i < end && bytes[i] >= '0' && bytes[i] <= '9'; ++i)
        weight = weight * 10 + (bytes[i] - '0');
      for (uint32_t s : scalars(bytes + start, bytes + tab)) {
        if (s == 0xB7)
          continue;
        occurrences[s] += 1;
        frequency[s] += weight;
      }
      start = end + 1;
    }
  }
};

// nova_quanpin.txt：音节 → 自然码编码。
inline std::optional<std::map<std::string, std::string>> load_syllables(
    const fs::path& path) {
  std::string text;
  if (!read_file(path, &text) || !valid_utf8(text))
    return std::nullopt;
  std::map<std::string, std::string> out;
  for (const auto& line : split(text, '\n')) {
    if (!starts_with(line, "s\t"))
      continue;
    const auto f = split(line, '\t');
    if (f.size() >= 3)
      out[f[1]] = f[2];
  }
  return out;
}

using Files =
    std::map<std::string, std::string>;  // 文件名 → 内容（不含 manifest.yaml）
using Syllables = std::map<std::string, std::string>;

inline const std::vector<std::string>& required_keys() {
  // check_schema_sync.py --self-test edits this line as text: one line.
  // clang-format off
  static const std::vector<std::string> v = {"id", "type", "name", "version", "author", "license", "files"};
  // clang-format on
  return v;
}

// 插件只是数据：带这些扩展名的文件一律拒绝。
inline const std::set<std::string>& forbidden_extensions() {
  static const std::set<std::string> v = {
      "lua", "py",  "pyc", "sh",  "bash",  "zsh", "command", "js",
      "mjs", "rb",  "pl",  "so",  "dylib", "dll", "exe",     "bat",
      "cmd", "ps1", "app", "jar", "scpt",  "bin"};
  return v;
}

// 只有模型插件可以带这些扩展名。
inline const std::set<std::string>& model_only_extensions() {
  static const std::set<std::string> v = {"gguf", "json"};
  return v;
}

// 只有字体插件可以带这些扩展名。
inline const std::set<std::string>& font_only_extensions() {
  static const std::set<std::string> v = {"ttf", "otf", "ttc"};
  return v;
}

// 打包工具顺手带进来的，忽略。
inline bool ignored_name(const std::string& name) {
  return name == ".DS_Store" || name == "__MACOSX";
}

inline bool valid_id(const std::string& id) {
  if (id.empty() || id.size() > 64)
    return false;
  for (char c : id)
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' ||
          c == '-'))
      return false;
  return true;
}

inline bool valid_file_name(const std::string& name) {
  auto alnum = [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9');
  };
  if (name.empty() || name.size() > 128 || !alnum(name[0]))
    return false;
  for (char c : name)
    if (!(alnum(c) || c == '.' || c == '_' || c == '-'))
      return false;
  return true;
}

// Windows 保留设备名（无论是否带扩展名都不能在 Windows 上创建文件）。
inline bool is_win_reserved_name(const std::string& name) {
  const size_t dot = name.find('.');
  std::string stem = dot == std::string::npos ? name : name.substr(0, dot);
  for (char& c : stem)
    if (c >= 'A' && c <= 'Z')
      c = static_cast<char>(c - 'A' + 'a');
  if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul")
    return true;
  if (stem.size() == 4 && stem[3] >= '1' && stem[3] <= '9') {
    if (stem.compare(0, 3, "com") == 0 || stem.compare(0, 3, "lpt") == 0)
      return true;
  }
  return false;
}

// 和 NSString.pathExtension
// 一样：最后一个点后面的部分；点在开头或结尾时没有扩展名。
inline std::string path_extension(const std::string& name) {
  const size_t dot = name.rfind('.');
  if (dot == std::string::npos || dot == 0 || dot + 1 == name.size())
    return "";
  return name.substr(dot + 1);
}

inline std::vector<long long> version_tuple(const std::string& v) {
  std::vector<long long> out;
  std::string digits;
  for (char c : v + " ") {
    if (c >= '0' && c <= '9') {
      digits += c;
    } else if (!digits.empty()) {
      out.push_back(std::stoll(digits.substr(0, 18)));
      digits.clear();
    }
  }
  return out;
}

// 按 UTF-8 文本读成行：去掉 BOM、每行末尾的 \r，最后一个空行不算。不是 UTF-8
// 时记一条错误、返回空。
inline std::vector<std::string> text_lines(const std::string& data,
                                           const std::string& name,
                                           std::vector<std::string>* errors) {
  if (!valid_utf8(data)) {
    errors->push_back(name + u8" 不是 UTF-8");
    return {};
  }
  std::string text = starts_with(data, "\xEF\xBB\xBF") ? data.substr(3) : data;
  auto lines = split(text, '\n');
  if (!lines.empty() && lines.back().empty())
    lines.pop_back();
  for (auto& l : lines)
    if (!l.empty() && l.back() == '\r')
      l.pop_back();
  return lines;
}

struct Check {
  Manifest manifest;
  std::vector<std::string> errors;
  std::vector<std::string> warnings;

  static constexpr double kAuxCoverage = 0.99;
  static constexpr size_t kReadmeMaxBytes = 256 * 1024;

  // files：插件里除 manifest.yaml 以外的文件。syllables：nova_quanpin.txt
  // 的「音节 → 自然码编码」。
  Check(
      const Files& files,
      const std::string& manifest_text,
      const std::string* folder_name,
      const Syllables* syllables,
      const BaseChars* base,
      const std::string& nova_version = resolve_nova_version(kRawNovaVersion),
      const std::map<std::string, std::string>* precomputed_hashes = nullptr) {
    manifest = parse_manifest(manifest_text, &errors);
    const Manifest& m = manifest;
    for (const auto& key : required_keys())
      if (!m.has(key) || (key != "files" && m.str(key).empty()))
        errors.push_back(u8"manifest 缺少 " + key);
    const std::string id = m.str("id");
    if (!id.empty() && !valid_id(id))
      errors.push_back(u8"id 只能用小写字母、数字、- 和 _：" + id);
    if (id == "quanpin")
      errors.push_back(u8"id 不能是 " + id + u8"（Nova 保留）");
    if (folder_name && !id.empty() && *folder_name != id)
      errors.push_back(u8"文件夹名 " + *folder_name + u8" 和 id " + id +
                       u8" 不一致");
    const std::string type = m.str("type");
    static const std::unordered_set<std::string> kTypes = {
        "shuangpin", "aux",  "table",   "dict",  "theme", "keymap",
        "phrase",    "hook", "algebra", "model", "punct", "font"};
    if (!kTypes.count(type)) {
      errors.push_back(
          u8"type 只能是 shuangpin | aux | table | dict | theme | keymap | "
          u8"phrase | hook | algebra | model | punct | font");
    } else {
      static const std::unordered_set<std::string> kCommonKeys = {
          "id",       "type",        "name",        "version",  "author",
          "license",  "files",       "description", "homepage", "source",
          "min_nova", "api_version", "settings"};
      static const std::unordered_map<std::string,
                                      std::unordered_set<std::string>>
          kTypeKeys = {
              {"shuangpin", {"semicolon", "keymap", "unreachable"}},
              {"aux", {"label"}},
              {"table", {"max_code_len", "alphabet", "delimiter"}},
              {"dict", {"lang"}},
              {"theme", {"appearance"}},
              {"keymap", {"bindings"}},
              {"phrase", {}},
              {"hook", {"priority", "hook_point", "capabilities"}},
              {"algebra", {"mode"}},
              {"model",
               {"arch", "role", "tokenizer", "context", "tau", "repick_tau",
                "reranker_weight", "eval", "charmap", "rare"}},
              {"punct", {}},
              {"font", {"families"}},
          };
      const auto& extra = kTypeKeys.at(type);
      for (const auto& k : m.keys) {
        if (!kCommonKeys.count(k) && !extra.count(k) &&
            (m.scalars.count(k) || m.lists.count(k) || m.maps.count(k)))
          errors.push_back(u8"manifest 含有未知字段：" + k);
      }
    }
    if (m.has("api_version")) {
      const std::string av = m.str("api_version");
      if (av != "1" && av != "2")
        errors.push_back(u8"api_version 应为 1 或 2，现在是 " + av);
    }
    if (type == "hook") {
      if (m.has("priority")) {
        const std::string pr = m.str("priority");
        bool pr_ok = false;
        if (pr == "0") {
          pr_ok = true;
        } else if (!pr.empty()) {
          const size_t idx = (pr[0] == '-') ? 1 : 0;
          const size_t digits = pr.size() - idx;
          if (digits >= 1 && digits <= 4 && pr[idx] >= '1' && pr[idx] <= '9') {
            pr_ok = true;
            for (size_t i = idx + 1; i < pr.size(); ++i) {
              if (pr[i] < '0' || pr[i] > '9') {
                pr_ok = false;
                break;
              }
            }
            if (pr_ok) {
              int pr_val = 0;
              try {
                pr_val = std::stoi(pr);
              } catch (...) {
                pr_ok = false;
              }
              if (pr_val < -1000 || pr_val > 1000)
                pr_ok = false;
            }
          }
        }
        if (!pr_ok)
          errors.push_back(u8"priority 应为 -1000 到 1000 的整数，现在是 " +
                           pr);
      }
      auto collect_items = [&](const std::string& key) {
        std::vector<std::string> items;
        auto lit = m.lists.find(key);
        if (lit != m.lists.end()) {
          items = lit->second;
        } else {
          for (const auto& part : split(m.str(key), ',')) {
            std::string t = trim(part);
            if (!t.empty())
              items.push_back(t);
          }
        }
        return items;
      };
      if (m.has("hook_point")) {
        if (m.maps.count("hook_point")) {
          errors.push_back(u8"hook_point 应为列表或逗号分隔字符串");
        } else {
          static const std::unordered_set<std::string> kPoints = {
              "key",    "translate",    "filter",    "commit",    "idle",
              "on_key", "on_translate", "on_filter", "on_commit", "on_idle"};
          for (const auto& item : collect_items("hook_point")) {
            if (!kPoints.count(item))
              errors.push_back(u8"hook_point 含有无效回调：" + item);
          }
        }
      }
      if (m.has("capabilities")) {
        if (m.maps.count("capabilities")) {
          errors.push_back(u8"capabilities 应为列表或逗号分隔字符串");
        } else {
          static const std::unordered_set<std::string> kCaps = {
              "clear_composition", "override_empty_tree", "toggle_mode",
              "transform_text"};
          for (const auto& item : collect_items("capabilities")) {
            if (!kCaps.count(item))
              errors.push_back(u8"capabilities 含有未知能力：" + item);
          }
        }
      }
    }
    if (type == "algebra" && m.has("mode")) {
      const std::string mode = m.str("mode");
      if (mode != "append" && mode != "replace")
        errors.push_back(u8"mode 只能是 append 或 replace，现在是 " + mode);
    }
    if (type == "theme" && m.has("appearance")) {
      const std::string av = m.str("appearance");
      if (av != "light" && av != "dark")
        errors.push_back(u8"appearance 只能是 light 或 dark，现在是 " + av);
    }
    if (const auto* min_nova = m.get("min_nova")) {
      // 规则见 NovaVersion.h（1.1.0-beta.N 早于 1.1.0）；
      // 和 Python、Swift 校验器一致。
      if (::nova_version::compare(nova_version, *min_nova) < 0)
        errors.push_back(u8"要 Nova " + *min_nova + u8" 以上");
    }
    for (const auto& kv : files) {
      if (!valid_file_name(kv.first))
        errors.push_back(u8"文件名 " + kv.first +
                         u8" 不合规（不能有子文件夹）");
      else if (is_win_reserved_name(kv.first))
        errors.push_back(u8"文件名 " + kv.first +
                         u8" 是 Windows 保留设备名，跨平台插件不能使用");
    }
    check_files(files, precomputed_hashes);
    check_settings();
    const char* need = type == "shuangpin" ? "keys.tsv"
                       : type == "aux"     ? "codes.tsv"
                       : type == "table"   ? "table.tsv"
                       : type == "dict"    ? "words.tsv"
                       : type == "theme"   ? "theme.yaml"
                       : type == "keymap"  ? "keys.yaml"
                       : type == "phrase"  ? "phrases.tsv"
                       : type == "hook"    ? "hook.lua"
                       : type == "algebra" ? "rules.tsv"
                       : type == "model"   ? "model.gguf"
                       : type == "punct"   ? "symbols.yaml"
                                           : nullptr;
    if (need) {
      auto it = files.find(need);
      if (it == files.end())
        errors.push_back(type + u8" 插件要有 " + need);
      else if (type == "shuangpin")
        check_shuangpin(it->second, syllables);
      else if (type == "aux")
        check_aux(it->second, base);
      else if (type == "table")
        check_table(it->second);
      else if (type == "dict")
        check_dict(it->second, syllables);
      else if (type == "theme")
        check_theme(it->second, files);
      else if (type == "keymap")
        check_keymap(it->second);
      else if (type == "phrase")
        check_phrase(it->second);
      else if (type == "hook")
        check_hook(it->second);
      else if (type == "algebra")
        check_algebra(it->second);
      else if (type == "model")
        check_model(it->second);
      else if (type == "punct")
        check_punct(it->second);
    } else if (type == "font") {
      check_font(files);
    }
  }

 private:
  void check_files(
      const Files& files,
      const std::map<std::string, std::string>* precomputed_hashes) {
    auto it = manifest.maps.find("files");
    if (it == manifest.maps.end()) {
      errors.push_back(u8"files 应是「文件名: SHA-256」的映射");
      return;
    }
    const auto& listed = it->second;
    const std::string type = manifest.str("type");
    for (const auto& kv : files) {
      const std::string& name = kv.first;
      const std::string ext = lower(path_extension(name));
      auto hash = listed.find(name);
      if (forbidden_extensions().count(ext) &&
          !(type == "hook" && name == "hook.lua"))
        errors.push_back(name + u8"：插件只能带数据，不能带脚本或可执行文件");
      else if (model_only_extensions().count(ext) && type != "model")
        errors.push_back(name + u8"：只有模型插件可以带 ." + ext + u8" 文件");
      else if (font_only_extensions().count(ext) && type != "font")
        errors.push_back(name + u8"：只有字体插件可以带 ." + ext + u8" 文件");
      else if (hash != listed.end()) {
        std::string actual;
        if (precomputed_hashes) {
          auto ph = precomputed_hashes->find(name);
          if (ph != precomputed_hashes->end())
            actual = ph->second;
        }
        if (actual.empty())
          actual = sha256(kv.second);
        if (lower(hash->second) != actual)
          errors.push_back(name + u8" 的 SHA-256 和 manifest 不符");
      } else {
        errors.push_back(name + u8" 不在 manifest 的 files 里");
      }
      if (name == "README.md") {
        if (kv.second.size() > kReadmeMaxBytes)
          errors.push_back(u8"README.md 太大（不能超过 256 KB）");
        else if (!valid_utf8(kv.second))
          errors.push_back(u8"README.md 不是 UTF-8");
      }
    }
    for (const auto& kv : listed)
      if (!files.count(kv.first))
        errors.push_back(u8"manifest 的 files 里有 " + kv.first +
                         u8"，但插件里没有这个文件");
  }

  void check_shuangpin(const std::string& data, const Syllables* syllables) {
    bool semicolon = false;
    const std::string sv = manifest.str("semicolon", "false");
    if (manifest.get("semicolon") == nullptr || sv == "false")
      semicolon = false;
    else if (sv == "true")
      semicolon = true;
    else
      errors.push_back(u8"semicolon 只能是 true 或 false，现在是 " + sv);
    if (manifest.has("keymap") && !manifest.maps.count("keymap"))
      errors.push_back(u8"keymap 应是映射");
    std::vector<std::string> unreachable;
    if (manifest.has("unreachable")) {
      auto it = manifest.lists.find("unreachable");
      if (it != manifest.lists.end())
        unreachable = it->second;
      else
        errors.push_back(u8"unreachable 应是列表");
    }
    std::map<std::string, std::string> table;
    bool uses_semicolon = false;
    auto key_char = [](char c) { return (c >= 'a' && c <= 'z') || c == ';'; };
    const auto lines = text_lines(data, "keys.tsv", &errors);
    for (size_t index = 0; index < lines.size(); ++index) {
      const std::string n = std::to_string(index + 1);
      const auto parts = split(lines[index], '\t');
      if (parts.size() != 2) {
        errors.push_back(u8"keys.tsv 第 " + n +
                         u8" 行：应为「两个键<Tab>音节」");
        continue;
      }
      const std::string& keys = parts[0];
      const std::string& syllable = parts[1];
      if (keys.size() != 2 || !key_char(keys[0]) || !key_char(keys[1])) {
        errors.push_back(u8"keys.tsv 第 " + n +
                         u8" 行：键只能是两个 a–z 或 ;，现在是 " + keys);
        continue;
      }
      if (keys[0] == ';') {
        errors.push_back(u8"keys.tsv 第 " + n + u8" 行：" + keys +
                         u8" 和 Nova 保留的键冲突（; 开头是选第一个候选）");
        continue;
      }
      if (keys[1] == ';') {
        uses_semicolon = true;
        if (!semicolon)
          errors.push_back(
              u8"keys.tsv 第 " + n +
              u8" 行：用到了 ; 键，manifest 里要写 semicolon: true");
      }
      if (syllables && !syllables->count(syllable)) {
        errors.push_back(u8"keys.tsv 第 " + n + u8" 行：" + syllable +
                         u8" 不是 Nova 的音节（ü 写成 v）");
        continue;
      }
      auto old = table.find(keys);
      if (old != table.end()) {
        errors.push_back(u8"keys.tsv 第 " + n + u8" 行：" + keys +
                         u8" 重复（已经是 " + old->second + u8"）");
        continue;
      }
      table[keys] = syllable;
    }
    if (semicolon && !uses_semicolon)
      errors.push_back(u8"semicolon: true，但 keys.tsv 里没有用到 ; 键");
    if (!syllables) {
      warnings.push_back(u8"没有音节表，没查覆盖");
      return;
    }
    // 覆盖：Nova 内部的每个自然码编码都要打得出。lo 和 luo 在自然码里都是
    // lo，有一个就行。
    std::set<std::string> reached;
    for (const auto& kv : table) {
      auto it = syllables->find(kv.second);
      if (it != syllables->end())
        reached.insert(it->second);
    }
    std::vector<std::string>
        missing;  // syllables 是有序的 map，和 Swift 的 sorted() 一样按字节排
    for (const auto& kv : *syllables)
      if (!reached.count(kv.second))
        missing.push_back(kv.first);
    auto contains = [](const std::vector<std::string>& v,
                       const std::string& s) {
      return std::find(v.begin(), v.end(), s) != v.end();
    };
    for (const auto& s : unreachable) {
      if (!syllables->count(s))
        errors.push_back(u8"unreachable 里的 " + s + u8" 不是 Nova 的音节");
      else if (!contains(missing, s))
        errors.push_back(u8"unreachable 里的 " + s + u8" 其实打得出，删掉它");
    }
    std::vector<std::string> really, declared;
    for (const auto& s : missing)
      (contains(unreachable, s) ? declared : really).push_back(s);
    if (!really.empty())
      errors.push_back(u8"打不出这些音节：" + join(really, " "));
    if (!declared.empty())
      warnings.push_back(u8"方案本身分不开、打不出的音节：" +
                         join(declared, " "));
  }

  void check_aux(const std::string& data, const BaseChars* base) {
    std::unordered_set<uint32_t> table;
    const auto lines = text_lines(data, "codes.tsv", &errors);
    for (size_t index = 0; index < lines.size(); ++index) {
      const std::string n = std::to_string(index + 1);
      const auto parts = split(lines[index], '\t');
      const auto chars =
          parts.size() == 2 ? scalars(parts[0]) : std::vector<uint32_t>();
      if (parts.size() != 2 || chars.size() != 1) {
        errors.push_back(u8"codes.tsv 第 " + n +
                         u8" 行：应为「一个字<Tab>辅助码[,辅助码…]」");
        continue;
      }
      std::vector<std::string> bad;
      for (const auto& code : split(parts[1], ',')) {
        bool ok = code.size() == 2;
        for (char c : code)
          ok = ok && c >= 'a' && c <= 'z';
        if (!ok)
          bad.push_back(code);
      }
      if (!bad.empty()) {
        errors.push_back(u8"codes.tsv 第 " + n +
                         u8" 行：辅助码要是两个小写字母，" + join(bad, ",") +
                         u8" 不是");
        continue;
      }
      if (!table.insert(chars[0]).second)
        errors.push_back(u8"codes.tsv 第 " + n + u8" 行：" + parts[0] +
                         u8" 重复");
    }
    if (!base) {
      warnings.push_back(u8"没有词条表，没查覆盖率");
      return;
    }
    long long total = 0, covered = 0;
    for (const auto& kv : base->occurrences) {
      total += kv.second;
      if (table.count(kv.first))
        covered += kv.second;
    }
    const double share = total > 0 ? double(covered) / double(total) : 0;
    char percent[32];
    std::snprintf(percent, sizeof(percent), "%.2f%%", share * 100);
    if (share < kAuxCoverage)
      errors.push_back(u8"只覆盖词库里 " + std::string(percent) +
                       u8" 的字（要 99% 以上）");
    else
      warnings.push_back(u8"覆盖词库里 " + std::string(percent) + u8" 的字");
    std::vector<std::pair<uint32_t, long long>> top;
    for (const auto& kv : base->frequency)
      if (!table.count(kv.first))
        top.push_back(kv);
    std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) {
      return a.second != b.second ? a.second > b.second : a.first < b.first;
    });
    if (top.size() > 20)
      top.resize(20);
    std::string chars;
    for (const auto& kv : top)
      chars += encode(kv.first);
    if (!chars.empty())
      warnings.push_back(u8"缺码的常用字：" + chars);
  }

  void check_table(const std::string& data) {
    const std::string max_len_raw = manifest.str("max_code_len", "4");
    int max_len = 4;
    if (max_len_raw.size() == 1 && max_len_raw[0] >= '1' &&
        max_len_raw[0] <= '6') {
      max_len = max_len_raw[0] - '0';
    } else {
      errors.push_back(u8"max_code_len 应为 1–6 的整数，现在是 " + max_len_raw);
    }
    std::string alphabet =
        manifest.str("alphabet", "abcdefghijklmnopqrstuvwxy");
    bool alpha_ok = !alphabet.empty();
    for (char c : alphabet)
      alpha_ok = alpha_ok && c >= 'a' && c <= 'z';
    if (!alpha_ok) {
      errors.push_back(u8"alphabet 应为非空小写字母，现在是 " + alphabet);
      alphabet = "abcdefghijklmnopqrstuvwxy";
    }
    bool alpha_set[256] = {};
    for (unsigned char c : alphabet)
      alpha_set[c] = true;
    const std::string delimiter = manifest.str("delimiter", ";");
    if (delimiter.size() != 1 || alpha_set[(unsigned char)delimiter[0]] ||
        (unsigned char)delimiter[0] < 33 || (unsigned char)delimiter[0] > 126) {
      errors.push_back(
          u8"delimiter 应为不在 alphabet 里的单个 ASCII 符号，现在是 " +
          delimiter);
    }
    int count = 0, bad_lines = 0;
    const auto lines = text_lines(data, "table.tsv", &errors);
    for (size_t index = 0; index < lines.size(); ++index) {
      if (lines[index].empty())
        continue;
      const std::string n = std::to_string(index + 1);
      const auto parts = split(lines[index], '\t');
      if (parts.size() != 2 || parts[0].empty() || parts[1].empty()) {
        if (++bad_lines <= 5)
          errors.push_back(u8"table.tsv 第 " + n +
                           u8" 行：应为「编码<Tab>字词」");
        continue;
      }
      const std::string& code = parts[0];
      bool ok = (int)code.size() <= max_len;
      for (unsigned char c : code)
        ok = ok && alpha_set[c];
      if (!ok) {
        if (++bad_lines <= 5)
          errors.push_back(u8"table.tsv 第 " + n + u8" 行：编码 " + code +
                           u8" 超出长度或字母表");
        continue;
      }
      ++count;
    }
    if (bad_lines > 5)
      errors.push_back(u8"table.tsv 另有 " + std::to_string(bad_lines - 5) +
                       u8" 行格式不对");
    if (count < 100)
      errors.push_back(u8"table.tsv 词条太少（" + std::to_string(count) +
                       u8" 条，至少 100 条）");
  }

  void check_dict(const std::string& data, const Syllables* syllables) {
    std::string lang = "zh";
    if (manifest.has("lang")) {
      auto sit = manifest.scalars.find("lang");
      if (sit != manifest.scalars.end() &&
          (sit->second == "zh" || sit->second == "en")) {
        lang = sit->second;
      } else {
        errors.push_back(u8"lang 只能是 zh 或 en");
      }
    }
    int count = 0, bad_lines = 0, unknown_syl = 0;
    const auto lines = text_lines(data, "words.tsv", &errors);
    for (size_t index = 0; index < lines.size(); ++index) {
      const std::string& line = lines[index];
      if (line.empty() || line[0] == '#')
        continue;
      const std::string n = std::to_string(index + 1);
      const auto parts = split(line, '\t');
      if (lang == "en") {
        if ((parts.size() != 1 && parts.size() != 2) || parts[0].empty()) {
          if (++bad_lines <= 5)
            errors.push_back(u8"words.tsv 第 " + n +
                             u8" 行：英文词库应为「单词[<Tab>权重]」");
          continue;
        }
        const std::string& w = parts[0];
        bool ok =
            !w.empty() && w.size() <= 64 &&
            ((w[0] >= 'A' && w[0] <= 'Z') || (w[0] >= 'a' && w[0] <= 'z'));
        for (char c : w) {
          ok = ok &&
               ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                (c >= '0' && c <= '9') || c == '\'' || c == '.' || c == '-');
        }
        if (!ok) {
          if (++bad_lines <= 5)
            errors.push_back(u8"words.tsv 第 " + n +
                             u8" 行：英文词条格式不对：" + w);
          continue;
        }
        if (parts.size() == 2 && !parts[1].empty()) {
          bool num_ok = true;
          for (char c : parts[1])
            num_ok = num_ok && c >= '0' && c <= '9';
          if (!num_ok) {
            if (++bad_lines <= 5)
              errors.push_back(u8"words.tsv 第 " + n +
                               u8" 行：权重应为非负整数，现在是 " + parts[1]);
            continue;
          }
        }
        ++count;
        continue;
      }
      if ((parts.size() != 2 && parts.size() != 3) || parts[0].empty() ||
          parts[1].empty()) {
        if (++bad_lines <= 5)
          errors.push_back(u8"words.tsv 第 " + n +
                           u8" 行：应为「词<Tab>空格分隔拼音[<Tab>权重]」");
        continue;
      }
      if (parts.size() == 3 && !parts[2].empty()) {
        bool num_ok = true;
        for (char c : parts[2])
          num_ok = num_ok && c >= '0' && c <= '9';
        if (!num_ok) {
          if (++bad_lines <= 5)
            errors.push_back(u8"words.tsv 第 " + n +
                             u8" 行：权重应为非负整数，现在是 " + parts[2]);
          continue;
        }
      }
      const auto syls = split(parts[1], ' ');
      bool syl_ok = !syls.empty();
      for (const auto& s : syls) {
        if (s.empty())
          syl_ok = false;
        for (char c : s)
          syl_ok = syl_ok && c >= 'a' && c <= 'z';
      }
      if (!syl_ok) {
        if (++bad_lines <= 5)
          errors.push_back(u8"words.tsv 第 " + n +
                           u8" 行：拼音应为空格分隔的小写字母，现在是 " +
                           parts[1]);
        continue;
      }
      const size_t char_count = scalars(parts[0]).size();
      if (syls.size() != char_count) {
        if (++bad_lines <= 5)
          errors.push_back(u8"words.tsv 第 " + n + u8" 行：字数（" +
                           std::to_string(char_count) + u8"）和音节数（" +
                           std::to_string(syls.size()) + u8"）不符：" +
                           parts[0]);
        continue;
      }
      if (syllables) {
        bool miss = false;
        for (const auto& s : syls)
          if (!syllables->count(s))
            miss = true;
        if (miss)
          ++unknown_syl;
      }
      ++count;
    }
    if (bad_lines > 5)
      errors.push_back(u8"words.tsv 另有 " + std::to_string(bad_lines - 5) +
                       u8" 行格式不对");
    if (count == 0)
      errors.push_back(u8"words.tsv 没有有效词条");
    if (unknown_syl > 0)
      warnings.push_back(u8"有 " + std::to_string(unknown_syl) +
                         u8" 条含非标准音节，加载时会跳过");
  }

  static bool parse_png_size(const std::string& data,
                             uint32_t* w_out,
                             uint32_t* h_out) {
    if (data.size() < 24)
      return false;
    static const unsigned char kSig[16] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A,
                                           0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D,
                                           0x49, 0x48, 0x44, 0x52};
    for (int i = 0; i < 16; ++i)
      if (static_cast<unsigned char>(data[i]) != kSig[i])
        return false;
    auto u32 = [&](size_t off) -> uint32_t {
      return (static_cast<uint32_t>(static_cast<unsigned char>(data[off]))
              << 24) |
             (static_cast<uint32_t>(static_cast<unsigned char>(data[off + 1]))
              << 16) |
             (static_cast<uint32_t>(static_cast<unsigned char>(data[off + 2]))
              << 8) |
             static_cast<uint32_t>(static_cast<unsigned char>(data[off + 3]));
    };
    const uint32_t w = u32(16), h = u32(20);
    if (w == 0 || h == 0)
      return false;
    *w_out = w;
    *h_out = h;
    return true;
  }

  static bool parse_skin_int(const std::string& raw, int lo, int hi, int* out) {
    const std::string s = detail::scalar(raw);
    if (s.empty())
      return false;
    size_t i = 0;
    if (s[0] == '-') {
      if (lo >= 0 || s.size() == 1)
        return false;
      i = 1;
    }
    for (; i < s.size(); ++i)
      if (s[i] < '0' || s[i] > '9')
        return false;
    long long v = 0;
    try {
      v = std::stoll(s);
    } catch (...) {
      return false;
    }
    if (v < lo || v > hi)
      return false;
    *out = static_cast<int>(v);
    return true;
  }

  static bool parse_skin_insets(const std::string& raw,
                                int hi,
                                std::array<int, 4>* out) {
    const std::string s = trim(raw);
    if (s.size() < 2 || s.front() != '[' || s.back() != ']')
      return false;
    const auto parts = detail::split_flow_items(s.substr(1, s.size() - 2));
    if (parts.size() != 4)
      return false;
    for (size_t i = 0; i < 4; ++i)
      if (!parse_skin_int(parts[i], 0, hi, &(*out)[i]))
        return false;
    return true;
  }

  static bool parse_skin_inline_map(const std::string& raw,
                                    std::map<std::string, std::string>* out) {
    out->clear();
    const std::string s = trim(raw);
    if (s.size() < 2 || s.front() != '{' || s.back() != '}')
      return false;
    const std::string inner = trim(s.substr(1, s.size() - 2));
    if (inner.empty())
      return false;
    for (const auto& part : detail::split_flow_items(inner)) {
      const size_t colon = part.find(':');
      if (colon == std::string::npos)
        return false;
      const std::string k = detail::scalar(part.substr(0, colon));
      const std::string v = detail::scalar(part.substr(colon + 1));
      if (k.empty() || out->count(k))
        return false;
      (*out)[k] = v;
    }
    return true;
  }

  static bool is_png_name(const std::string& name) {
    return name.size() >= 5 && lower(name.substr(name.size() - 4)) == ".png";
  }

  std::set<std::string> check_skin(const std::string& data,
                                   const Files& files) {
    static constexpr size_t kSkinMaxBytes = 16384;
    static constexpr uint32_t kSkinMaxEdge = 2048;
    static constexpr size_t kSkinMaxPngBytes = 8 * 1024 * 1024;
    static constexpr uint64_t kSkinMaxPngPixels = 4194304;
    static constexpr size_t kSkinMaxDecorations = 16;
    static const std::unordered_set<std::string> kDecoKeys = {
        "image", "side",    "mode",    "layer", "width", "x",
        "y",     "opacity", "spacing", "count", "avoid"};
    static const std::unordered_set<std::string> kSides = {"left", "right",
                                                           "top", "bottom"};
    static const std::unordered_set<std::string> kModes = {
        "start", "center", "end", "repeat", "space-between", "stretch"};
    static const std::unordered_set<std::string> kSideModes = {"start",
                                                               "center", "end"};
    static const std::unordered_set<std::string> kAvoids = {
        "none", "left", "right", "top", "bottom"};

    std::set<std::string> referenced;
    if (data.size() > kSkinMaxBytes) {
      errors.push_back(u8"skin.yaml 太大（不能超过 16 KB）");
      return referenced;
    }
    const size_t before = errors.size();
    const auto lines = text_lines(data, "skin.yaml", &errors);
    if (errors.size() > before)
      return referenced;

    bool in_decorations = false;
    std::set<std::string> seen;
    bool has_version = false;
    std::string frame_name;
    bool has_slice = false;
    std::array<int, 4> slice_vals{};
    std::vector<std::string> raw_decorations;
    bool too_many_decos = false;
    bool bad_deco_fmt = false;

    for (const auto& line : lines) {
      const std::string raw = detail::strip_comment(line);
      const std::string s = trim(raw);
      if (s.empty())
        continue;
      size_t indent = 0;
      while (indent < raw.size() && (raw[indent] == ' ' || raw[indent] == '\t'))
        ++indent;
      if (indent > 0) {
        if (!in_decorations || s[0] != '-') {
          errors.push_back(u8"skin.yaml 含有不合法的缩进行");
          continue;
        }
        const std::string item = trim(s.substr(1));
        if (raw_decorations.size() >= kSkinMaxDecorations) {
          if (!too_many_decos) {
            errors.push_back(u8"skin.yaml 的 decorations 不能超过 16 层");
            too_many_decos = true;
          }
          continue;
        }
        raw_decorations.push_back(item);
        continue;
      }
      in_decorations = false;
      const size_t colon = s.find(':');
      if (colon == std::string::npos) {
        errors.push_back(u8"skin.yaml 含有无法解析的行");
        continue;
      }
      const std::string key = detail::scalar(s.substr(0, colon));
      const std::string val = trim(s.substr(colon + 1));
      const std::string canonical =
          key == "padding" ? "frame_padding" : (key == "layout" ? "wrap" : key);
      if (seen.count(canonical)) {
        errors.push_back(u8"skin.yaml 含有重复字段：" + key);
        continue;
      }
      seen.insert(canonical);
      int iv = 0;
      std::array<int, 4> ins{};
      if (key == "version") {
        if (!parse_skin_int(val, 1, 1, &iv))
          errors.push_back(u8"skin.yaml 的 version 必须为 1");
        else
          has_version = true;
      } else if (key == "wrap") {
        const std::string sv = detail::scalar(val);
        if (sv != "panel" && sv != "main_row")
          errors.push_back(u8"skin.yaml 的 wrap 只能是 panel 或 main_row");
      } else if (key == "layout") {
        const std::string sv = detail::scalar(val);
        if (sv != "classic" && sv != "layered")
          errors.push_back(u8"skin.yaml 的 layout 只能是 classic 或 layered");
      } else if (key == "frame") {
        const std::string fn = detail::scalar(val);
        if (!is_png_name(fn)) {
          errors.push_back(u8"skin.yaml 的 frame 必须是 PNG 文件");
        } else {
          frame_name = fn;
          referenced.insert(fn);
        }
      } else if (key == "slice") {
        if (!parse_skin_insets(val, static_cast<int>(kSkinMaxEdge),
                               &slice_vals))
          errors.push_back(u8"skin.yaml 的 slice 应为 4 个 0 到 2048 的整数");
        else
          has_slice = true;
      } else if (key == "frame_padding" || key == "padding") {
        if (!parse_skin_insets(val, 256, &ins))
          errors.push_back(
              u8"skin.yaml 的 frame_padding 应为 4 个 0 到 256 的整数");
      } else if (key == "min_width") {
        if (!parse_skin_int(val, 0, static_cast<int>(kSkinMaxEdge), &iv))
          errors.push_back(u8"skin.yaml 的 min_width 应为 0 到 2048 的整数");
      } else if (key == "frame_height") {
        if (!parse_skin_int(val, 0, static_cast<int>(kSkinMaxEdge), &iv))
          errors.push_back(u8"skin.yaml 的 frame_height 应为 0 到 2048 的整数");
      } else if (key == "decorations") {
        if (val.empty())
          in_decorations = true;
        else if (val != "[]")
          errors.push_back(u8"skin.yaml 的 decorations 格式不对");
      } else {
        errors.push_back(u8"skin.yaml 含有未知字段：" + key);
      }
    }

    if (!has_version)
      errors.push_back(u8"skin.yaml 缺少 version");
    if (frame_name.empty())
      errors.push_back(u8"skin.yaml 缺少 frame");
    if (!has_slice)
      errors.push_back(u8"skin.yaml 缺少 slice");

    std::vector<std::pair<std::string, int>> deco_dims;
    std::set<std::string> missing_reported;
    bool deco_dim_err = false;
    for (const auto& raw_item : raw_decorations) {
      std::map<std::string, std::string> m;
      if (!parse_skin_inline_map(raw_item, &m)) {
        if (!bad_deco_fmt) {
          errors.push_back(u8"skin.yaml 的 decorations 格式不对");
          bad_deco_fmt = true;
        }
        continue;
      }
      for (const auto& kv : m)
        if (!kDecoKeys.count(kv.first))
          errors.push_back(u8"skin.yaml 的 decorations 含有未知字段：" +
                           kv.first);
      auto get = [&](const char* k, const char* def) -> std::string {
        auto it = m.find(k);
        return it == m.end() ? std::string(def) : it->second;
      };
      const std::string img = get("image", "");
      if (!is_png_name(img)) {
        errors.push_back(u8"skin.yaml 的 decorations 缺少合法 PNG 图片");
      } else {
        referenced.insert(img);
        if (!files.count(img) && !missing_reported.count(img)) {
          errors.push_back(u8"skin.yaml 引用的图片不在插件里：" + img);
          missing_reported.insert(img);
        }
      }
      const std::string side = get("side", "");
      if (!kSides.count(side))
        errors.push_back(u8"skin.yaml 的 decorations 的 side 无效");
      const std::string mode = get("mode", "center");
      if (!kModes.count(mode) ||
          ((side == "left" || side == "right") && !kSideModes.count(mode)))
        errors.push_back(u8"skin.yaml 的 decorations 的 mode 无效");
      const std::string layer = get("layer", "foreground");
      if (layer != "background" && layer != "foreground")
        errors.push_back(u8"skin.yaml 的 decorations 的 layer 无效");
      const std::string avoid = get("avoid", "none");
      if (!kAvoids.count(avoid))
        errors.push_back(u8"skin.yaml 的 decorations 的 avoid 无效");
      int dw = 0, dummy = 0;
      bool num_ok = true;
      if (m.count("width") && !parse_skin_int(m["width"], 1, 512, &dw))
        num_ok = false;
      if (!parse_skin_int(get("x", "0"), -512, 512, &dummy) ||
          !parse_skin_int(get("y", "0"), -512, 512, &dummy) ||
          !parse_skin_int(get("opacity", "100"), 0, 100, &dummy) ||
          !parse_skin_int(get("spacing", "64"), 4, 2048, &dummy) ||
          !parse_skin_int(get("count", "3"), 2, 64, &dummy))
        num_ok = false;
      if (!num_ok)
        errors.push_back(u8"skin.yaml 的 decorations 数值参数越界");
      else if (is_png_name(img))
        deco_dims.emplace_back(img, dw);
    }

    if (!frame_name.empty() && !files.count(frame_name) &&
        !missing_reported.count(frame_name)) {
      errors.push_back(u8"skin.yaml 引用的图片不在插件里：" + frame_name);
      missing_reported.insert(frame_name);
    }

    std::map<std::string, std::pair<uint32_t, uint32_t>> png_sizes;
    size_t total_bytes = 0;
    uint64_t total_pixels = 0;
    for (const auto& name : referenced) {
      auto it = files.find(name);
      if (it == files.end())
        continue;
      total_bytes += it->second.size();
      uint32_t w = 0, h = 0;
      if (!parse_png_size(it->second, &w, &h)) {
        errors.push_back(name + u8" 不是合法的 PNG 图片");
        continue;
      }
      if (w > kSkinMaxEdge || h > kSkinMaxEdge) {
        errors.push_back(name + u8" 尺寸超出限制（单边不能超过 2048 像素）");
        continue;
      }
      png_sizes[name] = {w, h};
      total_pixels += static_cast<uint64_t>(w) * static_cast<uint64_t>(h);
    }

    if (has_slice) {
      auto fit = png_sizes.find(frame_name);
      if (fit != png_sizes.end()) {
        const uint64_t fw = fit->second.first, fh = fit->second.second;
        if (static_cast<uint64_t>(slice_vals[0]) + slice_vals[2] >= fw ||
            static_cast<uint64_t>(slice_vals[1]) + slice_vals[3] >= fh)
          errors.push_back(u8"skin.yaml 的 slice 超出框体图片尺寸");
      }
    }

    for (const auto& item : deco_dims) {
      auto pit = png_sizes.find(item.first);
      if (pit == png_sizes.end())
        continue;
      const uint64_t iw = pit->second.first, ih = pit->second.second;
      const uint64_t eff_w = item.second > 0 ? item.second : iw;
      if (eff_w > 512 || eff_w * ih > 512 * iw) {
        if (!deco_dim_err) {
          errors.push_back(
              u8"skin.yaml 的 decorations 渲染尺寸不能超过 512 像素");
          deco_dim_err = true;
        }
      }
    }

    if (total_bytes > kSkinMaxPngBytes)
      errors.push_back(u8"skin.yaml 引用的图片总大小不能超过 8 MB");
    if (total_pixels > kSkinMaxPngPixels)
      errors.push_back(u8"skin.yaml 引用的图片总像素不能超过 4194304 像素");
    return referenced;
  }

  void check_theme(const std::string& data, const Files& files) {
    static constexpr size_t kThemeMaxBytes = 65536;
    static constexpr size_t kPreviewMaxBytes = 2 * 1024 * 1024;
    static constexpr uint32_t kPreviewMaxEdge = 2048;
    static constexpr uint64_t kPreviewMaxPixels = 2097152;
    if (data.size() > kThemeMaxBytes) {
      errors.push_back(u8"theme.yaml 太大（不能超过 64 KB）");
      return;
    }
    const size_t before = errors.size();
    const auto lines = text_lines(data, "theme.yaml", &errors);
    if (errors.size() > before)
      return;
    static const std::unordered_set<std::string> kTop = {
        "version", "name",   "author", "appearance", "font",
        "shape",   "layout", "style",  "colors"};
    static const std::unordered_map<std::string,
                                    std::unordered_set<std::string>>
        kSec = {
            {"font", {"face", "latin", "mono", "size", "preedit_size"}},
            {"shape",
             {"card_radius", "chip_radius", "edge", "chip_padding",
              "column_gap", "row_height", "chip_height", "selected_char",
              "preview_alt"}},
            {"layout",
             {"mode", "backdrop", "preedit_position", "preedit_gap", "edge",
              "column_gap", "row_height", "chip_height", "item_gap",
              "candidate_direction"}},
            {"style",
             {"card_radius", "chip_radius", "chip_padding", "connector",
              "branch", "divider", "syllable_separator", "selected_char",
              "preview_alt", "candidate_container", "highlight",
              "label_format"}},
            {"colors",
             {"blue", "purple", "orange", "green", "chip_text", "focus",
              "focus_text", "alt_fill", "alt_hover", "card", "text", "dim",
              "share", "branch", "preedit", "divider", "connector"}},
        };
    bool has_content = false;
    bool has_name = false;
    std::string section;
    std::vector<std::string> bad_fields;
    for (const auto& line : lines) {
      const std::string raw = detail::strip_comment(line);
      const std::string s = trim(raw);
      if (s.empty())
        continue;
      has_content = true;
      size_t indent = 0;
      while (indent < raw.size() && raw[indent] == ' ')
        ++indent;
      const size_t colon = s.find(':');
      if (colon == std::string::npos)
        continue;
      const std::string key = detail::scalar(s.substr(0, colon));
      const std::string val = trim(s.substr(colon + 1));
      if (indent == 0) {
        if (key == "name")
          has_name = true;
        if (key == "appearance") {
          const std::string av = detail::scalar(val);
          if (av != "light" && av != "dark")
            errors.push_back(
                u8"theme.yaml 的 appearance 只能是 light 或 dark，现在是 " +
                av);
        }
        if (!kTop.count(key)) {
          bad_fields.push_back(key);
          section.clear();
        } else if (kSec.count(key) && val.empty()) {
          section = key;
        } else {
          section.clear();
        }
      } else if (kSec.count(section)) {
        if (!kSec.at(section).count(key))
          bad_fields.push_back(section + "/" + key);
      }
    }
    if (!has_content) {
      errors.push_back(u8"theme.yaml 为空");
      return;
    }
    if (!has_name)
      errors.push_back(u8"theme.yaml 缺少 name:");
    for (size_t i = 0; i < bad_fields.size() && i < 5; ++i)
      errors.push_back(u8"theme.yaml 含有未知字段：" + bad_fields[i]);
    if (bad_fields.size() > 5)
      errors.push_back(u8"theme.yaml 另有 " +
                       std::to_string(bad_fields.size() - 5) + u8" 个未知字段");

    auto pit = files.find("preview.png");
    if (pit != files.end()) {
      if (pit->second.size() > kPreviewMaxBytes) {
        errors.push_back(u8"preview.png 太大（不能超过 2 MB）");
      } else {
        uint32_t pw = 0, ph = 0;
        if (!parse_png_size(pit->second, &pw, &ph))
          errors.push_back(u8"preview.png 不是合法的 PNG 图片");
        else if (pw > kPreviewMaxEdge || ph > kPreviewMaxEdge)
          errors.push_back(
              u8"preview.png 尺寸超出限制（单边不能超过 2048 像素）");
        else if (static_cast<uint64_t>(pw) * static_cast<uint64_t>(ph) >
                 kPreviewMaxPixels)
          errors.push_back(
              u8"preview.png 总像素超出限制（不能超过 2097152 像素）");
      }
    }

    std::set<std::string> referenced;
    auto sit = files.find("skin.yaml");
    if (sit != files.end())
      referenced = check_skin(sit->second, files);

    for (const auto& kv : files) {
      if (is_png_name(kv.first) && kv.first != "preview.png" &&
          !referenced.count(kv.first))
        errors.push_back(kv.first + u8" 未被 skin.yaml 引用");
    }
  }

  void check_font(const Files& files) {
    int font_count = 0;
    for (const auto& kv : files) {
      const std::string& name = kv.first;
      const std::string& data = kv.second;
      const std::string ext = lower(path_extension(name));
      if (font_only_extensions().count(ext)) {
        ++font_count;
        if (data.empty()) {
          errors.push_back(name + u8" 为空");
        } else if (data.size() < 4) {
          errors.push_back(name + u8" 不是有效的字体文件");
        } else {
          const unsigned char b0 = static_cast<unsigned char>(data[0]);
          const unsigned char b1 = static_cast<unsigned char>(data[1]);
          const unsigned char b2 = static_cast<unsigned char>(data[2]);
          const unsigned char b3 = static_cast<unsigned char>(data[3]);
          bool ok = false;
          if (ext == "ttc") {
            ok = (b0 == 't' && b1 == 't' && b2 == 'c' && b3 == 'f');
          } else {
            ok = (b0 == 0x00 && b1 == 0x01 && b2 == 0x00 && b3 == 0x00) ||
                 (b0 == 'O' && b1 == 'T' && b2 == 'T' && b3 == 'O') ||
                 (b0 == 't' && b1 == 'r' && b2 == 'u' && b3 == 'e');
          }
          if (!ok)
            errors.push_back(name + u8" 不是有效的字体文件");
        }
      } else if (name != "README.md" && name != "LICENSE" &&
                 name != "LICENSE.txt") {
        errors.push_back(name +
                         u8"：font 插件只能包含字体文件（.ttf / .otf / "
                         u8".ttc）、README.md 或 LICENSE");
      }
    }
    if (font_count == 0)
      errors.push_back(u8"font 插件至少要有一个字体文件（.ttf / .otf / .ttc）");
  }

  void check_punct(const std::string& data) {
    const size_t before = errors.size();
    const auto lines = text_lines(data, "symbols.yaml", &errors);
    if (errors.size() > before)
      return;
    int count = 0, bad = 0;
    for (const auto& line : lines) {
      const std::string raw = detail::strip_comment(line);
      const std::string s = trim(raw);
      if (s.empty())
        continue;
      size_t indent = 0;
      while (indent < raw.size() && raw[indent] == ' ')
        ++indent;
      if (indent > 0)
        continue;
      const size_t colon = s.find(':');
      if (colon == std::string::npos)
        continue;
      const std::string k = detail::scalar(s.substr(0, colon));
      bool valid_key = k.size() >= 2 && k.size() <= 17 && k[0] == '/';
      for (size_t i = 1; i < k.size() && valid_key; ++i)
        valid_key = (k[i] >= 'a' && k[i] <= 'z');
      if (!valid_key) {
        if (++bad <= 5)
          errors.push_back(u8"symbols.yaml 键名必须以 / 加小写字母开头：" + k);
        continue;
      }
      if (k[1] == 'o' || k[1] == 'u') {
        if (++bad <= 5)
          errors.push_back(u8"symbols.yaml 键名不能以 /o 或 /u 开头：" + k);
        continue;
      }
      ++count;
    }
    if (count == 0 && bad == 0)
      errors.push_back(u8"symbols.yaml 为空");
  }

  static bool is_valid_keymap_step(const std::string& act,
                                   bool has_step,
                                   const std::string& step) {
    if (act == "select_num")
      return has_step && step.size() == 1 && step[0] >= '1' && step[0] <= '9';
    if (act == "letter" || act == "syllable" || act == "focus" ||
        act == "resize" || act == "page" || act == "select_char" ||
        act == "cycle_alt" || act == "kill_block")
      return !has_step || step == "1" || step == "-1";
    return !has_step;
  }

  void check_keymap(const std::string& data) {
    const size_t before = errors.size();
    const auto lines = text_lines(data, "keys.yaml", &errors);
    if (errors.size() > before)
      return;
    static const std::unordered_set<std::string> kNoModKeys = {
        "left",   "right", "up",        "down",     "home", "end",    "page_up",
        "pageup", "pgup",  "page_down", "pagedown", "pgdn", "delete", "del",
        "f1",     "f2",    "f3",        "f4",       "f5",   "f6",     "f7",
        "f8",     "f9",    "f10",       "f11",      "f12",
    };
    static const std::unordered_set<std::string> kModRequiredKeys = {
        "tab",          "iso_left_tab",  "return",      "enter",
        "backspace",    "escape",        "esc",         "space",
        "comma",        "period",        "bracketleft", "bracket_left",
        "bracketright", "bracket_right", "semicolon",   "minus",
        "equal",        "slash",         "backslash",
    };
    static const std::unordered_set<std::string> kActions = {
        "letter",
        "syllable",
        "focus",
        "resize",
        "toggle_ascii",
        "toggle_punct",
        "toggle_full_shape",
        "page",
        "select_char",
        "commit",
        "select_num",
        "delete_word",
        "home",
        "end",
        "cycle_alt",
        "backspace",
        "delete_char",
        "cancel",
        "kill_line",
        "transpose",
        "kill_block",
    };
    bool has_content = false;
    bool in_bindings = false;
    for (size_t index = 0; index < lines.size(); ++index) {
      const std::string n = std::to_string(index + 1);
      const std::string raw = detail::strip_comment(lines[index]);
      const std::string s = trim(raw);
      if (s.empty())
        continue;
      has_content = true;
      size_t indent = 0;
      bool has_tab = false;
      while (indent < raw.size() && is_space(raw[indent])) {
        if (raw[indent] == '\t')
          has_tab = true;
        ++indent;
      }
      if (has_tab) {
        errors.push_back(u8"keys.yaml 第 " + n + u8" 行：缩进不能用 Tab");
        continue;
      }
      const size_t colon = s.find(':');
      if (colon == std::string::npos)
        continue;
      const std::string key = detail::scalar(s.substr(0, colon));
      const std::string val_sub = s.substr(colon + 1);
      const std::string val_raw = trim(val_sub);
      const std::string val = detail::scalar(val_sub);
      if (indent == 0) {
        in_bindings = (key == "bindings" && val_raw.empty());
      } else if (in_bindings) {
        const std::string spec = trim(key);
        if (spec.empty()) {
          errors.push_back(u8"keys.yaml 第 " + n + u8" 行：无法识别的按键：" +
                           key);
        } else {
          const std::vector<std::string> parts =
              (spec == "+") ? std::vector<std::string>{"+"} : split(spec, '+');
          bool has_ctrl = false;
          bool has_alt = false;
          bool mod_ok = true;
          for (size_t i = 0; i + 1 < parts.size(); ++i) {
            const std::string mod = lower(trim(parts[i]));
            if (mod == "ctrl" || mod == "control") {
              has_ctrl = true;
            } else if (mod == "alt" || mod == "option" || mod == "opt" ||
                       mod == "meta") {
              has_alt = true;
            } else if (mod == "shift") {
            } else {
              errors.push_back(u8"keys.yaml 第 " + n + u8" 行：未知修饰键 " +
                               mod + u8"（" + key + u8"）");
              mod_ok = false;
              break;
            }
          }
          if (mod_ok) {
            const std::string key_part = trim(parts.back());
            const std::string kl = lower(key_part);
            const bool is_no_mod = kNoModKeys.count(kl) > 0;
            const bool is_mod_req =
                kModRequiredKeys.count(kl) > 0 ||
                (key_part.size() == 1 && (unsigned char)key_part[0] >= 0x21 &&
                 (unsigned char)key_part[0] <= 0x7E);
            if (!is_no_mod && !is_mod_req) {
              errors.push_back(u8"keys.yaml 第 " + n +
                               u8" 行：无法识别的按键：" + key);
            } else if (is_mod_req && !(has_ctrl || has_alt)) {
              errors.push_back(u8"keys.yaml 第 " + n + u8" 行：按键 " + key +
                               u8" 必须搭配 ctrl 或 alt 修饰键");
            }
          }
        }
        const size_t v_colon = val.find(':');
        const bool has_step = (v_colon != std::string::npos);
        const std::string act = has_step ? val.substr(0, v_colon) : val;
        const std::string step =
            has_step ? val.substr(v_colon + 1) : std::string();
        if (!kActions.count(act)) {
          errors.push_back(u8"keys.yaml 第 " + n + u8" 行：未知动作：" + act);
        } else if (!is_valid_keymap_step(act, has_step, step)) {
          errors.push_back(u8"keys.yaml 第 " + n + u8" 行：动作 " + act +
                           u8" 的参数不合法：" + val);
        }
      }
    }
    if (!has_content)
      errors.push_back(u8"keys.yaml 为空");
  }

  void check_phrase(const std::string& data) {
    int count = 0, bad_lines = 0;
    const auto lines = text_lines(data, "phrases.tsv", &errors);
    for (size_t index = 0; index < lines.size(); ++index) {
      const std::string& line = lines[index];
      if (line.empty() || line[0] == '#')
        continue;
      const std::string n = std::to_string(index + 1);
      const auto parts = split(line, '\t');
      if (parts.size() != 2 || parts[0].empty() || parts[1].empty()) {
        if (++bad_lines <= 5)
          errors.push_back(u8"phrases.tsv 第 " + n +
                           u8" 行：应为「短语<Tab>编码」");
        continue;
      }
      const std::string& code = parts[1];
      bool ok = true;
      for (char c : code)
        ok = ok && c >= 'a' && c <= 'z';
      if (!ok) {
        if (++bad_lines <= 5)
          errors.push_back(u8"phrases.tsv 第 " + n +
                           u8" 行：编码应为小写英文字母，现在是 " + code);
        continue;
      }
      ++count;
    }
    if (bad_lines > 5)
      errors.push_back(u8"phrases.tsv 另有 " + std::to_string(bad_lines - 5) +
                       u8" 行格式不对");
    if (count == 0)
      errors.push_back(u8"phrases.tsv 没有有效词条");
  }

  void check_algebra(const std::string& data) {
    int count = 0, bad_lines = 0;
    const auto lines = text_lines(data, "rules.tsv", &errors);
    for (size_t index = 0; index < lines.size(); ++index) {
      const std::string& line = lines[index];
      if (line.empty() || line[0] == '#')
        continue;
      const std::string n = std::to_string(index + 1);
      const auto parts = split(line, '\t');
      if ((parts.size() != 3 && parts.size() != 4) || parts[0].empty() ||
          parts[1].empty() || parts[2].empty()) {
        if (++bad_lines <= 5)
          errors.push_back(
              u8"rules.tsv 第 " + n +
              u8" 行：应为「类型<Tab>原拼写<Tab>目标拼写[<Tab>代价]」");
        continue;
      }
      const std::string& kind = parts[0];
      const std::string& src = parts[1];
      const std::string& dst = parts[2];
      if (kind != "initial" && kind != "final" && kind != "syllable") {
        if (++bad_lines <= 5)
          errors.push_back(
              u8"rules.tsv 第 " + n +
              u8" 行：类型应为 initial、final 或 syllable，现在是 " + kind);
        continue;
      }
      auto is_lower_ascii = [](const std::string& s) {
        if (s.empty())
          return false;
        for (char c : s)
          if (c < 'a' || c > 'z')
            return false;
        return true;
      };
      if (!is_lower_ascii(src) || !is_lower_ascii(dst)) {
        if (++bad_lines <= 5)
          errors.push_back(u8"rules.tsv 第 " + n +
                           u8" 行：拼写应为小写英文字母，现在是 " + src +
                           " -> " + dst);
        continue;
      }
      if (parts.size() == 4 && !parts[3].empty()) {
        const std::string& cost_str = parts[3];
        int dots = 0;
        bool num_ok = !cost_str.empty() && cost_str.front() != '.' &&
                      cost_str.back() != '.';
        for (char c : cost_str) {
          if (c == '.') {
            if (++dots > 1) {
              num_ok = false;
              break;
            }
          } else if (c < '0' || c > '9') {
            num_ok = false;
            break;
          }
        }
        bool pos = false;
        if (num_ok) {
          for (char c : cost_str)
            if (c >= '1' && c <= '9')
              pos = true;
        }
        if (!num_ok || !pos) {
          if (++bad_lines <= 5)
            errors.push_back(u8"rules.tsv 第 " + n +
                             u8" 行：代价应为正数，现在是 " + cost_str);
          continue;
        }
      }
      ++count;
    }
    if (bad_lines > 5)
      errors.push_back(u8"rules.tsv 另有 " + std::to_string(bad_lines - 5) +
                       u8" 行格式不对");
    if (count == 0)
      errors.push_back(u8"rules.tsv 没有有效规则");
  }

  static std::string strip_lua_comments_and_strings(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    const size_t n = text.size();
    size_t i = 0;
    while (i < n) {
      const char c = text[i];
      if (c == '-' && i + 1 < n && text[i + 1] == '-') {
        const size_t j = i + 2;
        if (j < n && text[j] == '[') {
          size_t k = j + 1;
          while (k < n && text[k] == '=')
            ++k;
          if (k < n && text[k] == '[') {
            const size_t eq = k - (j + 1);
            i = k + 1;
            while (i < n) {
              if (text[i] == ']') {
                size_t m = i + 1;
                while (m < n && m - (i + 1) < eq && text[m] == '=')
                  ++m;
                if (m - (i + 1) == eq && m < n && text[m] == ']') {
                  i = m + 1;
                  break;
                }
              }
              ++i;
            }
            out += ' ';
            continue;
          }
        }
        i += 2;
        while (i < n && text[i] != '\n')
          ++i;
        out += ' ';
      } else if (c == '[') {
        size_t k = i + 1;
        while (k < n && text[k] == '=')
          ++k;
        if (k < n && text[k] == '[') {
          const size_t eq = k - (i + 1);
          i = k + 1;
          while (i < n) {
            if (text[i] == ']') {
              size_t m = i + 1;
              while (m < n && m - (i + 1) < eq && text[m] == '=')
                ++m;
              if (m - (i + 1) == eq && m < n && text[m] == ']') {
                i = m + 1;
                break;
              }
            }
            ++i;
          }
          out += ' ';
          continue;
        }
        out += c;
        ++i;
      } else if (c == '"' || c == '\'') {
        const char q = c;
        ++i;
        while (i < n) {
          if (text[i] == '\\') {
            i += 2;
          } else if (text[i] == q) {
            ++i;
            break;
          } else {
            ++i;
          }
        }
        out += ' ';
      } else {
        out += c;
        ++i;
      }
    }
    return out;
  }

  static bool has_lua_global_ref(const std::string& stripped,
                                 const char* ident,
                                 char next_char) {
    auto is_ident = [](unsigned char c) {
      return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
             (c >= '0' && c <= '9') || c == '_';
    };
    auto is_ws = [](unsigned char c) {
      return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' ||
             c == '\f';
    };
    const size_t len = std::strlen(ident);
    size_t pos = 0;
    while ((pos = stripped.find(ident, pos)) != std::string::npos) {
      if (pos == 0 || !is_ident((unsigned char)stripped[pos - 1])) {
        size_t j = pos + len;
        while (j < stripped.size() && is_ws((unsigned char)stripped[j]))
          ++j;
        if (j < stripped.size() && stripped[j] == next_char)
          return true;
      }
      pos += len;
    }
    return false;
  }

  void check_hook(const std::string& data) {
    if (!valid_utf8(data)) {
      errors.push_back(u8"hook.lua 不是 UTF-8");
      return;
    }
    std::string text =
        starts_with(data, "\xEF\xBB\xBF") ? data.substr(3) : data;
    const std::string stripped = strip_lua_comments_and_strings(text);
    bool has_code = false;
    for (char c : stripped) {
      if (c != ' ' && c != '\t' && c != '\n' && c != '\r' && c != '\v' &&
          c != '\f') {
        has_code = true;
        break;
      }
    }
    if (!has_code) {
      errors.push_back(u8"hook.lua 为空");
      return;
    }
    struct Rule {
      const char* label;
      const char* ident;
      char next_char;
    };
    static const Rule rules[] = {
        {"os.", "os", '.'},           {"io.", "io", '.'},
        {"package.", "package", '.'}, {"require(", "require", '('},
        {"dofile(", "dofile", '('},   {"loadfile(", "loadfile", '('},
        {"debug.", "debug", '.'},
    };
    for (const auto& r : rules) {
      if (has_lua_global_ref(stripped, r.ident, r.next_char))
        errors.push_back(std::string(u8"hook.lua 禁止使用沙盒外全局符号：") +
                         r.label);
    }
  }

  static bool valid_setting_key(const std::string& s) {
    if (s.empty() || s.size() > 64)
      return false;
    for (char c : s) {
      const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '_';
      if (!ok)
        return false;
    }
    return true;
  }

  static std::optional<double> parse_finite_number(const std::string& s) {
    return detail::parse_finite_number(s);
  }

  void check_settings() {
    if (!manifest.has("settings"))
      return;
    auto map_it = manifest.maps.find("settings");
    if (map_it == manifest.maps.end() || map_it->second.empty()) {
      errors.push_back(u8"settings 应为非空映射");
      return;
    }
    const auto& raw = map_it->second;
    std::vector<std::string> ordered;
    auto mk_it = manifest.map_keys.find("settings");
    if (mk_it != manifest.map_keys.end()) {
      ordered = mk_it->second;
    } else {
      for (const auto& kv : raw)
        ordered.push_back(kv.first);
    }
    for (const auto& key : ordered) {
      auto rv = raw.find(key);
      if (rv == raw.end())
        continue;
      if (!valid_setting_key(key)) {
        errors.push_back(u8"settings 的键只能用字母、数字和 _：" + key);
        continue;
      }
      auto spec_opt = detail::inline_map(rv->second);
      if (!spec_opt) {
        errors.push_back(u8"settings." + key + u8" 应为 {...} 映射");
        continue;
      }
      const auto& spec = *spec_opt;
      auto get_s = [&](const char* k) -> std::string {
        auto it = spec.find(k);
        return it == spec.end() ? "" : it->second;
      };
      const std::string stype = get_s("type");
      if (stype != "bool" && stype != "slider" && stype != "select") {
        errors.push_back(u8"settings." + key +
                         u8" 的 type 只能是 bool、slider 或 select，现在是 " +
                         stype);
        continue;
      }
      const std::string label = get_s("label");
      if (label.empty())
        errors.push_back(u8"settings." + key + u8" 缺少 label");
      if (stype == "bool") {
        const std::string dval = get_s("default");
        if (dval != "true" && dval != "false")
          errors.push_back(u8"settings." + key +
                           u8" 的 default 只能是 true 或 false，现在是 " +
                           dval);
      } else if (stype == "slider") {
        const auto vmin = parse_finite_number(get_s("min"));
        const auto vmax = parse_finite_number(get_s("max"));
        const auto vdef = parse_finite_number(get_s("default"));
        if (!vmin || !vmax || !vdef || !(*vmin < *vmax) || *vdef < *vmin ||
            *vdef > *vmax) {
          errors.push_back(u8"settings." + key +
                           u8" 的 min、max、default 应为有效数字且满足 min <= "
                           u8"default <= max");
        }
        const std::string step_raw = get_s("step");
        if (!step_raw.empty()) {
          const auto vstep = parse_finite_number(step_raw);
          if (!vstep || *vstep <= 0)
            errors.push_back(u8"settings." + key +
                             u8" 的 step 应为正数，现在是 " + step_raw);
        }
      } else if (stype == "select") {
        const std::string opts_raw = get_s("options");
        std::set<std::string> seen_vals;
        bool ok = !opts_raw.empty();
        if (ok) {
          for (const auto& item : split(opts_raw, '|')) {
            const size_t colon = item.find(':');
            if (colon == std::string::npos) {
              ok = false;
              break;
            }
            const std::string ov = trim(item.substr(0, colon));
            const std::string ot = trim(item.substr(colon + 1));
            if (ov.empty() || ot.empty() || seen_vals.count(ov)) {
              ok = false;
              break;
            }
            seen_vals.insert(ov);
          }
        }
        if (!ok) {
          errors.push_back(u8"settings." + key +
                           u8" 的 options 应为「值:名称|值:名称」");
        } else {
          const std::string dval = get_s("default");
          if (!seen_vals.count(dval))
            errors.push_back(u8"settings." + key +
                             u8" 的 default 不在 options 里：" + dval);
        }
      }
    }
  }

  static bool is_unit_open_float(const std::string& s) {
    const size_t dot = s.find('.');
    if (dot == std::string::npos || dot == 0 || dot + 1 == s.size())
      return false;
    for (size_t i = 0; i < dot; ++i)
      if (s[i] != '0')
        return false;
    bool has_non_zero = false;
    for (size_t i = dot + 1; i < s.size(); ++i) {
      if (s[i] < '0' || s[i] > '9')
        return false;
      if (s[i] != '0')
        has_non_zero = true;
    }
    return has_non_zero;
  }

  static bool is_reranker_weight(const std::string& s) {
    if (s.empty())
      return false;
    size_t dot = s.find('.');
    if (dot != std::string::npos && s.find('.', dot + 1) != std::string::npos)
      return false;
    if (dot == 0 || (dot != std::string::npos && dot + 1 >= s.size()))
      return false;
    for (size_t i = 0; i < s.size(); ++i) {
      if (i == dot)
        continue;
      if (s[i] < '0' || s[i] > '9')
        return false;
    }
    char* end = nullptr;
    double v = std::strtod(s.c_str(), &end);
    return end && *end == '\0' && v >= 0.0 && v <= 5.0;
  }

  void check_model(const std::string& data) {
    if (data.empty()) {
      errors.push_back(u8"model.gguf 为空");
    } else if (data.size() < 4 || data.compare(0, 4, "GGUF") != 0) {
      errors.push_back(u8"model.gguf 不是有效的 GGUF 文件（文件头不是 GGUF）");
    }
    if (manifest.has("arch")) {
      const std::string arch = manifest.str("arch");
      if (arch != "gpt2" && arch != "llama" && arch != "qwen2" &&
          arch != "qwen3" && arch != "qwen35")
        errors.push_back(
            u8"arch 只能是 gpt2、llama、qwen2、qwen3 或 qwen35，现在是 " +
            arch);
    }
    if (manifest.has("role")) {
      const std::string role = manifest.str("role");
      if (role != "primary" && role != "reranker")
        errors.push_back(u8"role 只能是 primary 或 reranker，现在是 " + role);
    }
    if (manifest.has("tokenizer")) {
      const std::string tok = manifest.str("tokenizer");
      auto files_it = manifest.maps.find("files");
      if (tok.empty() || !valid_file_name(tok))
        errors.push_back(u8"tokenizer 应为插件内的文件名，现在是 " + tok);
      else if (files_it == manifest.maps.end() || !files_it->second.count(tok))
        errors.push_back(u8"tokenizer 指定的 " + tok +
                         u8" 不在 manifest 的 files 里");
    }
    if (manifest.has("context")) {
      const std::string ctx = manifest.str("context");
      bool all_digits = !ctx.empty();
      bool has_non_zero = false;
      for (char c : ctx) {
        if (c < '0' || c > '9') {
          all_digits = false;
          break;
        }
        if (c != '0')
          has_non_zero = true;
      }
      if (!all_digits || !has_non_zero)
        errors.push_back(u8"context 应为正整数，现在是 " + ctx);
    }
    for (const char* key : {"tau", "repick_tau"}) {
      if (manifest.has(key)) {
        const std::string val = manifest.str(key);
        if (!is_unit_open_float(val))
          errors.push_back(std::string(key) +
                           u8" 应为 0 到 1 之间的小数，现在是 " + val);
      }
    }
    if (manifest.has("reranker_weight")) {
      const std::string val = manifest.str("reranker_weight");
      if (!is_reranker_weight(val))
        errors.push_back(u8"reranker_weight 应为 0 到 5 之间的数字，现在是 " +
                         val);
    }
  }
};

// MARK: - 插件

struct PluginSettingOption {
  std::string value;
  std::string title;
};

struct PluginSetting {
  std::string key;
  std::string type;  // "bool" | "slider" | "select"
  std::string label;
  std::string default_value;
  double min_value = 0.0;
  double max_value = 1.0;
  double step = 0.0;
  std::string unit;
  std::string hint;
  std::vector<PluginSettingOption> options;
};

inline std::vector<PluginSetting> parse_plugin_settings(const Manifest& m) {
  std::vector<PluginSetting> out;
  auto map_it = m.maps.find("settings");
  if (map_it == m.maps.end() || map_it->second.empty())
    return out;
  const auto& raw = map_it->second;
  std::vector<std::string> ordered;
  auto mk_it = m.map_keys.find("settings");
  if (mk_it != m.map_keys.end()) {
    ordered = mk_it->second;
  } else {
    for (const auto& kv : raw)
      ordered.push_back(kv.first);
  }
  for (const auto& key : ordered) {
    auto rv = raw.find(key);
    if (rv == raw.end())
      continue;
    auto spec_opt = detail::inline_map(rv->second);
    if (!spec_opt)
      continue;
    const auto& spec = *spec_opt;
    auto get_s = [&](const char* k) -> std::string {
      auto it = spec.find(k);
      return it == spec.end() ? "" : it->second;
    };
    const std::string stype = get_s("type");
    const std::string label = get_s("label");
    if (label.empty() ||
        (stype != "bool" && stype != "slider" && stype != "select"))
      continue;
    PluginSetting s;
    s.key = key;
    s.type = stype;
    s.label = label;
    s.default_value = get_s("default");
    s.min_value = detail::parse_finite_number(get_s("min")).value_or(0.0);
    s.max_value = detail::parse_finite_number(get_s("max")).value_or(1.0);
    s.step = detail::parse_finite_number(get_s("step")).value_or(0.0);
    s.unit = get_s("unit");
    s.hint = get_s("hint");
    if (stype == "select") {
      const std::string opts_raw = get_s("options");
      if (!opts_raw.empty()) {
        for (const auto& item : split(opts_raw, '|')) {
          const size_t colon = item.find(':');
          if (colon == std::string::npos)
            continue;
          const std::string ov = trim(item.substr(0, colon));
          const std::string ot = trim(item.substr(colon + 1));
          if (!ov.empty() && !ot.empty())
            s.options.push_back({ov, ot});
        }
      }
    }
    out.push_back(std::move(s));
  }
  return out;
}

struct Plugin {
  std::string id;
  std::string type;
  std::string name;
  std::string version;
  std::string author;
  std::string license;
  std::string homepage;
  std::string source;
  std::string description;  // 设置里名字后面的一句说明（可选）
  std::string
      label;  // 辅助码插件生成词库时写在文件头里的名字（可选，没有时用 name）
  std::string readme;  // 可选的插件说明文档（README.md）
  std::vector<PluginSetting>
      settings;  // 声明式插件设置项（manifest 的 settings:）
  std::string model_arch;  // 模型架构（gpt2 | llama | qwen2 | qwen3 |
                           // qwen35，type == "model" 时有效）
  std::string model_role =
      "primary";  // 模型角色（primary | reranker，type == "model" 时有效）
  std::string model_tau;         // 模型阈值 tau（可选）
  std::string model_repick_tau;  // 重选阈值 repick_tau（可选）
  std::string model_reranker_weight;  // 重排融合权重 reranker_weight（可选）
  int64_t model_size_bytes = 0;  // model.gguf 字节数
  std::string model_eval;        // 自报评测成绩摘要（可选）
  fs::path dir;
  bool builtin = false;
  bool overrides = false;  // 用户插件，id 和某个内置插件相同（盖住了它）
  bool has_static_skin = false;  // 主题清单列出了 skin.yaml，供插件中心提示选装
  std::string preview_sha256;  // 仅记录主题预览图的摘要，扫描时不缓存图片
  std::vector<std::string>
      problems;  // 不能用的原因。非空时不出现在输入方式、辅助码的选项里

  bool usable() const { return problems.empty(); }
  // 列表里的唯一键：同 id 的内置、用户插件可能同时列出（用户的有问题时）。
  std::string key() const { return (builtin ? "builtin/" : "user/") + id; }
  std::string type_name() const {
    if (type == "shuangpin")
      return u8"双拼方案";
    if (type == "aux")
      return u8"辅助码";
    if (type == "table")
      return u8"形码方案";
    if (type == "dict")
      return u8"词库";
    if (type == "theme")
      return u8"主题";
    if (type == "keymap")
      return u8"键位映射";
    if (type == "phrase")
      return u8"短语";
    if (type == "hook")
      return u8"Lua 钩子";
    if (type == "algebra")
      return u8"规则";
    if (type == "model")
      return u8"语言模型";
    return type;
  }
};

// 内置插件的排列顺序；其余的（用户导入的）按名字排在后面。
inline const std::vector<std::string>& builtin_order() {
  static const std::vector<std::string> v = {
      "zrm", "flypy", "mspy", "sogou", "aux-zrm", "aux-flypy", "aux-moqi"};
  return v;
}

struct Folder {
  Files files;
  std::map<std::string, std::string> hashes;
  std::map<std::string, int64_t> sizes;
  std::optional<std::string> manifest;
  std::vector<std::string> errors;
};

// 文件夹里的文件（不含 manifest.yaml）。子文件夹、链接算错误。
// 对 model.gguf 改用 64 KB 流式 SHA-256，仅保留前 4 字节供魔数校验，
// 避免数百 MB 模型文件整份进入内存。
inline Folder read_folder(const fs::path& dir) {
  Folder out;
  std::error_code ec;
  std::vector<std::pair<std::string, fs::path>> entries;
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end;
       it.increment(ec))
    entries.emplace_back(u8name(it->path()), it->path());
  std::sort(entries.begin(), entries.end());
  for (const auto& e : entries) {
    const std::string& name = e.first;
    if (ignored_name(name) || name == "manifest.yaml")
      continue;
    std::error_code sec;
    if (fs::symlink_status(e.second, sec).type() != fs::file_type::regular) {
      out.errors.push_back(name +
                           u8"：插件里只能有普通文件，不能有文件夹或链接");
      continue;
    }
    const std::string ext = lower(path_extension(name));
    if (name == "model.gguf" || font_only_extensions().count(ext)) {
      std::error_code fec;
      const auto fsz = fs::file_size(e.second, fec);
      if (!fec && fsz > 1024 * 1024) {
        std::string digest, head4;
        int64_t sz = 0;
        if (sha256_file(e.second, &digest, &head4, &sz)) {
          out.files[name] = std::move(head4);
          out.hashes[name] = std::move(digest);
          out.sizes[name] = sz;
        } else {
          out.errors.push_back(name + u8" 读不出来");
        }
        continue;
      }
    }
    std::string data;
    if (read_file(e.second, &data))
      out.files[name] = std::move(data);
    else
      out.errors.push_back(name + u8" 读不出来");
  }
  const fs::path mpath = dir / "manifest.yaml";
  std::error_code sec;
  if (fs::symlink_status(mpath, sec).type() == fs::file_type::regular) {
    std::string text;
    if (read_file(mpath, &text) && valid_utf8(text))
      out.manifest = text;
  }
  return out;
}

inline Plugin make_plugin_from_manifest(
    const std::string& folder,
    const fs::path& dir,
    bool builtin,
    const Manifest& m,
    const std::vector<std::string>& problems,
    const Files* files = nullptr,
    const std::map<std::string, int64_t>* sizes = nullptr) {
  Plugin p;
  p.id = folder;
  p.type = m.str("type");
  if (p.type == "theme" && problems.empty()) {
    const auto items = m.maps.find("files");
    if (items != m.maps.end()) {
      p.has_static_skin = items->second.count("skin.yaml") != 0;
      auto preview = items->second.find("preview.png");
      if (preview != items->second.end())
        p.preview_sha256 = lower(preview->second);
    }
  }
  p.name = m.str("name", folder);
  p.version = m.str("version");
  p.author = m.str("author");
  p.license = m.str("license");
  p.homepage = m.str("homepage");
  p.source = m.str("source");
  p.description = m.str("description");
  p.label = m.get("label") ? m.str("label") : m.str("name", folder);
  if (files) {
    auto it = files->find("README.md");
    if (it != files->end() && it->second.size() <= Check::kReadmeMaxBytes &&
        valid_utf8(it->second)) {
      p.readme = starts_with(it->second, "\xEF\xBB\xBF") ? it->second.substr(3)
                                                         : it->second;
    }
  } else {
    const fs::path rpath = dir / "README.md";
    std::error_code sec;
    if (fs::symlink_status(rpath, sec).type() == fs::file_type::regular) {
      std::string rtext;
      if (read_file(rpath, &rtext) && rtext.size() <= Check::kReadmeMaxBytes &&
          valid_utf8(rtext)) {
        p.readme = starts_with(rtext, "\xEF\xBB\xBF") ? rtext.substr(3) : rtext;
      }
    }
  }
  p.settings = parse_plugin_settings(m);
  if (p.type == "dict" && m.str("lang") != "en") {
    bool has_boost = false;
    for (const auto& s : p.settings) {
      if (s.key == "boost") {
        has_boost = true;
        break;
      }
    }
    if (!has_boost) {
      PluginSetting ps;
      ps.key = "boost";
      ps.type = "bool";
      ps.label = "优先出词";
      ps.default_value = "false";
      ps.hint =
          "默认仅作备选（不抢日常首选），手选一次即由当前 App "
          "记忆提权；仅建议个人小词库或术语表开启。";
      p.settings.push_back(std::move(ps));
    }
  }
  if (p.type == "model") {
    p.model_arch = m.str("arch", "gpt2");
    p.model_role = (m.str("role") == "reranker") ? "reranker" : "primary";
    p.model_tau = m.str("tau");
    p.model_repick_tau = m.str("repick_tau");
    p.model_reranker_weight = m.str("reranker_weight");
    if (sizes && sizes->count("model.gguf")) {
      p.model_size_bytes = sizes->at("model.gguf");
    } else if (files && files->count("model.gguf")) {
      p.model_size_bytes = static_cast<int64_t>(files->at("model.gguf").size());
    } else {
      std::error_code fec;
      const auto sz = fs::file_size(dir / "model.gguf", fec);
      if (!fec)
        p.model_size_bytes = static_cast<int64_t>(sz);
    }
    auto eval_it = m.maps.find("eval");
    if (eval_it != m.maps.end()) {
      std::vector<std::string> parts;
      auto add_kv = [&](const char* key, const std::string& prefix) {
        auto kv = eval_it->second.find(key);
        if (kv != eval_it->second.end() && !kv->second.empty())
          parts.push_back(prefix + kv->second);
      };
      add_kv("dataset", "");
      add_kv("exact", "exact ");
      add_kv("strict", "strict ");
      p.model_eval = join(parts, u8" · ");
    }
  }
  p.dir = dir;
  p.builtin = builtin;
  p.problems = problems;
  return p;
}

inline Plugin make_plugin(
    const std::string& folder,
    const fs::path& dir,
    bool builtin,
    const Check& check,
    const std::vector<std::string>& read_errors,
    const Files* files = nullptr,
    const std::map<std::string, int64_t>* sizes = nullptr) {
  std::vector<std::string> problems = read_errors;
  problems.insert(problems.end(), check.errors.begin(), check.errors.end());
  return make_plugin_from_manifest(folder, dir, builtin, check.manifest,
                                   problems, files, sizes);
}

// 插件文件夹里每一项的名字、类型、大小、修改时间。有一项变了就要重新读、
// 重新核对；读不出目录时返回空。
inline std::string folder_stamp(const fs::path& dir) {
  std::error_code ec;
  std::vector<std::string> items;
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end;
       it.increment(ec)) {
    std::error_code sec;
    const auto type = fs::symlink_status(it->path(), sec).type();
    std::string item =
        u8name(it->path()) + '\t' + std::to_string(static_cast<int>(type));
    if (type == fs::file_type::regular) {
      std::error_code fec, tec;
      const auto size = fs::file_size(it->path(), fec);
      const auto mtime = fs::last_write_time(it->path(), tec);
      if (fec || tec)
        return std::string();
      item += '\t' + std::to_string(size) + '\t' +
              std::to_string(
                  static_cast<long long>(mtime.time_since_epoch().count()));
    }
    items.push_back(std::move(item));
  }
  if (ec)
    return std::string();
  std::sort(items.begin(), items.end());
  return join(items, "\n");
}

// 跨进程持久化扫描缓存（user_plugins/.scan_cache.tsv）：
// 只记录已校验通过的目录指纹（key -> sha256(folder_stamp)），
// 新进程冷启动（如打开插件中心）命中时只读 manifest.yaml + README.md + stat，
// 跳过数百 MB 模型重复 SHA-256。文件大小/修改时间/增删或 Nova 版本变化即失效。
inline std::map<std::string, std::string> load_disk_scan_cache(
    const fs::path& cache_file) {
  std::map<std::string, std::string> out;
  if (cache_file.empty())
    return out;
  std::string text;
  if (!read_file(cache_file, &text))
    return out;
  const std::string ver = resolve_nova_version(kRawNovaVersion);
  size_t pos = 0;
  while (pos < text.size()) {
    size_t end = text.find('\n', pos);
    if (end == std::string::npos)
      end = text.size();
    std::string line = text.substr(pos, end - pos);
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    const size_t t1 = line.find('\t');
    const size_t t2 = (t1 == std::string::npos) ? t1 : line.find('\t', t1 + 1);
    if (t1 != std::string::npos && t2 != std::string::npos &&
        line.substr(0, t1) == ver) {
      out[line.substr(t1 + 1, t2 - t1 - 1)] = line.substr(t2 + 1);
    }
    pos = (end < text.size()) ? end + 1 : text.size();
  }
  return out;
}

inline void save_disk_scan_cache(
    const fs::path& cache_file,
    const std::map<std::string, std::string>& entries) {
  if (cache_file.empty())
    return;
  const std::string ver = resolve_nova_version(kRawNovaVersion);
  std::string body;
  for (const auto& kv : entries) {
    body += ver;
    body += '\t';
    body += kv.first;
    body += '\t';
    body += kv.second;
    body += '\n';
  }
  std::error_code ec;
  fs::path tmp = cache_file;
  tmp += ".tmp";
  if (!write_file(tmp, body))
    return;
  fs::rename(tmp, cache_file, ec);
  if (ec) {
    fs::remove(tmp, ec);
    write_file(cache_file, body);
  }
}

// 命中持久化缓存时仅读 manifest.yaml 与可选 README.md，跳过大文件重算哈希。
inline std::optional<Plugin> load_plugin_fast(const fs::path& dir,
                                              bool builtin) {
  const fs::path mpath = dir / "manifest.yaml";
  std::error_code sec;
  if (fs::symlink_status(mpath, sec).type() != fs::file_type::regular)
    return std::nullopt;
  std::string text;
  if (!read_file(mpath, &text) || !valid_utf8(text))
    return std::nullopt;
  std::vector<std::string> errors;
  const Manifest m = parse_manifest(text, &errors);
  if (!errors.empty())
    return std::nullopt;
  return make_plugin_from_manifest(u8name(dir), dir, builtin, m, {});
}

// 一个插件文件夹（只核对文件和 SHA-256，不查覆盖率）。没有 manifest.yaml
// 时返回空。
//
// 同一个文件夹的文件没变（folder_stamp 一样）时优先复用进程内缓存，
// 其次复用跨进程持久化缓存（disk_cache），不再整份读出、重算 SHA-256。
inline std::optional<Plugin> load_plugin(
    const fs::path& dir,
    bool builtin,
    std::map<std::string, std::string>* disk_cache = nullptr,
    bool* disk_dirty = nullptr) {
  struct Cached {
    std::string stamp;
    std::optional<Plugin> plugin;
  };
  static std::mutex mu;
  static std::map<std::string, Cached> cache;
  const std::string key = (builtin ? "b:" : "u:") + dir.u8string();
  const std::string stamp = folder_stamp(dir);
  if (!stamp.empty()) {
    std::lock_guard<std::mutex> lock(mu);
    auto it = cache.find(key);
    if (it != cache.end() && it->second.stamp == stamp)
      return it->second.plugin;
  }
  const std::string stamp_hash = stamp.empty() ? std::string() : sha256(stamp);
  if (disk_cache && !stamp_hash.empty()) {
    auto dit = disk_cache->find(key);
    if (dit != disk_cache->end() && dit->second == stamp_hash) {
      auto fast = load_plugin_fast(dir, builtin);
      if (fast && folder_stamp(dir) == stamp) {
        std::lock_guard<std::mutex> lock(mu);
        cache[key] = Cached{stamp, fast};
        return fast;
      }
    }
  }
  const std::string folder = u8name(dir);
  Folder f = read_folder(dir);
  std::optional<Plugin> out;
  if (f.manifest) {
    const Check check(f.files, *f.manifest, &folder, nullptr, nullptr,
                      resolve_nova_version(kRawNovaVersion), &f.hashes);
    out =
        make_plugin(folder, dir, builtin, check, f.errors, &f.files, &f.sizes);
  }
  // 读的过程中文件又变了（正在安装、下载）：不记，下次重新读。
  if (!stamp.empty() && folder_stamp(dir) == stamp) {
    {
      std::lock_guard<std::mutex> lock(mu);
      cache[key] = Cached{stamp, out};
    }
    if (disk_cache && !stamp_hash.empty()) {
      if (out && out->usable()) {
        auto dit = disk_cache->find(key);
        if (dit == disk_cache->end() || dit->second != stamp_hash) {
          (*disk_cache)[key] = stamp_hash;
          if (disk_dirty)
            *disk_dirty = true;
        }
      } else if (disk_cache->erase(key) > 0 && disk_dirty) {
        *disk_dirty = true;
      }
    }
  }
  return out;
}

inline bool is_enabled(const std::map<std::string, bool>& choices,
                       const std::string& id,
                       bool builtin,
                       const std::string& type = "");

// 只读 manifest.yaml 取出插件类型（几百字节，不碰模型等大文件）。
inline std::string peek_manifest_type(const fs::path& dir) {
  const fs::path mpath = dir / "manifest.yaml";
  std::error_code sec;
  if (fs::symlink_status(mpath, sec).type() != fs::file_type::regular)
    return std::string();
  std::string text;
  if (!read_file(mpath, &text) || !valid_utf8(text))
    return std::string();
  std::vector<std::string> ignore;
  return parse_manifest(text, &ignore).str("type");
}

// 列出 builtin、user 两个目录下的插件，用户的盖住同 id 的内置。只核对文件和
// SHA-256，不查覆盖率。
//
// 传了 only_enabled / only_type 时，在读取插件大文件与计算 SHA-256 之前先按
// manifest.yaml 过滤，避免已停用或不相干的数百 MB 语言模型在首次冷扫描时被
// 整份读入校验（nova-windows#44）。
inline std::vector<Plugin> scan(
    const fs::path& builtin,
    const fs::path& user,
    const std::map<std::string, bool>* only_enabled = nullptr,
    const std::string& only_type = "") {
  const fs::path cache_file =
      user.empty() ? fs::path() : user / ".scan_cache.tsv";
  std::map<std::string, std::string> disk_cache =
      load_disk_scan_cache(cache_file);
  bool disk_dirty = false;
  std::map<std::string, Plugin> by_id;
  for (int pass = 0; pass < 2; ++pass) {
    const fs::path& root = pass == 0 ? builtin : user;
    const bool is_builtin = pass == 0;
    if (root.empty())
      continue;
    std::error_code ec;
    std::vector<std::pair<std::string, fs::path>> names;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end;
         it.increment(ec))
      names.emplace_back(u8name(it->path()), it->path());
    std::sort(names.begin(), names.end());
    for (const auto& n : names) {
      if (starts_with(n.first, "."))
        continue;
      std::error_code dec;
      if (!fs::is_directory(n.second, dec))
        continue;
      if (only_enabled || !only_type.empty()) {
        if (only_enabled) {
          auto it = only_enabled->find(n.first);
          if (it != only_enabled->end() && !it->second)
            continue;
        }
        const std::string type = peek_manifest_type(n.second);
        if (type.empty())
          continue;
        if (!only_type.empty() && type != only_type)
          continue;
        if (only_enabled &&
            !is_enabled(*only_enabled, n.first, is_builtin, type))
          continue;
      }
      auto plugin = load_plugin(n.second, is_builtin, &disk_cache, &disk_dirty);
      if (!plugin)
        continue;
      auto old = by_id.find(n.first);
      if (!is_builtin && old != by_id.end() && old->second.builtin) {
        // 内置插件改不了类型：同 id 不同类型的用户插件不用。
        if (old->second.type != plugin->type)
          plugin->problems.push_back(u8"和内置的「" + old->second.name +
                                     u8"」同 id，类型却不同");
        plugin->overrides = true;
        // 有问题的用户插件不盖住内置的，两个都列出来，用户的显示问题。
        if (!plugin->usable()) {
          by_id["user/" + n.first] = *plugin;
          continue;
        }
      }
      by_id[n.first] = *plugin;
    }
  }
  if (disk_dirty)
    save_disk_scan_cache(cache_file, disk_cache);
  std::vector<Plugin> out;
  for (auto& kv : by_id)
    out.push_back(std::move(kv.second));
  const auto& order = builtin_order();
  auto rank = [&](const std::string& id) {
    auto it = std::find(order.begin(), order.end(), id);
    return it == order.end() ? order.size() + 1 : size_t(it - order.begin());
  };
  std::sort(out.begin(), out.end(), [&](const Plugin& a, const Plugin& b) {
    const size_t ia = rank(a.id), ib = rank(b.id);
    if (ia != ib)
      return ia < ib;
    if (a.name != b.name)
      return a.name < b.name;
    if (a.id != b.id)
      return a.id < b.id;
    return a.builtin != b.builtin ? a.builtin : a.key() < b.key();
  });
  return out;
}

// 能用的那份插件（用户的优先，有问题时退回内置的），没有就是空。服务按它找选中双拼方案的文件夹。
inline std::optional<Plugin> find_usable(const fs::path& builtin,
                                         const fs::path& user,
                                         const std::string& id,
                                         const std::string& type) {
  if (!valid_id(id))
    return std::nullopt;
  std::optional<Plugin> b;
  std::error_code ec;
  if (!builtin.empty() && fs::is_directory(builtin / fs::u8path(id), ec))
    b = load_plugin(builtin / fs::u8path(id), true);
  if (!user.empty() && fs::is_directory(user / fs::u8path(id), ec)) {
    auto u = load_plugin(user / fs::u8path(id), false);
    if (u && b && b->type != u->type)
      u->problems.push_back(u8"和内置的「" + b->name + u8"」同 id，类型却不同");
    if (u && u->usable() && u->type == type)
      return u;
  }
  if (b && b->usable() && b->type == type)
    return b;
  return std::nullopt;
}

// MARK: - 导入

struct ImportResult {
  bool ok = false;
  std::vector<std::string> problems;  // 校验没通过的原因（ok 为假时）
  std::string failure;  // 校验通过了但没装上（写文件失败）
  Plugin plugin;
  std::vector<std::string> warnings;

  std::string message() const {
    return failure.empty() ? join(problems, "\n") : failure;
  }
};

// 解开后的根：manifest.yaml 在根上；Finder「压缩」出来的 zip
// 外面多一层同名文件夹，也认。
inline fs::path plugin_root(const fs::path& dir) {
  std::error_code ec;
  if (fs::exists(dir / "manifest.yaml", ec))
    return dir;
  std::vector<fs::path> names;
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end;
       it.increment(ec))
    if (!ignored_name(u8name(it->path())))
      names.push_back(it->path());
  if (names.size() == 1 && fs::exists(names[0] / "manifest.yaml", ec))
    return names[0];
  return dir;
}

inline std::string random_suffix() {
  std::random_device rd;
  std::mt19937_64 gen(((uint64_t)rd() << 32) ^ rd());
  char buf[24];
  std::snprintf(buf, sizeof(buf), "%016llx", (unsigned long long)gen());
  return buf;
}

// 校验一个解开的插件文件夹，通过后放进 user 目录。builtins：已有的内置插件（同
// id 不同类型的不收）。 base：辅助码插件才调，算覆盖率用（读约 39 MB
// 的词条表）。
inline ImportResult install_folder(
    const fs::path& root,
    const fs::path& user,
    const std::vector<Plugin>& builtins,
    const Syllables* syllables,
    const std::function<std::optional<BaseChars>()>& base,
    const std::string& nova_version = resolve_nova_version(kRawNovaVersion),
    const std::string& confirmed_manifest = {}) {
  ImportResult r;
  Folder f = read_folder(root);
  if (!f.manifest) {
    r.problems = f.errors;
    r.problems.push_back(u8"没有 manifest.yaml");
    return r;
  }
  // 用户确认后源包可能被替换。清单绑定了每个文件的摘要，下面照常校验全部内容。
  if (!confirmed_manifest.empty() &&
      sha256(*f.manifest) != confirmed_manifest) {
    r.failure = u8"确认后插件内容发生变化，请重新导入。";
    return r;
  }
  std::vector<std::string> ignore;
  std::optional<BaseChars> chars;
  if (parse_manifest(*f.manifest, &ignore).str("type") == "aux" && base)
    chars = base();
  const Check check(f.files, *f.manifest, nullptr, syllables,
                    chars ? &*chars : nullptr, nova_version, &f.hashes);
  r.problems = f.errors;
  r.problems.insert(r.problems.end(), check.errors.begin(), check.errors.end());
  const std::string id = check.manifest.str("id");
  for (const auto& old : builtins)
    if (old.builtin && old.id == id && old.type != check.manifest.str("type")) {
      r.problems.push_back(u8"和内置的「" + old.name + u8"」同 id，类型却不同");
      break;
    }
  if (!r.problems.empty())
    return r;

  // 先写到同一目录下的临时文件夹，再换上去：中途失败不会留下半个插件。
  std::error_code ec;
  fs::create_directories(user, ec);
  const fs::path staging = user / (".importing-" + random_suffix());
  fs::create_directories(staging, ec);
  bool written = !ec && write_file(staging / "manifest.yaml", *f.manifest);
  for (const auto& kv : f.files) {
    if (!written)
      break;
    if (f.hashes.count(kv.first)) {
      std::error_code cec;
      fs::copy_file(root / fs::u8path(kv.first), staging / fs::u8path(kv.first),
                    fs::copy_options::overwrite_existing, cec);
      written = !cec;
    } else {
      written = write_file(staging / fs::u8path(kv.first), kv.second);
    }
  }
  const fs::path target = user / fs::u8path(id);
  if (written) {
    fs::remove_all(target, ec);
    ec.clear();
    fs::rename(staging, target, ec);
    written = !ec;
  }
  if (!written) {
    std::error_code ignored;
    fs::remove_all(staging, ignored);
    r.failure =
        u8"写入插件失败：" + (ec ? ec.message() : std::string(u8"写不进文件"));
    return r;
  }
  auto installed = load_plugin(target, false);
  if (!installed) {
    r.failure = u8"装好后读不出插件 " + id;
    return r;
  }
  r.ok = true;
  r.plugin = *installed;
  r.warnings = check.warnings;
  return r;
}

// MARK: - 开关

// 默认开的内置插件：原来就有的四种双拼和三种辅助码。后加的内置方案默认关，在「插件」页打开。
inline bool default_on(const std::string& id) {
  static const std::set<std::string> v = {
      "zrm", "flypy", "mspy", "sogou", "aux-zrm", "aux-flypy", "aux-moqi"};
  return v.count(id) > 0;
}

// 只记用户动过的（choices），没动过的：模型插件（type ==
// "model"）默认关，其余内置插件按 default_on，导入的插件默认开。
inline bool is_enabled(const std::map<std::string, bool>& choices,
                       const std::string& id,
                       bool builtin,
                       const std::string& type) {
  auto it = choices.find(id);
  if (it != choices.end())
    return it->second;
  if (type == "model")
    return false;
  return builtin ? default_on(id) : true;
}

// 读写 <user_data_dir>/plugin_settings/<plugin_id>.tsv（UTF-8，每行
// key\tvalue）。
inline std::map<std::string, std::string> load_plugin_settings(
    const fs::path& user_data_dir,
    const std::string& plugin_id) {
  std::map<std::string, std::string> out;
  if (!valid_id(plugin_id) || user_data_dir.empty())
    return out;
  std::string text;
  if (!read_file(
          user_data_dir / "plugin_settings" / fs::u8path(plugin_id + ".tsv"),
          &text) ||
      !valid_utf8(text))
    return out;
  if (starts_with(text, "\xEF\xBB\xBF"))
    text = text.substr(3);
  for (auto line : split(text, '\n')) {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    if (line.empty() || line[0] == '#')
      continue;
    const size_t tab = line.find('\t');
    if (tab == std::string::npos || tab == 0)
      continue;
    out[line.substr(0, tab)] = line.substr(tab + 1);
  }
  return out;
}

inline bool save_plugin_settings(
    const fs::path& user_data_dir,
    const std::string& plugin_id,
    const std::map<std::string, std::string>& values) {
  if (!valid_id(plugin_id) || user_data_dir.empty())
    return false;
  std::error_code ec;
  const fs::path dir = user_data_dir / "plugin_settings";
  fs::create_directories(dir, ec);
  if (ec)
    return false;
  std::string content;
  for (const auto& kv : values) {
    if (kv.first.empty())
      continue;
    std::string clean;
    for (char c : kv.second) {
      if (c == '\r')
        continue;
      clean += (c == '\n' || c == '\t') ? ' ' : c;
    }
    content += kv.first + "\t" + clean + "\n";
  }
  const fs::path target = dir / fs::u8path(plugin_id + ".tsv");
  const fs::path tmp = dir / fs::u8path(plugin_id + ".tsv.tmp");
  if (!write_file(tmp, content))
    return false;
  fs::rename(tmp, target, ec);
  if (ec) {
    ec.clear();
    fs::remove(target, ec);
    ec.clear();
    fs::rename(tmp, target, ec);
    if (ec) {
      fs::remove(tmp, ec);
      return false;
    }
  }
  return true;
}

}  // namespace nova_plugins
