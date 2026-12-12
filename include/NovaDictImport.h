#pragma once
// 将本地 .scel 细胞词库或 Rime .dict.yaml / .tsv / .txt 文本词库直接转换为
// 符合 Nova 规范的 type: dict 插件目录，供 nova_plugins::install_folder
// 校验与安装。 与 macOS
// NovaPluginsApp/DictImporter.swift、scripts/scel2plugin.py 保持一致。

#include "NovaPlugins.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nova_plugins {

inline bool is_raw_dict_file(const std::filesystem::path& path) {
  std::error_code ec;
  if (std::filesystem::is_directory(path, ec))
    return false;
  const std::string name = lower(path.filename().u8string());
  if (name == "manifest.yaml")
    return false;
  const std::string ext = lower(path.extension().u8string());
  return ext == ".scel" || ext == ".tsv" || ext == ".txt" || ext == ".yaml" ||
         (name.size() > 10 &&
          name.compare(name.size() - 10, 10, ".dict.yaml") == 0);
}

namespace dict_detail {

inline uint16_t read_u16_le(const std::string& data, size_t off) {
  return static_cast<uint16_t>(static_cast<unsigned char>(data[off])) |
         (static_cast<uint16_t>(static_cast<unsigned char>(data[off + 1]))
          << 8);
}

inline void append_utf8(std::string& out, uint32_t cp) {
  if (cp <= 0x7F) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FF) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp <= 0xFFFF) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp <= 0x10FFFF) {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

inline std::string decode_utf16_le_z(const std::string& data,
                                     size_t start,
                                     size_t end) {
  if (start >= data.size() || end <= start)
    return {};
  if (end > data.size())
    end = data.size();
  std::string out;
  out.reserve((end - start));
  for (size_t i = start; i + 1 < end; i += 2) {
    uint16_t u = read_u16_le(data, i);
    if (u == 0)
      break;
    uint32_t cp = u;
    if (u >= 0xD800 && u <= 0xDBFF && i + 3 < end) {
      uint16_t low = read_u16_le(data, i + 2);
      if (low >= 0xDC00 && low <= 0xDFFF) {
        cp = 0x10000u +
             (((uint32_t)(u - 0xD800u) << 10) | (uint32_t)(low - 0xDC00u));
        i += 2;
      }
    }
    append_utf8(out, cp);
  }
  return trim(out);
}

inline size_t utf8_char_count(const std::string& s) {
  size_t n = 0;
  for (unsigned char c : s) {
    if ((c & 0xC0u) != 0x80u)
      ++n;
  }
  return n;
}

inline std::string normalize_syllable(std::string s) {
  s = lower(trim(s));
  // Replace UTF-8 "ü" (0xC3 0xBC) and "u:" with "v".
  std::string norm;
  norm.reserve(s.size());
  for (size_t i = 0; i < s.size();) {
    if (i + 1 < s.size() && static_cast<unsigned char>(s[i]) == 0xC3 &&
        static_cast<unsigned char>(s[i + 1]) == 0xBC) {
      norm.push_back('v');
      i += 2;
    } else if (i + 1 < s.size() && s[i] == 'u' && s[i + 1] == ':') {
      norm.push_back('v');
      i += 2;
    } else {
      norm.push_back(s[i]);
      ++i;
    }
  }
  static const std::unordered_map<std::string, std::string> kFix = {
      {"lue", "lve"}, {"nue", "nve"}, {"qv", "qu"},
      {"xv", "xu"},   {"jv", "ju"},   {"yv", "yu"},
  };
  auto it = kFix.find(norm);
  if (it != kFix.end())
    norm = it->second;
  if (norm.empty())
    return {};
  for (unsigned char c : norm) {
    if (c < 'a' || c > 'z')
      return {};
  }
  return norm;
}

struct RawEntry {
  std::string word;
  std::string pinyin;
  int weight = 100;
};

inline bool has_scel_magic(const std::string& data) {
  if (data.size() < 8)
    return false;
  static const unsigned char kM1[8] = {0x40, 0x15, 0x00, 0x00,
                                       0x44, 0x43, 0x53, 0x01};
  static const unsigned char kM2[8] = {0x40, 0x15, 0x00, 0x00,
                                       0x45, 0x43, 0x53, 0x01};
  return std::memcmp(data.data(), kM1, 8) == 0 ||
         std::memcmp(data.data(), kM2, 8) == 0;
}

inline bool parse_scel(const std::string& data,
                       std::string* meta_name,
                       std::string* meta_desc,
                       std::vector<RawEntry>* entries,
                       std::string* err) {
  constexpr size_t kPyTableOffset = 0x1540;
  constexpr size_t kWordTableOffset = 0x2628;
  if (data.size() < kWordTableOffset || !has_scel_magic(data)) {
    if (err)
      *err = u8"不是有效的 .scel 细胞词库文件。";
    return false;
  }
  *meta_name = decode_utf16_le_z(data, 0x130, 0x338);
  *meta_desc = decode_utf16_le_z(data, 0x540, 0xD40);

  std::unordered_map<uint16_t, std::string> py_map;
  size_t pos = kPyTableOffset + 4;
  while (pos + 4 <= kWordTableOffset) {
    const uint16_t idx = read_u16_le(data, pos);
    const uint16_t len = read_u16_le(data, pos + 2);
    pos += 4;
    if (pos + len > kWordTableOffset)
      break;
    const std::string py = decode_utf16_le_z(data, pos, pos + len);
    pos += len;
    const std::string norm = normalize_syllable(py);
    if (!norm.empty())
      py_map[idx] = norm;
  }

  pos = kWordTableOffset;
  const size_t total = data.size();
  while (pos + 4 <= total) {
    const uint16_t same = read_u16_le(data, pos);
    const uint16_t py_len = read_u16_le(data, pos + 2);
    pos += 4;
    if (py_len == 0 || (py_len % 2) != 0 || pos + py_len > total)
      break;
    const size_t syl_count = py_len / 2;
    std::string py_joined;
    bool valid_py = syl_count > 0;
    for (size_t i = 0; i < syl_count; ++i) {
      const uint16_t idx = read_u16_le(data, pos + i * 2);
      auto it = py_map.find(idx);
      if (it == py_map.end() || it->second.empty()) {
        valid_py = false;
      } else if (valid_py) {
        if (!py_joined.empty())
          py_joined.push_back(' ');
        py_joined += it->second;
      }
    }
    pos += py_len;

    for (uint16_t k = 0; k < same; ++k) {
      if (pos + 2 > total)
        break;
      const uint16_t word_len = read_u16_le(data, pos);
      pos += 2;
      if (pos + word_len > total)
        break;
      const std::string word = decode_utf16_le_z(data, pos, pos + word_len);
      pos += word_len;
      if (pos + 2 > total)
        break;
      const uint16_t ext_len = read_u16_le(data, pos);
      pos += 2;
      if (pos + ext_len > total)
        break;
      const int freq =
          ext_len >= 2 ? static_cast<int>(read_u16_le(data, pos)) : 100;
      pos += ext_len;
      if (valid_py && !word.empty() && utf8_char_count(word) == syl_count)
        entries->push_back({word, py_joined, (std::max)(1, freq)});
    }
  }
  return true;
}

inline void parse_text_dict(const std::string& raw_data,
                            std::vector<RawEntry>* entries) {
  std::string text = raw_data;
  if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
      static_cast<unsigned char>(text[1]) == 0xBB &&
      static_cast<unsigned char>(text[2]) == 0xBF) {
    text.erase(0, 3);
  }
  const auto lines = split(text, '\n');
  bool has_yaml_sep = false;
  for (size_t i = 0; i < lines.size() && i < 50; ++i) {
    if (trim(lines[i]) == "...") {
      has_yaml_sep = true;
      break;
    }
  }
  bool body = !has_yaml_sep;
  for (const auto& raw_line : lines) {
    const std::string line = trim(raw_line);
    if (!body) {
      if (line == "...")
        body = true;
      continue;
    }
    if (line.empty() || line[0] == '#')
      continue;
    const auto parts = split(line, '\t');
    if (parts.size() < 2)
      continue;
    const std::string word = trim(parts[0]);
    if (word.empty())
      continue;
    const size_t nchars = utf8_char_count(word);
    // Split pinyin by space or apostrophe.
    std::vector<std::string> syls;
    std::string cur;
    for (char c : parts[1]) {
      if (c == ' ' || c == '\'') {
        if (!cur.empty()) {
          syls.push_back(cur);
          cur.clear();
        }
      } else {
        cur.push_back(c);
      }
    }
    if (!cur.empty())
      syls.push_back(cur);
    if (syls.size() != nchars)
      continue;
    std::string py_joined;
    bool ok = true;
    for (const auto& s : syls) {
      const std::string norm = normalize_syllable(s);
      if (norm.empty()) {
        ok = false;
        break;
      }
      if (!py_joined.empty())
        py_joined.push_back(' ');
      py_joined += norm;
    }
    if (!ok)
      continue;
    int weight = 100;
    if (parts.size() >= 3) {
      const std::string w = trim(parts[2]);
      if (!w.empty() && std::all_of(w.begin(), w.end(), [](unsigned char c) {
            return c >= '0' && c <= '9';
          })) {
        try {
          int v = std::stoi(w);
          if (v > 0)
            weight = v;
        } catch (...) {
        }
      }
    }
    entries->push_back({word, py_joined, weight});
  }
}

