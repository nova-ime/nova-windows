#include "stdafx.h"
#include "NovaSettingsWindow.h"
#include "NovaAux.h"
#include "NovaLogExport.h"
#include "NovaPluginStore.h"
#include "NovaThemeUI.h"
#include <WeaselIPC.h>
#include <WeaselUtility.h>
#include <NovaOptions.h>
#include <NovaSwitchKey.h>
#include <atlbase.h>
#include <atlhost.h>
#include <commctrl.h>
#include <commdlg.h>
#include <windowsx.h>
#include "resource.h"
#include <shellapi.h>
#include <algorithm>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace np = nova_plugins;

namespace {

constexpr wchar_t kClass[] = L"NovaSettingsWindow";
constexpr UINT_PTR kTimer = 1;

enum : int {
  IDC_PAGE = 101,    // 101…106，顶上一排页签（kPageCount 个）
  IDC_TOGGLE = 120,  // 120…122，顺序同 nova::kToggles 前 3
                     // 项（全角、英文标点、中英混输）
  IDC_OPEN_DIR = 140,
  IDC_RELOAD = 141,
  IDC_OPEN_HELP = 142,
  IDC_EXPORT_LOGS = 143,
  IDC_PHRASES = 144,
  IDC_PHRASE_HOTKEY = 145,
  IDC_PHRASE_HOTKEY_CLEAR = 146,
  IDC_PHRASE_HOTKEY_RESET = 147,
  IDC_IMPORT_PHRASES = 148,
  IDC_AUX = 160,
  IDC_MANAGE = 161,
  IDC_OPTIONS_MANAGE = 162,
  IDC_INLINE = 170,
  IDC_CAPS_SHIFT = 171,
  IDC_INPUT_STYLE =
      172,  // 172、173：整句输入风格的两个单选，顺序同 kInputStyles
  IDC_AUTO_FIX = 174,  // 自动改字范围下拉框，选项顺序同 kAutoFixChoices
  IDC_SWITCH_KEY =
      175,  // 中英切换键下拉框，选项顺序同 nova_switch_key::kPresets
  IDC_STYLE_INFO = 176,  // 176、177：整句输入风格的「说明」按钮
  IDC_OPEN_GITHUB = 184,
  IDC_FUZZY = 190,  // 190…200，顺序同 nova::kFuzzyPairs
  IDC_LAYOUT = 2000,  // 2000 起，每个打法一个单选（个数跟着插件变）
  // 3000…3007：「模糊音」里自定义规则插件的开关（跟着插件变）
  IDC_ALGEBRA = 3000,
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

// 配色和「插件中心」（NovaPlugins/NovaPluginsAppWindow.cpp 的 ThemePalette
// 浅色）一致： 顶上页签区浅灰底，内容区白底，1px
// 分隔线，说明文字浅灰，主操作按钮蓝色。这一版只做浅色。
struct Palette {
  COLORREF header_bg = RGB(0xF6, 0xF8, 0xFA);
  COLORREF content_bg = RGB(0xFF, 0xFF, 0xFF);
  COLORREF divider = RGB(0xE2, 0xE8, 0xF0);
  COLORREF text_primary = RGB(0x0F, 0x17, 0x2A);
  COLORREF text_secondary = RGB(0x47, 0x55, 0x69);
  COLORREF text_muted = RGB(0x64, 0x74, 0x8B);
  COLORREF accent = RGB(0x25, 0x63, 0xEB);
  COLORREF accent_hover = RGB(0x1D, 0x4E, 0xD8);
  COLORREF accent_text = RGB(0xFF, 0xFF, 0xFF);
  COLORREF tab_idle_bg = RGB(0xEB, 0xEF, 0xF4);
  COLORREF tab_active_bg = RGB(0xFF, 0xFF, 0xFF);
  COLORREF tab_active_border = RGB(0xCB, 0xD5, 0xE1);
};

// 顶上页签区的几何（96 dpi 逻辑单位）：页签 y = kStripY，高 kStripH；分隔线在
// kStripLine； 各页内容从 kTop（见下）开始。
constexpr int kStripY = 8, kStripH = 30, kStripLine = 46;
constexpr int kPageButtonW = 76, kPageButtonGap = 6;

struct Window {
  HWND hwnd = NULL;
  HWND page_buttons[kPageCount] = {};
  HFONT font = NULL, bold = NULL;
  Palette pal;
  HBRUSH br_header = NULL, br_content = NULL, br_divider = NULL;
  std::set<HWND> dividers;  // 1px 分隔线（空文字的 STATIC，用 br_divider 涂底）
  std::set<HWND> muted;  // 说明文字，用 text_muted
  std::set<HWND> bold_ctrls;
  struct DipRect {
    int x, y, w, h;
  };
  std::map<HWND, DipRect> ctrl_rects;
  HWND layout_div_aux = NULL,
       layout_div_manage =
           NULL;  // 「输入方式」页的两条分隔线，由 place_layout_page 摆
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

  HWND toggles[3] = {};
  HWND fuzzy[11] = {};
  // 拼写规则插件（type: algebra，用户自己写的模糊音规则）：最多列 8
  // 个（两行），多的在插件中心开关。 不放进 pages：个数跟着插件变，显示由
  // show_page 管（同 layout_radios）。
  HWND algebra_boxes[8] = {};
  HWND algebra_hint = NULL;
  int algebra_y = 0;  // 第一行开关的 y（dip）
  // 现在显示着开关的插件，顺序同 algebra_boxes
  std::vector<std::string> algebra_ids;
  bool algebra_more = false;  // 超过 8 个：只列前 4 个，第二行是提示
  HWND inline_candidate = NULL, caps_shift = NULL;
  HWND switch_key = NULL, switch_key_status = NULL;
  HWND input_style[2] = {};
  HWND auto_fix = NULL, auto_fix_label = NULL, auto_fix_note = NULL;
  // 整句输入风格的「说明」按钮和展开的两行（├ 优点 …、└ 缺点
  // …：树线、徽标、文字各一个），由 place_style 摆。
  HWND style_info[2] = {};
  HWND style_rows[2][6] = {};
  bool style_open[2] = {};
  int style_y = 0;                       // 这一栏第一个单选的位置
  std::set<HWND> badge_good, badge_bad;  // 「优点」绿底、「缺点」橙底白字
  HBRUSH br_good = NULL, br_bad = NULL;

  HWND help = NULL;
  HWND reload = NULL, reload_status = NULL;
  HWND export_status = NULL;
  HWND phrase_hotkey_btn = NULL;
  bool recording_phrase_hotkey = false;

  nova_aux::Builder builder;
  std::thread worker;
  std::string building;  // 正在换成的辅助码插件 id
  bool reloading = false;  // 正在跑的是「重新加载设置」而不是换辅助码
  bool showing_progress = false;

