#pragma once
// 设置 → 高级 /托盘菜单「导出日志」：把最近 7 天的日志和一份 info.txt 打成一个
// zip 放在桌面。 对应 Mac 版
// sources/NovaLogExport.swift，删去用户的字的规则两边一致。
#include <filesystem>
#include <string>

namespace nova_log_export {

struct Result {
  bool ok = false;
  std::filesystem::path zip;
  std::wstring error;
};

// dir 为空时放桌面。
Result Export(const std::filesystem::path& dir = {});

// 给用户看的一句话：导出到了哪里、怎么用。
std::wstring Message(const Result& r);

// 在资源管理器里选中 zip。
void Reveal(const std::filesystem::path& zip);

}  // namespace nova_log_export
