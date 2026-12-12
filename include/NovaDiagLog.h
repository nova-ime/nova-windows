#pragma once
// Nova 诊断日志：少量 INFO 行，只在状态变化时写，写进
// %TEMP%\rime.nova\nova_ui.log。
//
// 候选面板和 TSF（weasel.dll）跑在打字的那个程序里，NovaServer.exe
// 是另一个进程。小狼毫自己的 DEBUG / LOG() 只走
// OutputDebugString，平时什么都不留；这里所有进程写同一个文件，每行带 PID 和
// 进程名。设置 → 高级
// →「导出日志」会把它打包（WeaselDeployer/NovaLogExport.cpp）。
//
// 只记状态：窗口句柄、HRESULT、进程名、开关值。不记打的字、候选、上屏的字。
// 文件超过 1 MB 时改名成 nova_ui.old.log 重新开始。
//
// 这几个工程用 /Zc:threadSafeInit- 编译，函数里的 static 初始化不是线程安全的，
// 所以状态放在命名空间级的 inline 变量里（std::mutex 是常量初始化，DLL
// 加载时就好了）。
#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>

namespace nova_diag {

inline std::mutex g_mutex;
inline std::map<std::string, std::string>* g_seen = nullptr;  // 故意不释放
inline std::string* g_process = nullptr;                      // 故意不释放

inline std::string Format(const char* fmt, ...) {
  char buf[1024];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  return buf;
}

// 调用方持有 g_mutex。
inline const std::string& ProcessNameLocked() {
  if (!g_process) {
    wchar_t path[MAX_PATH] = {0};
    GetModuleFileNameW(NULL, path, MAX_PATH);
    const wchar_t* base = wcsrchr(path, L'\\');
    base = base ? base + 1 : path;
    char out[MAX_PATH * 3] = {0};
    WideCharToMultiByte(CP_UTF8, 0, base, -1, out, sizeof(out), NULL, NULL);
    g_process = new std::string(out);
  }
  return *g_process;
}

// 调用方持有 g_mutex。写不进去（目录没权限、沙盒进程）就算了，不影响打字。
inline void WriteLocked(const std::string& msg) {
  const DWORD saved_error = GetLastError();
  wchar_t dir[MAX_PATH] = {0};
  ExpandEnvironmentStringsW(L"%TEMP%\\rime.nova", dir, MAX_PATH);
  CreateDirectoryW(dir, NULL);
  const std::wstring path = std::wstring(dir) + L"\\nova_ui.log";
  WIN32_FILE_ATTRIBUTE_DATA attr;
  if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attr) &&
      (attr.nFileSizeHigh > 0 || attr.nFileSizeLow > 1024 * 1024))
    MoveFileExW(path.c_str(),
                (std::wstring(dir) + L"\\nova_ui.old.log").c_str(),
                MOVEFILE_REPLACE_EXISTING);
  HANDLE f = CreateFileW(path.c_str(), FILE_APPEND_DATA,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
  if (f != INVALID_HANDLE_VALUE) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::string line =
        Format("I%04u%02u%02u %02u:%02u:%02u.%03u %5lu %s] ", t.wYear, t.wMonth,
               t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds,
               GetCurrentProcessId(), ProcessNameLocked().c_str());
    line += msg;
    line += "\r\n";
    DWORD written = 0;
    WriteFile(f, line.data(), (DWORD)line.size(), &written, NULL);
    CloseHandle(f);
  }
  SetLastError(saved_error);
}

// 无条件写一行。
inline void Write(const std::string& msg) {
  std::lock_guard<std::mutex> lock(g_mutex);
  WriteLocked(msg);
}

// key 的状态和这个进程上次记的不同才写一行「key: state detail」。
// detail 不参与比较，放每次都会变的东西（窗口句柄、尺寸）。
inline void LogIfChanged(const char* key,
                         const std::string& state,
                         const std::string& detail = std::string()) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!g_seen)
    g_seen = new std::map<std::string, std::string>();
  auto& last = (*g_seen)[key];
  if (last == state)
    return;
  last = state;
  WriteLocked(std::string(key) + ": " + state + (detail.empty() ? "" : " ") +
              detail);
}

}  // namespace nova_diag