  int px(int dip) const { return MulDiv(dip, dpi, 96); }
};

Window* g = nullptr;

// 整句输入风格（nova::input_style），和 Mac 版 NovaOptions.inputStyles
// 一致。设置里只显示名字， 点「说明 ▸」才展开优点、缺点。
struct InputStyle {
  const wchar_t* id;
  const wchar_t* name;
  const wchar_t* pros;
  const wchar_t* cons;
};
constexpr InputStyle kInputStyles[] = {
    {L"edit_as_you_go", L"一边输一边选", L"已经显示的字不会被后文改错",
     L"后文能纠正的错，要你看橙色自己选"},
    {L"pick_at_end", L"输入完再选", L"后文能自动纠正前面的错字",
     L"前面对的字偶尔会被改错，要回头检查"},
};

// 自动改字范围（nova::auto_fix_chars），和 Mac 版 NovaOptions.autoFixChoices
// 一致。
struct AutoFixChoice {
  DWORD chars;
  const wchar_t* name;
};
constexpr AutoFixChoice kAutoFixChoices[] = {
    {2, L"最近 2 个字（默认）"},
    {3, L"最近 3 个字"},
    {4, L"最近 4 个字"},
    {6, L"最近 6 个字"},
};

void notify_server() {
  weasel::Client client;
  if (client.Connect())
    client.TrayCommand(ID_NOVA_OPTIONS_CHANGED);
}

void open_plugins_window() {
  wchar_t exe[MAX_PATH] = {0};
  if (GetModuleFileNameW(NULL, exe, MAX_PATH) > 0) {
    const std::filesystem::path plugins_exe =
        std::filesystem::path(exe).parent_path() / L"NovaPlugins.exe";
    ShellExecuteW(NULL, L"open", plugins_exe.c_str(), NULL, NULL,
                  SW_SHOWNORMAL);
  }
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
  if (bold)
    g->bold_ctrls.insert(c);
  g->ctrl_rects[c] = {x, y, w, h};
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

HWND label(Page page,
           const wchar_t* text,
           int x,
           int y,
           int w,
           int h = 20,
           bool bold = false) {
  return add(page, L"STATIC", text, SS_LEFT, x, y, w, h, 0, bold);
}

void move(HWND c, int x, int y, int w, int h) {
  if (!c)
    return;
  g->ctrl_rects[c] = {x, y, w, h};
  SetWindowPos(c, NULL, g->px(x), g->px(y), g->px(w), g->px(h),
               SWP_NOZORDER | SWP_NOACTIVATE);
}

int measure_label_dip(HWND c, int w_dip, int min_h_dip = 20) {
  if (!c || !g || !g->hwnd || w_dip <= 0)
    return min_h_dip;
  const int len = GetWindowTextLengthW(c);
  if (len <= 0)
    return min_h_dip;
  std::wstring text(static_cast<size_t>(len) + 1, L'\0');
  GetWindowTextW(c, text.data(), len + 1);
  text.resize(static_cast<size_t>(len));
  HDC dc = GetDC(g->hwnd);
  if (!dc)
    return min_h_dip;
  HFONT f = g->bold_ctrls.count(c) ? g->bold : g->font;
  HGDIOBJ old = SelectObject(dc, f);
  RECT rc = {0, 0, g->px(w_dip), 0};
  DrawTextW(dc, text.c_str(), -1, &rc,
            DT_LEFT | DT_WORDBREAK | DT_NOPREFIX | DT_CALCRECT);
  SelectObject(dc, old);
  ReleaseDC(g->hwnd, dc);
  const int h_dip = MulDiv(rc.bottom - rc.top, 96, g->dpi) + 6;
  return (std::max)(min_h_dip, h_dip);
}

void ensure_window_height_dip(int needed_h_dip) {
  if (!g || !g->hwnd)
    return;
  constexpr int kBaseW = 580;
  constexpr int kBaseH = 760;
  int target_h_dip = (std::max)(kBaseH, needed_h_dip + 24);
  RECT work = {0, 0, 1920, 1080};
  if (HMONITOR mon = MonitorFromWindow(g->hwnd, MONITOR_DEFAULTTONEAREST)) {
    MONITORINFO mi = {sizeof(mi)};
    if (GetMonitorInfoW(mon, &mi))
      work = mi.rcWork;
  }
  const int max_h_dip =
      (std::max)(kBaseH, MulDiv((work.bottom - work.top) - 64, 96, g->dpi));
  target_h_dip = (std::min)(target_h_dip, max_h_dip);

  RECT cur = {};
  GetClientRect(g->hwnd, &cur);
  const int cur_h_dip = MulDiv(cur.bottom - cur.top, 96, g->dpi);
  if (cur_h_dip >= target_h_dip)
    return;
  RECT wr = {0, 0, g->px(kBaseW), g->px(target_h_dip)};
  const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(g->hwnd, GWL_STYLE));
  AdjustWindowRectEx(&wr, style, FALSE, 0);
  SetWindowPos(g->hwnd, NULL, 0, 0, wr.right - wr.left, wr.bottom - wr.top,
               SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

// 小节之间的 1px 分隔线：空文字的 STATIC，WM_CTLCOLORSTATIC
// 里用分隔线颜色涂底。
HWND divider(Page page, int x, int y, int w) {
  HWND c = add(page, L"STATIC", L"", SS_LEFT, x, y, w, 1);
  g->dividers.insert(c);
  return c;
}

// 说明文字：浅灰。
HWND mute(HWND c) {
  g->muted.insert(c);
  return c;
}

// 「选项」页最下面的整句输入风格：每个单选一行（旁边「说明」按钮），展开时下面多两行（├
// 优点、└ 缺点）， 「一边输一边选」下面是 自动改字范围。展开的两行不放进
// pages，跟着切页和展开状态显示。
void place_style() {
  if (!g->style_y)
    return;
  constexpr int x = 28, wd = 524;  // 同 kX、kW
  int y = g->style_y;
  for (size_t i = 0; i < std::size(g->input_style); ++i) {
    move(g->input_style[i], x, y, 150, 22);
    move(g->style_info[i], x + 158, y, 68, 22);
    y += 26;
    const bool show = g->page == kOptionsPage && g->style_open[i];
    for (int r = 0; r < 2; ++r) {
      HWND* row = &g->style_rows[i][r * 3];
      const int row_h = measure_label_dip(row[2], wd - 82, 20);
      move(row[0], x + 20, y + 1, 14, row_h);
      move(row[1], x + 38, y + 1, 36, 20);
      move(row[2], x + 82, y + 1, wd - 82, row_h);
      if (show)
        y += row_h + 4;
    }
    for (HWND c : g->style_rows[i])
      ShowWindow(c, show ? SW_SHOW : SW_HIDE);
    if (show)
      y += 4;
    if (i == 0) {
      move(g->auto_fix_label, x + 20, y + 4, 100, 20);
      move(g->auto_fix, x + 124, y, 168, 200);
      y += 28;
      const int note_h = measure_label_dip(g->auto_fix_note, wd - 20, 20);
      move(g->auto_fix_note, x + 20, y, wd - 20, note_h);
      y += note_h + 10;
    }
  }
  ensure_window_height_dip(y);
  InvalidateRect(g->hwnd, NULL, TRUE);
}

void show_page(int page) {
  g->page = page;
  // 页签是自绘按钮，选中的那个样子不同，切页时全部重画。
  for (HWND b : g->page_buttons)
    if (b)
      InvalidateRect(b, NULL, FALSE);
  for (int p = 0; p < kPageCount; ++p)
    for (HWND c : g->pages[p])
      ShowWindow(c, p == page ? SW_SHOW : SW_HIDE);
  for (HWND r : g->layout_radios)
    ShowWindow(r, page == kLayoutPage ? SW_SHOW : SW_HIDE);
  for (size_t i = 0; i < std::size(g->algebra_boxes); ++i)
    if (g->algebra_boxes[i])
      ShowWindow(g->algebra_boxes[i],
                 page == kOptionsPage && i < g->algebra_ids.size() ? SW_SHOW
                                                                   : SW_HIDE);
  if (g->algebra_hint)
    ShowWindow(
        g->algebra_hint,
        page == kOptionsPage && (g->algebra_ids.empty() || g->algebra_more)
            ? SW_SHOW
            : SW_HIDE);
  if (page == kLayoutPage && !g->showing_progress) {
    ShowWindow(g->progress, SW_HIDE);
    for (HWND s : g->stages)
      ShowWindow(s, SW_HIDE);
  }
  place_style();
}

void select_page(int page) {
  show_page(page);
}

std::wstring w(const std::string& s) {
  return u8tow(s);
}

// MARK: - 输入方式

constexpr int kX = 28, kTop = 58, kW = 524;

// 打法：开着的双拼插件和全拼（全拼不是插件，总列出来，排在自然码、小鹤、微软、搜狗后面）。
struct LayoutItem {
  std::string id;
  std::wstring text;
};

std::vector<LayoutItem> layout_items() {
  const std::string current = nova_store::current_layout(g->plugins);
  std::vector<LayoutItem> items;
  for (const auto& p : nova_store::choices(g->plugins, "shuangpin", current))
    items.push_back(
        {p.id,
         w(p.name) + (p.description.empty() ? L"" : L"　" + w(p.description))});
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
  items.insert(items.begin() + at,
               {"quanpin", L"全拼　可以只打声母，没打完也出候选"});
  for (const auto& p : nova_store::choices(g->plugins, "table", current))
    items.push_back(
        {p.id,
         w(p.name) + (p.description.empty() ? L"" : L"　" + w(p.description))});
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
  const int layout_hint_h = measure_label_dip(g->layout_hint, kW, 38);
  move(g->layout_hint, kX, y, kW, layout_hint_h);
  y += layout_hint_h + 6;
  move(g->layout_div_aux, kX, y, kW, 1);
  y += 10;
  move(g->aux_title, kX, y, kW, 20);
  y += 24;
  const int aux_desc_h = measure_label_dip(g->aux_desc, kW, 38);
  move(g->aux_desc, kX, y, kW, aux_desc_h);
  y += aux_desc_h + 6;
  move(g->aux, kX + 8, y, 250, 300);
  y += 34;
  move(g->progress, kX, y, kW, 14);
  y += 22;
  for (int i = 0; i < nova_aux::kStageCount; ++i)
    move(g->stages[i], kX + 8 + (i % 3) * 168, y + (i / 3) * 22, 160, 20);
  y += 48;
  const int status_h = measure_label_dip(g->status, kW, 38);
  move(g->status, kX, y, kW, status_h);
  y += status_h + 4;
  move(g->layout_div_manage, kX, y, kW, 1);
  y += 10;
  const int manage_hint_h = measure_label_dip(g->manage_hint, kW, 38);
  move(g->manage_hint, kX, y, kW, manage_hint_h);
  y += manage_hint_h + 6;
  move(g->manage, kX, y, 136, 28);
  y += 28;
  ensure_window_height_dip(y);
}

void rebuild_layouts() {
  for (HWND r : g->layout_radios) {
    g->ctrl_rects.erase(r);
    g->bold_ctrls.erase(r);
    DestroyWindow(r);
  }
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

// 「模糊音」下面的自定义规则插件开关：名字、开没开；没装时一句提示，超过 8
// 个时提示其余的去插件中心开关。
void sync_algebra() {
  auto list = nova_store::usable(g->plugins, "algebra");
  // 升级时已换成内置开关的模糊音插件不列出（见 nova::fuzzy_superseded）。
  list.erase(std::remove_if(
                 list.begin(), list.end(),
                 [](const auto& p) { return nova::fuzzy_superseded(p.id); }),
             list.end());
  g->algebra_ids.clear();
  g->algebra_more = list.size() > std::size(g->algebra_boxes);
  const size_t shown = g->algebra_more ? 4 : list.size();
  for (size_t i = 0; i < std::size(g->algebra_boxes); ++i) {
    HWND b = g->algebra_boxes[i];
    if (!b)
      continue;
    if (i < shown) {
      SetWindowTextW(b, w(list[i].name).c_str());
      Button_SetCheck(
          b, nova_store::is_enabled(list[i]) ? BST_CHECKED : BST_UNCHECKED);
      g->algebra_ids.push_back(list[i].id);
    }
  }
  if (g->algebra_hint) {
    std::wstring hint =
        L"内置之外的规则（某地口音、个人习惯）可以写成「拼写规则」插件，"
        L"装好后会在这里出现开关";
    if (g->algebra_more)
      hint = L"还有 " + std::to_wstring(list.size() - shown) +
             L" 个拼写规则插件，在插件中心开关";
    SetWindowTextW(g->algebra_hint, hint.c_str());
    move(g->algebra_hint, kX, g->algebra_y + (g->algebra_more ? 28 : 2), kW,
         20);
  }
}

void set_busy(bool busy) {
  EnableWindow(g->aux, !busy);
  EnableWindow(g->reload, !busy);
  if (g->switch_key)
    EnableWindow(g->switch_key, !busy);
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
  sync_algebra();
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
      if (g->switch_key_status) {
        SetWindowTextW(g->switch_key_status,
                       err.empty() ? L"已生效。" : err.c_str());
      }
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
    std::wstring s =
        L"正在换辅助码，已用 " + seconds(b.elapsed()) + L"。期间照常打字。";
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

// MARK: - 自定义短语编辑器（读写 %APPDATA%\Nova\nova_phrases.txt）

namespace phrases_dlg {

constexpr wchar_t kPhrasesClass[] = L"NovaPhrasesEditorWindow";
enum : int {
  IDC_LIST = 301,
  IDC_CODE = 302,
  IDC_TEXT = 303,
  IDC_ADD = 304,
  IDC_DEL = 305,
  IDC_SAVE = 306,
  IDC_CANCEL = 307,
  IDC_STATUS = 308,
  IDC_IMPORT_FILE = 309,
};

struct Entry {
  std::string code;
  std::string text;
};

struct State {
  HWND hwnd = NULL, parent = NULL;
  HWND list = NULL, code_edit = NULL, text_edit = NULL, status = NULL,
       del_btn = NULL;
  HFONT font = NULL;
  int dpi = 96;
  std::filesystem::path file;
  std::vector<std::string> headers;
  std::vector<Entry> entries;
  int saved_count = -1;
  bool done = false;
  int px(int d) const { return MulDiv(d, dpi, 96); }
};

std::string w2u8(const std::wstring& ws) {
  if (ws.empty())
    return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), nullptr,
                              0, nullptr, nullptr);
  if (n <= 0)
    return {};
  std::string out(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), out.data(), n,
                      nullptr, nullptr);
  return out;
}

std::wstring u82w(const std::string& s) {
  if (s.empty())
    return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
  if (n <= 0)
    return {};
  std::wstring out(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), out.data(), n);
  return out;
}

void load_entries(State* st) {
  std::string data;
  if (!np::read_file(st->file, &data))
    return;
  bool seen = false;
  for (const auto& raw : np::split(data, '\n')) {
    std::string line = raw;
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    const std::string trimmed = np::trim(line);
    if (trimmed.empty())
      continue;
    if (trimmed[0] == '#') {
      if (!seen)
        st->headers.push_back(line);
      continue;
    }
    const auto parts = np::split(line, '\t');
    if (parts.size() < 2)
      continue;
    const std::string text = parts[0];
    const std::string code = np::trim(parts[1]);
    if (!text.empty() && !code.empty()) {
      seen = true;
      st->entries.push_back({code, text});
    }
  }
}

bool save_entries(State* st) {
  std::error_code ec;
  std::filesystem::create_directories(st->file.parent_path(), ec);
  std::string out;
  if (st->headers.empty()) {
    out +=
        u8"# Nova "
        u8"自定义短语：每行「文字<Tab>编码」（编码仅限小写字母），保存后 2 "
        u8"秒内自动生效。\n";
  } else {
    for (const auto& h : st->headers)
      out += h + "\n";
  }
  for (const auto& e : st->entries)
    out += e.text + "\t" + e.code + "\n";
  auto tmp = st->file;
  tmp += L".tmp";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    f.write(out.data(), static_cast<std::streamsize>(out.size()));
    if (!f.good())
      return false;
  }
  return MoveFileExW(tmp.c_str(), st->file.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}

bool is_ascii_letters(const std::string& s) {
  if (s.empty())
    return false;
  for (unsigned char c : s)
    if (c < 'a' || c > 'z')
      return false;
  return true;
}

bool is_ascii_digits(const std::string& s) {
  if (s.empty())
    return false;
  for (unsigned char c : s)
    if (c < '0' || c > '9')
      return false;
  return true;
}

std::string sanitize_text(std::string s) {
  for (char& ch : s)
    if (ch == '\t' || ch == '\r' || ch == '\n')
      ch = ' ';
  return np::trim(s);
}

bool read_text_as_utf8(const std::filesystem::path& path,
                       std::string* out,
                       std::wstring* err) {
  constexpr size_t kMaxBytes = 10u * 1024u * 1024u;
  std::error_code ec;
  const auto fsize = std::filesystem::file_size(path, ec);
  if (!ec && fsize > kMaxBytes) {
    if (err)
      *err = L"短语文件不能超过 10 MB。";
    return false;
  }
  std::string raw;
  if (!np::read_file(path, &raw)) {
    if (err)
      *err = L"无法读取短语文件。";
    return false;
  }
  if (raw.size() > kMaxBytes) {
    if (err)
      *err = L"短语文件不能超过 10 MB。";
    return false;
  }
  const auto bytes_as_u16 = [](const std::string& b, bool be) -> std::wstring {
    std::wstring w;
    if (b.size() < 2)
      return w;
    w.reserve((b.size() - 2) / 2);
    for (size_t i = 2; i + 1 < b.size(); i += 2) {
      unsigned char b0 = static_cast<unsigned char>(b[i]);
      unsigned char b1 = static_cast<unsigned char>(b[i + 1]);
      wchar_t ch = be ? static_cast<wchar_t>((b0 << 8) | b1)
                      : static_cast<wchar_t>(b0 | (b1 << 8));
      w.push_back(ch);
    }
    return w;
  };
  if (raw.size() >= 2 && static_cast<unsigned char>(raw[0]) == 0xFF &&
      static_cast<unsigned char>(raw[1]) == 0xFE) {
    *out = w2u8(bytes_as_u16(raw, false));
  } else if (raw.size() >= 2 && static_cast<unsigned char>(raw[0]) == 0xFE &&
             static_cast<unsigned char>(raw[1]) == 0xFF) {
    *out = w2u8(bytes_as_u16(raw, true));
  } else {
    if (raw.size() >= 3 && static_cast<unsigned char>(raw[0]) == 0xEF &&
        static_cast<unsigned char>(raw[1]) == 0xBB &&
        static_cast<unsigned char>(raw[2]) == 0xBF) {
      raw.erase(0, 3);
    }
    if (np::valid_utf8(raw)) {
      *out = std::move(raw);
    } else {
      constexpr UINT kCP_GB18030 = 54936;
      auto decode_cp = [&](UINT cp) -> std::wstring {
        if (raw.empty())
          return {};
        int n = MultiByteToWideChar(cp, MB_ERR_INVALID_CHARS, raw.c_str(),
                                    (int)raw.size(), nullptr, 0);
        if (n <= 0)
          return {};
        std::wstring ws(n, L'\0');
        MultiByteToWideChar(cp, MB_ERR_INVALID_CHARS, raw.c_str(),
                            (int)raw.size(), ws.data(), n);
        return ws;
      };
      std::wstring ws = decode_cp(kCP_GB18030);
      if (ws.empty())
        ws = decode_cp(CP_ACP);
      if (ws.empty() && !raw.empty()) {
        if (err)
          *err = L"无法识别文件编码（支持 UTF-8 / UTF-16 / GB18030）。";
        return false;
      }
      *out = w2u8(ws);
    }
  }
  return true;
}

void parse_imported_phrases(const std::string& utf8,
                            std::vector<Entry>* out,
                            int* skipped_out) {
  int skipped = 0;
  for (const auto& raw : np::split(utf8, '\n')) {
    std::string line = raw;
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    const std::string trimmed = np::trim(line);
    if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == ';')
      continue;
    if (line.find('\t') != std::string::npos) {
      const auto cols = np::split(line, '\t');
      if (cols.size() >= 2) {
        const std::string c1_code = np::lower(np::trim(cols[1]));
        const std::string c0_text = sanitize_text(cols[0]);
        if (is_ascii_letters(c1_code) && !c0_text.empty()) {
          out->push_back({c1_code, c0_text});
          continue;
        }
        const std::string c0_code = np::lower(np::trim(cols[0]));
        const std::string c1_text = sanitize_text(cols[1]);
        if (is_ascii_letters(c0_code) && !c1_text.empty()) {
          out->push_back({c0_code, c1_text});
          continue;
        }
      }
      ++skipped;
      continue;
    }
    const size_t eq = trimmed.find('=');
    if (eq != std::string::npos) {
      const std::string lhs = np::trim(trimmed.substr(0, eq));
      const std::string rhs = sanitize_text(trimmed.substr(eq + 1));
      std::string code_raw;
      const size_t comma = lhs.find(',');
      if (comma != std::string::npos) {
        const std::string idx_part = np::trim(lhs.substr(comma + 1));
        if (is_ascii_digits(idx_part))
          code_raw = np::lower(np::trim(lhs.substr(0, comma)));
      } else {
        code_raw = np::lower(lhs);
      }
      if (is_ascii_letters(code_raw) && !rhs.empty()) {
        out->push_back({code_raw, rhs});
        continue;
      }
    }
    ++skipped;
  }
  if (skipped_out)
    *skipped_out = skipped;
}

int merge_entries(std::vector<Entry>* target,
                  const std::vector<Entry>& incoming,
                  int* dup_skipped) {
  std::set<std::pair<std::string, std::string>> seen;
  for (const auto& e : *target)
    seen.insert({e.code, e.text});
  int added = 0;
  int dups = 0;
  for (const auto& e : incoming) {
    if (seen.insert({e.code, e.text}).second) {
      target->push_back(e);
      ++added;
    } else {
      ++dups;
    }
  }
  if (dup_skipped)
    *dup_skipped = dups;
  return added;
}

bool pick_phrase_file(HWND owner, std::filesystem::path* out) {
  wchar_t buf[MAX_PATH * 2] = {};
  OPENFILENAMEW ofn = {};
  ofn.lStructSize = sizeof(ofn);
  ofn.hwndOwner = owner;
  ofn.lpstrFilter =
      L"短语文件 (*.txt;*.tsv;*.ini)\0*.txt;*.tsv;*.ini\0所有文件 (*.*)\0*.*\0";
  ofn.lpstrFile = buf;
  ofn.nMaxFile = (DWORD)std::size(buf);
  ofn.lpstrTitle = L"选择自定义短语文件";
  ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
  if (!GetOpenFileNameW(&ofn))
    return false;
  *out = std::filesystem::path(buf);
  return true;
}

bool import_phrases_from_file(HWND owner, std::wstring* status_out) {
  std::filesystem::path src;
  if (!pick_phrase_file(owner, &src))
    return false;
  std::string utf8;
  std::wstring err;
  if (!read_text_as_utf8(src, &utf8, &err)) {
    if (status_out)
      *status_out = L"导入失败：" + err;
    return true;
  }
  std::vector<Entry> incoming;
  int invalid_skipped = 0;
  parse_imported_phrases(utf8, &incoming, &invalid_skipped);
  if (incoming.empty()) {
    if (status_out)
      *status_out =
          L"未解析出有效短语（支持「短语<Tab>编码」「编码<Tab>短语」「编码="
          L"短语」）。";
    return true;
  }
  State st;
  st.file = WeaselUserDataPath() / L"nova_phrases.txt";
  load_entries(&st);
  int dup_skipped = 0;
  const int added = merge_entries(&st.entries, incoming, &dup_skipped);
  if (!save_entries(&st)) {
    if (status_out)
      *status_out = L"保存 nova_phrases.txt 失败。";
    return true;
  }
  if (status_out) {
    *status_out = L"已导入 " + std::to_wstring(added) + L" 条短语（跳过 " +
                  std::to_wstring(invalid_skipped + dup_skipped) +
                  L" 条重复或无效），现有共 " +
                  std::to_wstring(st.entries.size()) +
                  L" 条（2 秒内自动生效，无需重新加载）。";
  }
  return true;
}

void reload_list(State* st) {
  ListView_DeleteAllItems(st->list);
  for (int i = 0; i < (int)st->entries.size(); ++i) {
    std::wstring c = u82w(st->entries[i].code);
    std::wstring t = u82w(st->entries[i].text);
    LVITEMW item = {};
    item.mask = LVIF_TEXT;
    item.iItem = i;
    item.pszText = c.data();
    ListView_InsertItem(st->list, &item);
    ListView_SetItemText(st->list, i, 1, t.data());
  }
  const int sel = ListView_GetNextItem(st->list, -1, LVNI_SELECTED);
  EnableWindow(st->del_btn, sel >= 0 ? TRUE : FALSE);
}

LRESULT CALLBACK dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  auto* st = reinterpret_cast<State*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  switch (msg) {
    case WM_NOTIFY: {
      if (st && lp) {
        const NMHDR* n = reinterpret_cast<const NMHDR*>(lp);
        if (n->idFrom == IDC_LIST && n->code == LVN_ITEMCHANGED) {
          const int sel = ListView_GetNextItem(st->list, -1, LVNI_SELECTED);
          EnableWindow(st->del_btn, sel >= 0 ? TRUE : FALSE);
        }
      }
      break;
    }
    case WM_COMMAND: {
      if (!st || HIWORD(wp) != BN_CLICKED)
        break;
      const int id = LOWORD(wp);
      if (id == IDC_ADD) {
        wchar_t cbuf[128] = {}, tbuf[1024] = {};
        GetWindowTextW(st->code_edit, cbuf, (int)std::size(cbuf));
        GetWindowTextW(st->text_edit, tbuf, (int)std::size(tbuf));
        std::string code = np::lower(np::trim(w2u8(cbuf)));
        std::string text = np::trim(w2u8(tbuf));
        for (char& ch : text)
          if (ch == '\t' || ch == '\r' || ch == '\n')
            ch = ' ';
        bool valid_code = !code.empty();
        for (unsigned char ch : code)
          if (ch < 'a' || ch > 'z')
            valid_code = false;
        if (!valid_code) {
          SetWindowTextW(st->status, L"编码只能包含小写英文字母（a–z）。");
          return 0;
        }
        if (text.empty()) {
          SetWindowTextW(st->status, L"短语内容不能为空。");
          return 0;
        }
        SetWindowTextW(st->status, L"");
        st->entries.push_back({code, text});
        SetWindowTextW(st->code_edit, L"");
        SetWindowTextW(st->text_edit, L"");
        reload_list(st);
        return 0;
      } else if (id == IDC_DEL) {
        const int sel = ListView_GetNextItem(st->list, -1, LVNI_SELECTED);
        if (sel >= 0 && sel < (int)st->entries.size()) {
          st->entries.erase(st->entries.begin() + sel);
          reload_list(st);
        }
        return 0;
      } else if (id == IDC_IMPORT_FILE) {
        std::filesystem::path src;
        if (!pick_phrase_file(hwnd, &src))
          return 0;
        std::string utf8;
        std::wstring err;
        if (!read_text_as_utf8(src, &utf8, &err)) {
          SetWindowTextW(st->status, (L"导入失败：" + err).c_str());
          return 0;
        }
        std::vector<Entry> incoming;
        int invalid_skipped = 0;
        parse_imported_phrases(utf8, &incoming, &invalid_skipped);
        if (incoming.empty()) {
          SetWindowTextW(
              st->status,
              L"未解析出有效短语（支持「短语<Tab>编码」「编码=短语」）。");
          return 0;
        }
        int dup_skipped = 0;
        const int added = merge_entries(&st->entries, incoming, &dup_skipped);
        reload_list(st);
        const std::wstring msg =
            L"已导入 " + std::to_wstring(added) + L" 条（跳过 " +
            std::to_wstring(invalid_skipped + dup_skipped) +
            L" 条重复或无效），点「保存」生效。";
        SetWindowTextW(st->status, msg.c_str());
        return 0;
      } else if (id == IDC_SAVE) {
        if (!save_entries(st)) {
          SetWindowTextW(st->status, L"保存 nova_phrases.txt 失败。");
          return 0;
        }
        st->saved_count = (int)st->entries.size();
        st->done = true;
        DestroyWindow(hwnd);
        return 0;
      } else if (id == IDC_CANCEL) {
        st->done = true;
        DestroyWindow(hwnd);
        return 0;
      }
      break;
    }
    case WM_CLOSE:
      if (st)
        st->done = true;
      DestroyWindow(hwnd);
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace phrases_dlg

int open_phrases_editor(HWND parent, HFONT font, int dpi) {
  WNDCLASSW wc = {};
  wc.lpfnWndProc = phrases_dlg::dlg_proc;
  wc.hInstance = GetModuleHandleW(NULL);
  wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
  wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
  wc.lpszClassName = phrases_dlg::kPhrasesClass;
  RegisterClassW(&wc);

  phrases_dlg::State st;
  st.parent = parent;
  st.font = font;
  st.dpi = dpi;
  st.file = WeaselUserDataPath() / L"nova_phrases.txt";
  phrases_dlg::load_entries(&st);

  const int w = st.px(540), h = st.px(410);
  RECT pr = {};
  GetWindowRect(parent, &pr);
  const int wx = pr.left + (pr.right - pr.left - w) / 2;
  const int wy = pr.top + (pr.bottom - pr.top - h) / 2;

  HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, phrases_dlg::kPhrasesClass,
                              L"自定义短语（nova_phrases.txt）",
                              WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, wx, wy,
                              w, h, parent, NULL, wc.hInstance, NULL);
  if (!hwnd)
    return -1;
  st.hwnd = hwnd;
  SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&st));