inline std::string clean_stem(const std::filesystem::path& source) {
  const std::string name = source.filename().u8string();
  const std::string low = lower(name);
  if (low.size() > 10 && low.compare(low.size() - 10, 10, ".dict.yaml") == 0)
    return name.substr(0, name.size() - 10);
  return source.stem().u8string();
}

inline std::string make_plugin_id(const std::string& stem) {
  std::string ascii;
  bool prev_dash = false;
  for (unsigned char c : lower(stem)) {
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' ||
        c == '-') {
      ascii.push_back(static_cast<char>(c));
      prev_dash = false;
    } else if (!prev_dash && !ascii.empty()) {
      ascii.push_back('-');
      prev_dash = true;
    }
  }
  while (!ascii.empty() && (ascii.front() == '-' || ascii.front() == '_'))
    ascii.erase(ascii.begin());
  while (!ascii.empty() && (ascii.back() == '-' || ascii.back() == '_'))
    ascii.pop_back();
  if (ascii.empty())
    return "dict-" + sha256(stem).substr(0, 8);
  std::string id = (ascii.rfind("dict-", 0) == 0) ? ascii : ("dict-" + ascii);
  if (id.size() > 64)
    id.resize(64);
  return id;
}

inline std::string yaml_quote(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 2);
  out.push_back('"');
  for (char c : trim(s)) {
    if (c == '\r' || c == '\n')
      out.push_back(' ');
    else if (c == '"')
      out.push_back('\'');
    else
      out.push_back(c);
  }
  out.push_back('"');
  return out;
}

}  // namespace dict_detail

