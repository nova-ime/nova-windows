#include "stdafx.h"
#include "NovaPluginsAppWindow.h"
#include <NovaOptions.h>
#include <WeaselUtility.h>

namespace {

void EnableBestDpiAwareness() {
  HMODULE user32 = GetModuleHandleW(L"user32.dll");
  if (user32) {
    using SetProcessDpiAwarenessContextFn = BOOL(WINAPI*)(HANDLE);
    auto fn = reinterpret_cast<SetProcessDpiAwarenessContextFn>(
        GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
    if (fn) {
      // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 == ((DPI_AWARENESS_CONTEXT)-4)
      if (fn(reinterpret_cast<HANDLE>(static_cast<INT_PTR>(-4))))
        return;
    }
  }
}

std::wstring ParseImportArgument() {
  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  if (!argv)
    return L"";
  std::wstring import_path;
  for (int i = 1; i < argc; ++i) {
    const std::wstring arg = argv[i];
    if (_wcsicmp(arg.c_str(), L"/plugins") == 0 ||
        _wcsicmp(arg.c_str(), L"--plugins") == 0) {
      continue;
    }
    if ((_wcsicmp(arg.c_str(), L"/importplugin") == 0 ||
         _wcsicmp(arg.c_str(), L"--import") == 0) &&
        i + 1 < argc) {
      import_path = argv[++i];
      break;
    }
    if (!arg.empty() && arg[0] != L'/' && arg[0] != L'-') {
      import_path = arg;
      break;
    }
  }
  LocalFree(argv);
  return import_path;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
  EnableBestDpiAwareness();
  LoadWeaselLogLevelFromRegistry();
  LANGID langId = get_language_id();
  SetThreadUILanguage(langId);
  SetThreadLocale(langId);

  const HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
  CreateDirectoryW(WeaselUserDataPath().c_str(), NULL);
  nova::migrate_plugins();

  const std::wstring import_path = ParseImportArgument();
  const int ret = nova_plugins_app::RunApp(import_path);

  if (SUCCEEDED(hr))
    CoUninitialize();
  return ret;
}
