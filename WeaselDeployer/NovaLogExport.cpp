#include "stdafx.h"
#include "NovaLogExport.h"
#include "NovaPluginStore.h"
#include "NovaLogRedact.h"
#include <NovaOptions.h>
#include <WeaselConstants.h>
#include <WeaselUtility.h>
#include <msctf.h>
#include <shellscalingapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <algorithm>
#include <chrono>
#include <ctime>
#include <fstream>
#include <map>
#include <sstream>
#include <vector>

#pragma comment(lib, "shcore.lib")

namespace fs = std::filesystem;

namespace nova_log_export {

namespace {

constexpr int kDays = 7;
// 单个日志文件最多带 5 MB，超了只留结尾。
constexpr uintmax_t kMaxFileBytes = 5 * 1024 * 1024;

// {8477793C-C788-4092-AFBC-3644BF64CD59}，同 WeaselTSF/Globals.cpp。
const GUID kNovaTextService = {
    0x8477793c,
    0xc788,
    0x4092,
    {0xaf, 0xbc, 0x36, 0x44, 0xbf, 0x64, 0xcd, 0x59}};

std::string Utf8(const std::wstring& w) {
  if (w.empty())
    return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), NULL, 0,
                              NULL, NULL);
  std::string s(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, NULL,
                      NULL);
  return s;
}

std::wstring Wide(const std::string& s) {
  if (s.empty())
    return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), NULL, 0);
  std::wstring w(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
  return w;
}

std::wstring Env(const wchar_t* name) {
  wchar_t buf[MAX_PATH] = {0};
  DWORD n = GetEnvironmentVariableW(name, buf, MAX_PATH);
  return n > 0 && n < MAX_PATH ? std::wstring(buf, n) : std::wstring();
}

// view：KEY_WOW64_64KEY 读 64 位视图（安装器用 SetRegView 64 写的键）。
std::wstring RegString(HKEY root,
                       const wchar_t* key,
                       const wchar_t* name,
                       REGSAM view = 0) {
  HKEY h;
  if (RegOpenKeyExW(root, key, 0, KEY_READ | view, &h) != ERROR_SUCCESS)
    return L"";
  wchar_t buf[512] = {0};
  DWORD size = sizeof(buf);
  const LSTATUS st =
      RegGetValueW(h, NULL, name, RRF_RT_REG_SZ, NULL, buf, &size);
  RegCloseKey(h);
  return st == ERROR_SUCCESS ? std::wstring(buf) : std::wstring();
}

DWORD RegDword(HKEY root,
               const wchar_t* key,
               const wchar_t* name,
               DWORD fallback,
               DWORD flags = 0) {
  DWORD v = 0, size = sizeof(v);
  if (RegGetValueW(root, key, name, RRF_RT_REG_DWORD | flags, NULL, &v,
                   &size) != ERROR_SUCCESS)
    return fallback;
  return v;
}

std::string Stamp(const tm& t, const char* fmt) {
  char buf[64];
  strftime(buf, sizeof(buf), fmt, &t);
  return buf;
}

