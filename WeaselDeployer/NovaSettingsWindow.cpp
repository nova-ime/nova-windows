#include "stdafx.h"
#include "NovaSettingsWindow.h"
#include "NovaAux.h"
#include "NovaLogExport.h"
#include "NovaPluginStore.h"
#include "NovaThemeUI.h"
#include <WeaselIPC.h>
#include <WeaselUtility.h>
#include <NovaOptions.h>
#include <atlbase.h>
#include <atlhost.h>
#include <commctrl.h>
#include <windowsx.h>
#include "resource.h"
#include <shellapi.h>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace np = nova_plugins;

namespace {

constexpr wchar_t kClass[] = L"NovaSettingsWindow";
constexpr UINT_PTR kTimer = 1;

enum : int {
  IDC_TAB = 100,
  IDC_TOGGLE = 120,  // 120…125，顺序同 nova::kToggles 前 6 项
  IDC_OPEN_DIR = 140,
  IDC_RELOAD = 141,
  IDC_OPEN_HELP = 142,
  IDC_EXPORT_LOGS = 143,
  IDC_AUX = 160,
  IDC_MANAGE = 161,
  IDC_OPTIONS_MANAGE = 162,
  IDC_INLINE = 170,
  IDC_CAPS_SHIFT = 171,
  IDC_OVERVIEW_MODE = 172,
  IDC_OPEN_GITHUB = 184,
  IDC_LAYOUT = 2000,  // 2000 起，每个打法一个单选（个数跟着插件变）
};

enum Page {
  kLayoutPage,
  kOptionsPage,
  kAppearancePage,
  kHelpPage,
  kAdvancedPage,
  kAboutPage,
  kPageCount
};

struct Window {
  HWND hwnd = NULL;
  HWND tab = NULL;
  HFONT font = NULL, bold = NULL;
  int dpi = 96;
  int page = kLayoutPage;
  std::vector<HWND> pages[kPageCount];

  std::vector<np::Plugin> plugins;  // 最近一次 scan 的结果
  DWORD last_plugins_gen = 0;

  // 输入方式：打法单选（跟着插件变，不放进 pages）、辅助码下拉框和进度。
  HWND layout_title = NULL;
  std::vector<HWND> layout_radios;
  std::vector<std::string> layout_ids;
  HWND layout_hint = NULL, aux_title = NULL, aux_desc = NULL, aux = NULL;
  std::vector<std::string> aux_ids;
  HWND progress = NULL, status = NULL;
  HWND stages[nova_aux::kStageCount] = {};
  HWND manage = NULL, manage_hint = NULL;

  HWND toggles[6] = {};
  HWND inline_candidate = NULL, caps_shift = NULL, overview_mode = NULL;

  HWND help = NULL;
  HWND reload = NULL, reload_status = NULL;
  HWND export_status = NULL;

  nova_aux::Builder builder;
  std::thread worker;
  std::string building;      // 正在换成的辅助码插件 id
  bool reloading = false;    // 正在跑的是「重新加载设置」而不是换辅助码
  bool showing_progress = false;

