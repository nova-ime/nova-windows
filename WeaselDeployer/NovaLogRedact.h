#pragma once
// 导出日志用的两个纯标准库部件：删去日志里用户的字、写 zip。不依赖 Windows，Mac
// 上也能单独编译测试：
//   clang++ -std=c++17 NovaLogRedact.cpp test.cpp
// 规则和 Mac 版 sources/NovaLogExport.swift 的 Redactor 一致。
#include <cstdint>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace nova_log_export {

// 逐行处理日志。librime 和 Nova 的 Lua
// 在发布版里只有下面几种行会带用户的词或打的字：
// - nova_tree_keys「取不到辅助码，词没写进用户词库：<编码> <词>」
// - librime 用户词库相关（memory.cc 删词、user_dictionary.cc、user_db.cc）和
//   词库编译（entry_collector.cc、table.cc）报的词条
// 另外把用户目录换成 %USERPROFILE%，删去机器名和 installation id。
class Redactor {
 public:
  // home：用户目录（UTF-8），如 C:\Users\name；replacement：换成什么。
  Redactor(std::string home, std::string replacement);
  std::string Line(const std::string& line);
  // 删了什么、多少行。
  const std::map<std::string, int>& counts() const { return counts_; }

  static const char kMark[];

 private:
  std::vector<std::string> homes_;
  std::string replacement_;
  std::map<std::string, int> counts_;
};

// glog
// 的文件名带机器名和用户名：rime.nova.<机器>.<用户>.log.INFO.<时间>.<pid>.log，去掉这两段。
// 不是这个格式的原样返回。
std::string AnonymizedName(const std::string& name);

// 只存不压的 zip（日志一般几百 KB 到几 MB），文件名按 UTF-8 标记。
class ZipWriter {
 public:
  explicit ZipWriter(std::ofstream& out) : out_(out) {}
  void Add(const std::string& name, const std::string& data);
  bool Finish();

 private:
  struct Entry {
    std::string name;
    uint32_t crc, size, offset;
  };
  std::ofstream& out_;
  std::vector<Entry> entries_;
  uint32_t offset_ = 0;
  uint16_t time_ = 0, date_ = 0;
  friend void SetZipTime(ZipWriter&, int, int, int, int, int, int);
};

// zip 里记的修改时间（本地时间）。
void SetZipTime(ZipWriter& z,
                int year,
                int month,
                int day,
                int hour,
                int minute,
                int second);

}  // namespace nova_log_export
