// 不用 stdafx.h：只用标准库，在 vcxproj 里关掉了预编译头，Mac
// 上也能单独编译测试。
#include "NovaLogRedact.h"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace nova_log_export {

const char Redactor::kMark[] =
    "[\xE5\xB7\xB2\xE5\x88\xA0\xE5\x8E\xBB]";  // [已删去]

namespace {

// 不分大小写找子串（Windows 路径大小写不敏感，只比 ASCII）。
size_t FindNoCase(const std::string& s, const std::string& what, size_t from) {
  if (what.empty() || s.size() < what.size())
    return std::string::npos;
  for (size_t i = from; i + what.size() <= s.size(); ++i) {
    size_t k = 0;
    while (k < what.size() &&
           std::tolower(static_cast<unsigned char>(s[i + k])) ==
               std::tolower(static_cast<unsigned char>(what[k])))
      ++k;
    if (k == what.size())
      return i;
  }
  return std::string::npos;
}

// glog 行头之后的「 <源文件>.cc:<行号>] 」，源文件是会带词条的几个之一。
bool FromUserWordSource(const std::string& line) {
  static const char* const kSources[] = {"memory", "user_dictionary", "user_db",
                                         "entry_collector", "table"};
  for (const char* src : kSources) {
    const std::string needle = std::string(" ") + src + ".cc:";
    size_t pos = line.find(needle);
    while (pos != std::string::npos) {
      size_t i = pos + needle.size();
      size_t digits = i;
      while (i < line.size() &&
             std::isdigit(static_cast<unsigned char>(line[i])))
        ++i;
      if (i > digits && line.compare(i, 2, "] ") == 0)
        return true;
      pos = line.find(needle, pos + 1);
    }
  }
  return false;
}

// 把 open...close 之间的内容（含括号本身时 keep_delims=false）换成
// placeholder。
bool ReplaceDelimited(std::string& line,
                      char open,
                      char close,
                      bool keep_delims,
                      const std::string& placeholder) {
  std::string out;
  bool changed = false;
  size_t i = 0;
  while (i < line.size()) {
    if (line[i] == open) {
      size_t end = line.find(close, i + 1);
      if (end == std::string::npos)
        break;
      if (keep_delims) {
        out += open;
        out += placeholder;
        out += close;
      } else {
        out += placeholder;
      }
      i = end + 1;
      changed = true;
    } else {
      out += line[i++];
    }
  }
  out.append(line, i, std::string::npos);
  line.swap(out);
  return changed;
}

// 连续的非 ASCII 字节换成一个 placeholder。
bool ReplaceNonAscii(std::string& line, const std::string& placeholder) {
  std::string out;
  bool changed = false;
  for (size_t i = 0; i < line.size();) {
    if (static_cast<unsigned char>(line[i]) >= 0x80) {
      while (i < line.size() && static_cast<unsigned char>(line[i]) >= 0x80)
        ++i;
      out += placeholder;
      changed = true;
    } else {
      out += line[i++];
    }
  }
  line.swap(out);
  return changed;
}

// prefix 之后到行尾换成 mark。
bool CutAfter(std::string& line,
              const std::string& prefix,
              bool at_start,
              const std::string& mark) {
  size_t pos = line.find(prefix);
  if (pos == std::string::npos || (at_start && pos != 0))
    return false;
  line.erase(pos + prefix.size());
  line += mark;
  return true;
}

}  // namespace

Redactor::Redactor(std::string home, std::string replacement)
    : replacement_(std::move(replacement)) {
  if (!home.empty()) {
    homes_.push_back(home);
    // 有的日志用正斜杠。
    std::string slash = home;
    std::replace(slash.begin(), slash.end(), '\\', '/');
    if (slash != home)
      homes_.push_back(slash);
  }
}

std::string Redactor::Line(const std::string& input) {
  std::string line = input;
  const std::string mark = kMark;
  bool home_hit = false;
  for (const auto& home : homes_) {
    size_t pos;
    size_t from = 0;
    while ((pos = FindNoCase(line, home, from)) != std::string::npos) {
      line.replace(pos, home.size(), replacement_);
      from = pos + replacement_.size();
      home_hit = true;
    }
  }
  if (home_hit)
    ++counts_
        ["\xE7\x94\xA8\xE6\x88\xB7\xE7\x9B\xAE\xE5\xBD\x95\xE8\xB7\xAF\xE5\xBE"
         "\x84\xE6\x8D\xA2\xE6\x88\x90 " +
         replacement_];  // 用户目录路径换成 <replacement>
  // 词没写进用户词库：
  if (CutAfter(line,
               "\xE8\xAF\x8D\xE6\xB2\xA1\xE5\x86\x99\xE8\xBF\x9B\xE7\x94\xA8"
               "\xE6\x88\xB7"
               "\xE8\xAF\x8D\xE5\xBA\x93\xEF\xBC\x9A",
               false, mark))
    ++counts_
        ["nova_tree_keys "
         "\xE6\xB2\xA1\xE5\xAD\x98\xE8\xBF\x9B\xE8\xAF\x8D\xE5\xBA\x93\xE7\x9A"
         "\x84\xE8\xAF\x8D"];  // 没存进词库的词
  if (CutAfter(line, "installation id: ", false, mark))
    ++counts_["installation id"];
  if (CutAfter(line, "Running on machine: ", true, mark))
    ++counts_["\xE6\x9C\xBA\xE5\x99\xA8\xE5\x90\x8D"];  // 机器名
  if (FromUserWordSource(line)) {
    // 词在引号里，编码在方括号里，其余非 ASCII 也删。glog 行头「...]
    // 」不能当方括号删， 所以只处理行头之后的部分。先用 ASCII
    // 占位符，最后再换成标记，免得删非 ASCII 时删掉标记本身。
    const std::string placeholder = "\x01";
    size_t head = line.find("] ");
    std::string prefix =
        head == std::string::npos ? "" : line.substr(0, head + 2);
    std::string body = head == std::string::npos ? line : line.substr(head + 2);
    bool changed = ReplaceDelimited(body, '\'', '\'', true, placeholder);
    changed = ReplaceDelimited(body, '[', ']', false, placeholder) || changed;
    changed = ReplaceNonAscii(body, placeholder) || changed;
    std::string out;
    for (char c : body) {
      if (c == '\x01')
        out += mark;
      else
        out += c;
    }
    line = prefix + out;
    if (changed)
      ++counts_
          ["librime \xE7\x94\xA8\xE6\x88\xB7\xE8\xAF\x8D\xE5\xBA\x93/"
           "\xE8\xAF\x8D\xE5\xBA\x93\xE7\xBC\x96\xE8\xAF\x91\xE6\x97\xA5\xE5"
           "\xBF\x97"
           "\xE9\x87\x8C\xE7\x9A\x84\xE8\xAF\x8D\xE6\x9D\xA1"];  // librime
                                                                 // 用户词库/词库编译日志里的词条
  }
  return line;
}