  auto mk = [&](const wchar_t* cls, const wchar_t* txt, DWORD style, int x,
                int y, int cw, int ch, int id = 0, DWORD ex = 0) {
    HWND c = CreateWindowExW(ex, cls, txt, WS_CHILD | WS_VISIBLE | style,
                             st.px(x), st.px(y), st.px(cw), st.px(ch), hwnd,
                             (HMENU)(INT_PTR)id, wc.hInstance, NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)font, FALSE);
    return c;
  };

  mk(L"STATIC",
     L"整串输入正好等于编码时短语排第一位；编码仅限小写英文字母（如 yx、dz）。",
     0, 14, 12, 496, 20);
  st.list = mk(WC_LISTVIEWW, L"",
               LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP, 14,
               38, 496, 200, phrases_dlg::IDC_LIST, WS_EX_CLIENTEDGE);
  ListView_SetExtendedListViewStyle(st.list,
                                    LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);
  LVCOLUMNW col = {};
  col.mask = LVCF_TEXT | LVCF_WIDTH;
  wchar_t c1[] = L"编码", c2[] = L"短语内容";
  col.pszText = c1;
  col.cx = st.px(110);
  ListView_InsertColumn(st.list, 0, &col);
  col.pszText = c2;
  col.cx = st.px(360);
  ListView_InsertColumn(st.list, 1, &col);

  st.code_edit = mk(L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, 14, 250, 110, 24,
                    phrases_dlg::IDC_CODE, WS_EX_CLIENTEDGE);
  SendMessageW(st.code_edit, EM_SETCUEBANNER, FALSE, (LPARAM)L"编码（如 yx）");
  st.text_edit = mk(L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, 132, 250, 290,
                    24, phrases_dlg::IDC_TEXT, WS_EX_CLIENTEDGE);
  SendMessageW(st.text_edit, EM_SETCUEBANNER, FALSE,
               (LPARAM)L"短语内容（如 my@email.com）");
  mk(L"BUTTON", L"添加", BS_PUSHBUTTON | WS_TABSTOP, 430, 248, 80, 28,
     phrases_dlg::IDC_ADD);
  st.status = mk(L"STATIC", L"", 0, 14, 282, 496, 20, phrases_dlg::IDC_STATUS);
  st.del_btn = mk(L"BUTTON", L"删除选中", BS_PUSHBUTTON | WS_TABSTOP, 14, 314,
                  96, 28, phrases_dlg::IDC_DEL);
  mk(L"BUTTON", L"导入文件…", BS_PUSHBUTTON | WS_TABSTOP, 118, 314, 96, 28,
     phrases_dlg::IDC_IMPORT_FILE);
  mk(L"BUTTON", L"取消", BS_PUSHBUTTON | WS_TABSTOP, 342, 314, 80, 28,
     phrases_dlg::IDC_CANCEL);
  mk(L"BUTTON", L"保存", BS_DEFPUSHBUTTON | WS_TABSTOP, 430, 314, 80, 28,
     phrases_dlg::IDC_SAVE);

  phrases_dlg::reload_list(&st);
  EnableWindow(parent, FALSE);
  ShowWindow(hwnd, SW_SHOW);
  UpdateWindow(hwnd);

  MSG m;
  while (!st.done && GetMessageW(&m, NULL, 0, 0) > 0) {
    if (IsDialogMessageW(hwnd, &m))
      continue;
    TranslateMessage(&m);
    DispatchMessageW(&m);
  }
  EnableWindow(parent, TRUE);
  SetForegroundWindow(parent);
  return st.saved_count;
}

