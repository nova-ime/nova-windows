// Exercise real controls and registry transactions in an isolated test root.
// No desktop broadcasts, installed Nova paths, server requests or market
// fetches.
#include "../stdafx.h"
#undef _WIN32_WINNT
#include "../../NovaPlugins/stdafx.h"
#include <WeaselIPC.h>
#include <iostream>
#include <stdexcept>

#define REQUIRE(x)                  \
  do {                              \
    if (!(x))                       \
      throw std::runtime_error(#x); \
  } while (0)

namespace {
const HKEY user = HKEY_CURRENT_USER;
HKEY test_key = nullptr;
HWND settings, center;
fs::path root;
HWND WINAPI TestWindow(HWND, HWND after, LPCWSTR cls, LPCWSTR) {
  if (after)
    return nullptr;
  if (!wcscmp(cls, L"NovaSettingsWindow"))
    return settings;
  if (!wcscmp(cls, L"NovaPluginsCenterWindow"))
    return center;
  return nullptr;
}
}  // namespace

fs::path WeaselSharedDataPath() {
  return root / "data";
}
fs::path WeaselUserDataPath() {
  return root / "user";
}

#undef HKEY_CURRENT_USER
#undef HKEY_LOCAL_MACHINE
#define HKEY_CURRENT_USER test_key
#define HKEY_LOCAL_MACHINE test_key
#define FindWindowExW TestWindow
#include "../NovaThemeUI.cpp"
#include "../../WeaselUI/NovaRenderer.cpp"
#include "../NovaPluginStore.cpp"
#include "../../NovaPlugins/NovaPluginsAppWindow.cpp"
#undef FindWindowExW
#undef HKEY_CURRENT_USER
#undef HKEY_LOCAL_MACHINE

namespace {
using namespace nova_theme_ui;

void Drain() {
  MSG msg;
  while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
    DispatchMessageW(&msg);
}

std::wstring Text(HWND ctrl) {
  wchar_t value[1024]{};
  GetWindowTextW(ctrl, value, 1024);
  return value;
}

void OpenSettings() {
  settings =
      CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 580, 760, nullptr,
                      nullptr, GetModuleHandleW(nullptr), nullptr);
  REQUIRE(settings && !IsWindowVisible(settings));
  std::vector<HWND> controls;
  auto font = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
  BuildPage(settings, {font, font, 96}, 28, 58, 524, &controls);
  REQUIRE(g_page.preview && g_page.active && g_page.apply);
}

void Select(int control, const std::wstring& id) {
  HWND combo = GetDlgItem(settings, control);
  int index = -1;
  if (control == IDC_THEME) {
    if (id == nova_theme::kAuto)
      index = 0;
    for (size_t i = 0; i < g_page.entries.size(); ++i)
      if (g_page.entries[i].id == id)
        index = int(i) + 1;
  } else {
    const auto& ids = control == IDC_LIGHT ? g_page.light_ids : g_page.dark_ids;
    for (size_t i = 0; i < ids.size(); ++i)
      if (ids[i] == id)
        index = int(i);
  }
  REQUIRE(index >= 0 && ComboBox_SetCurSel(combo, index) == index);
  REQUIRE(
      OnCommand(settings, MAKEWPARAM(control, CBN_SELCHANGE), LPARAM(combo)));
}

void Click(int id) {
  REQUIRE(IsWindowEnabled(GetDlgItem(settings, id)));
  REQUIRE(OnCommand(settings, MAKEWPARAM(id, BN_CLICKED), 0));
  Drain();
}

void CheckPixels(const nova_plugins_app::ThemePicture& picture,
                 HWND dialog = nullptr) {
  HDC dc = CreateCompatibleDC(nullptr);
  BITMAPINFO info{};
  info.bmiHeader = {sizeof(BITMAPINFOHEADER), 480, -160, 1, 32, BI_RGB};
  void* pixels = nullptr;
  auto bitmap =
      CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
  REQUIRE(bitmap && pixels);
  auto old = SelectObject(dc, bitmap);
  RECT rect{0, 0, 480, 160};
  FillRect(dc, &rect, GetSysColorBrush(COLOR_WINDOW));
  if (dialog) {
    DRAWITEMSTRUCT item{};
    item.hDC = dc;
    item.rcItem = rect;
    item.CtlType = ODT_STATIC;
    item.CtlID = IDC_THEME_PICTURE;
    item.hwndItem = GetDlgItem(dialog, IDC_THEME_PICTURE);
    SendMessageW(dialog, WM_DRAWITEM, IDC_THEME_PICTURE, LPARAM(&item));
  } else {
    picture.draw(dc, rect);
  }
  GdiFlush();
  auto buf = static_cast<DWORD*>(pixels);
  int changed_pixels = 0;
  for (int i = 0; i < 480 * 160; ++i)
    changed_pixels += buf[i] != buf[0];
  REQUIRE(changed_pixels > 1000);
  SelectObject(dc, old);
  DeleteObject(bitmap);
  DeleteDC(dc);
}

np::Plugin Import(const fs::path& source) {
  LocalConfirm req{source.native(), nova_store::inspect_plugin(source)};
  const auto& doc = req.preview;
  REQUIRE(doc.is_theme && !doc.readme.empty() && !doc.preview_png.empty());
  REQUIRE(!fs::exists(nova_store::user_dir() / doc.id));
  auto dlg = CreateDialogParamW(GetModuleHandleW(nullptr),
                                MAKEINTRESOURCEW(IDD_THEME_IMPORT), nullptr,
                                theme_import_proc, LPARAM(&req));
  REQUIRE(dlg && !IsWindowVisible(dlg) && req.picture);
  const auto body = Text(GetDlgItem(dlg, IDC_THEME_README));
  REQUIRE(!body.empty() && body.find(L"preview.png") == std::wstring::npos);
  CheckPixels(req.picture, dlg);
  DestroyWindow(dlg);
  REQUIRE(!nova_store::import_plugin(source, std::string(64, '0')).ok);
  REQUIRE(!fs::exists(nova_store::user_dir() / doc.id));
  auto outcome = nova_store::import_plugin(source, doc.manifest_sha256);
  REQUIRE(outcome.ok && outcome.plugin.usable());
  REQUIRE(nova_store::read_theme_preview(outcome.plugin) == doc.preview_png);
  const auto folder =
      nova_store::inspect_plugin(outcome.plugin.dir / "manifest.yaml");
  REQUIRE(folder.readme == doc.readme && folder.preview_png == doc.preview_png);
  return outcome.plugin;
}

void SystemDark(bool dark) {
  DWORD value = !dark;
  REQUIRE(
      RegSetKeyValueW(
          test_key,
          L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
          L"AppsUseLightTheme", REG_DWORD, &value,
          sizeof(value)) == ERROR_SUCCESS);
  for (auto window : {settings, center})
    SendMessageW(window, WM_SETTINGCHANGE, 0, LPARAM(L"ImmersiveColorSet"));
}

void CheckLivePreview(const fs::path& component, const fs::path& selected) {
  const auto dll = root / "NovaSkinRenderer.dll";
  REQUIRE(fs::copy_file(component, dll));
  auto* p = preview_of(g_page.preview);
  REQUIRE(p && p->theme_path != selected);
  ComPtr<IWICImagingFactory> factory;
  REQUIRE(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                     CLSCTX_INPROC_SERVER,
                                     IID_PPV_ARGS(&factory))));
  ComPtr<IWICBitmap> bitmap;
  ComPtr<ID2D1RenderTarget> target;
  const D2D1_SIZE_U size{680, 420};
  REQUIRE(SUCCEEDED(factory->CreateBitmap(size.width, size.height,
                                          GUID_WICPixelFormat32bppPBGRA,
                                          WICBitmapCacheOnLoad, &bitmap)));
  REQUIRE(SUCCEEDED(d2d()->CreateWicBitmapRenderTarget(
      bitmap.Get(), D2D1::RenderTargetProperties(), &target)));
  auto paint = [&] {
    REQUIRE(
        SUCCEEDED(draw_preview(g_page.preview, *p, target.Get(), size, 1.25)));
    REQUIRE(nova_theme::current_path() == selected);
    std::vector<BYTE> pixels(size.width * size.height * 4);
    REQUIRE(SUCCEEDED(bitmap->CopyPixels(nullptr, size.width * 4,
                                         static_cast<UINT>(pixels.size()),
                                         pixels.data())));
    return pixels;
  };
  const auto initial = paint();
  const auto limit = GetTickCount64() + 5000;
  while (!p->tree.SkinReady() || !p->list.SkinReady()) {
    REQUIRE(GetTickCount64() < limit);
    Sleep(5);
  }
  const auto decorated = paint();
  REQUIRE(p->tree.has_skin() && p->list.has_skin() && initial != decorated);
  p->upward = true;
  REQUIRE(paint() != decorated);
  p->upward = false;
  REQUIRE(paint() == decorated);
  puts("PASS live tree/list preview, both directions, selection unchanged");
}

