#pragma once
// Nova
// 星语的主题选择和读取，候选面板（WeaselUI，跑在各个应用的进程里）和设置窗口
// （WeaselDeployer /nova）共用。对应 Mac 版 sources/NovaTheme.swift 里的
// NovaThemes。
//
// 选择存在 HKCU\Software\Nova：
//   NovaTheme          主题编号，或 "auto"（跟随系统，默认）
//   NovaThemeLight     跟随系统时浅色用哪套（默认 light）
//   NovaThemeDark      跟随系统时深色用哪套（默认 dark）
//   NovaThemePath      选中主题为插件时经设置页校验后的 theme.yaml
//   路径（非插件为空） NovaThemeLightPath 浅色槽位为插件时经校验的 theme.yaml
//   路径 NovaThemeDarkPath  深色槽位为插件时经校验的 theme.yaml 路径
//   NovaThemePluginPaths\<id> 设置页校验并启用后的主题插件 theme.yaml 路径
// 主题文件：安装目录 data\nova_themes\<编号>.yaml 是自带的，用户目录
// nova_themes\<编号>.yaml
// 是用户的，同名时用户的优先。面板读取登记路径时也排除已明确禁用的插件。
// 读写主题本身用 nova-ui 的 nova_ui_theme_*。
//
// 这里不用 WeaselUtility 里的路径函数：面板在 weasel.dll
// 里，跑在别的应用的进程中， GetModuleFileName(NULL)
// 拿到的是那个应用的路径。安装目录从 HKLM 的 WeaselRoot 读。
#include <windows.h>
#if !defined(NOVA_THEME_REGISTRY_ONLY) && __has_include(<nova_ui.h>)
#include <nova_ui.h>
#define NOVA_THEME_HAS_UI 1
#else
#define NOVA_THEME_HAS_UI 0
#endif

#include <atomic>
#include <cwctype>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

// Win10 SDK 只在 _WIN32_WINNT >= 0x0A00
// 时定义它；项目目标版本更低，值本身各版本都认。
#ifndef RRF_SUBKEY_WOW6464KEY
#define RRF_SUBKEY_WOW6464KEY 0x00010000
#endif
#ifndef RRF_SUBKEY_WOW6432KEY
#define RRF_SUBKEY_WOW6432KEY 0x00020000
#endif