void sync_options() {
  for (size_t i = 0; i < std::size(g->toggles); ++i)
    Button_SetCheck(g->toggles[i], nova::toggle(nova::kToggles[i])
                                       ? BST_CHECKED
                                       : BST_UNCHECKED);
  for (size_t i = 0; i < std::size(g->fuzzy); ++i)
    Button_SetCheck(g->fuzzy[i], nova::fuzzy_pair(nova::kFuzzyPairs[i].id)
                                     ? BST_CHECKED
                                     : BST_UNCHECKED);
  // 内嵌候选没设过时按安装包的 weasel.yaml（style/inline_preedit:
  // false）显示成关。
  Button_SetCheck(g->inline_candidate,
                  nova::inline_candidate() == 1 ? BST_CHECKED : BST_UNCHECKED);
  Button_SetCheck(g->caps_shift,
                  nova::caps_shift_to_chinese() ? BST_CHECKED : BST_UNCHECKED);
  if (g->switch_key) {
    const size_t idx =
        nova_switch_key::preset_index(wtou8(nova::ascii_switch_key()));
    ComboBox_SetCurSel(g->switch_key, (int)idx);
  }
  const std::wstring style = nova::input_style();
  for (size_t i = 0; i < std::size(kInputStyles); ++i)
    Button_SetCheck(g->input_style[i],
                    style == kInputStyles[i].id ? BST_CHECKED : BST_UNCHECKED);
  const DWORD chars = nova::auto_fix_chars();
  for (size_t i = 0; i < std::size(kAutoFixChoices); ++i)
    if (kAutoFixChoices[i].chars == chars)
      ComboBox_SetCurSel(g->auto_fix, (int)i);
  // 自动改字范围只在「一边输一边选」下有用。
  const bool on = style == kInputStyles[0].id;
  EnableWindow(g->auto_fix, on);
  EnableWindow(g->auto_fix_label, on);
  EnableWindow(g->auto_fix_note, on);
}