// 注册表里一个键下的所有值，一行一个；字符串里的用户目录换成 %USERPROFILE%。
void DumpKey(std::ostringstream& out,
             HKEY root,
             const std::wstring& path,
             REGSAM view,
             const std::string& home,
             int depth = 0) {
  HKEY key;
  if (RegOpenKeyExW(root, path.c_str(), 0, KEY_READ | view, &key) !=
      ERROR_SUCCESS) {
    out << "  (" << Utf8(path) << " 不存在)\n";
    return;
  }
  Redactor paths(home, "%USERPROFILE%");
  std::map<std::wstring, std::string> values;
  for (DWORD i = 0;; ++i) {
    wchar_t name[256];
    DWORD name_len = 256, type = 0, size = 0;
    if (RegEnumValueW(key, i, name, &name_len, NULL, &type, NULL, &size) !=
        ERROR_SUCCESS)
      break;
    std::vector<BYTE> data(size + 2, 0);
    name_len = 256;
    if (RegEnumValueW(key, i, name, &name_len, NULL, &type, data.data(),
                      &size) != ERROR_SUCCESS)
      continue;
    std::string text;
    if (type == REG_SZ || type == REG_EXPAND_SZ) {
      text = paths.Line(Utf8((const wchar_t*)data.data()));
      if (text.size() > 300)
        text = text.substr(0, 300) + "…";
    } else if (type == REG_DWORD && size >= 4) {
      text = std::to_string(*(const DWORD*)data.data());
    } else if (type == REG_QWORD && size >= 8) {
      text = std::to_string(*(const unsigned long long*)data.data());
    } else {
      text = "<" + std::to_string(size) + " 字节, 类型 " +
             std::to_string(type) + ">";
    }
    values[name_len ? std::wstring(name, name_len) : L"(默认)"] = text;
  }
  out << "  [" << Utf8(path) << "]\n";
  for (const auto& [name, text] : values)
    out << "  " << Utf8(name) << " = " << text << "\n";
  // 下一层子键（如 Updates）。
  for (DWORD i = 0;; ++i) {
    wchar_t sub[256];
    DWORD sub_len = 256;
    if (RegEnumKeyExW(key, i, sub, &sub_len, NULL, NULL, NULL, NULL) !=
        ERROR_SUCCESS)
      break;
    if (depth == 0)
      DumpKey(out, root, path + L"\\" + sub, view, home, depth + 1);
  }
  RegCloseKey(key);
}

const char* ArchName(USHORT machine) {
  switch (machine) {
    case IMAGE_FILE_MACHINE_AMD64:
      return "x64";
    case IMAGE_FILE_MACHINE_I386:
      return "x86";
    case IMAGE_FILE_MACHINE_ARM64:
      return "ARM64";
    case IMAGE_FILE_MACHINE_ARMNT:
      return "ARM";
    default:
      return "?";
  }
}

std::string CpuText() {
  std::string text;
  using Fn = BOOL(WINAPI*)(HANDLE, USHORT*, USHORT*);
  auto fn =
      (Fn)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "IsWow64Process2");
  USHORT process = 0, native = 0;
  if (fn && fn(GetCurrentProcess(), &process, &native)) {
    text = ArchName(native);
  } else {
    SYSTEM_INFO si;
    GetNativeSystemInfo(&si);
    text = si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64   ? "x64"
           : si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64 ? "ARM64"
           : si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_INTEL ? "x86"
                                                                       : "?";
  }
  std::string brand = Utf8(RegString(
      HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
      L"ProcessorNameString"));
  if (!brand.empty())
    text += ", " + brand;
#if defined(_M_ARM64)
  text += "（设置程序 ARM64）";
#elif defined(_WIN64)
  text += "（设置程序 x64）";
#else
  text += "（设置程序 x86）";
#endif
  return text;
}

std::string WindowsText() {
  using Fn = LONG(WINAPI*)(OSVERSIONINFOW*);
  RTL_OSVERSIONINFOW v = {sizeof(v)};
  auto fn = (Fn)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
  if (fn)
    fn((OSVERSIONINFOW*)&v);
  const wchar_t* key = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
  std::ostringstream out;
  out << Utf8(RegString(HKEY_LOCAL_MACHINE, key, L"ProductName")) << " "
      << Utf8(RegString(HKEY_LOCAL_MACHINE, key, L"DisplayVersion")) << " ("
      << v.dwMajorVersion << "." << v.dwMinorVersion << "." << v.dwBuildNumber
      << "." << RegDword(HKEY_LOCAL_MACHINE, key, L"UBR", 0) << ")";
  // Windows 11 的 ProductName 仍写 Windows 10，看 build 号：22000 起是 11。
  if (v.dwBuildNumber >= 22000)
    out << "，即 Windows 11";
  return out.str();
}