inline bool convert_raw_dict_to_plugin_folder(
    const std::filesystem::path& source,
    const std::filesystem::path& temp_root,
    const std::map<std::string, std::string>* syllables,
    std::filesystem::path* plugin_dir_out,
    std::string* err_out) {
  std::string data;
  if (!read_file(source, &data)) {
    if (err_out)
      *err_out = u8"无法读取词库文件。";
    return false;
  }

  const std::string ext = lower(source.extension().u8string());
  std::string meta_name, meta_desc;
  std::vector<dict_detail::RawEntry> entries;
  if (ext == ".scel" || dict_detail::has_scel_magic(data)) {
    if (!dict_detail::parse_scel(data, &meta_name, &meta_desc, &entries,
                                 err_out))
      return false;
  } else {
    if (!valid_utf8(data)) {
      if (err_out)
        *err_out = u8"文本词库必须是 UTF-8 编码。";
      return false;
    }
    dict_detail::parse_text_dict(data, &entries);
  }

  std::map<std::pair<std::string, std::string>, int> dedup;
  for (const auto& e : entries) {
    if (syllables) {
      bool ok = true;
      for (const auto& s : split(e.pinyin, ' ')) {
        if (syllables->find(s) == syllables->end()) {
          ok = false;
          break;
        }
      }
      if (!ok)
        continue;
    }
    auto key = std::make_pair(e.word, e.pinyin);
    auto it = dedup.find(key);
    if (it == dedup.end() || e.weight > it->second)
      dedup[key] = e.weight;
  }

  if (dedup.empty()) {
    if (err_out)
      *err_out =
          u8"未解析出有效词条（需包含「词条<Tab>空格分隔全拼」或标准 .scel "
          u8"词库）。";
    return false;
  }

  struct Row {
    std::string word, pinyin;
    int weight;
  };
  std::vector<Row> rows;
  rows.reserve(dedup.size());
  for (const auto& kv : dedup)
    rows.push_back({kv.first.first, kv.first.second, kv.second});
  std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
    if (a.weight != b.weight)
      return a.weight > b.weight;
    if (a.pinyin != b.pinyin)
      return a.pinyin < b.pinyin;
    return a.word < b.word;
  });

  std::string words_tsv;
  words_tsv.reserve(rows.size() * 24);
  for (const auto& r : rows) {
    words_tsv += r.word;
    words_tsv.push_back('\t');
    words_tsv += r.pinyin;
    words_tsv.push_back('\t');
    words_tsv += std::to_string(r.weight);
    words_tsv.push_back('\n');
  }
  const std::string digest = sha256(words_tsv);

  const std::string stem = dict_detail::clean_stem(source);
  const std::string plugin_id = dict_detail::make_plugin_id(stem);
  const std::string display_name = meta_name.empty() ? stem : meta_name;
  std::string desc = meta_desc.empty()
                         ? (std::string(u8"本地导入词库，共 ") +
                            std::to_string(rows.size()) + u8" 条词条")
                         : meta_desc;
  if (desc.size() > 180)
    desc = desc.substr(0, 180);

  const std::string manifest =
      "id: " + plugin_id + "\n" + "type: dict\n" +
      "name: " + dict_detail::yaml_quote(display_name) + "\n" +
      "description: " + dict_detail::yaml_quote(desc) + "\n" +
      "version: 1.0.0\n" + "author: " + dict_detail::yaml_quote(u8"用户导入") +
      "\n" + "license: \"Custom\"\n" +
      "source: " + dict_detail::yaml_quote(source.filename().u8string()) +
      "\n" + "files:\n" + "  words.tsv: " + digest + "\n";

  const auto plugin_dir = temp_root / std::filesystem::u8path(plugin_id);
  std::error_code ec;
  std::filesystem::create_directories(plugin_dir, ec);
  if (ec) {
    if (err_out)
      *err_out = u8"无法创建临时词库目录。";
    return false;
  }
  {
    std::ofstream mf(plugin_dir / "manifest.yaml", std::ios::binary);
    mf.write(manifest.data(), static_cast<std::streamsize>(manifest.size()));
    std::ofstream wf(plugin_dir / "words.tsv", std::ios::binary);
    wf.write(words_tsv.data(), static_cast<std::streamsize>(words_tsv.size()));
    if (!mf.good() || !wf.good()) {
      if (err_out)
        *err_out = u8"写入临时词库插件失败。";
      return false;
    }
  }
  *plugin_dir_out = plugin_dir;
  return true;
}

}  // namespace nova_plugins
