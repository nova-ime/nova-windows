// WeaselDeployer.cpp : Defines the entry point for the application.
//
#include "stdafx.h"
#include <WeaselUtility.h>
#include <fstream>
#include <vector>
#include "WeaselDeployer.h"
#include "Configurator.h"
#include "NovaAux.h"
#include "NovaLogExport.h"
#include "NovaSettingsWindow.h"
#include <NovaOptions.h>
#include <NovaPlugins.h>
#include <ShellScalingApi.h>

CAppModule _Module;

static int Run(int argc, wchar_t* argv[]);

static bool IsOption(const std::wstring& value, const wchar_t* option) {
  return _wcsicmp(value.c_str(), option) == 0;
}

static int ShowHelp() {
  WCHAR msg[2048] = {0};
  if (LoadString(GetModuleHandle(NULL), IDS_STR_HELP, msg,
                 sizeof(msg) / sizeof(TCHAR))) {
    std::wstring help(msg);
    help.append(
        L"\n\n/dict list - List user dictionaries\n"
        L"/dict backup <dict> - Backup a user dictionary\n"
        L"/dict restore <file> - Restore a user dictionary snapshot\n"
        L"/dict export <dict> <file> - Export a user dictionary\n"
        L"/dict import <dict> <file> - Import a user dictionary");
    MessageBox(NULL, help.c_str(), L"Weasel Deployer",
               MB_ICONINFORMATION | MB_OK);
  } else {
    MessageBox(NULL,
               L"Usage: WeaselDeployer.exe [options]\n"
               L"/? or /help\t\t- Show this help message\n"
               L"/deploy\t\t- Update Workspace\n"
               L"/dict\t\t- Manage dictionary\n"
               L"/dict list\t\t- List user dictionaries\n"
               L"/dict backup <dict>\t- Backup a user dictionary\n"
               L"/dict restore <file>\t- Restore a user dictionary snapshot\n"
               L"/dict export <dict> <file>\t- Export a user dictionary\n"
               L"/dict import <dict> <file>\t- Import a user dictionary\n"
               L"/sync\t\t- Sync user data\n"
               L"/install\t\t- Install Weasel (Initial deployment)",
               L"Weasel Deployer", MB_ICONINFORMATION | MB_OK);
  }
  return 0;
}

static bool IsDictionaryCli(int argc, wchar_t* argv[]) {
  return argc > 2 && IsOption(argv[1], L"/dict");
}

static void DetachGuiConsole() {
  HWND console = GetConsoleWindow();
  if (console) {
    DWORD processes[64] = {0};
    const DWORD count = GetConsoleProcessList(processes, _countof(processes));
    if (count == 1 && processes[0] == GetCurrentProcessId()) {
      ShowWindow(console, SW_HIDE);
    }
  }
  FreeConsole();
}

static bool LaunchNovaPlugins(const wchar_t* import_path) {
  wchar_t exe[MAX_PATH] = {0};
  if (GetModuleFileNameW(NULL, exe, _countof(exe)) == 0)
    return false;
  const std::filesystem::path plugins_exe =
      std::filesystem::path(exe).parent_path() / L"NovaPlugins.exe";
  std::wstring params;
  if (import_path && import_path[0]) {
    params = L"\"";
    params += import_path;
    params += L"\"";
  }
  return (uintptr_t)ShellExecuteW(NULL, L"open", plugins_exe.c_str(),
                                  params.empty() ? NULL : params.c_str(), NULL,
                                  SW_SHOWNORMAL) > 32;
}