BOOL CALLBACK OnMonitor(HMONITOR mon, HDC, LPRECT, LPARAM lp) {
  auto* lines = (std::vector<std::string>*)lp;
  MONITORINFOEXW mi = {};
  mi.cbSize = sizeof(mi);
  GetMonitorInfoW(mon, &mi);
  UINT dx = 96, dy = 96;
  GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dx, &dy);
  DEVMODEW dm = {};
  dm.dmSize = sizeof(dm);
  EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm);
  std::ostringstream out;
  out << "  显示器 " << lines->size() + 1 << ": "
      << (mi.rcMonitor.right - mi.rcMonitor.left) << "x"
      << (mi.rcMonitor.bottom - mi.rcMonitor.top) << ", 缩放 " << dx * 100 / 96
      << "%";
  if (dm.dmDisplayFrequency > 1)
    out << ", " << dm.dmDisplayFrequency << " Hz";
  if (mi.dwFlags & MONITORINFOF_PRIMARY)
    out << ", 主屏";
  lines->push_back(out.str());
  return TRUE;
}

// Nova 的 TSF 输入法配置：装了几个、启没启用。ACTIVE
// 指的是导出这个进程当前的状态，不代表游戏里的状态。
std::vector<std::string> NovaProfiles() {
  std::vector<std::string> lines;
  CComPtr<ITfInputProcessorProfileMgr> mgr;
  if (FAILED(mgr.CoCreateInstance(CLSID_TF_InputProcessorProfiles, NULL,
                                  CLSCTX_INPROC_SERVER))) {
    lines.push_back("  (读不到 TSF 输入法列表)");
    return lines;
  }
  CComPtr<IEnumTfInputProcessorProfiles> profiles;
  if (FAILED(mgr->EnumProfiles(0, &profiles)) || !profiles)
    return lines;
  TF_INPUTPROCESSORPROFILE p;
  ULONG fetched = 0;
  int keyboard_layouts = 0;
  while (profiles->Next(1, &p, &fetched) == S_OK && fetched == 1) {
    if (p.dwProfileType == TF_PROFILETYPE_KEYBOARDLAYOUT) {
      if (p.dwFlags & TF_IPP_FLAG_ENABLED)
        ++keyboard_layouts;
      continue;
    }
    wchar_t clsid[64] = {0};
    StringFromGUID2(p.clsid, clsid, 64);
    const bool nova = IsEqualGUID(p.clsid, kNovaTextService);
    if (!nova && !(p.dwFlags & TF_IPP_FLAG_ENABLED))
      continue;
    std::ostringstream out;
    char lang[16];
    snprintf(lang, sizeof(lang), "%04x", p.langid);
    out << "  " << (nova ? "Nova " : "其他输入法 ") << Utf8(clsid) << " 语言 "
        << lang << " 启用=" << ((p.dwFlags & TF_IPP_FLAG_ENABLED) ? 1 : 0)
        << " 当前=" << ((p.dwFlags & TF_IPP_FLAG_ACTIVE) ? 1 : 0);
    lines.push_back(out.str());
  }
  lines.push_back("  启用的键盘布局（非输入法）: " +
                  std::to_string(keyboard_layouts));
  return lines;
}

std::vector<std::string> NovaProcesses() {
  std::vector<std::string> lines;
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE)
    return lines;
  PROCESSENTRY32W e = {sizeof(e)};
  for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e)) {
    if (_wcsicmp(e.szExeFile, L"NovaServer.exe") == 0 ||
        _wcsicmp(e.szExeFile, L"WeaselServer.exe") == 0 ||
        _wcsicmp(e.szExeFile, L"ctfmon.exe") == 0)
      lines.push_back("  " + Utf8(e.szExeFile) + " pid " +
                      std::to_string(e.th32ProcessID));
  }
  CloseHandle(snap);
  if (lines.empty())
    lines.push_back("  (NovaServer.exe、ctfmon.exe 都没在运行)");
  return lines;
}