void Run(const fs::path& samples, const fs::path& component) {
  auto inst = GetModuleHandleW(nullptr);
  nova_theme_ui::Register(inst);
  fs::create_directories(WeaselUserDataPath());
  fs::create_directories(WeaselSharedDataPath() / "nova_themes");
  for (auto id : {"light", "dark"})
    std::ofstream(WeaselSharedDataPath() / "nova_themes" /
                  (std::string(id) + ".yaml"))
        << "version: 1\nname: " << id << "\nappearance: " << id << "\n";
  nova_theme::set_reg_string(L"WeaselRoot", root.native());
  nova_theme::set_reg_string(L"RimeUserDir", WeaselUserDataPath().native());
  REQUIRE(nova_theme::user_dir() == WeaselUserDataPath() / "nova_themes");
  REQUIRE(nova_theme::install_root() == root);
  const auto legacy = root / "legacy";
  fs::create_directory(legacy);
  const std::string yaml = "version: 1\nname: Legacy\nappearance: light\n";
  std::ofstream(legacy / "theme.yaml", std::ios::binary) << yaml;
  std::ofstream(legacy / "manifest.yaml")
      << "id: legacy\ntype: theme\nname: Legacy\nversion: 1.0.0\napi_version: "
         "1\n"
         "author: test\nlicense: NOASSERTION\nappearance: light\nfiles:\n  "
         "theme.yaml: "
      << np::sha256(yaml) << "\n";
  const auto old = nova_store::inspect_plugin(legacy);
  REQUIRE(old.is_theme && old.preview_png.empty() && old.readme.empty());
  REQUIRE(nova_store::import_plugin(legacy, old.manifest_sha256).ok);
  const bool v1 = fs::exists(samples / "layered.novaplugin");
  const auto a =
      Import(samples / (v1 ? "base.novaplugin" : "grid-lamp-base.novaplugin"));
  const auto b = Import(
      samples / (v1 ? "layered.novaplugin" : "grid-lamp-static.novaplugin"));
  REQUIRE(a.name == b.name && a.id != b.id && !a.has_static_skin &&
          b.has_static_skin);
  const auto A = u8tow(a.id), B = u8tow(b.id);
  const auto pathA = a.dir / "theme.yaml", pathB = b.dir / "theme.yaml";
  nova_theme::set_selection(A, pathA.native());

  AppWindow app;
  g = &app;
  recreate_fonts(96);
  WNDCLASSW wc{};
  wc.lpfnWndProc = main_wnd_proc;
  wc.hInstance = inst;
  wc.lpszClassName = L"NovaTestPluginCenter";
  REQUIRE(RegisterClassW(&wc));
  center = g->hwnd = CreateWindowW(wc.lpszClassName, L"", WS_POPUP, 0, 0, 1020,
                                   680, nullptr, nullptr, inst, nullptr);
  REQUIRE(center && !IsWindowVisible(center));
  build_controls();
  populate_list("legacy");
  REQUIRE(!g->picture &&
          Text(g->readme_edit).find(L"未提供") != std::wstring::npos);
  populate_list(b.id);
  REQUIRE(g->picture && !IsRectEmpty(&g->picture_rect));
  CheckPixels(g->picture);
  REQUIRE(Text(g->readme_edit).find(L"preview.png") == std::wstring::npos);
  REQUIRE(installed_status_badge(a).text == L"正在生效");
  REQUIRE(installed_status_badge(b).text == L"已启用");
  nm::MarketEntry entry;
  entry.id = b.id;
  entry.type = "theme";
  entry.version = "2.0.0";
  entry.name = b.name;
  entry.sha256 = "mock";
  g->registry.plugins.push_back(entry);
  OpenSettings();
  REQUIRE(shown_id() == A && entry_of(A)->label != entry_of(B)->label);
  const auto initial = Text(g_page.active);
  Select(IDC_THEME, B);
  REQUIRE(preview_of(g_page.preview)->theme_path == pathB);
  REQUIRE(nova_theme::current_path() == pathA &&
          Text(g_page.active) == initial);
  REQUIRE(Text(g_page.caption).find(L"基础样式") != std::wstring::npos);
  REQUIRE(nova_store::in_use(a, g->plugins, "") &&
          !nova_store::in_use(b, g->plugins, ""));
  if (!component.empty())
    CheckLivePreview(component, pathA);
  Click(IDC_REVERT);
  REQUIRE(shown_id() == A && !changed());
  Select(IDC_THEME, B);
  DestroyWindow(settings);
  OpenSettings();
  REQUIRE(shown_id() == A && nova_theme::selection_path() == pathA);
  Select(IDC_THEME, B);
  Click(IDC_APPLY);
  REQUIRE(nova_theme::current_path() == pathB &&
          Text(g_page.active) != initial);
  REQUIRE(g->detail_badges.front().text == L"正在生效 · 可更新");
  REQUIRE(market_status_badge(entry)->text == g->detail_badges.front().text);
  REQUIRE(installed_status_badge(a).text == L"已启用");
  DestroyWindow(settings);
  OpenSettings();
  REQUIRE(shown_id() == B && !changed());
  switch_mode(ViewMode::kMarket, b.id);
  auto* downloaded = new nm::ThemePreview();
  downloaded->id = b.id;
  downloaded->sha256 = entry.sha256;
  downloaded->readme = b.readme;
  downloaded->png = nova_store::read_theme_preview(b);
  finish_market_preview(downloaded);
  REQUIRE(g->picture);
  g->registry.plugins.front().sha256 = "new";
  update_details();
  REQUIRE(!g->picture);
  RECT preview_button{};
  REQUIRE(GetWindowRect(g->btn_preview, &preview_button) &&
          !IsRectEmpty(&preview_button));
  switch_mode(ViewMode::kInstalled, b.id);
  puts(
      "PASS import preview and installed image, market version, A/B draft, "
      "cancel, reopen, apply, badges");

  Select(IDC_THEME, L"light");
  Click(IDC_APPLY);
  REQUIRE(!nova_store::in_use(a, g->plugins, "") &&
          !nova_store::in_use(b, g->plugins, ""));
  SystemDark(false);
  Select(IDC_THEME, L"auto");
  Select(IDC_LIGHT, A);
  Select(IDC_DARK, B);
  REQUIRE(shown_id() == B && nova_theme::current_id() == L"light");
  REQUIRE(nova_theme::dark_id() == L"dark" &&
          nova_theme::light_id() == L"light");
  auto broken = g_page.draft;
  broken.dark.plugin_path = std::wstring(2048, 'x');
  REQUIRE(!apply_choices(broken));
  REQUIRE(nova_theme::selection() == L"light" &&
          nova_theme::light_id() == L"light");
  Click(IDC_APPLY);
  REQUIRE(nova_theme::current_path() == pathA && shown_id() == A);
  SystemDark(true);
  REQUIRE(nova_theme::current_path() == pathB && shown_id() == B);
  REQUIRE(nova_store::in_use(b, g->plugins, "") &&
          !nova_store::in_use(a, g->plugins, ""));
  Select(IDC_THEME, A);
  REQUIRE(nova_store::set_enabled(b, false, g->plugins));
  Drain();
  REQUIRE(nova_theme::dark_id() == L"dark" && nova_theme::light_id() == A);
  REQUIRE(shown_id() == A && changed() && !entry_of(B));
  Click(IDC_REVERT);
  REQUIRE(nova_store::set_enabled(b, true, g->plugins));
  Drain();
  REQUIRE(entry_of(B) && !nova_store::in_use(b, g->plugins, ""));
  Select(IDC_THEME, B);
  REQUIRE(nova_store::set_enabled(b, false, g->plugins));
  REQUIRE(OnCommand(settings, MAKEWPARAM(IDC_APPLY, BN_CLICKED), 0));
  REQUIRE(Text(g_page.message).find(L"应用失败") != std::wstring::npos);
  REQUIRE(nova_theme::current_id() == L"dark");
  Drain();
  REQUIRE(nova_store::set_enabled(b, true, g->plugins));
  Drain();
  Select(IDC_THEME, B);
  Click(IDC_APPLY);
  fs::create_directories(nova_theme::user_dir());
  auto override_path = nova_theme::user_dir() / (B + L".yaml");
  fs::copy_file(pathA, override_path);
  REQUIRE(!nova_store::in_use(b, g->plugins, ""));
  fs::remove(override_path);
  REQUIRE(nova_store::in_use(b, g->plugins, ""));
  std::wstring message;
  REQUIRE(nova_store::delete_plugin(b, &message));
  Drain();
  REQUIRE(nova_theme::selection() == L"auto" && !entry_of(B) &&
          shown_id() == L"dark");
  SystemDark(false);
  REQUIRE(nova_theme::current_path() == pathA);
  std::ofstream(a.dir / "preview.png", std::ios::app) << "modified";
  REQUIRE(nova_store::read_theme_preview(a).empty());
  DestroyWindow(settings);
  DestroyWindow(center);
  g = nullptr;
  puts(
      "PASS system slots, rollback, disable/re-enable, stale selection, "
      "override, uninstall and invalid image");
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
  if ((argc != 2 && argc != 3) ||
      FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)))
    return 2;
  const auto name = L"Software\\NovaAppearanceTest-" +
                    std::to_wstring(GetCurrentProcessId()) + L"-" +
                    std::to_wstring(GetTickCount64());
  DWORD disposition = 0;
  if (RegCreateKeyExW(user, name.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS,
                      nullptr, &test_key, &disposition) != ERROR_SUCCESS ||
      disposition != REG_CREATED_NEW_KEY)
    return 2;
  root = fs::temp_directory_path() / fs::path(name).filename();
  int result = 1;
  bool created = false;
  try {
    created = fs::create_directory(root);
    REQUIRE(created);
    Run(fs::absolute(argv[1]), argc == 3 ? fs::absolute(argv[2]) : fs::path());
    result = 0;
  } catch (const std::exception& error) {
    fprintf(stderr, "FAIL %s\n", error.what());
  }
  RegCloseKey(test_key);
  if (created)
    fs::remove_all(root);
  if (RegDeleteTreeW(user, name.c_str()) != ERROR_SUCCESS)
    return 2;
  CoUninitialize();
  return result;
}