namespace nova_theme {

namespace fs = std::filesystem;

constexpr wchar_t kRegKey[] = L"Software\\Nova";
constexpr wchar_t kPluginPathsKey[] = L"Software\\Nova\\NovaThemePluginPaths";
constexpr wchar_t kAuto[] = L"auto";

inline std::wstring reg_string(HKEY root,
                               const wchar_t* subkey,
                               const wchar_t* name,
                               DWORD flags = 0) {
  wchar_t buf[2048] = {0};
  DWORD len = sizeof(buf);
  if (RegGetValueW(root, subkey, name, RRF_RT_REG_SZ | flags, NULL, buf,
                   &len) == ERROR_SUCCESS)
    return buf;
  return L"";
}

inline std::wstring reg_string(HKEY root,
                               const wchar_t* name,
                               DWORD flags = 0) {
  return reg_string(root, kRegKey, name, flags);
}

inline void set_reg_string(const wchar_t* subkey,
                           const wchar_t* name,
                           const std::wstring& value) {
  if (value.empty()) {
    RegDeleteKeyValueW(HKEY_CURRENT_USER, subkey, name);
    return;
  }
  RegSetKeyValueW(HKEY_CURRENT_USER, subkey, name, REG_SZ, value.c_str(),
                  (DWORD)((value.size() + 1) * sizeof(wchar_t)));
}

inline void set_reg_string(const wchar_t* name, const std::wstring& value) {
  set_reg_string(kRegKey, name, value);
}

inline std::wstring selection() {
  std::wstring v = reg_string(HKEY_CURRENT_USER, L"NovaTheme");
  return v.empty() ? kAuto : v;
}
inline std::wstring light_id() {
  std::wstring v = reg_string(HKEY_CURRENT_USER, L"NovaThemeLight");
  return v.empty() ? L"light" : v;
}
inline std::wstring dark_id() {
  std::wstring v = reg_string(HKEY_CURRENT_USER, L"NovaThemeDark");
  return v.empty() ? L"dark" : v;
}
inline std::wstring selection_path() {
  return reg_string(HKEY_CURRENT_USER, L"NovaThemePath");
}
inline std::wstring light_path() {
  return reg_string(HKEY_CURRENT_USER, L"NovaThemeLightPath");
}
inline std::wstring dark_path() {
  return reg_string(HKEY_CURRENT_USER, L"NovaThemeDarkPath");
}
inline void set_selection_path(const std::wstring& path) {
  set_reg_string(L"NovaThemePath", path);
}
inline void set_light_path(const std::wstring& path) {
  set_reg_string(L"NovaThemeLightPath", path);
}
inline void set_dark_path(const std::wstring& path) {
  set_reg_string(L"NovaThemeDarkPath", path);
}
inline void set_selection(const std::wstring& id,
                          const std::wstring& path = L"") {
  set_reg_string(L"NovaTheme", id);
  set_selection_path(path);
}
inline void set_light_id(const std::wstring& id,
                         const std::wstring& path = L"") {
  set_reg_string(L"NovaThemeLight", id);
  set_light_path(path);
}
inline void set_dark_id(const std::wstring& id,
                        const std::wstring& path = L"") {
  set_reg_string(L"NovaThemeDark", id);
  set_dark_path(path);
}

inline bool valid_theme_id(const std::wstring& id) {
  return !id.empty() && id != L"." && id != L".." &&
         id.find_first_of(L"/\\:") == std::wstring::npos;
}

inline bool paths_equal(const std::wstring& a, const std::wstring& b) {
  if (a.size() != b.size())
    return false;
  for (size_t i = 0; i < a.size(); ++i) {
    wchar_t ca = a[i] == L'/' ? L'\\' : std::towlower(a[i]);
    wchar_t cb = b[i] == L'/' ? L'\\' : std::towlower(b[i]);
    if (ca != cb)
      return false;
  }
  return true;
}

inline std::wstring plugin_theme_path(const std::wstring& id) {
  if (!valid_theme_id(id))
    return L"";
  return reg_string(HKEY_CURRENT_USER, kPluginPathsKey, id.c_str());
}

inline void set_plugin_theme_path(const std::wstring& id,
                                  const std::wstring& path) {
  if (!valid_theme_id(id))
    return;
  set_reg_string(kPluginPathsKey, id.c_str(), path);
}

inline void clear_plugin_theme_path(const std::wstring& id) {
  if (!valid_theme_id(id))
    return;
  const std::wstring reg_path = plugin_theme_path(id);
  if (!reg_path.empty()) {
    if (paths_equal(selection_path(), reg_path))
      set_selection_path(L"");
    if (paths_equal(light_path(), reg_path))
      set_light_path(L"");
    if (paths_equal(dark_path(), reg_path))
      set_dark_path(L"");
  }
  set_reg_string(kPluginPathsKey, id.c_str(), L"");
}

// 同步全部经设置页校验且已启用的主题插件路径；禁用、卸载或被用户主题覆盖的旧项一律清除。
inline void sync_plugin_theme_paths(
    const std::map<std::wstring, std::wstring>& valid_paths) {
  HKEY key = NULL;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, kPluginPathsKey, 0, KEY_READ | KEY_WRITE,
                    &key) == ERROR_SUCCESS) {
    std::vector<std::wstring> stale;
    for (DWORD i = 0;; ++i) {
      wchar_t name[256] = {0};
      DWORD name_len = (DWORD)(sizeof(name) / sizeof(name[0]));
      const LSTATUS st =
          RegEnumValueW(key, i, name, &name_len, NULL, NULL, NULL, NULL);
      if (st == ERROR_MORE_DATA)
        continue;
      if (st != ERROR_SUCCESS)
        break;
      if (valid_paths.find(name) == valid_paths.end())
        stale.emplace_back(name);
    }
    for (const auto& name : stale)
      RegDeleteValueW(key, name.c_str());
    RegCloseKey(key);
  }
  for (const auto& kv : valid_paths)
    set_plugin_theme_path(kv.first, kv.second);
}

// 系统的「应用模式」是不是深色。读不到（Win10 1809 以前）就当浅色。
inline bool system_dark() {
  DWORD v = 1, len = sizeof(v);
  if (RegGetValueW(HKEY_CURRENT_USER,
                   L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\"
                   L"Personalize",
                   L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &v,
                   &len) != ERROR_SUCCESS)
    return false;
  return v == 0;
}

// 现在该用的主题编号。
inline std::wstring current_id() {
  const std::wstring sel = selection();
  if (sel != kAuto)
    return sel;
  return system_dark() ? dark_id() : light_id();
}