std::string InfoText(const tm& now,
                     const std::vector<std::string>& included,
                     const Redactor& redactor,
                     const std::string& home) {
  std::ostringstream out;
  Redactor paths(home, "%USERPROFILE%");
  out << "Nova 星语 诊断信息\n";
  out << "导出时间: " << Stamp(now, "%Y-%m-%d %H:%M:%S %z") << "\n";
  const wchar_t* uninst =
      L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Nova";
  // 安装器的卸载键写在 32 位视图（WOW6432Node），旧版可能在 64
  // 位视图，两边都查。
  std::wstring version =
      RegString(HKEY_LOCAL_MACHINE, uninst, L"DisplayVersion", KEY_WOW64_32KEY);
  if (version.empty())
    version = RegString(HKEY_LOCAL_MACHINE, uninst, L"DisplayVersion",
                        KEY_WOW64_64KEY);
  out << "Nova 版本: " << (version.empty() ? "?" : Utf8(version)) << "（小狼毫 "
      << WEASEL_VERSION << "）\n";
  wchar_t exe[MAX_PATH] = {0};
  GetModuleFileNameW(NULL, exe, MAX_PATH);
  out << "程序位置: " << paths.Line(Utf8(fs::path(exe).parent_path().wstring()))
      << "\n";
  out << "Windows: " << WindowsText() << "\n";
  out << "CPU: " << CpuText() << "\n";
  MEMORYSTATUSEX mem = {sizeof(mem)};
  GlobalMemoryStatusEx(&mem);
  out << "内存: " << (mem.ullTotalPhys + (512ull << 20)) / (1024ull << 20)
      << " GB\n";
  std::vector<std::string> monitors;
  EnumDisplayMonitors(NULL, NULL, OnMonitor, (LPARAM)&monitors);
  out << "显示器数量: " << monitors.size() << "\n";
  for (const auto& m : monitors)
    out << m << "\n";
  const wchar_t* personalize =
      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
  out << "外观: 应用" << (IsUserDarkMode() ? "深色" : "浅色") << "，系统"
      << (RegDword(HKEY_CURRENT_USER, personalize, L"SystemUsesLightTheme", 1)
              ? "浅色"
              : "深色")
      << "\n";
  out << "双拼方案: " << Utf8(nova::layout()) << "\n";
  out << "辅助码: " << Utf8(nova::aux()) << "\n";
  // 插件（内置和导入的）：能不能用、开没开。
  for (const auto& p : nova_store::scan())
    out << "  插件 " << p.key() << " " << p.type << " " << p.version
        << (p.usable() ? "" : " 不能用")
        << (nova_store::is_enabled(p) ? " 开" : " 关") << "\n";
  for (const auto& t : nova::kToggles)
    out << "  选项 " << t.option << ": " << (nova::toggle(t) ? "开" : "关")
        << "\n";

  out << "\n[注册表里 Nova 的设置]\n";
  DumpKey(out, HKEY_CURRENT_USER, L"Software\\Nova", 0, home);
  out << "  (HKLM)\n";
  DumpKey(out, HKEY_LOCAL_MACHINE, L"Software\\Nova", KEY_WOW64_64KEY, home);

  out << "\n[输入法]\n";
  for (const auto& l : NovaProfiles())
    out << l << "\n";
  out << "进程:\n";
  for (const auto& l : NovaProcesses())
    out << l << "\n";

  out << "\n[zip 里的日志（最近 " << kDays << " 天）]\n";
  if (included.empty())
    out << "（日志目录里没有最近的日志）\n";
  for (const auto& name : included)
    out << name << "\n";
  out << "\n[隐私]\n";
  out << "没有带：用户词库、userdb、nova_picked.txt、nova_pairs."
         "txt、设置文件夹里的任何文件、打过的字。\n";
  out << "nova_ui.log 记的是候选窗口和 TSF "
         "的状态（窗口句柄、错误码、用输入法的程序名），不含打的字。\n";
  out << "日志里删去的内容（行数）：\n";
  if (redactor.counts().empty())
    out << "  无\n";
  for (const auto& [label, count] : redactor.counts())
    out << "  " << label << ": " << count << "\n";
  // 记事本按 CRLF 显示最稳。
  std::string text = out.str();
  std::string crlf;
  for (char c : text) {
    if (c == '\n')
      crlf += '\r';
    crlf += c;
  }
  return crlf;
}