void build() {
  RECT rc;
  GetClientRect(g->hwnd, &rc);
  // 顶上一排页签：自绘按钮（draw_page_button），样子和插件中心的页签一样，在窗口里居中。
  // 用 Tab 键可以走到页签上，空格或回车切页。
  const wchar_t* titles[kPageCount] = {L"输入方式", L"选项", L"外观",
                                       L"使用说明", L"高级", L"关于"};
  const int client_w = MulDiv(rc.right, 96, g->dpi);
  const int strip_w =
      kPageCount * kPageButtonW + (kPageCount - 1) * kPageButtonGap;
  const int strip_x = (client_w - strip_w) / 2;
  for (int i = 0; i < kPageCount; ++i) {
    g->page_buttons[i] =
        create(L"BUTTON", titles[i],
               WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP | (i == 0 ? WS_GROUP : 0),
               strip_x + i * (kPageButtonW + kPageButtonGap), kStripY,
               kPageButtonW, kStripH, IDC_PAGE + i);
  }

  const int x = kX, top = kTop, wd = kW;

  // 输入方式：打法（开着的双拼插件和全拼）、辅助码（开着的辅助码插件），更多方案在「插件」页打开。
  // 位置由 place_layout_page 按打法的个数排。
  g->layout_title = label(kLayoutPage, L"打法", x, top, wd, 20, true);
  // 页签自成一组（方向键只在页签之间走）：页签后面建的第一个控件开始新的一组。
  SetWindowLongPtrW(g->layout_title, GWL_STYLE,
                    GetWindowLongPtrW(g->layout_title, GWL_STYLE) | WS_GROUP);
  g->layout_hint = mute(label(kLayoutPage,
                              L"马上生效。双拼和全拼学到的词互通，切换不会丢。"
                              L"托盘菜单「输入方式」里也能换"
                              L"自然码、小鹤、微软、搜狗和全拼。",
                              x, top, wd, 40));
  g->layout_div_aux = divider(kLayoutPage, x, top, wd);
  g->aux_title = label(kLayoutPage, L"辅助码", x, top, wd, 20, true);
  g->aux_desc = mute(
      label(kLayoutPage,
            L"音节后打两个大写字母筛字，全拼也能用（niRE、ni`re 都是「你」）。"
            L"换了以后要在本机重新编译一次词库，约一分钟，期间照常打字。",
            x, top, wd, 40));
  g->aux = add(kLayoutPage, WC_COMBOBOXW, L"",
               CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP | WS_GROUP, x + 8,
               top, 240, 300, IDC_AUX);
  g->progress =
      add(kLayoutPage, PROGRESS_CLASSW, L"", PBS_SMOOTH, x, top, wd, 14);
  SendMessageW(g->progress, PBM_SETRANGE32, 0, 1000);
  for (int i = 0; i < nova_aux::kStageCount; ++i)
    g->stages[i] = label(kLayoutPage, nova_aux::kStages[i], x, top, 145);
  g->status = label(kLayoutPage, L"", x, top, wd, 40);
  g->layout_div_manage = divider(kLayoutPage, x, top, wd);
  g->manage_hint = mute(
      label(kLayoutPage,
            L"双拼简拼、邻键/顺序纠错、自定义拼写规则、五笔/"
            L"小众双拼、更多辅助码与键位均可在「Nova 插件中心」在线一键安装",
            x, top, wd, 40));
  // 主操作按钮：蓝色自绘（draw_accent_button）。
  g->manage =
      add(kLayoutPage, L"BUTTON", L"打开插件中心…",
          BS_OWNERDRAW | WS_TABSTOP | WS_GROUP, x, top, 136, 28, IDC_MANAGE);

  // 选项：保留最核心的输入行为开关，其余高阶能力均通过「Nova
  // 插件中心」按需安装。
  const wchar_t* toggle_names[] = {
      L"全角字符", L"中文状态下用英文标点",
      L"中英混输：打英文单词出英文（github、readme）"};
  static_assert(std::size(toggle_names) == std::size(g->toggles));
  static_assert(std::size(toggle_names) <= std::size(nova::kToggles));
  int y = top;
  for (size_t i = 0; i < std::size(toggle_names); ++i) {
    g->toggles[i] = add(kOptionsPage, L"BUTTON", toggle_names[i],
                        BS_AUTOCHECKBOX | WS_TABSTOP, x, y, wd - 8, 24,
                        IDC_TOGGLE + (int)i);
    y += 26;
  }
  y += 12;
  // 模糊音：11 对，四列（nova::kFuzzyPairs，和 Mac 版设置页同名同序）。
  label(kOptionsPage, L"模糊音", x, y, wd, 20, true);
  y += 24;
  mute(label(kOptionsPage,
             L"全拼、双拼都生效；只开自己分不清的几对，开得越多越容易出别的字",
             x, y, wd, 20));
  y += 24;
  {
    const wchar_t* fuzzy_names[] = {L"z ↔ zh",     L"c ↔ ch",     L"s ↔ sh",
                                    L"an ↔ ang",   L"en ↔ eng",   L"in ↔ ing",
                                    L"ian ↔ iang", L"uan ↔ uang", L"n ↔ l",
                                    L"f ↔ h",      L"r ↔ l"};
    static_assert(std::size(fuzzy_names) == std::size(nova::kFuzzyPairs));
    static_assert(std::size(fuzzy_names) == std::size(g->fuzzy));
    const int col = wd / 4;
    for (size_t i = 0; i < std::size(fuzzy_names); ++i) {
      g->fuzzy[i] = add(kOptionsPage, L"BUTTON", fuzzy_names[i],
                        BS_AUTOCHECKBOX | WS_TABSTOP, x + col * (int)(i % 4), y,
                        col - 8, 24, IDC_FUZZY + (int)i);
      if (i % 4 == 3 || i + 1 == std::size(fuzzy_names))
        y += 26;
    }
  }
  // 自定义规则插件：两行、每行 4 个，位置固定（个数变时不挪下面的控件）。
  mute(label(kOptionsPage, L"自定义规则（插件）", x, y + 2, wd, 20));
  y += 24;
  {
    const int col = wd / 4;
    for (size_t i = 0; i < std::size(g->algebra_boxes); ++i)
      g->algebra_boxes[i] = create(
          L"BUTTON", L"", BS_AUTOCHECKBOX | WS_TABSTOP, x + col * (int)(i % 4),
          y + 26 * (int)(i / 4), col - 8, 24, IDC_ALGEBRA + (int)i);
    // 提示的位置由 sync_algebra 摆：没装插件时在第一行，超过 8 个时在第二行。
    g->algebra_hint = mute(create(L"STATIC", L"", SS_LEFT, x, y + 2, wd, 20));
    g->algebra_y = y;
  }
  y += 52;
  y += 12;
  mute(label(kOptionsPage,
             L"双拼简拼、邻键/顺序纠错、自定义拼写规则、五笔/"
             L"小众双拼、更多辅助码与键位均可在「Nova 插件中心」在线一键安装",
             x, y, wd, 40));
  y += 44;
  add(kOptionsPage, L"BUTTON", L"打开插件中心…", BS_OWNERDRAW | WS_TABSTOP, x,
      y, 136, 28, IDC_OPTIONS_MANAGE);
  y += 40;
  divider(kOptionsPage, x, y, wd);
  y += 12;
  // 输入框与按键：前端自己处理的开关（nova-macos#26、#27），都默认关。
  label(kOptionsPage, L"输入框与按键", x, y, wd, 20, true);
  y += 24;
  g->inline_candidate =
      add(kOptionsPage, L"BUTTON",
          L"内嵌候选：首选直接显示在输入框里（不只显示在候选面板上）",
          BS_AUTOCHECKBOX | WS_TABSTOP, x, y, wd, 24, IDC_INLINE);
  y += 26;
  g->caps_shift = add(
      kOptionsPage, L"BUTTON", L"大写锁定时单按 Shift：关掉大写锁定，切回中文",
      BS_AUTOCHECKBOX | WS_TABSTOP, x, y, wd, 24, IDC_CAPS_SHIFT);
  y += 30;
  divider(kOptionsPage, x, y, wd);
  y += 12;
  label(kOptionsPage, L"中英切换键", x, y + 3, 88, 20);
  g->switch_key = add(kOptionsPage, WC_COMBOBOXW, L"",
                      CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP | WS_GROUP,
                      x + 92, y, 168, 200, IDC_SWITCH_KEY);
  for (const auto& p : nova_switch_key::kPresets)
    ComboBox_AddString(g->switch_key, p.label);
  g->switch_key_status = mute(label(kOptionsPage, L"切换后自动重新加载生效",
                                    x + 270, y + 3, wd - 270, 20));
  y += 34;
  divider(kOptionsPage, x, y, wd);
  y += 12;
  // 整句输入风格：单选只有名字，「说明 ▸」点开才列出优点、缺点；位置由
  // place_style 摆。
  label(kOptionsPage, L"整句输入风格", x, y, wd, 20, true);
  y += 24;
  g->style_y = y;
  static_assert(std::size(kInputStyles) == std::size(g->input_style));
  for (size_t i = 0; i < std::size(kInputStyles); ++i) {
    g->input_style[i] =
        add(kOptionsPage, L"BUTTON", kInputStyles[i].name,
            BS_AUTORADIOBUTTON | WS_TABSTOP | (i == 0 ? WS_GROUP : 0), x, y,
            130, 22, IDC_INPUT_STYLE + (int)i);
    g->style_info[i] = add(kOptionsPage, L"BUTTON", L"说明 ▸",
                           BS_PUSHBUTTON | WS_TABSTOP | WS_GROUP, x + 140, y,
                           64, 22, IDC_STYLE_INFO + (int)i);
    const wchar_t* texts[2][3] = {{L"├", L"优点", kInputStyles[i].pros},
                                  {L"└", L"缺点", kInputStyles[i].cons}};
    for (int r = 0; r < 2; ++r) {
      HWND glyph = mute(create(L"STATIC", texts[r][0], SS_LEFT, x, y, 14, 18));
      HWND badge =
          create(L"STATIC", texts[r][1], SS_CENTER, x, y, 36, 18, 0, true);
      HWND text = mute(create(L"STATIC", texts[r][2], SS_LEFT, x, y, wd, 18));
      (r == 0 ? g->badge_good : g->badge_bad).insert(badge);
      g->style_rows[i][r * 3] = glyph;
      g->style_rows[i][r * 3 + 1] = badge;
      g->style_rows[i][r * 3 + 2] = text;
    }
    if (i == 0) {
      g->auto_fix_label = label(kOptionsPage, L"自动改字范围", x, y, 96, 20);
      g->auto_fix = add(kOptionsPage, WC_COMBOBOXW, L"",
                        CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP | WS_GROUP,
                        x, y, 150, 200, IDC_AUTO_FIX);
      for (const auto& c : kAutoFixChoices)
        ComboBox_AddString(g->auto_fix, c.name);
      g->auto_fix_note =
          mute(label(kOptionsPage, L"更早的字不自动改，模型有不同看法时标橙", x,
                     y, wd, 20));
    }
  }
  place_style();

  // 外观：主题选择和编辑器，见 NovaThemeUI.cpp。
  nova_theme_ui::Fonts fonts;
  fonts.normal = g->font;
  fonts.bold = g->bold;
  fonts.dpi = g->dpi;
  std::vector<HWND> theme_hints;
  nova_theme_ui::BuildPage(g->hwnd, fonts, x, top, wd,
                           &g->pages[kAppearancePage], &theme_hints);
  // Include the separately constructed theme controls in WM_DPICHANGED.
  for (HWND c : g->pages[kAppearancePage]) {
    RECT rect{};
    GetWindowRect(c, &rect);
    MapWindowPoints(nullptr, g->hwnd, reinterpret_cast<POINT*>(&rect), 2);
    auto dip = [](int value) { return MulDiv(value, 96, g->dpi); };
    wchar_t cls[32]{};
    GetClassNameW(c, cls, 32);
    const bool combo = _wcsicmp(cls, WC_COMBOBOXW) == 0;
    g->ctrl_rects[c] = {dip(rect.left), dip(rect.top),
                        dip(rect.right - rect.left),
                        combo ? 300 : dip(rect.bottom - rect.top)};
    if ((HFONT)SendMessageW(c, WM_GETFONT, 0, 0) == fonts.bold)
      g->bold_ctrls.insert(c);
  }
  for (HWND h : theme_hints)
    mute(h);

  // 使用说明：用系统自带的网页控件显示安装目录里的 help.html。
  const std::wstring url = L"file:///" + help_path().wstring();
  // 从页签下面的分隔线往下 8 开始，底下留出按钮那一行。
  g->help = add(kHelpPage, L"AtlAxWin", url.c_str(), WS_VSCROLL, 16,
                kStripLine + 8, MulDiv(rc.right, 96, g->dpi) - 32,
                MulDiv(rc.bottom, 96, g->dpi) - (kStripLine + 8) - 52);
  add(kHelpPage, L"BUTTON", L"在浏览器里打开", BS_PUSHBUTTON | WS_TABSTOP, 16,
      MulDiv(rc.bottom, 96, g->dpi) - 44, 140, 28, IDC_OPEN_HELP);

  // 高级
  mute(label(
      kAdvancedPage,
      L"打字未上屏时按即时造短语快捷键，可一键把当前首选词存为自定义短语；"
      L"也可点「导入短语文件…」批量导入，或点「自定义短语…」管理。",
      x, top, wd, 40));
  label(kAdvancedPage, L"即时造短语快捷键：", x, top + 48, 130, 22);
  g->phrase_hotkey_btn =
      add(kAdvancedPage, L"BUTTON",
          nova::format_add_phrase_hotkey(nova::add_phrase_hotkey()).c_str(),
          BS_PUSHBUTTON | WS_TABSTOP, x + 132, top + 44, 150, 28,
          IDC_PHRASE_HOTKEY);
  add(kAdvancedPage, L"BUTTON", L"禁用", BS_PUSHBUTTON | WS_TABSTOP, x + 290,
      top + 44, 60, 28, IDC_PHRASE_HOTKEY_CLEAR);
  add(kAdvancedPage, L"BUTTON", L"恢复默认", BS_PUSHBUTTON | WS_TABSTOP,
      x + 358, top + 44, 78, 28, IDC_PHRASE_HOTKEY_RESET);
  add(kAdvancedPage, L"BUTTON", L"自定义短语…", BS_PUSHBUTTON | WS_TABSTOP, x,
      top + 82, 120, 30, IDC_PHRASES);
  add(kAdvancedPage, L"BUTTON", L"导入短语文件…", BS_PUSHBUTTON | WS_TABSTOP,
      x + 128, top + 82, 132, 30, IDC_IMPORT_PHRASES);
  add(kAdvancedPage, L"BUTTON", L"打开设置文件夹", BS_PUSHBUTTON | WS_TABSTOP,
      x, top + 120, 140, 30, IDC_OPEN_DIR);
  g->reload =
      add(kAdvancedPage, L"BUTTON", L"重新加载设置", BS_PUSHBUTTON | WS_TABSTOP,
          x + 148, top + 120, 130, 30, IDC_RELOAD);
  g->reload_status = label(kAdvancedPage, L"", x, top + 158, wd, 36);

  divider(kAdvancedPage, x, top + 198, wd);
  // 反馈问题：导出日志（NovaLogExport.cpp）。
  mute(
      label(kAdvancedPage,
            L"出了问题可以导出日志：把最近 7 天的日志和系统信息（版本、显示器、"
            L"各项设置）打成一个 zip 放到桌面，提 GitHub issue 时附上。"
            L"日志里出现的词、用户目录路径和机器名会被抹掉；用户词库和打过的字"
            L"不导出。发之前可以先解压看一遍。",
            x, top + 210, wd, 64));
  add(kAdvancedPage, L"BUTTON", L"导出日志", BS_PUSHBUTTON | WS_TABSTOP, x,
      top + 282, 160, 30, IDC_EXPORT_LOGS);
  g->export_status = label(kAdvancedPage, L"", x, top + 324, wd, 60);

  // 关于
  label(kAboutPage, L"Nova 星语输入法", x, top, wd, 24, true);
  auto read_installed_version = []() -> std::wstring {
    constexpr wchar_t kUninst[] =
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Nova";
    for (REGSAM wow : {KEY_WOW64_32KEY, KEY_WOW64_64KEY}) {
      HKEY h = NULL;
      if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kUninst, 0, KEY_READ | wow, &h) ==
          ERROR_SUCCESS) {
        wchar_t buf[64] = {};
        DWORD sz = sizeof(buf), type = 0;
        LONG rc = RegQueryValueExW(h, L"DisplayVersion", nullptr, &type,
                                   reinterpret_cast<LPBYTE>(buf), &sz);
        RegCloseKey(h);
        if (rc == ERROR_SUCCESS && type == REG_SZ && buf[0])
          return std::wstring(buf);
      }
    }
    return w(np::kNovaVersion);
  };
  // 测试版的 DisplayVersion 带后缀（1.1.0-beta.2，见 nova/package.sh）。
  const std::wstring installed_ver = read_installed_version();
  const std::wstring ver = L"版本 " + installed_ver +
                           (installed_ver.find(L'-') != std::wstring::npos
                                ? L"（测试版，Windows x64）"
                                : L"（Windows x64）");
  mute(label(kAboutPage, ver.c_str(), x, top + 28, wd, 20));
  label(kAboutPage,
        L"整句盲打，一次打对；偶尔打错，按一两个键就能改。\n"
        L"模型装在本地，打字时不联网，打过的字只留在你的电脑上。",
        x, top + 60, wd, 44);
  divider(kAboutPage, x, top + 110, wd);
  mute(label(kAboutPage,
             L"引擎：Rime（小狼毫分支）+ 本地 GPT-2 中文模型\n"
             L"许可：GPL-3.0 开源\n"
             L"QQ 交流群：1130358110",
             x, top + 122, wd, 66));
  add(kAboutPage, L"BUTTON", L"打开 GitHub 项目主页",
      BS_PUSHBUTTON | WS_TABSTOP, x, top + 202, 180, 30, IDC_OPEN_GITHUB);

  sync_options();
  refresh_all();
  select_page(kLayoutPage);
}