inline fs::path install_root() {
  // Win32 WeaselSetup 写入 32 位视图。两种位数的宿主都要能读到它，
  // 也兼容只写入 64 位视图的安装。
  std::wstring root =
      reg_string(HKEY_LOCAL_MACHINE, L"WeaselRoot", RRF_SUBKEY_WOW6432KEY);
  if (root.empty())
    root = reg_string(HKEY_LOCAL_MACHINE, L"WeaselRoot", RRF_SUBKEY_WOW6464KEY);
  if (root.empty())
    root = reg_string(HKEY_LOCAL_MACHINE, L"WeaselRoot");
  return fs::path(root);
}

inline fs::path renderer_path() {
  const auto root = install_root();
  if (!root.is_absolute() || root.root_name().native().size() != 2)
    return {};
  return root / L"NovaSkinRenderer.dll";
}

inline fs::path shared_dir() {
  const auto root = install_root();
  return root.empty() ? fs::path() : root / L"data" / L"nova_themes";
}

inline fs::path user_dir() {
  std::wstring dir = reg_string(HKEY_CURRENT_USER, L"RimeUserDir");
  if (dir.empty()) {
    wchar_t buf[MAX_PATH] = {0};
    ExpandEnvironmentStringsW(L"%AppData%\\Nova", buf, MAX_PATH);
    dir = buf;
  }
  return fs::path(dir) / L"nova_themes";
}

inline std::string utf8(const fs::path& p) {
  auto u8 = p.u8string();
  return std::string(u8.begin(), u8.end());
}

inline std::string utf8(const std::wstring& w) {
  if (w.empty())
    return std::string();
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0,
                              nullptr, nullptr);
  std::string s(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr,
                      nullptr);
  return s;
}

inline std::wstring wide(const char* s) {
  if (!s || !*s)
    return std::wstring();
  int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
  if (n <= 1)
    return std::wstring();
  std::wstring w(n - 1, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s, -1, &w[0], n);
  return w;
}

inline bool plugin_disabled(const std::wstring& id) {
  DWORD enabled = 1, len = sizeof(enabled);
  return RegGetValueW(HKEY_CURRENT_USER, L"Software\\Nova\\NovaPluginsEnabled",
                      id.c_str(), RRF_RT_REG_DWORD, NULL, &enabled,
                      &len) == ERROR_SUCCESS &&
         enabled == 0;
}

// 编号对应的文件：用户主题目录 → 自带主题目录 →
// 设置页校验并写入注册表的主题插件路径。都没有就返回空。
inline fs::path path_of(const std::wstring& id) {
  if (!valid_theme_id(id))
    return fs::path();
  std::error_code ec;
  for (const fs::path& dir : {user_dir(), shared_dir()}) {
    if (dir.empty())
      continue;
    fs::path p = dir / (id + L".yaml");
    if (fs::is_regular_file(p, ec))
      return p;
  }
  if (plugin_disabled(id))
    return {};
  HKEY plugin_paths_key = NULL;
  const LSTATUS st = RegOpenKeyExW(HKEY_CURRENT_USER, kPluginPathsKey, 0,
                                   KEY_READ, &plugin_paths_key);
  if (st == ERROR_SUCCESS) {
    RegCloseKey(plugin_paths_key);
    const std::wstring plugin_p = plugin_theme_path(id);
    if (!plugin_p.empty()) {
      fs::path p(plugin_p);
      if (fs::is_regular_file(p, ec))
        return p;
    }
    return fs::path();
  }
  if (st == ERROR_FILE_NOT_FOUND) {
    // 升级兼容：旧版尚未生成 NovaThemePluginPaths
    // 子键时，按未显式禁用的主题插件目录回退解析。
    for (const fs::path& theme_dir : {user_dir(), shared_dir()}) {
      if (theme_dir.empty())
        continue;
      fs::path p = theme_dir.parent_path() / L"plugins" / id / L"theme.yaml";
      if (fs::is_regular_file(p, ec))
        return p;
    }
  }
  return fs::path();
}