std::string ReadTail(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    return {};
  in.seekg(0, std::ios::end);
  const std::streamoff size = in.tellg();
  std::streamoff start = 0;
  if (size > (std::streamoff)kMaxFileBytes)
    start = size - (std::streamoff)kMaxFileBytes;
  in.seekg(start);
  std::string data((size_t)(size - start), '\0');
  in.read(&data[0], data.size());
  data.resize((size_t)in.gcount());
  return data;
}

std::string RedactText(const std::string& text, Redactor& redactor) {
  std::string out;
  out.reserve(text.size());
  size_t start = 0;
  while (start <= text.size()) {
    size_t end = text.find('\n', start);
    const bool last = end == std::string::npos;
    std::string line =
        text.substr(start, last ? std::string::npos : end - start);
    const bool cr = !line.empty() && line.back() == '\r';
    if (cr)
      line.pop_back();
    out += redactor.Line(line);
    if (cr)
      out += '\r';
    if (last)
      break;
    out += '\n';
    start = end + 1;
  }
  return out;
}

}  // namespace

Result Export(const fs::path& dir_in) {
  Result result;
  const std::string home = Utf8(Env(L"USERPROFILE"));
  fs::path dir = dir_in;
  if (dir.empty()) {
    PWSTR desktop = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, NULL, &desktop))) {
      dir = desktop;
      CoTaskMemFree(desktop);
    } else {
      dir = fs::path(Env(L"USERPROFILE")) / L"Desktop";
    }
  }

  const time_t now_t = time(nullptr);
  tm now = {};
  localtime_s(&now, &now_t);
  const std::string stamp = Stamp(now, "%Y%m%d-%H%M");

  Redactor redactor(home, "%USERPROFILE%");
  std::vector<std::pair<std::string, std::string>> files;  // zip 里的名字, 内容
  std::vector<std::string> included;
  std::error_code ec;
  const auto cutoff =
      fs::file_time_type::clock::now() - std::chrono::hours(24 * kDays);
  std::vector<fs::path> logs;
  for (const auto& entry : fs::directory_iterator(WeaselLogPath(), ec)) {
    std::error_code e2;
    if (!entry.is_regular_file(e2) || entry.path().extension() != L".log")
      continue;
    if (entry.last_write_time(e2) < cutoff)
      continue;
    logs.push_back(entry.path());
  }
  std::sort(logs.begin(), logs.end());
  for (const auto& path : logs) {
    const std::string name =
        "logs/" + AnonymizedName(Utf8(path.filename().wstring()));
    files.emplace_back(name, RedactText(ReadTail(path), redactor));
    included.push_back(name);
  }

  const std::string folder = "Nova-logs-" + stamp + "/";
  const std::wstring base = L"Nova-日志-" + Wide(stamp);
  fs::path zip = dir / (base + L".zip");
  for (int i = 2; fs::exists(zip, ec); ++i)
    zip = dir / (base + L"-" + std::to_wstring(i) + L".zip");

  std::ofstream out(zip, std::ios::binary | std::ios::trunc);
  if (!out) {
    result.error = L"写不进 " + zip.wstring();
    return result;
  }
  ZipWriter writer(out);
  SetZipTime(writer, now.tm_year + 1900, now.tm_mon + 1, now.tm_mday,
             now.tm_hour, now.tm_min, now.tm_sec);
  writer.Add(folder + "info.txt", InfoText(now, included, redactor, home));
  for (const auto& [name, data] : files)
    writer.Add(folder + name, data);
  if (!writer.Finish()) {
    out.close();
    fs::remove(zip, ec);
    result.error = L"写 zip 失败：" + zip.wstring();
    return result;
  }
  result.ok = true;
  result.zip = zip;
  return result;
}

std::wstring Message(const Result& r) {
  if (!r.ok)
    return L"导出失败：" + r.error;
  return L"已导出到桌面：" + r.zip.filename().wstring() +
         L"。提 GitHub issue 时把它拖进去作附件。";
}

void Reveal(const fs::path& zip) {
  PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(zip.c_str());
  if (pidl) {
    SHOpenFolderAndSelectItems(pidl, 0, NULL, 0);
    ILFree(pidl);
  }
}

}  // namespace nova_log_export