// MARK: - 绘制（和插件中心 NovaPluginsAppWindow.cpp 的页签、主按钮画法一样）

void fill_round_rect(HDC dc,
                     const RECT& rc,
                     int radius,
                     COLORREF fill,
                     COLORREF border,
                     bool draw_border) {
  HBRUSH br = CreateSolidBrush(fill);
  HPEN pen = draw_border ? CreatePen(PS_SOLID, 1, border)
                         : static_cast<HPEN>(GetStockObject(NULL_PEN));
  HGDIOBJ old_br = SelectObject(dc, br);
  HGDIOBJ old_pen = SelectObject(dc, pen);
  RoundRect(dc, rc.left, rc.top, rc.right, rc.bottom, radius, radius);
  SelectObject(dc, old_br);
  SelectObject(dc, old_pen);
  DeleteObject(br);
  if (draw_border)
    DeleteObject(pen);
}

void draw_focus(const DRAWITEMSTRUCT* dis) {
  if ((dis->itemState & ODS_FOCUS) && !(dis->itemState & ODS_NOFOCUSRECT)) {
    RECT f = dis->rcItem;
    InflateRect(&f, -g->px(3), -g->px(3));
    DrawFocusRect(dis->hDC, &f);
  }
}

// 顶上的页签：选中的白底、细边框、底部一条蓝色指示线；没选中的浅灰底。
void draw_page_button(const DRAWITEMSTRUCT* dis, int page) {
  const RECT& rc = dis->rcItem;
  wchar_t buf[64] = {};
  GetWindowTextW(dis->hwndItem, buf, static_cast<int>(std::size(buf)));
  FillRect(dis->hDC, &rc, g->br_header);
  SetBkMode(dis->hDC, TRANSPARENT);
  const bool active = page == g->page;
  const COLORREF bg = active ? g->pal.tab_active_bg : g->pal.tab_idle_bg;
  fill_round_rect(dis->hDC, rc, g->px(7), bg, g->pal.tab_active_border, active);
  if (active) {
    RECT ind = {rc.left + g->px(16), rc.bottom - g->px(3), rc.right - g->px(16),
                rc.bottom - 1};
    fill_round_rect(dis->hDC, ind, g->px(2), g->pal.accent, g->pal.accent,
                    false);
  }
  HGDIOBJ old_f = SelectObject(dis->hDC, active ? g->bold : g->font);
  SetTextColor(dis->hDC, active ? g->pal.text_primary : g->pal.text_secondary);
  RECT tr = rc;
  DrawTextW(dis->hDC, buf, -1, &tr,
            DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  SelectObject(dis->hDC, old_f);
  draw_focus(dis);
}

// 主操作按钮（打开插件中心…）：蓝色圆角。
void draw_accent_button(const DRAWITEMSTRUCT* dis) {
  const RECT& rc = dis->rcItem;
  const bool disabled = (dis->itemState & ODS_DISABLED) != 0;
  const bool pressed = (dis->itemState & ODS_SELECTED) != 0;
  wchar_t buf[64] = {};
  GetWindowTextW(dis->hwndItem, buf, static_cast<int>(std::size(buf)));
  FillRect(dis->hDC, &rc, g->br_content);
  SetBkMode(dis->hDC, TRANSPARENT);
  const COLORREF bg = disabled
                          ? g->pal.tab_idle_bg
                          : (pressed ? g->pal.accent_hover : g->pal.accent);
  const COLORREF fg = disabled ? g->pal.text_muted : g->pal.accent_text;
  fill_round_rect(dis->hDC, rc, g->px(7), bg, bg, false);
  HGDIOBJ old_f = SelectObject(dis->hDC, g->bold);
  SetTextColor(dis->hDC, fg);
  RECT tr = rc;
  DrawTextW(dis->hDC, buf, -1, &tr,
            DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  SelectObject(dis->hDC, old_f);
  draw_focus(dis);  // 键盘焦点：虚线框（异或画，蓝底上也看得见）
}

// 窗口底色：页签区浅灰，下面一条 1px 分隔线，其余（各页内容）白色。
void paint_window(HWND hwnd) {
  PAINTSTRUCT ps;
  HDC dc = BeginPaint(hwnd, &ps);
  RECT cr;
  GetClientRect(hwnd, &cr);
  const int line = g->px(kStripLine);
  RECT top = {0, 0, cr.right, line};
  FillRect(dc, &top, g->br_header);
  RECT div = {0, line, cr.right, line + 1};
  FillRect(dc, &div, g->br_divider);
  RECT rest = {0, line + 1, cr.right, cr.bottom};
  FillRect(dc, &rest, g->br_content);
  EndPaint(hwnd, &ps);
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
    case WM_ERASEBKGND:
      return 1;  // 底色在 WM_PAINT 里一次画好（paint_window），不闪
    case WM_PAINT:
      paint_window(hwnd);
      return 0;
    case WM_DRAWITEM: {
      const auto* dis = reinterpret_cast<const DRAWITEMSTRUCT*>(lp);
      if (!dis || dis->CtlType != ODT_BUTTON)
        break;
      const int id = static_cast<int>(dis->CtlID);
      if (id >= IDC_PAGE && id < IDC_PAGE + kPageCount) {
        draw_page_button(dis, id - IDC_PAGE);
        return TRUE;
      }
      if (id == IDC_MANAGE || id == IDC_OPTIONS_MANAGE) {
        draw_accent_button(dis);
        return TRUE;
      }
      break;
    }
    case WM_COMMAND: {
      if (nova_theme_ui::OnCommand(hwnd, wp, lp))
        return 0;
      const int id = LOWORD(wp);
      if (id >= IDC_PAGE && id < IDC_PAGE + kPageCount) {
        if (HIWORD(wp) == BN_CLICKED)
          select_page(id - IDC_PAGE);
        return 0;
      }
      if (id == IDC_AUTO_FIX) {
        if (HIWORD(wp) != CBN_SELCHANGE)
          break;
        const int sel = ComboBox_GetCurSel(g->auto_fix);
        if (sel >= 0 && sel < (int)std::size(kAutoFixChoices)) {
          nova::set_auto_fix_chars(kAutoFixChoices[sel].chars);
          notify_server();
        }
        return 0;
      }
      if (id == IDC_SWITCH_KEY) {
        if (HIWORD(wp) != CBN_SELCHANGE)
          break;
        const int sel = ComboBox_GetCurSel(g->switch_key);
        if (sel >= 0 && sel < (int)std::size(nova_switch_key::kPresets) &&
            !g->builder.running()) {
          const auto& preset = nova_switch_key::kPresets[sel];
          nova::set_ascii_switch_key(u8tow(preset.id));
          const auto custom_path =
              WeaselUserDataPath() / L"default.custom.yaml";
          if (!nova_switch_key::write_default_custom_yaml(custom_path,
                                                          preset)) {
            SetWindowTextW(g->switch_key_status,
                           L"写入 default.custom.yaml 失败");
          } else {
            SetWindowTextW(g->switch_key_status, L"正在重新加载…");
            start_reload();
          }
        }
        return 0;
      }
      if (id == IDC_AUX) {
        if (HIWORD(wp) != CBN_SELCHANGE)
          break;
        const int sel = ComboBox_GetCurSel(g->aux);
        if (sel >= 0 && sel < (int)g->aux_ids.size() && !g->builder.running())
          start_aux(g->aux_ids[sel]);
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
      } else if (id >= IDC_ALGEBRA &&
                 id < IDC_ALGEBRA + (int)g->algebra_ids.size()) {
        const auto* p = nova_store::find(
            g->plugins, g->algebra_ids[id - IDC_ALGEBRA], "algebra");
        if (p && nova_store::set_enabled(
                     *p, Button_GetCheck((HWND)lp) == BST_CHECKED, g->plugins))
          g->last_plugins_gen = nova::plugins_gen();
        sync_algebra();
        notify_server();
      } else if (id >= IDC_FUZZY && id < IDC_FUZZY + (int)std::size(g->fuzzy)) {
        nova::set_fuzzy_pair(nova::kFuzzyPairs[id - IDC_FUZZY].id,
                             Button_GetCheck((HWND)lp) == BST_CHECKED);
        notify_server();
      } else if (id == IDC_INLINE) {
        nova::set_inline_candidate(Button_GetCheck((HWND)lp) == BST_CHECKED);
        notify_server();
      } else if (id == IDC_CAPS_SHIFT) {
        // 输入法 DLL 每次按 Shift 时读注册表，不用通知服务。
        nova::set_caps_shift_to_chinese(Button_GetCheck((HWND)lp) ==
                                        BST_CHECKED);
      } else if (id >= IDC_INPUT_STYLE &&
                 id < IDC_INPUT_STYLE + (int)std::size(kInputStyles)) {
        nova::set_input_style(kInputStyles[id - IDC_INPUT_STYLE].id);
        notify_server();
        sync_options();
      } else if (id >= IDC_STYLE_INFO &&
                 id < IDC_STYLE_INFO + (int)std::size(g->style_info)) {
        const int i = id - IDC_STYLE_INFO;
        g->style_open[i] = !g->style_open[i];
        SetWindowTextW(g->style_info[i],
                       g->style_open[i] ? L"收起 ▾" : L"说明 ▸");
        place_style();
      } else if (id == IDC_MANAGE || id == IDC_OPTIONS_MANAGE) {
        open_plugins_window();
      } else if (id == IDC_PHRASE_HOTKEY) {
        g->recording_phrase_hotkey = !g->recording_phrase_hotkey;
        SetWindowTextW(
            g->phrase_hotkey_btn,
            g->recording_phrase_hotkey
                ? L"请按组合键(Esc取消)…"
                : nova::format_add_phrase_hotkey(nova::add_phrase_hotkey())
                      .c_str());
      } else if (id == IDC_PHRASE_HOTKEY_CLEAR) {
        g->recording_phrase_hotkey = false;
        nova::set_add_phrase_hotkey(0, 0);
        SetWindowTextW(
            g->phrase_hotkey_btn,
            nova::format_add_phrase_hotkey(nova::add_phrase_hotkey()).c_str());
      } else if (id == IDC_PHRASE_HOTKEY_RESET) {
        g->recording_phrase_hotkey = false;
        nova::set_add_phrase_hotkey(nova::AddPhraseHotkey::kDefaultVk,
                                    nova::AddPhraseHotkey::kDefaultMod);
        SetWindowTextW(
            g->phrase_hotkey_btn,
            nova::format_add_phrase_hotkey(nova::add_phrase_hotkey()).c_str());
      } else if (id == IDC_PHRASES) {
        int saved = open_phrases_editor(hwnd, g->font, g->dpi);
        if (saved >= 0) {
          SetWindowTextW(g->reload_status,
                         (L"已保存 " + std::to_wstring(saved) +
                          L" 条自定义短语（2 秒内自动生效，无需重新加载）。")
                             .c_str());
        }
      } else if (id == IDC_IMPORT_PHRASES) {
        std::wstring status_msg;
        if (phrases_dlg::import_phrases_from_file(hwnd, &status_msg)) {
          SetWindowTextW(g->reload_status, status_msg.c_str());
        }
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
      // 各页的控件都在白色内容区上。分隔线用分隔线颜色涂满；说明文字浅灰，其余深色。
      HDC dc = (HDC)wp;
      HWND c = (HWND)lp;
      if (g->dividers.count(c))
        return (LRESULT)g->br_divider;
      if (g->badge_good.count(c) || g->badge_bad.count(c)) {
        const bool good = g->badge_good.count(c) > 0;
        SetBkMode(dc, OPAQUE);
        SetBkColor(dc, good ? RGB(0x1A, 0x7F, 0x37) : RGB(0xD9, 0x6C, 0x00));
        SetTextColor(dc, RGB(0xFF, 0xFF, 0xFF));
        return (LRESULT)(good ? g->br_good : g->br_bad);
      }
      SetBkMode(dc, TRANSPARENT);
      SetBkColor(dc, g->pal.content_bg);
      SetTextColor(dc,
                   g->muted.count(c) ? g->pal.text_muted : g->pal.text_primary);
      return (LRESULT)g->br_content;
    }
    case WM_DPICHANGED: {
      if (g) {
        const int new_dpi = HIWORD(wp);
        if (new_dpi > 0 && new_dpi != g->dpi) {
          g->dpi = new_dpi;
          HFONT old_font = g->font;
          HFONT old_bold = g->bold;
          LOGFONTW lf = {};
          lf.lfHeight = -MulDiv(9, g->dpi, 72);
          lf.lfQuality = CLEARTYPE_QUALITY;
          wcscpy_s(lf.lfFaceName, L"Microsoft YaHei UI");
          g->font = CreateFontIndirectW(&lf);
          lf.lfWeight = FW_BOLD;
          g->bold = CreateFontIndirectW(&lf);
          for (const auto& [c, r] : g->ctrl_rects) {
            if (!IsWindow(c))
              continue;
            SendMessageW(c, WM_SETFONT,
                         (WPARAM)(g->bold_ctrls.count(c) ? g->bold : g->font),
                         FALSE);
          }
          if (old_font)
            DeleteObject(old_font);
          if (old_bold)
            DeleteObject(old_bold);
          const RECT* suggested = reinterpret_cast<const RECT*>(lp);
          if (suggested) {
            SetWindowPos(hwnd, NULL, suggested->left, suggested->top,
                         suggested->right - suggested->left,
                         suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
          }
          for (const auto& [c, r] : g->ctrl_rects) {
            if (!IsWindow(c))
              continue;
            SetWindowPos(c, NULL, g->px(r.x), g->px(r.y), g->px(r.w),
                         g->px(r.h), SWP_NOZORDER | SWP_NOACTIVATE);
          }
          place_layout_page();
          place_style();
          InvalidateRect(hwnd, NULL, TRUE);
        }
      }
      return 0;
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
  auto window = std::make_unique<Window>();
  g = window.get();
  // 配色画刷：窗口类的底色也用它，所以在注册窗口类之前建，退出时注销窗口类以后再删。
  g->br_header = CreateSolidBrush(g->pal.header_bg);
  g->br_content = CreateSolidBrush(g->pal.content_bg);
  g->br_divider = CreateSolidBrush(g->pal.divider);
  g->br_good = CreateSolidBrush(RGB(0x1A, 0x7F, 0x37));
  g->br_bad = CreateSolidBrush(RGB(0xD9, 0x6C, 0x00));

  WNDCLASSEXW wc = {sizeof(wc)};
  wc.lpfnWndProc = proc;
  wc.hInstance = inst;
  wc.hCursor = LoadCursor(NULL, IDC_ARROW);
  wc.hbrBackground = g->br_content;
  wc.lpszClassName = kClass;
  wc.hIcon = LoadIcon(inst, MAKEINTRESOURCE(IDI_DEPLOY));
  RegisterClassExW(&wc);
  nova_theme_ui::Register(inst);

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

  // 高度和宽度留足余量，避免高 DPI、系统大字号或展开「说明」时文字遮挡。
  RECT r = {0, 0, g->px(580), g->px(760)};
  // WS_CLIPCHILDREN：窗口底色在 WM_PAINT 里整块画，不能盖住各页的控件。
  const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX |
                      WS_CLIPCHILDREN;
  AdjustWindowRectEx(&r, style, FALSE, 0);
  g->hwnd = CreateWindowExW(0, kClass, L"Nova 星语 设置", style, CW_USEDEFAULT,
                            CW_USEDEFAULT, r.right - r.left, r.bottom - r.top,
                            NULL, NULL, inst, NULL);
  if (g->hwnd) {
    using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
    auto getDpi = reinterpret_cast<GetDpiForWindowFn>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
    const int win_dpi = getDpi ? static_cast<int>(getDpi(g->hwnd)) : g->dpi;
    if (win_dpi > 0 && win_dpi != g->dpi) {
      g->dpi = win_dpi;
      if (g->font)
        DeleteObject(g->font);
      if (g->bold)
        DeleteObject(g->bold);
      LOGFONTW lf2 = {};
      lf2.lfHeight = -MulDiv(9, g->dpi, 72);
      lf2.lfQuality = CLEARTYPE_QUALITY;
      wcscpy_s(lf2.lfFaceName, L"Microsoft YaHei UI");
      g->font = CreateFontIndirectW(&lf2);
      lf2.lfWeight = FW_BOLD;
      g->bold = CreateFontIndirectW(&lf2);
      RECT r2 = {0, 0, g->px(580), g->px(760)};
      AdjustWindowRectEx(&r2, style, FALSE, 0);
      SetWindowPos(g->hwnd, NULL, 0, 0, r2.right - r2.left, r2.bottom - r2.top,
                   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
  }
  if (!g->hwnd) {
    UnregisterClassW(kClass, inst);
    DeleteObject(g->br_header);
    DeleteObject(g->br_content);
    DeleteObject(g->br_divider);
    DeleteObject(g->br_good);
    DeleteObject(g->br_bad);
    g = nullptr;
    return 1;
  }
  build();
  ShowWindow(g->hwnd, SW_SHOW);
  SetForegroundWindow(g->hwnd);

  MSG msg;
  while (GetMessageW(&msg, NULL, 0, 0) > 0) {
    if (g && g->recording_phrase_hotkey &&
        (msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN)) {
      const UINT vk = static_cast<UINT>(msg.wParam);
      if (vk == VK_ESCAPE) {
        g->recording_phrase_hotkey = false;
        SetWindowTextW(
            g->phrase_hotkey_btn,
            nova::format_add_phrase_hotkey(nova::add_phrase_hotkey()).c_str());
        continue;
      }
      if (vk != VK_CONTROL && vk != VK_LCONTROL && vk != VK_RCONTROL &&
          vk != VK_MENU && vk != VK_LMENU && vk != VK_RMENU && vk != VK_SHIFT &&
          vk != VK_LSHIFT && vk != VK_RSHIFT) {
        UINT mod = 0;
        if (GetKeyState(VK_CONTROL) & 0x8000)
          mod |= MOD_CONTROL;
        if (GetKeyState(VK_MENU) & 0x8000)
          mod |= MOD_ALT;
        if (GetKeyState(VK_SHIFT) & 0x8000)
          mod |= MOD_SHIFT;
        if (mod & (MOD_CONTROL | MOD_ALT)) {
          nova::set_add_phrase_hotkey(vk, mod);
          g->recording_phrase_hotkey = false;
          SetWindowTextW(g->phrase_hotkey_btn, nova::format_add_phrase_hotkey(
                                                   nova::add_phrase_hotkey())
                                                   .c_str());
        } else {
          MessageBeep(MB_OK);
        }
        continue;
      }
    }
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
  UnregisterClassW(kClass, inst);
  DeleteObject(g->br_header);
  DeleteObject(g->br_content);
  DeleteObject(g->br_divider);
  DeleteObject(g->br_good);
  DeleteObject(g->br_bad);
  g = nullptr;
  return 0;
}

namespace {

constexpr wchar_t kQuickAddClass[] = L"NovaQuickAddPhraseWindow";
enum : int {
  IDC_QA_TEXT = 401,
  IDC_QA_CODE = 402,
  IDC_QA_STATUS = 403,
  IDC_QA_SAVE = 404,
  IDC_QA_CANCEL = 405,
};

struct QuickAddState {
  HWND hwnd = NULL, text_edit = NULL, code_edit = NULL, status = NULL;
  bool done = false;
  int rc = 1;
};

LRESULT CALLBACK quick_add_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  auto* st =
      reinterpret_cast<QuickAddState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  switch (msg) {
    case WM_COMMAND: {
      if (!st || HIWORD(wp) != BN_CLICKED)
        break;
      const int id = LOWORD(wp);
      if (id == IDC_QA_SAVE) {
        wchar_t tbuf[1024] = {}, cbuf[128] = {};
        GetWindowTextW(st->text_edit, tbuf, (int)std::size(tbuf));
        GetWindowTextW(st->code_edit, cbuf, (int)std::size(cbuf));
        std::string code = np::lower(np::trim(phrases_dlg::w2u8(cbuf)));
        std::string text = np::trim(phrases_dlg::w2u8(tbuf));
        for (char& ch : text)
          if (ch == '\t' || ch == '\r' || ch == '\n')
            ch = ' ';
        bool valid = !code.empty();
        for (unsigned char ch : code)
          if (ch < 'a' || ch > 'z')
            valid = false;
        if (!valid) {
          SetWindowTextW(st->status, L"编码只能包含小写英文字母（a–z）。");
          return 0;
        }
        if (text.empty()) {
          SetWindowTextW(st->status, L"短语内容不能为空。");
          return 0;
        }
        const auto file = WeaselUserDataPath() / L"nova_phrases.txt";
        std::error_code ec;
        std::filesystem::create_directories(file.parent_path(), ec);
        std::string existing;
        np::read_file(file, &existing);
        if (existing.empty()) {
          existing =
              u8"# Nova "
              u8"自定义短语：每行「文字<Tab>"
              u8"编码」（编码仅限小写字母），保存后立即生效。\n";
        } else if (existing.back() != '\n') {
          existing.push_back('\n');
        }
        existing += text + "\t" + code + "\n";
        auto tmp = file;
        tmp += L".tmp";
        {
          std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
          f.write(existing.data(),
                  static_cast<std::streamsize>(existing.size()));
          if (!f.good()) {
            SetWindowTextW(st->status, L"写入 nova_phrases.txt 失败。");
            return 0;
          }
        }
        if (!MoveFileExW(tmp.c_str(), file.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
          SetWindowTextW(st->status, L"保存 nova_phrases.txt 失败。");
          return 0;
        }
        st->rc = 0;
        st->done = true;
        DestroyWindow(hwnd);
        return 0;
      } else if (id == IDC_QA_CANCEL) {
        st->done = true;
        DestroyWindow(hwnd);
        return 0;
      }
      break;
    }
    case WM_CLOSE:
      if (st)
        st->done = true;
      DestroyWindow(hwnd);
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

int ShowNovaQuickAddPhrase(const std::wstring& initial_text) {
  HINSTANCE inst = GetModuleHandle(NULL);
  WNDCLASSW wc = {};
  wc.lpfnWndProc = quick_add_proc;
  wc.hInstance = inst;
  wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
  wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
  wc.lpszClassName = kQuickAddClass;
  RegisterClassW(&wc);

  HDC sdc = GetDC(NULL);
  const int dpi = GetDeviceCaps(sdc, LOGPIXELSY);
  ReleaseDC(NULL, sdc);
  auto px = [&](int d) { return MulDiv(d, dpi, 96); };

  LOGFONTW lf = {};
  lf.lfHeight = -MulDiv(9, dpi, 72);
  lf.lfQuality = CLEARTYPE_QUALITY;
  wcscpy_s(lf.lfFaceName, L"Microsoft YaHei UI");
  HFONT font = CreateFontIndirectW(&lf);

  const int w = px(430), h = px(185);
  const int sx = GetSystemMetrics(SM_CXSCREEN),
            sy = GetSystemMetrics(SM_CYSCREEN);
  HWND hwnd = CreateWindowExW(
      WS_EX_TOPMOST | WS_EX_DLGMODALFRAME, kQuickAddClass, L"添加自定义短语",
      WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, (sx - w) / 2, (sy - h) / 2, w, h,
      NULL, NULL, inst, NULL);
  if (!hwnd) {
    DeleteObject(font);
    return 1;
  }

  QuickAddState st;
  st.hwnd = hwnd;
  SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&st));

  auto mk = [&](const wchar_t* cls, const wchar_t* txt, DWORD style, int x,
                int y, int cw, int ch, int id = 0, DWORD ex = 0) {
    HWND c = CreateWindowExW(ex, cls, txt, WS_CHILD | WS_VISIBLE | style, px(x),
                             px(y), px(cw), px(ch), hwnd, (HMENU)(INT_PTR)id,
                             inst, NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)font, FALSE);
    return c;
  };

  mk(L"STATIC", L"短语内容：", 0, 14, 18, 76, 20);
  st.text_edit = mk(L"EDIT", initial_text.c_str(), ES_AUTOHSCROLL | WS_TABSTOP,
                    94, 14, 306, 24, IDC_QA_TEXT, WS_EX_CLIENTEDGE);
  mk(L"STATIC", L"自定义编码：", 0, 14, 52, 76, 20);
  st.code_edit = mk(L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, 94, 48, 306, 24,
                    IDC_QA_CODE, WS_EX_CLIENTEDGE);
  SendMessageW(st.code_edit, EM_SETCUEBANNER, FALSE,
               (LPARAM)L"仅小写字母（如 yx、dz），回车保存");
  st.status = mk(L"STATIC", L"", 0, 14, 80, 386, 20, IDC_QA_STATUS);
  mk(L"BUTTON", L"取消", BS_PUSHBUTTON | WS_TABSTOP, 232, 108, 76, 28,
     IDC_QA_CANCEL);
  mk(L"BUTTON", L"保存", BS_DEFPUSHBUTTON | WS_TABSTOP, 316, 108, 84, 28,
     IDC_QA_SAVE);

  ShowWindow(hwnd, SW_SHOW);
  SetForegroundWindow(hwnd);
  SetFocus(st.code_edit);

  MSG m;
  while (!st.done && GetMessageW(&m, NULL, 0, 0) > 0) {
    if (m.message == WM_KEYDOWN && m.wParam == VK_RETURN) {
      SendMessageW(hwnd, WM_COMMAND, MAKEWPARAM(IDC_QA_SAVE, BN_CLICKED), 0);
      continue;
    }
    if (m.message == WM_KEYDOWN && m.wParam == VK_ESCAPE) {
      SendMessageW(hwnd, WM_COMMAND, MAKEWPARAM(IDC_QA_CANCEL, BN_CLICKED), 0);
      continue;
    }
    if (IsDialogMessageW(hwnd, &m))
      continue;
    TranslateMessage(&m);
    DispatchMessageW(&m);
  }
  DeleteObject(font);
  return st.rc;
}