// 当前生效主题的文件路径：先按编号查（含用户/自带/注册表插件路径），未命中再查对应槽位写入的校验路径。
inline fs::path current_path() {
  const std::wstring sel = selection();
  const bool use_auto = sel == kAuto;
  const bool dark = use_auto ? system_dark() : false;
  const std::wstring id = use_auto ? (dark ? dark_id() : light_id()) : sel;
  fs::path p = path_of(id);
  if (!p.empty())
    return p;
  const std::wstring slot_path =
      use_auto ? (dark ? dark_path() : light_path()) : selection_path();
  if (!slot_path.empty() && valid_theme_id(id) && !plugin_disabled(id)) {
    std::error_code ec;
    fs::path sp(slot_path);
    if (fs::is_regular_file(sp, ec))
      return sp;
  }
  return fs::path();
}

#if NOVA_THEME_HAS_UI

struct ThemeDeleter {
  void operator()(NovaUITheme* t) const { nova_ui_theme_free(t); }
};
using ThemePtr = std::shared_ptr<NovaUITheme>;

inline ThemePtr wrap(NovaUITheme* t) {
  return ThemePtr(t ? t : nova_ui_theme_new(), ThemeDeleter());
}

// 读编号对应的主题；找不到或读不了（比如沙盒应用读不到用户目录）就用默认主题。
inline ThemePtr load(const std::wstring& id) {
  fs::path p = path_of(id);
  return wrap(p.empty() ? nullptr : nova_ui_theme_load(utf8(p).c_str()));
}

// 面板用：当前主题。最多每秒重新看一次注册表和文件修改时间，
// 这样换主题、改主题文件、系统换深浅色都不用重启应用。
struct ThemeStamp {
  fs::file_time_type theme{}, manifest{}, skin{}, component{};
  DWORD plugins_gen = 0;
  bool operator==(const ThemeStamp& other) const {
    return theme == other.theme && manifest == other.manifest &&
           skin == other.skin && component == other.component &&
           plugins_gen == other.plugins_gen;
  }
};

// Only poll plugin metadata at the existing one-second cadence. An updated
// manifest or newly installed component must invalidate a same-path theme.
inline ThemeStamp theme_stamp(const fs::path& path) {
  auto modified = [](const fs::path& file) {
    std::error_code ec;
    const auto time = fs::last_write_time(file, ec);
    return ec ? fs::file_time_type{} : time;
  };
  ThemeStamp stamp;
  if (path.empty())
    return stamp;
  stamp.theme = modified(path);
  if (path.filename() == L"theme.yaml") {
    const auto folder = path.parent_path();
    stamp.manifest = modified(folder / L"manifest.yaml");
    stamp.skin = modified(folder / L"skin.yaml");
    if (stamp.skin != fs::file_time_type{}) {
      // An in-place package update can preserve every ZIP timestamp. Use
      // the plugin store's generation without pulling in the settings UI.
      DWORD size = sizeof(stamp.plugins_gen);
      RegGetValueW(HKEY_CURRENT_USER, kRegKey, L"NovaPluginsGen",
                   RRF_RT_REG_DWORD | RRF_ZEROONFAILURE, nullptr,
                   &stamp.plugins_gen, &size);
      const auto dll = renderer_path();
      if (!dll.empty())
        stamp.component = modified(dll);
    }
  }
  return stamp;
}

inline std::atomic<bool> refresh_requested{false};

// Only publish a path for image preparation when this revision has both a
// valid base theme and a skin description. Plain themes never queue workers.
inline ThemePtr current(fs::path* skin_theme_path = nullptr) {
  static std::mutex mutex;
  static ThemePtr cached;
  static fs::path cached_path;
  static ThemeStamp cached_stamp;
  static bool loaded = false;
  static ULONGLONG checked = 0;
  std::lock_guard<std::mutex> lock(mutex);
  const ULONGLONG now = GetTickCount64();
  if (refresh_requested.exchange(false) || !cached || now - checked >= 1000) {
    checked = now;
    fs::path p = current_path();
    const auto stamp = theme_stamp(p);
    if (!cached || p != cached_path || !(stamp == cached_stamp)) {
      auto* theme = p.empty() ? nullptr : nova_ui_theme_load(utf8(p).c_str());
      cached = wrap(theme);
      const char* problems = theme ? nova_ui_theme_problems(theme) : nullptr;
      loaded = problems && !*problems;
      cached_path = std::move(p);
      cached_stamp = stamp;
    }
  }
  if (skin_theme_path)
    *skin_theme_path = loaded && cached_stamp.skin != fs::file_time_type{}
                           ? cached_path
                           : fs::path();
  return cached;
}

#endif  // NOVA_THEME_HAS_UI

}  // namespace nova_theme
