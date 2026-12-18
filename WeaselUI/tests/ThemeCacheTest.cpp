// Exercise the real theme resolver without reading or changing user settings.
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace {
namespace fs = std::filesystem;
fs::path work, install32, install64, selected;
DWORD generation = 0;
ULONGLONG tick = 1000;

LSTATUS ReadValue(HKEY root,
                  LPCWSTR,
                  LPCWSTR key,
                  DWORD flags,
                  LPDWORD,
                  PVOID data,
                  LPDWORD bytes) {
  const std::wstring name(key);
  if (root == HKEY_CURRENT_USER && name == L"NovaPluginsGen" &&
      (flags & RRF_RT_REG_DWORD) && *bytes == sizeof(generation)) {
    *static_cast<DWORD*>(data) = generation;
    return ERROR_SUCCESS;
  }
  std::wstring value;
  if (root == HKEY_CURRENT_USER) {
    if (name == L"NovaTheme")
      value = L"grid-lamp-static";
    else if (name == L"NovaThemePath")
      value = selected.native();
    else if (name == L"RimeUserDir")
      value = work.native();
  } else if (root == HKEY_LOCAL_MACHINE && name == L"WeaselRoot") {
    value = (flags & RRF_SUBKEY_WOW6432KEY ? install32 : install64).native();
  }
  if (value.empty())
    return ERROR_FILE_NOT_FOUND;
  const auto length = (value.size() + 1) * sizeof(wchar_t);
  if (length > *bytes)
    return ERROR_MORE_DATA;
  memcpy(data, value.c_str(), length);
  *bytes = static_cast<DWORD>(length);
  return ERROR_SUCCESS;
}

void Check(bool ok, const char* message) {
  if (!ok)
    throw std::runtime_error(message);
}
}  // namespace

#define RegGetValueW ReadValue
#define RegOpenKeyExW(...) ERROR_FILE_NOT_FOUND
#define GetTickCount64() tick
#include "../../include/NovaTheme.h"
#undef GetTickCount64
#undef RegOpenKeyExW
#undef RegGetValueW

int wmain(int argc, wchar_t** argv) {
  if (argc != 2)
    return 2;
  work = fs::temp_directory_path() /
         (L"NovaThemeCache-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
          std::to_wstring(GetTickCount64()));
  if (!fs::create_directory(work))
    return 2;
  int status = 0;
  try {
    install64 = work / L"old";
    Check(nova_theme::install_root() == install64, "64-bit fallback");
    install32 = work;
    const auto dll = work / L"NovaSkinRenderer.dll";
    Check(nova_theme::renderer_path() == dll, "32-bit setup view");
    const auto folder = work / L"plugin";
    fs::copy(fs::path(argv[1]) / L"grid-lamp-static", folder,
             fs::copy_options::recursive);
    selected = folder / L"theme.yaml";
    fs::path resolved;
    const auto first = nova_theme::current(&resolved);
    Check(first && resolved == selected, "valid theme");
    std::ofstream(dll) << "placeholder";
    tick += 999;
    Check(nova_theme::current() == first, "poll interval");
    ++tick;
    const auto installed = nova_theme::current(&resolved);
    Check(installed != first && resolved == selected, "component installed");
    tick += 1000;
    Check(nova_theme::current() == installed, "unchanged cache");
    // Model a store update with identical paths and preserved timestamps.
    ++generation;
    nova_theme::refresh_requested = true;
    const auto updated = nova_theme::current(&resolved);
    Check(updated != installed && resolved == selected, "plugin revision");
    const auto saved = folder / L"saved.yaml";
    fs::rename(selected, saved);
    tick += 1000;
    Check(nova_theme::current(&resolved) && resolved.empty(), "missing theme");
    std::ofstream(selected) << "invalid_key: value\n";
    tick += 1000;
    const auto partial = nova_theme::current(&resolved);
    Check(partial && *nova_ui_theme_problems(partial.get()) && resolved.empty(),
          "theme with parse errors");
    fs::remove(selected);
    fs::rename(saved, selected);
    ++generation;
    tick += 1000;
    Check(nova_theme::current(&resolved) != partial && resolved == selected,
          "restored theme");
    fs::remove(folder / L"skin.yaml");
    tick += 1000;
    const auto base = nova_theme::current(&resolved);
    Check(base && !*nova_ui_theme_problems(base.get()) && resolved.empty(),
          "base theme does not request image work");
    std::cout << "Theme cache tests passed\n";
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    status = 1;
  }
  fs::remove_all(work);
  return status;
}