int wmain(int argc, wchar_t* argv[]) {
  if (!IsDictionaryCli(argc, argv)) {
    // The GUI entry points are launched from the tray or Explorer. Detach
    // from the inherited or newly created console so those paths stay silent.
    DetachGuiConsole();
  }

  HINSTANCE hInstance = GetModuleHandle(NULL);
  LoadWeaselLogLevelFromRegistry();
  SetProcessDpiAwareness(PROCESS_PER_MONITOR_DPI_AWARE);
  LANGID langId = get_language_id();
  SetThreadUILanguage(langId);
  SetThreadLocale(langId);

  HRESULT hRes = ::CoInitialize(NULL);
  // If you are running on NT 4.0 or higher you can use the following call
  // instead to make the EXE free threaded. This means that calls come in on a
  // random RPC thread.
  // HRESULT hRes = ::CoInitializeEx(NULL, COINIT_MULTITHREADED);
  ATLASSERT(SUCCEEDED(hRes));

  // this resolves ATL window thunking problem when Microsoft Layer for Unicode
  // (MSLU) is used
  ::DefWindowProc(NULL, 0, 0, 0L);

  AtlInitCommonControls(
      ICC_BAR_CLASSES);  // add flags to support other controls

  hRes = _Module.Init(NULL, hInstance);
  ATLASSERT(SUCCEEDED(hRes));

  CreateDirectory(WeaselUserDataPath().c_str(), NULL);

  // Nova：托盘菜单「导出日志」。只读日志和设置，不用和部署互斥；设置窗口开着时也能用。
  if (argc == 2 && IsOption(argv[1], L"/exportlogs")) {
    const auto r = nova_log_export::Export();
    if (r.ok)
      nova_log_export::Reveal(r.zip);
    MessageBoxW(NULL, nova_log_export::Message(r).c_str(), L"Nova 星语",
                MB_OK | (r.ok ? MB_ICONINFORMATION : MB_ICONWARNING));
    _Module.Term();
    ::CoUninitialize();
    return r.ok ? 0 : 1;
  }

  // Nova：1.0.5.4 以前的辅助码设置换成插件
  // id，正在用的方案记成开（只读写注册表，各做一次）。
  nova::migrate_plugins();

  // Nova：插件中心已拆分为独立进程 NovaPlugins.exe；保留旧命令行参数兼容转发。
  if (argc == 2 && IsOption(argv[1], L"/plugins")) {
    const bool ok = LaunchNovaPlugins(nullptr);
    _Module.Term();
    ::CoUninitialize();
    return ok ? 0 : 1;
  }
  if (argc == 3 && IsOption(argv[1], L"/importplugin")) {
    const bool ok = LaunchNovaPlugins(argv[2]);
    _Module.Term();
    ::CoUninitialize();
    return ok ? 0 : 1;
  }
  if (argc >= 2 && IsOption(argv[1], L"/addphrase")) {
    std::wstring initial;
    if (argc >= 3 && argv[2][0]) {
      std::string raw;
      if (nova_plugins::read_file(std::filesystem::path(argv[2]), &raw)) {
        int n = MultiByteToWideChar(CP_UTF8, 0, raw.c_str(), (int)raw.size(),
                                    nullptr, 0);
        if (n > 0) {
          initial.resize(n);
          MultiByteToWideChar(CP_UTF8, 0, raw.c_str(), (int)raw.size(),
                              initial.data(), n);
        }
      }
      std::error_code ec;
      std::filesystem::remove(std::filesystem::path(argv[2]), ec);
    }
    const int rc = ShowNovaQuickAddPhrase(initial);
    _Module.Term();
    ::CoUninitialize();
    return rc;
  }

  int ret = 0;
  HANDLE hMutex = CreateMutex(NULL, TRUE, L"NovaDeployerExclusiveMutex");
  if (!hMutex) {
    ret = 1;
  } else if (GetLastError() == ERROR_ALREADY_EXISTS) {
    // Nova：设置窗口已经开着时，再点「设置…」就把它提到前面。
    if (argc == 2 && IsOption(argv[1], L"/nova"))
      ActivateNovaSettings();
    ret = 1;
  } else {
    ret = Run(argc, argv);
  }

  if (hMutex) {
    CloseHandle(hMutex);
  }
  _Module.Term();
  ::CoUninitialize();

  return ret;
}

static int Run(int argc, wchar_t* argv[]) {
  std::vector<std::wstring> args;
  for (int i = 1; i < argc; ++i) {
    args.emplace_back(argv[i]);
  }

  if (args.size() == 1 &&
      (IsOption(args.front(), L"/?") || IsOption(args.front(), L"/help"))) {
    return ShowHelp();
  }

  Configurator configurator;
  configurator.Initialize();

  if (args.empty()) {
    return configurator.Run(false);
  }

  // Nova：星语的设置窗口。
  if (IsOption(args.front(), L"/nova") && args.size() == 1) {
    return ShowNovaSettings();
  }

  // Nova：用的不是自然码辅助码、而升级后词条表变了，部署前先按新词条重新生成词库。
  if (IsOption(args.front(), L"/deploy") && args.size() == 1) {
    nova_aux::rebuild_if_needed();
    return configurator.UpdateWorkspace();
  }

  if (IsOption(args.front(), L"/dict")) {
    return configurator.DictManagement(
        std::vector<std::wstring>(args.begin() + 1, args.end()));
  }

  if (IsOption(args.front(), L"/sync") && args.size() == 1) {
    return configurator.SyncUserData();
  }

  bool installing = IsOption(args.front(), L"/install") && args.size() == 1;
  if (installing)
    nova_aux::rebuild_if_needed();
  return configurator.Run(installing);
}