std::string AnonymizedName(const std::string& name) {
  // ^(rime\.[A-Za-z_-]+)\..+\.log\.(INFO|WARNING|ERROR|FATAL)\.(.+)$
  if (name.compare(0, 5, "rime.") != 0)
    return name;
  size_t i = 5;
  while (i < name.size() &&
         (std::isalpha(static_cast<unsigned char>(name[i])) || name[i] == '_' ||
          name[i] == '-'))
    ++i;
  if (i == 5 || i >= name.size() || name[i] != '.')
    return name;
  const std::string program = name.substr(0, i);
  static const char* const kLevels[] = {"INFO", "WARNING", "ERROR", "FATAL"};
  for (const char* level : kLevels) {
    const std::string needle = std::string(".log.") + level + ".";
    size_t pos = name.rfind(needle);
    if (pos != std::string::npos && pos > i + 1 &&
        pos + needle.size() < name.size())
      return program + "." + level + "." + name.substr(pos + needle.size());
  }
  return name;
}

// ---- zip ----

namespace {

uint32_t Crc32(const std::string& data) {
  static uint32_t table[256];
  static bool ready = false;
  if (!ready) {
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t c = i;
      for (int k = 0; k < 8; ++k)
        c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
      table[i] = c;
    }
    ready = true;
  }
  uint32_t crc = 0xFFFFFFFFu;
  for (unsigned char b : data)
    crc = table[(crc ^ b) & 0xFF] ^ (crc >> 8);
  return crc ^ 0xFFFFFFFFu;
}

void Put16(std::string& s, uint16_t v) {
  s += static_cast<char>(v & 0xFF);
  s += static_cast<char>(v >> 8);
}

void Put32(std::string& s, uint32_t v) {
  Put16(s, static_cast<uint16_t>(v & 0xFFFF));
  Put16(s, static_cast<uint16_t>(v >> 16));
}

const uint16_t kUtf8Flag = 1 << 11;

}  // namespace

void SetZipTime(ZipWriter& z,
                int year,
                int month,
                int day,
                int hour,
                int minute,
                int second) {
  z.time_ = static_cast<uint16_t>((hour << 11) | (minute << 5) | (second / 2));
  z.date_ = static_cast<uint16_t>(((year - 1980) << 9) | (month << 5) | day);
}

void ZipWriter::Add(const std::string& name, const std::string& data) {
  Entry e{name, Crc32(data), static_cast<uint32_t>(data.size()), offset_};
  std::string h;
  Put32(h, 0x04034b50);
  Put16(h, 20);  // version needed
  Put16(h, kUtf8Flag);
  Put16(h, 0);  // stored
  Put16(h, time_);
  Put16(h, date_);
  Put32(h, e.crc);
  Put32(h, e.size);
  Put32(h, e.size);
  Put16(h, static_cast<uint16_t>(name.size()));
  Put16(h, 0);
  h += name;
  out_.write(h.data(), h.size());
  out_.write(data.data(), data.size());
  offset_ += static_cast<uint32_t>(h.size() + data.size());
  entries_.push_back(e);
}

bool ZipWriter::Finish() {
  std::string cd;
  for (const auto& e : entries_) {
    Put32(cd, 0x02014b50);
    Put16(cd, 20);  // version made by
    Put16(cd, 20);
    Put16(cd, kUtf8Flag);
    Put16(cd, 0);
    Put16(cd, time_);
    Put16(cd, date_);
    Put32(cd, e.crc);
    Put32(cd, e.size);
    Put32(cd, e.size);
    Put16(cd, static_cast<uint16_t>(e.name.size()));
    Put16(cd, 0);  // extra
    Put16(cd, 0);  // comment
    Put16(cd, 0);  // disk
    Put16(cd, 0);  // internal attr
    Put32(cd, 0);  // external attr
    Put32(cd, e.offset);
    cd += e.name;
  }
  std::string end;
  Put32(end, 0x06054b50);
  Put16(end, 0);
  Put16(end, 0);
  Put16(end, static_cast<uint16_t>(entries_.size()));
  Put16(end, static_cast<uint16_t>(entries_.size()));
  Put32(end, static_cast<uint32_t>(cd.size()));
  Put32(end, offset_);
  Put16(end, 0);
  out_.write(cd.data(), cd.size());
  out_.write(end.data(), end.size());
  out_.flush();
  return static_cast<bool>(out_);
}

}  // namespace nova_log_export