  int px(int dip) const { return MulDiv(dip, dpi, 96); }
};

Window* g = nullptr;

void notify_server() {
  weasel::Client client;
  if (client.Connect())
    client.TrayCommand(ID_NOVA_OPTIONS_CHANGED);
}

void open_plugins_window() {
  wchar_t exe[MAX_PATH] = {0};
  if (GetModuleFileNameW(NULL, exe, MAX_PATH) > 0)
    ShellExecuteW(NULL, L"open", exe, L"/plugins", NULL, SW_SHOWNORMAL);
}

HWND create(const wchar_t* cls,
            const wchar_t* text,
            DWORD style,
            int x,
            int y,
            int w,
            int h,
            int id = 0,
            bool bold = false,
            DWORD ex_style = 0) {
  HWND c = CreateWindowExW(ex_style, cls, text, WS_CHILD | style, g->px(x),
                           g->px(y), g->px(w), g->px(h), g->hwnd,
                           (HMENU)(INT_PTR)id, GetModuleHandle(NULL), NULL);
  SendMessageW(c, WM_SETFONT, (WPARAM)(bold ? g->bold : g->font), TRUE);
  return c;
}

HWND add(Page page,
         const wchar_t* cls,
         const wchar_t* text,
         DWORD style,
         int x,
         int y,
         int w,
         int h,
         int id = 0,
         bool bold = false) {
  HWND c = create(cls, text, style, x, y, w, h, id, bold);
  g->pages[page].push_back(c);
  return c;
}

HWND label(Page page, const wchar_t* text, int x, int y, int w, int h = 20,
           bool bold = false) {
  return add(page, L"STATIC", text, SS_LEFT, x, y, w, h, 0, bold);
}

void move(HWND c, int x, int y, int w, int h) {
  SetWindowPos(c, NULL, g->px(x), g->px(y), g->px(w), g->px(h),
               SWP_NOZORDER | SWP_NOACTIVATE);
}

void show_page(int page) {
  g->page = page;
  for (int p = 0; p < kPageCount; ++p)
    for (HWND c : g->pages[p])
      ShowWindow(c, p == page ? SW_SHOW : SW_HIDE);
  for (HWND r : g->layout_radios)
    ShowWindow(r, page == kLayoutPage ? SW_SHOW : SW_HIDE);
  if (page == kLayoutPage && !g->showing_progress) {
    ShowWindow(g->progress, SW_HIDE);
    for (HWND s : g->stages)
      ShowWindow(s, SW_HIDE);
  }
}

void select_page(int page) {
  TabCtrl_SetCurSel(g->tab, page);
  show_page(page);
}

std::wstring w(const std::string& s) {
  return u8tow(s);
}

// MARK: - 输入方式

constexpr int kX = 28, kTop = 48, kW = 460;

// 打法：开着的双拼插件和全拼（全拼不是插件，总列出来，排在自然码、小鹤、微软、搜狗后面）。
struct LayoutItem {
  std::string id;
  std::wstring text;
};

std::vector<LayoutItem> layout_items() {
  const std::string current = nova_store::current_layout(g->plugins);
  std::vector<LayoutItem> items;
  for (const auto& p : nova_store::choices(g->plugins, "shuangpin", current))
    items.push_back({p.id, w(p.name) + (p.description.empty() ? L"" : L"　" + w(p.description))});
  bool has_zrm = false;
  for (const auto& i : items)
    has_zrm = has_zrm || i.id == "zrm";
  if (current == "zrm" && !has_zrm)
    items.insert(items.begin(), {"zrm", L"自然码双拼　Nova 的原生方案"});
  size_t at = items.size();
  for (size_t i = items.size(); i > 0; --i) {
    const std::string& id = items[i - 1].id;
    if (id == "zrm" || id == "flypy" || id == "mspy" || id == "sogou") {
      at = i;
      break;
    }
  }
  items.insert(items.begin() + at, {"quanpin", L"全拼　可以只打声母，没打完也出候选"});
  for (const auto& p : nova_store::choices(g->plugins, "table", current))
    items.push_back({p.id, w(p.name) + (p.description.empty() ? L"" : L"　" + w(p.description))});
  return items;
}

// 按现在的单选个数重新排「输入方式」页上的控件。
void place_layout_page() {
  int y = kTop;
  move(g->layout_title, kX, y, kW, 20);
  y += 26;
  for (HWND r : g->layout_radios) {
    move(r, kX + 8, y, kW - 8, 22);
    y += 24;
  }
  y += 4;
  move(g->layout_hint, kX, y, kW, 40);
  y += 48;
  move(g->aux_title, kX, y, kW, 20);
  y += 24;
  move(g->aux_desc, kX, y, kW, 40);
  y += 44;
  move(g->aux, kX + 8, y, 240, 300);
  y += 34;
  move(g->progress, kX, y, kW, 14);
  y += 22;
  for (int i = 0; i < nova_aux::kStageCount; ++i)
    move(g->stages[i], kX + 8 + (i % 3) * 150, y + (i / 3) * 22, 145, 20);
  y += 48;
  move(g->status, kX, y, kW, 40);
  y += 52;
  move(g->manage, kX, y, 120, 28);
  move(g->manage_hint, kX + 132, y + 5, kW - 132, 20);
}

void rebuild_layouts() {
  for (HWND r : g->layout_radios)
    DestroyWindow(r);
  g->layout_radios.clear();
  g->layout_ids.clear();
  const std::string current = nova_store::current_layout(g->plugins);
  const auto items = layout_items();
  for (size_t i = 0; i < items.size(); ++i) {
    HWND r = create(L"BUTTON", items[i].text.c_str(),
                    BS_AUTORADIOBUTTON | WS_TABSTOP | (i == 0 ? WS_GROUP : 0),
                    kX + 8, kTop, kW - 8, 22, IDC_LAYOUT + (int)i);
    Button_SetCheck(r, items[i].id == current ? BST_CHECKED : BST_UNCHECKED);
    g->layout_radios.push_back(r);
    g->layout_ids.push_back(items[i].id);
  }
  // 单选组到辅助码下拉框为止。
  SetWindowLongPtrW(g->aux, GWL_STYLE,
                    GetWindowLongPtrW(g->aux, GWL_STYLE) | WS_GROUP);
}

void rebuild_aux() {
  const std::string current =
      g->builder.running() ? g->building : nova_store::current_aux(g->plugins);
  ComboBox_ResetContent(g->aux);
  g->aux_ids.clear();
  int selected = -1;
  for (const auto& p : nova_store::choices(g->plugins, "aux", current)) {
    ComboBox_AddString(g->aux, w(p.name).c_str());
    if (p.id == current)
      selected = (int)g->aux_ids.size();
    g->aux_ids.push_back(p.id);
  }
  if (selected < 0) {
    // 自然码形码的插件也关不掉、删不掉；万一不在，照样列出来。
    ComboBox_AddString(g->aux, L"自然码形码");
    selected = (int)g->aux_ids.size();
    g->aux_ids.push_back(wtou8(std::wstring(nova::kNativeAux)));
  }
  ComboBox_SetCurSel(g->aux, selected);
}

void set_busy(bool busy) {
  EnableWindow(g->aux, !busy);
  EnableWindow(g->reload, !busy);
}

std::wstring seconds(double s) {
  wchar_t buf[32];
  swprintf_s(buf, L"%.0f 秒", s);
  return buf;
}

// 刷新「输入方式」里的打法与辅助码列表。
void refresh_all() {
  g->last_plugins_gen = nova::plugins_gen();
  g->plugins = nova_store::scan();
  rebuild_layouts();
  rebuild_aux();
  place_layout_page();
  show_page(g->page);
}

// 每 100 毫秒读一次 builder 的进度。
void tick() {
  auto& b = g->builder;
  const bool running = b.running();
  if (g->reloading) {
    if (!running) {
      KillTimer(g->hwnd, kTimer);
      if (g->worker.joinable())
        g->worker.join();
      g->reloading = false;
      set_busy(false);
      const std::wstring err = b.error();
      SetWindowTextW(g->reload_status,
                     err.empty() ? L"已重新加载。" : err.c_str());
    }
    return;
  }

  const int stage = b.stage();
  SendMessageW(g->progress, PBM_SETPOS, (WPARAM)(b.fraction() * 1000), 0);
  for (int i = 0; i < nova_aux::kStageCount; ++i) {
    std::wstring text = i < stage ? L"✓  " : (i == stage ? L"▸  " : L"    ");
    text += nova_aux::kStages[i];
    SetWindowTextW(g->stages[i], text.c_str());
  }
  if (running) {
    std::wstring s = L"正在换辅助码，已用 " + seconds(b.elapsed()) +
                     L"。期间照常打字。";
    SetWindowTextW(g->status, s.c_str());
    return;
  }

  KillTimer(g->hwnd, kTimer);
  if (g->worker.joinable())
    g->worker.join();
  g->building.clear();
  set_busy(false);
  const std::wstring err = b.error();
  if (err.empty()) {
    // 换好了：进度区收起，只在下面留一行结果。
    g->showing_progress = false;
    ShowWindow(g->progress, SW_HIDE);
    for (HWND s : g->stages)
      ShowWindow(s, SW_HIDE);
    std::wstring s = L"已换成" + nova_aux::scheme_name(nova_aux::current()) +
                     L"，用时 " + seconds(b.elapsed()) + L"。";
    SetWindowTextW(g->status, s.c_str());
  } else {
    SetWindowTextW(g->status, (L"没换成：" + err).c_str());
  }
  refresh_all();
}

// force：选的还是这个辅助码，但插件换了（导入了新版、删掉导入的回到内置的），也重新生成。
void start_aux(const std::string& id, bool force = false) {
  if (g->builder.running())
    return;
  const std::wstring scheme = u8tow(id);
  if (!force && scheme == nova_aux::current() && !nova_aux::needs_rebuild())
    return;
  g->showing_progress = true;
  g->reloading = false;
  g->building = id;
  set_busy(true);
  SendMessageW(g->progress, PBM_SETPOS, 0, 0);
  if (g->page == kLayoutPage) {
    ShowWindow(g->progress, SW_SHOW);
    ShowWindow(g->status, SW_SHOW);
    for (HWND s : g->stages)
      ShowWindow(s, SW_SHOW);
  }
  g->worker = std::thread([scheme] { g->builder.run(scheme); });
  SetTimer(g->hwnd, kTimer, 100, NULL);
  tick();
}

void start_reload() {
  g->reloading = true;
  set_busy(true);
  SetWindowTextW(g->reload_status, L"正在重新加载…");
  g->worker = std::thread([] { g->builder.reload(); });
  SetTimer(g->hwnd, kTimer, 100, NULL);
}

std::filesystem::path help_path() {
  return WeaselSharedDataPath() / L"help.html";
}

struct OverviewModeOption {
  const wchar_t* id;
  const wchar_t* label;
};

constexpr OverviewModeOption kOverviewModes[] = {
    {L"auto", L"默认（自动）"},
    {L"focus_only", L"仅焦点或辅码"},
    {L"off", L"关闭"},
};

void sync_options() {
  for (size_t i = 0; i < std::size(g->toggles); ++i)
    Button_SetCheck(g->toggles[i], nova::toggle(nova::kToggles[i])
                                       ? BST_CHECKED
                                       : BST_UNCHECKED);
  // 内嵌候选没设过时按安装包的 weasel.yaml（style/inline_preedit: false）显示成关。
  Button_SetCheck(g->inline_candidate,
                  nova::inline_candidate() == 1 ? BST_CHECKED : BST_UNCHECKED);
  Button_SetCheck(g->caps_shift,
                  nova::caps_shift_to_chinese() ? BST_CHECKED : BST_UNCHECKED);
  const std::wstring ov = nova::overview_mode();
  int ov_sel = 0;
  for (int i = 0; i < (int)std::size(kOverviewModes); ++i) {
    if (ov == kOverviewModes[i].id) {
      ov_sel = i;
      break;
    }
  }
  ComboBox_SetCurSel(g->overview_mode, ov_sel);
}

void build() {
  RECT rc;
  GetClientRect(g->hwnd, &rc);
  g->tab = CreateWindowExW(0, WC_TABCONTROLW, L"",
                           WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, g->px(8),
                           g->px(8), rc.right - g->px(16),
                           rc.bottom - g->px(16), g->hwnd,
                           (HMENU)(INT_PTR)IDC_TAB, GetModuleHandle(NULL), NULL);
  SendMessageW(g->tab, WM_SETFONT, (WPARAM)g->font, TRUE);
  const wchar_t* titles[kPageCount] = {L"输入方式", L"选项", L"外观",
                                       L"使用说明", L"高级", L"关于"};
  for (int i = 0; i < kPageCount; ++i) {
    TCITEMW item = {TCIF_TEXT};
    item.pszText = (LPWSTR)titles[i];
    TabCtrl_InsertItem(g->tab, i, &item);
  }

  const int x = kX, top = kTop, wd = kW;

  // 输入方式：打法（开着的双拼插件和全拼）、辅助码（开着的辅助码插件），更多方案在「插件」页打开。
  // 位置由 place_layout_page 按打法的个数排。
  g->layout_title = label(kLayoutPage, L"打法", x, top, wd, 20, true);
  g->layout_hint = label(
      kLayoutPage,
      L"马上生效。双拼和全拼学到的词互通，切换不会丢。托盘菜单「输入方式」里也能换"
      L"自然码、小鹤、微软、搜狗和全拼。",
      x, top, wd, 40);
  g->aux_title = label(kLayoutPage, L"辅助码", x, top, wd, 20, true);
  g->aux_desc = label(
      kLayoutPage,
      L"音节后打两个大写字母筛字，全拼也能用（niRE、ni`re 都是「你」）。"
      L"换了以后要在本机重新编译一次词库，约一分钟，期间照常打字。",
      x, top, wd, 40);
  g->aux = add(kLayoutPage, WC_COMBOBOXW, L"",
               CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP | WS_GROUP, x + 8, top,
               240, 300, IDC_AUX);
  g->progress = add(kLayoutPage, PROGRESS_CLASSW, L"", PBS_SMOOTH, x, top, wd, 14);
  SendMessageW(g->progress, PBM_SETRANGE32, 0, 1000);
  for (int i = 0; i < nova_aux::kStageCount; ++i)
    g->stages[i] = label(kLayoutPage, nova_aux::kStages[i], x, top, 145);
  g->status = label(kLayoutPage, L"", x, top, wd, 40);
  g->manage = add(kLayoutPage, L"BUTTON", L"管理插件…",
                  BS_PUSHBUTTON | WS_TABSTOP | WS_GROUP, x, top, 120, 28,
                  IDC_MANAGE);
  g->manage_hint =
      label(kLayoutPage, L"更多方案在「插件」管理器打开", x, top, wd, 20);

  // 选项
  // 前五个是通用/双拼开关，第 6 个是全拼补全（只在全拼下生效），中间加一行小标题。
  const wchar_t* toggle_names[] = {
      L"全角字符",
      L"中文状态下用英文标点",
      L"中英混输：打英文单词出英文（github、readme）",
      L"双拼简拼：只打一个声母也出字（l 出「了」，句末的 l 也算）",
      L"始终列出最后一个词的备选：数字键直接选，不用先移过去",
      L"全拼补全：没打完也出候选"};
  static_assert(std::size(toggle_names) == std::size(g->toggles));
  static_assert(std::size(toggle_names) <= std::size(nova::kToggles));
  int y = top;
  for (size_t i = 0; i < std::size(toggle_names); ++i) {
    if (i == 5) {
      y += 4;
      label(kOptionsPage, L"全拼（只在全拼下生效，默认关）", x, y, wd, 20, true);
      y += 22;
    }
    g->toggles[i] = add(kOptionsPage, L"BUTTON", toggle_names[i],
                        BS_AUTOCHECKBOX | WS_TABSTOP, x + (i >= 5 ? 8 : 0), y,
                        wd - 8, 22, IDC_TOGGLE + (int)i);
    y += 23;
  }
  // 方言模糊音与自定义键位已移至插件管理器。
  y += 10;
  label(kOptionsPage, L"方言模糊音与自定义键位已移至插件管理器，开关即时生效", x, y,
        wd, 20);
  y += 24;
  add(kOptionsPage, L"BUTTON", L"管理插件…", BS_PUSHBUTTON | WS_TABSTOP, x, y,
      120, 28, IDC_OPTIONS_MANAGE);
  y += 40;
  // 输入框与按键：前端自己处理的开关（nova-macos#26、#27），都默认关。
  label(kOptionsPage, L"输入框与按键", x, y, wd, 20, true);
  y += 24;
  g->inline_candidate =
      add(kOptionsPage, L"BUTTON",
          L"内嵌候选：首选直接显示在输入框里（不只显示在候选面板上）",
          BS_AUTOCHECKBOX | WS_TABSTOP, x, y, wd, 24, IDC_INLINE);
  y += 26;
  g->caps_shift = add(kOptionsPage, L"BUTTON",
                      L"大写锁定时单按 Shift：关掉大写锁定，切回中文",
                      BS_AUTOCHECKBOX | WS_TABSTOP, x, y, wd, 24,
                      IDC_CAPS_SHIFT);
  y += 28;
  label(kOptionsPage, L"自动展开备选：", x, y + 3, 105, 20);
  g->overview_mode =
      add(kOptionsPage, WC_COMBOBOXW, L"",
          CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, x + 108, y, 180, 120,
          IDC_OVERVIEW_MODE);
  for (const auto& m : kOverviewModes)
    ComboBox_AddString(g->overview_mode, m.label);
  y += 30;
  label(kOptionsPage, L"中英切换：单按 Shift。", x, y, wd, 20);

  // 外观：主题选择和编辑器，见 NovaThemeUI.cpp。
  nova_theme_ui::Fonts fonts;
  fonts.normal = g->font;
  fonts.bold = g->bold;
  fonts.dpi = g->dpi;
  nova_theme_ui::BuildPage(g->hwnd, fonts, x, top, wd,
                           &g->pages[kAppearancePage]);

  // 使用说明：用系统自带的网页控件显示安装目录里的 help.html。
  const std::wstring url = L"file:///" + help_path().wstring();
  g->help = add(kHelpPage, L"AtlAxWin", url.c_str(), WS_VSCROLL, 16, 40,
                MulDiv(rc.right, 96, g->dpi) - 32,
                MulDiv(rc.bottom, 96, g->dpi) - 90);
  add(kHelpPage, L"BUTTON", L"在浏览器里打开", BS_PUSHBUTTON | WS_TABSTOP,
      16, MulDiv(rc.bottom, 96, g->dpi) - 44, 140, 28, IDC_OPEN_HELP);

  // 高级
  label(kAdvancedPage,
        L"一般设置都在前两页。想细调的话，可以用编辑器打开设置文件夹里的 "
        L"nova.custom.yaml，改完点「重新加载设置」。",
        x, top, wd, 40);
  add(kAdvancedPage, L"BUTTON", L"打开设置文件夹", BS_PUSHBUTTON | WS_TABSTOP,
      x, top + 52, 160, 30, IDC_OPEN_DIR);
  g->reload = add(kAdvancedPage, L"BUTTON", L"重新加载设置",
                  BS_PUSHBUTTON | WS_TABSTOP, x + 172, top + 52, 160, 30,
                  IDC_RELOAD);
  g->reload_status = label(kAdvancedPage, L"", x, top + 96, wd, 40);

  // 反馈问题：导出日志（NovaLogExport.cpp）。
  label(kAdvancedPage,
        L"出了问题可以导出日志：把最近 7 天的日志和系统信息（版本、显示器、"
        L"各项设置）打成一个 zip 放到桌面，提 GitHub issue 时附上。"
        L"日志里出现的词、用户目录路径和机器名会被抹掉；用户词库和打过的字"
        L"不导出。发之前可以先解压看一遍。",
        x, top + 156, wd, 64);
  add(kAdvancedPage, L"BUTTON", L"导出日志", BS_PUSHBUTTON | WS_TABSTOP, x,
      top + 228, 160, 30, IDC_EXPORT_LOGS);
  g->export_status = label(kAdvancedPage, L"", x, top + 272, wd, 60);

  // 关于
  label(kAboutPage, L"Nova 星语输入法", x, top, wd, 24, true);
  const std::wstring ver = L"版本 " + w(np::kNovaVersion) + L"（Windows x64）";
  label(kAboutPage, ver.c_str(), x, top + 28, wd, 20);
  label(kAboutPage,
        L"整句盲打，一次打对；偶尔打错，按一两个键就能改。\n"
        L"模型装在本地，打字时不联网，打过的字只留在你的电脑上。",
        x, top + 60, wd, 44);
  label(kAboutPage,
        L"引擎：Rime（小狼毫分支）+ 本地 GPT-2 中文模型\n"
        L"许可：GPL-3.0 开源\n"
        L"QQ 交流群：1130358110",
        x, top + 116, wd, 66);
  add(kAboutPage, L"BUTTON", L"打开 GitHub 项目主页",
      BS_PUSHBUTTON | WS_TABSTOP, x, top + 196, 180, 30, IDC_OPEN_GITHUB);

  sync_options();
  refresh_all();
  select_page(kLayoutPage);
}

LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_ACTIVATE: {
      if (LOWORD(wp) != WA_INACTIVE && g && !g->builder.running() &&
          nova::plugins_gen() != g->last_plugins_gen) {
        refresh_all();
      }
      break;
    }
    case WM_NOTIFY: {
      const NMHDR* n = (const NMHDR*)lp;
      if (n->idFrom == IDC_TAB && n->code == TCN_SELCHANGE)
        show_page(TabCtrl_GetCurSel(g->tab));
      break;
    }
    case WM_COMMAND: {
      if (nova_theme_ui::OnCommand(hwnd, wp, lp))
        return 0;
      const int id = LOWORD(wp);
      if (id == IDC_AUX) {
        if (HIWORD(wp) != CBN_SELCHANGE)
          break;
        const int sel = ComboBox_GetCurSel(g->aux);
        if (sel >= 0 && sel < (int)g->aux_ids.size() && !g->builder.running())
          start_aux(g->aux_ids[sel]);
        return 0;
      }
      if (id == IDC_OVERVIEW_MODE) {
        if (HIWORD(wp) != CBN_SELCHANGE)
          break;
        const int sel = ComboBox_GetCurSel(g->overview_mode);
        if (sel >= 0 && sel < (int)std::size(kOverviewModes)) {
          nova::set_overview_mode(kOverviewModes[sel].id);
          notify_server();
        }
        return 0;
      }
      if (HIWORD(wp) != BN_CLICKED)
        break;
      if (id >= IDC_LAYOUT && id < IDC_LAYOUT + (int)g->layout_ids.size()) {
        nova::set_layout(u8tow(g->layout_ids[id - IDC_LAYOUT]).c_str());
        notify_server();
      } else if (id >= IDC_TOGGLE &&
                 id < IDC_TOGGLE + (int)std::size(g->toggles)) {
        const auto& t = nova::kToggles[id - IDC_TOGGLE];
        nova::set_toggle(t, Button_GetCheck((HWND)lp) == BST_CHECKED);
        notify_server();
      } else if (id == IDC_INLINE) {
        nova::set_inline_candidate(Button_GetCheck((HWND)lp) == BST_CHECKED);
        notify_server();
      } else if (id == IDC_CAPS_SHIFT) {
        // 输入法 DLL 每次按 Shift 时读注册表，不用通知服务。
        nova::set_caps_shift_to_chinese(Button_GetCheck((HWND)lp) ==
                                        BST_CHECKED);
      } else if (id == IDC_MANAGE || id == IDC_OPTIONS_MANAGE) {
        open_plugins_window();
      } else if (id == IDC_OPEN_DIR) {
        ShellExecuteW(NULL, L"open", WeaselUserDataPath().c_str(), NULL, NULL,
                      SW_SHOWNORMAL);
      } else if (id == IDC_RELOAD) {
        if (!g->builder.running())
          start_reload();
      } else if (id == IDC_EXPORT_LOGS) {
        // 日志一般几百 KB，直接在界面线程做，不到一秒。
        SetCursor(LoadCursor(NULL, IDC_WAIT));
        const auto r = nova_log_export::Export();
        SetWindowTextW(g->export_status, nova_log_export::Message(r).c_str());
        if (r.ok)
          nova_log_export::Reveal(r.zip);
      } else if (id == IDC_OPEN_HELP) {
        ShellExecuteW(NULL, L"open", help_path().c_str(), NULL, NULL,
                      SW_SHOWNORMAL);
      } else if (id == IDC_OPEN_GITHUB) {
        ShellExecuteW(NULL, L"open",
                      L"https://github.com/nova-ime/nova-windows", NULL, NULL,
                      SW_SHOWNORMAL);
      }
      return 0;
    }
    case WM_TIMER:
      if (wp == kTimer)
        tick();
      return 0;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN: {
      // 标签放在 Tab 控件上面，用 Tab 页的白底。
      HDC dc = (HDC)wp;
      SetBkMode(dc, TRANSPARENT);
      return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
    }
    case WM_CLOSE:
      if (g->builder.running()) {
        MessageBoxW(hwnd, L"词库还在编译，编好以后再关闭窗口。", L"Nova 星语",
                    MB_OK | MB_ICONINFORMATION);
        return 0;
      }
      DestroyWindow(hwnd);
      return 0;
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

bool ActivateNovaSettings() {
  HWND wnd = FindWindowW(kClass, NULL);
  if (!wnd)
    return false;
  if (IsIconic(wnd))
    ShowWindow(wnd, SW_RESTORE);
  SetForegroundWindow(wnd);
  return true;
}

int ShowNovaSettings() {
  AtlAxWinInit();
  INITCOMMONCONTROLSEX icc = {
      sizeof(icc), ICC_TAB_CLASSES | ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES};
  InitCommonControlsEx(&icc);

  HINSTANCE inst = GetModuleHandle(NULL);
  WNDCLASSEXW wc = {sizeof(wc)};
  wc.lpfnWndProc = proc;
  wc.hInstance = inst;
  wc.hCursor = LoadCursor(NULL, IDC_ARROW);
  wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
  wc.lpszClassName = kClass;
  wc.hIcon = LoadIcon(inst, MAKEINTRESOURCE(IDI_DEPLOY));
  RegisterClassExW(&wc);
  nova_theme_ui::Register(inst);

  auto window = std::make_unique<Window>();
  g = window.get();
  {
    HDC sdc = GetDC(NULL);
    g->dpi = GetDeviceCaps(sdc, LOGPIXELSY);
    ReleaseDC(NULL, sdc);
  }

  LOGFONTW lf = {};
  lf.lfHeight = -MulDiv(9, g->dpi, 72);
  lf.lfQuality = CLEARTYPE_QUALITY;
  wcscpy_s(lf.lfFaceName, L"Microsoft YaHei UI");
  g->font = CreateFontIndirectW(&lf);
  lf.lfWeight = FW_BOLD;
  g->bold = CreateFontIndirectW(&lf);

  RECT r = {0, 0, g->px(540), g->px(706)};
  const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
  AdjustWindowRectEx(&r, style, FALSE, 0);
  g->hwnd = CreateWindowExW(0, kClass, L"Nova 星语 设置", style, CW_USEDEFAULT,
                            CW_USEDEFAULT, r.right - r.left, r.bottom - r.top,
                            NULL, NULL, inst, NULL);
  if (!g->hwnd)
    return 1;
  build();
  ShowWindow(g->hwnd, SW_SHOW);
  SetForegroundWindow(g->hwnd);

  MSG msg;
  while (GetMessageW(&msg, NULL, 0, 0) > 0) {
    if (nova_theme_ui::PreTranslate(&msg))
      continue;
    if (IsDialogMessageW(g->hwnd, &msg))
      continue;
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  if (g->worker.joinable())
    g->worker.join();
  DeleteObject(g->font);
  DeleteObject(g->bold);
  g = nullptr;
  return 0;
}
