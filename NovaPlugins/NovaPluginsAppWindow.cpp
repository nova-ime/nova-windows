#include "stdafx.h"
#include "NovaPluginsAppWindow.h"
#include "NovaMarketplace.h"
#include "NovaPluginsResource.h"
#include "NovaPluginStore.h"
#include <NovaOptions.h>
#include <WeaselIPC.h>
#include <WeaselUtility.h>
#include <windowsx.h>
#include <cmath>
#include <cstdio>
#include <cwchar>

namespace np = nova_plugins;
namespace nm = nova_market;
namespace fs = std::filesystem;

namespace {

constexpr wchar_t kWindowClass[] = L"NovaPluginsCenterWindow";
constexpr wchar_t kSourceDlgClass[] = L"NovaPluginSourceDialogWindow";
constexpr wchar_t kMutexName[] = L"NovaPluginsCenterExclusiveMutex";
constexpr ULONG_PTR kCopyImportMagic = 0x4E4F5641;

constexpr UINT WM_NOVA_MARKET_FETCHED = WM_APP + 10;    // lParam: nm::FetchRegistryOutcome*
constexpr UINT WM_NOVA_TASK_PROGRESS = WM_APP + 11;     // lParam: std::wstring*
constexpr UINT WM_NOVA_MARKET_INSTALLED = WM_APP + 12;  // lParam: nm::InstallOutcome*
constexpr UINT WM_NOVA_MODEL_CONFIRM = WM_APP + 13;     // lParam: LocalModelConfirm*
constexpr UINT WM_NOVA_LOCAL_IMPORTED = WM_APP + 14;    // lParam: nova_store::ImportOutcome*

enum : int {
  IDC_MODE_INSTALLED = 3001,
  IDC_MODE_MARKET = 3002,
  IDC_CATEGORY = 3003,
  IDC_SEARCH = 3004,
  IDC_REFRESH_MARKET = 3005,
  IDC_SOURCE_SETTINGS = 3006,
  IDC_IMPORT_LOCAL = 3007,

  IDC_LIST = 3010,

  IDC_BTN_PRIMARY = 3020,
  IDC_BTN_UPDATE = 3021,
  IDC_BTN_OPEN_DIR = 3022,
  IDC_BTN_HOMEPAGE = 3023,
  IDC_BTN_UNINSTALL = 3024,

  IDC_README = 3030,
  IDC_STATUS = 3031,

  IDC_SETTING_BASE = 3200,

  // 源设置对话框控件 ID
  IDC_SRC_EDIT = 3501,
  IDC_SRC_RESET = 3502,
};

enum class ViewMode {
  kInstalled = 0,
  kMarket = 1,
};

struct CategorySpec {
  const char* type;
  const wchar_t* label;
};

constexpr CategorySpec kCategories[] = {
    {"", L"全部"},
    {"shuangpin", L"双拼方案"},
    {"table", L"码表方案"},
    {"aux", L"辅助码"},
    {"hook", L"功能钩子"},
    {"dict", L"词库"},
    {"phrase", L"短语"},
    {"algebra", L"拼写规则"},
    {"keymap", L"按键映射"},
    {"model", L"语言模型"},
    {"theme", L"外观主题"},
};

struct SettingCtrl {
  np::PluginSetting spec;
  HWND label = NULL;
  HWND control = NULL;
  HWND value_lbl = NULL;
  HWND hint_lbl = NULL;
  int slider_scale = 10;
};

struct LocalModelConfirm {
  std::wstring path;
  nova_store::ImportPreview preview;
};

struct AppWindow {
  HWND hwnd = NULL;
  HFONT font = NULL;
  HFONT bold = NULL;
  HFONT title_font = NULL;
  int dpi = 96;
  ViewMode mode = ViewMode::kInstalled;

  // 顶部工具栏
  HWND mode_installed_btn = NULL;
  HWND mode_market_btn = NULL;
  HWND category_combo = NULL;
  HWND search_edit = NULL;
  HWND refresh_btn = NULL;
  HWND source_btn = NULL;
  HWND import_btn = NULL;

  // 左侧列表
  HWND list_box = NULL;

  // 右侧详情区
  HWND title_lbl = NULL;
  HWND desc_lbl = NULL;
  HWND meta_lbl = NULL;
  HWND problems_lbl = NULL;
  HWND status_edit = NULL;

  HWND btn_primary = NULL;
  HWND btn_update = NULL;
  HWND btn_open_dir = NULL;
  HWND btn_homepage = NULL;
  HWND btn_uninstall = NULL;

  HWND settings_hdr = NULL;
  std::string settings_plugin_id;
  std::vector<SettingCtrl> setting_ctrls;

  HWND readme_edit = NULL;

  std::wstring desc_text;
  std::wstring meta_text;
  std::wstring problems_text;
  bool status_is_error = false;

  // 数据状态
  std::vector<np::Plugin> plugins;
  DWORD last_plugins_gen = 0;

  nm::MarketRegistry registry;
  std::string succeeded_base;
  bool market_loaded = false;
  bool fetching_market = false;
  bool busy_task = false;

  std::thread fetch_worker;
  std::thread task_worker;

  int px(int dip) const { return MulDiv(dip, dpi, 96); }
};

AppWindow* g = nullptr;

std::wstring w(const std::string& s) {
  return u8tow(s);
}

void notify_server() {
  weasel::Client client;
  if (client.Connect())
    client.TrayCommand(ID_NOVA_OPTIONS_CHANGED);
}

bool is_http_url(const std::string& url) {
  const std::string low = np::lower(url);
  return np::starts_with(low, "https://") || np::starts_with(low, "http://");
}

std::wstring format_size(int64_t bytes) {
  if (bytes <= 0)
    return L"未知";
  wchar_t buf[64] = {};
  if (bytes < 1024) {
    swprintf_s(buf, L"%lld B", static_cast<long long>(bytes));
  } else if (bytes < 1024 * 1024) {
    swprintf_s(buf, L"%.1f KB", static_cast<double>(bytes) / 1024.0);
  } else {
    const double mb = static_cast<double>(bytes) / (1024.0 * 1024.0);
    if (mb < 10.0)
      swprintf_s(buf, L"%.2f MB", mb);
    else
      swprintf_s(buf, L"%.1f MB", mb);
  }
  return buf;
}

std::wstring normalize_crlf(const std::string& utf8) {
  std::string out;
  out.reserve(utf8.size() + 64);
  for (size_t i = 0; i < utf8.size(); ++i) {
    if (utf8[i] == '\r') {
      if (i + 1 < utf8.size() && utf8[i + 1] == '\n')
        ++i;
      out += "\r\n";
    } else if (utf8[i] == '\n') {
      out += "\r\n";
    } else {
      out += utf8[i];
    }
  }
  return u8tow(out);
}

std::wstring to_lower_ascii_w(std::wstring s) {
  for (wchar_t& c : s) {
    if (c >= L'A' && c <= L'Z')
      c = wchar_t(c - L'A' + L'a');
  }
  return s;
}

bool contains_ci(const std::string& hay_utf8, const std::wstring& needle_lower) {
  if (needle_lower.empty())
    return true;
  const std::wstring hay = to_lower_ascii_w(w(hay_utf8));
  return hay.find(needle_lower) != std::wstring::npos;
}

std::string installed_type_label(const std::string& type) {
  if (type == "shuangpin")
    return u8"双拼方案";
  if (type == "table")
    return u8"码表方案";
  if (type == "aux")
    return u8"辅助码";
  if (type == "hook")
    return u8"功能钩子";
  if (type == "dict")
    return u8"词库";
  if (type == "phrase")
    return u8"短语";
  if (type == "algebra")
    return u8"拼写规则";
  if (type == "keymap")
    return u8"按键映射";
  if (type == "model")
    return u8"语言模型";
  if (type == "theme")
    return u8"外观主题";
  return type;
}

const nm::MarketEntry* find_market_entry(const std::string& id) {
  if (!g)
    return nullptr;
  for (const auto& e : g->registry.plugins) {
    if (e.id == id)
      return &e;
  }
  return nullptr;
}

const np::Plugin* find_installed_plugin(const std::string& id) {
  if (!g)
    return nullptr;
  for (const auto& p : g->plugins) {
    if (p.id == id && p.usable())
      return &p;
  }
  for (const auto& p : g->plugins) {
    if (p.id == id)
      return &p;
  }
  return nullptr;
}

bool has_market_update(const np::Plugin& p) {
  const nm::MarketEntry* me = find_market_entry(p.id);
  if (!me || me->version.empty())
    return false;
  if (p.version.empty())
    return !p.builtin;
  return nm::version_less(p.version, me->version);
}

HWND create_ctrl(const wchar_t* cls,
                 const wchar_t* text,
                 DWORD style,
                 int id = 0,
                 HFONT font = NULL,
                 DWORD ex_style = 0) {
  HWND c = CreateWindowExW(ex_style, cls, text, WS_CHILD | WS_VISIBLE | style,
                           0, 0, 0, 0, g->hwnd, (HMENU)(INT_PTR)id,
                           GetModuleHandleW(NULL), NULL);
  SendMessageW(c, WM_SETFONT, (WPARAM)(font ? font : g->font), TRUE);
  return c;
}

void move_ctrl(HWND c, int x, int y, int width, int height) {
  if (c)
    SetWindowPos(c, NULL, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
}

int measure_text_height(HDC dc, HFONT font, const std::wstring& text, int width) {
  if (text.empty() || width <= 0)
    return 0;
  HGDIOBJ old = SelectObject(dc, font);
  RECT rc = {0, 0, width, 0};
  DrawTextW(dc, text.c_str(), -1, &rc,
            DT_LEFT | DT_WORDBREAK | DT_NOPREFIX | DT_CALCRECT);
  SelectObject(dc, old);
  return (rc.bottom - rc.top) + g->px(2);
}

void set_status(const std::wstring& text, bool is_error) {
  if (!g || !g->status_edit)
    return;
  g->status_is_error = is_error;
  SetWindowTextW(g->status_edit, normalize_crlf(wtou8(text)).c_str());
  InvalidateRect(g->status_edit, NULL, TRUE);
}

void sync_toolbar_busy_state() {
  if (!g)
    return;
  EnableWindow(g->refresh_btn, !g->fetching_market ? TRUE : FALSE);
  EnableWindow(g->import_btn, !g->busy_task ? TRUE : FALSE);
}

// MARK: - 布局计算

void layout() {
  if (!g || !g->hwnd || !g->list_box)
    return;
  RECT rc = {};
  GetClientRect(g->hwnd, &rc);
  const int cw = rc.right - rc.left;
  const int ch = rc.bottom - rc.top;
  if (cw <= 0 || ch <= 0)
    return;

  const int m = g->px(12);
  const int gap = g->px(10);
  const int top_h = g->px(28);

  // 顶部栏：[已安装][插件市场]  [分类筛选]  [搜索框……]  [刷新市场][源设置…][导入本地包…]
  int tx = m;
  const int mode_w = g->px(84);
  move_ctrl(g->mode_installed_btn, tx, m, mode_w, top_h);
  tx += mode_w + g->px(4);
  move_ctrl(g->mode_market_btn, tx, m, mode_w, top_h);
  tx += mode_w + gap;

  const int cat_w = g->px(112);
  SetWindowPos(g->category_combo, NULL, tx, m + g->px(1), cat_w, g->px(280),
               SWP_NOZORDER | SWP_NOACTIVATE);
  tx += cat_w + gap;

  const int refresh_w = g->px(84);
  const int src_w = g->px(78);
  const int imp_w = g->px(102);
  const int right_btns_w = refresh_w + g->px(6) + src_w + g->px(6) + imp_w;
  const int right_btns_x = cw - m - right_btns_w;

  const int search_w = (std::max)(g->px(120), right_btns_x - gap - tx);
  move_ctrl(g->search_edit, tx, m + g->px(1), search_w, top_h - g->px(2));

  int bx = tx + search_w + gap;
  move_ctrl(g->refresh_btn, bx, m, refresh_w, top_h);
  bx += refresh_w + g->px(6);
  move_ctrl(g->source_btn, bx, m, src_w, top_h);
  bx += src_w + g->px(6);
  move_ctrl(g->import_btn, bx, m, imp_w, top_h);

  const int body_top = m + top_h + g->px(10);
  const int body_h = (std::max)(g->px(120), ch - body_top - m);
  const int left_w = (std::min)(g->px(310), (std::max)(g->px(220), cw * 34 / 100));
  move_ctrl(g->list_box, m, body_top, left_w, body_h);
  SendMessageW(g->list_box, LB_SETITEMHEIGHT, 0, g->px(24));

  const int right_x = m + left_w + g->px(12);
  const int right_w = (std::max)(g->px(240), cw - right_x - m);

  HDC dc = GetDC(g->hwnd);
  int y = body_top;

  const int title_h = g->px(26);
  move_ctrl(g->title_lbl, right_x, y, right_w, title_h);
  y += title_h + g->px(4);

  if (!g->desc_text.empty()) {
    const int dh = (std::min)(g->px(54), measure_text_height(dc, g->font, g->desc_text, right_w));
    move_ctrl(g->desc_lbl, right_x, y, right_w, dh);
    ShowWindow(g->desc_lbl, SW_SHOW);
    y += dh + g->px(6);
  } else {
    ShowWindow(g->desc_lbl, SW_HIDE);
  }

  if (!g->meta_text.empty()) {
    const int mh = (std::min)(g->px(136), measure_text_height(dc, g->font, g->meta_text, right_w));
    move_ctrl(g->meta_lbl, right_x, y, right_w, mh);
    ShowWindow(g->meta_lbl, SW_SHOW);
    y += mh + g->px(6);
  } else {
    ShowWindow(g->meta_lbl, SW_HIDE);
  }

  if (!g->problems_text.empty()) {
    const int ph = (std::min)(g->px(84), measure_text_height(dc, g->font, g->problems_text, right_w));
    move_ctrl(g->problems_lbl, right_x, y, right_w, ph);
    ShowWindow(g->problems_lbl, SW_SHOW);
    y += ph + g->px(6);
  } else {
    ShowWindow(g->problems_lbl, SW_HIDE);
  }

  // 操作按钮行（根据可见按钮自适应排布）
  int ax = right_x;
  const int btn_h = g->px(28);
  const int bgap = g->px(8);
  auto place_if_visible = [&](HWND btn, int w_dip) {
    if (btn && IsWindowVisible(btn)) {
      const int bw = g->px(w_dip);
      move_ctrl(btn, ax, y, bw, btn_h);
      ax += bw + bgap;
    }
  };
  place_if_visible(g->btn_primary, g->mode == ViewMode::kMarket ? 136 : 108);
  place_if_visible(g->btn_update, 126);
  place_if_visible(g->btn_open_dir, 88);
  place_if_visible(g->btn_homepage, 88);
  place_if_visible(g->btn_uninstall, 68);
  y += btn_h + g->px(8);

  // 状态/进度框
  const int status_h = g->px(44);
  move_ctrl(g->status_edit, right_x, y, right_w, status_h);
  y += status_h + g->px(8);

  // 动态插件设置项（仅「已安装」模式）
  if (!g->setting_ctrls.empty()) {
    const int hdr_h = g->px(20);
    move_ctrl(g->settings_hdr, right_x, y, right_w, hdr_h);
    ShowWindow(g->settings_hdr, SW_SHOW);
    y += hdr_h + g->px(4);
    for (auto& sc : g->setting_ctrls) {
      if (sc.spec.type == "bool") {
        const int cb_h = g->px(22);
        move_ctrl(sc.control, right_x, y, right_w, cb_h);
        y += cb_h + g->px(2);
      } else if (sc.spec.type == "slider") {
        const int row_h = g->px(24);
        const int lbl_w = g->px(112);
        const int val_w = g->px(68);
        const int tb_w = (std::max)(g->px(80), right_w - lbl_w - val_w - g->px(12));
        move_ctrl(sc.label, right_x, y + g->px(3), lbl_w, g->px(20));
        move_ctrl(sc.control, right_x + lbl_w + g->px(6), y, tb_w, row_h);
        move_ctrl(sc.value_lbl, right_x + lbl_w + g->px(6) + tb_w + g->px(6), y + g->px(3), val_w, g->px(20));
        y += row_h + g->px(2);
      } else if (sc.spec.type == "select") {
        const int row_h = g->px(24);
        const int lbl_w = g->px(120);
        const int cb_w = (std::min)(g->px(240), (std::max)(g->px(100), right_w - lbl_w - g->px(8)));
        move_ctrl(sc.label, right_x, y + g->px(3), lbl_w, g->px(20));
        SetWindowPos(sc.control, NULL, right_x + right_w - cb_w, y, cb_w, g->px(180),
                     SWP_NOZORDER | SWP_NOACTIVATE);
        y += row_h + g->px(4);
      }
      if (sc.hint_lbl) {
        const std::wstring htxt = w(sc.spec.hint);
        const int hh = (std::min)(g->px(40), measure_text_height(dc, g->font, htxt, right_w - g->px(16)));
        move_ctrl(sc.hint_lbl, right_x + g->px(16), y, right_w - g->px(16), hh);
        y += hh + g->px(4);
      }
    }
    y += g->px(4);
  } else if (g->settings_hdr) {
    ShowWindow(g->settings_hdr, SW_HIDE);
  }

  ReleaseDC(g->hwnd, dc);

  const int readme_h = (std::max)(g->px(80), ch - m - y);
  move_ctrl(g->readme_edit, right_x, y, right_w, readme_h);

  InvalidateRect(g->hwnd, NULL, TRUE);
}

// MARK: - 动态插件设置控件

void clear_setting_ctrls() {
  if (!g)
    return;
  for (auto& sc : g->setting_ctrls) {
    if (sc.label)
      DestroyWindow(sc.label);
    if (sc.control)
      DestroyWindow(sc.control);
    if (sc.value_lbl)
      DestroyWindow(sc.value_lbl);
    if (sc.hint_lbl)
      DestroyWindow(sc.hint_lbl);
  }
  g->setting_ctrls.clear();
  g->settings_plugin_id.clear();
  if (g->settings_hdr)
    ShowWindow(g->settings_hdr, SW_HIDE);
}

std::string format_slider_val(const np::PluginSetting& spec, double val) {
  const double step = spec.step > 0 ? spec.step : 0.0;
  double v = step > 0
                 ? (std::round((val - spec.min_value) / step) * step + spec.min_value)
                 : val;
  if (v < spec.min_value)
    v = spec.min_value;
  if (v > spec.max_value)
    v = spec.max_value;
  char buf[64] = {};
  if (step >= 1.0 && std::fabs(step - std::round(step)) < 1e-6) {
    std::snprintf(buf, sizeof(buf), "%d", static_cast<int>(std::llround(v)));
  } else {
    std::snprintf(buf, sizeof(buf), "%.1f", v);
  }
  return buf;
}

void save_single_setting(const std::string& plugin_id,
                         const std::string& key,
                         const std::string& val,
                         bool notify) {
  const auto user_root = WeaselUserDataPath();
  auto vals = np::load_plugin_settings(user_root, plugin_id);
  vals[key] = val;
  np::save_plugin_settings(user_root, plugin_id, vals);
  nova::bump_plugins_gen();
  if (notify)
    notify_server();
}

void rebuild_setting_ctrls(const np::Plugin* p) {
  if (!p || !p->usable() || p->settings.empty() || g->mode != ViewMode::kInstalled) {
    clear_setting_ctrls();
    return;
  }
  if (p->id == g->settings_plugin_id && !g->setting_ctrls.empty())
    return;
  clear_setting_ctrls();
  g->settings_plugin_id = p->id;
  const auto saved = np::load_plugin_settings(WeaselUserDataPath(), p->id);
  const size_t limit = (std::min<size_t>)(p->settings.size(), 64);
  for (size_t i = 0; i < limit; ++i) {
    const auto& spec = p->settings[i];
    auto it = saved.find(spec.key);
    const std::string cur = (it != saved.end()) ? it->second : spec.default_value;
    SettingCtrl sc;
    sc.spec = spec;
    const int cid = IDC_SETTING_BASE + static_cast<int>(i);
    if (spec.type == "bool") {
      sc.control = create_ctrl(L"BUTTON", w(spec.label).c_str(),
                               BS_AUTOCHECKBOX | WS_TABSTOP, cid);
      Button_SetCheck(sc.control, (cur == "true" || cur == "1") ? BST_CHECKED : BST_UNCHECKED);
    } else if (spec.type == "slider") {
      sc.label = create_ctrl(L"STATIC", w(spec.label).c_str(), SS_LEFT | SS_NOPREFIX);
      sc.control = create_ctrl(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_AUTOTICKS | WS_TABSTOP, cid);
      sc.slider_scale = (spec.step > 0 && spec.step < 1.0) ? 10 : 1;
      if (spec.step > 0 && spec.step < 0.1)
        sc.slider_scale = 100;
      const int rmin = static_cast<int>(std::llround(spec.min_value * sc.slider_scale));
      const int rmax = static_cast<int>(std::llround(spec.max_value * sc.slider_scale));
      double num = spec.min_value;
      try {
        num = std::stod(cur);
      } catch (...) {
        num = np::detail::parse_finite_number(spec.default_value).value_or(spec.min_value);
      }
      if (num < spec.min_value)
        num = spec.min_value;
      if (num > spec.max_value)
        num = spec.max_value;
      const int rpos = static_cast<int>(std::llround(num * sc.slider_scale));
      SendMessageW(sc.control, TBM_SETRANGE, TRUE, MAKELPARAM(rmin, rmax));
      if (spec.step > 0) {
        const int freq = (std::max)(1, static_cast<int>(std::llround(spec.step * sc.slider_scale)));
        SendMessageW(sc.control, TBM_SETTICFREQ, freq, 0);
        SendMessageW(sc.control, TBM_SETPAGESIZE, 0, freq);
      }
      SendMessageW(sc.control, TBM_SETPOS, TRUE, rpos);
      const std::string formatted = format_slider_val(spec, num);
      std::wstring vtext = w(formatted);
      if (!spec.unit.empty())
        vtext += L" " + w(spec.unit);
      sc.value_lbl = create_ctrl(L"STATIC", vtext.c_str(), SS_RIGHT | SS_NOPREFIX);
    } else if (spec.type == "select") {
      sc.label = create_ctrl(L"STATIC", w(spec.label).c_str(), SS_LEFT | SS_NOPREFIX);
      sc.control = create_ctrl(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, cid);
      int sel = 0;
      for (size_t oi = 0; oi < spec.options.size(); ++oi) {
        SendMessageW(sc.control, CB_ADDSTRING, 0, (LPARAM)w(spec.options[oi].title).c_str());
        if (spec.options[oi].value == cur)
          sel = static_cast<int>(oi);
      }
      if (!spec.options.empty())
        SendMessageW(sc.control, CB_SETCURSEL, sel, 0);
    }
    if (!spec.hint.empty()) {
      sc.hint_lbl = create_ctrl(L"STATIC", w(spec.hint).c_str(), SS_LEFT | SS_NOPREFIX);
    }
    g->setting_ctrls.push_back(sc);
  }
}

// MARK: - 筛选、列表与右侧详情刷新

std::string current_category_filter() {
  const int sel = ComboBox_GetCurSel(g->category_combo);
  if (sel >= 0 && sel < static_cast<int>(std::size(kCategories)))
    return kCategories[sel].type;
  return "";
}

std::wstring current_query_lower() {
  const int len = GetWindowTextLengthW(g->search_edit);
  if (len <= 0)
    return L"";
  std::wstring buf(len + 1, L'\0');
  GetWindowTextW(g->search_edit, buf.data(), len + 1);
  buf.resize(wcsnlen(buf.c_str(), buf.size()));
  size_t a = 0, b = buf.size();
  while (a < b && (buf[a] == L' ' || buf[a] == L'\t'))
    ++a;
  while (b > a && (buf[b - 1] == L' ' || buf[b - 1] == L'\t'))
    --b;
  return to_lower_ascii_w(buf.substr(a, b - a));
}

bool matches_installed_filter(const np::Plugin& p,
                              const std::string& cat,
                              const std::wstring& q) {
  if (!cat.empty() && p.type != cat)
    return false;
  if (q.empty())
    return true;
  return contains_ci(p.name, q) ||
         contains_ci(p.id, q) ||
         contains_ci(p.description, q) ||
         contains_ci(installed_type_label(p.type), q) ||
         contains_ci(p.author, q);
}

bool matches_market_filter(const nm::MarketEntry& e,
                           const std::string& cat,
                           const std::wstring& q) {
  if (!cat.empty() && e.type != cat)
    return false;
  if (q.empty())
    return true;
  if (contains_ci(e.name, q) ||
      contains_ci(e.id, q) ||
      contains_ci(e.description, q) ||
      contains_ci(e.type_name(), q) ||
      contains_ci(e.author, q)) {
    return true;
  }
  for (const auto& t : e.tags) {
    if (contains_ci(t, q))
      return true;
  }
  return false;
}

const np::Plugin* selected_installed() {
  if (!g || g->mode != ViewMode::kInstalled)
    return nullptr;
  const int sel = static_cast<int>(SendMessageW(g->list_box, LB_GETCURSEL, 0, 0));
  if (sel == LB_ERR || sel < 0)
    return nullptr;
  const LRESULT data = SendMessageW(g->list_box, LB_GETITEMDATA, sel, 0);
  if (data == LB_ERR || data < 0 || static_cast<size_t>(data) >= g->plugins.size())
    return nullptr;
  return &g->plugins[static_cast<size_t>(data)];
}

const nm::MarketEntry* selected_market() {
  if (!g || g->mode != ViewMode::kMarket)
    return nullptr;
  const int sel = static_cast<int>(SendMessageW(g->list_box, LB_GETCURSEL, 0, 0));
  if (sel == LB_ERR || sel < 0)
    return nullptr;
  const LRESULT data = SendMessageW(g->list_box, LB_GETITEMDATA, sel, 0);
  if (data == LB_ERR || data < 0 || static_cast<size_t>(data) >= g->registry.plugins.size())
    return nullptr;
  return &g->registry.plugins[static_cast<size_t>(data)];
}

std::wstring installed_list_label(const np::Plugin& p) {
  std::wstring suffix;
  if (!p.usable()) {
    suffix = L"[不可用]";
  } else if (has_market_update(p)) {
    suffix = L"[可更新]";
  } else if (nova_store::in_use(p, g->plugins, "")) {
    suffix = L"[使用中]";
  } else if (nova_store::is_enabled(p)) {
    suffix = L"[已开]";
  } else {
    suffix = L"[已关]";
  }
  return w(p.name) + L"  " + suffix;
}

std::wstring market_list_label(const nm::MarketEntry& e) {
  std::wstring suffix;
  if (const np::Plugin* inst = find_installed_plugin(e.id)) {
    if (!e.version.empty() && (inst->version.empty() ? !inst->builtin : nm::version_less(inst->version, e.version))) {
      suffix = L"  [可更新]";
    } else if (nova_store::in_use(*inst, g->plugins, "")) {
      suffix = L"  [使用中]";
    } else {
      suffix = L"  [已装]";
    }
  }
  return w(e.name) + L" · " + w(e.type_name()) + suffix;
}

void update_details() {
  if (!g)
    return;

  if (g->mode == ViewMode::kInstalled) {
    const np::Plugin* p = selected_installed();
    if (!p) {
      clear_setting_ctrls();
      SetWindowTextW(g->title_lbl, L"已安装插件");
      g->desc_text = L"在左侧选择一个已安装插件查看详情、开关与插件设置；也可切换到「插件市场」在线一键安装新插件。";
      g->meta_text.clear();
      g->problems_text.clear();
      SetWindowTextW(g->desc_lbl, g->desc_text.c_str());
      SetWindowTextW(g->meta_lbl, L"");
      SetWindowTextW(g->problems_lbl, L"");

      SetWindowTextW(g->btn_primary, L"启用插件");
      ShowWindow(g->btn_primary, SW_SHOW);
      EnableWindow(g->btn_primary, FALSE);
      ShowWindow(g->btn_update, SW_HIDE);
      ShowWindow(g->btn_open_dir, SW_SHOW);
      EnableWindow(g->btn_open_dir, FALSE);
      ShowWindow(g->btn_homepage, SW_SHOW);
      EnableWindow(g->btn_homepage, FALSE);
      ShowWindow(g->btn_uninstall, SW_SHOW);
      EnableWindow(g->btn_uninstall, FALSE);
      SetWindowTextW(g->readme_edit, L"请在左侧列表选择一个插件。");
      layout();
      return;
    }

    const nm::MarketEntry* me = find_market_entry(p->id);
    SetWindowTextW(g->title_lbl, w(p->name).c_str());
    g->desc_text = w(p->description);
    SetWindowTextW(g->desc_lbl, g->desc_text.c_str());

    const std::wstring origin =
        p->builtin ? L"内置" : (p->overrides ? L"用户安装（覆盖同名内置）" : L"用户安装");
    std::wstring meta = L"版本：" + (p->version.empty() ? L"—" : w(p->version)) +
                        L" · 类型：" + w(installed_type_label(p->type)) +
                        L" · 作者：" + (p->author.empty() ? L"未知" : w(p->author)) +
                        L" · 许可：" + (p->license.empty() ? L"未注明" : w(p->license)) +
                        L" · ID：" + w(p->id);
    meta += L"\n来源：" + origin;
    if (!p->source.empty())
      meta += L"（" + w(p->source) + L"）";
    if (p->type == "model") {
      meta += L"\n模型架构：" + w(p->model_arch.empty() ? "gpt2" : p->model_arch) +
              L" · 体积：" + format_size(p->model_size_bytes);
      if (!p->model_eval.empty())
        meta += L" · 评测：" + w(p->model_eval);
    }
    const bool in_use = p->usable() && nova_store::in_use(*p, g->plugins, "");
    if (in_use)
      meta += L"\n当前正在使用该方案，如需停用请先在「Nova 星语 设置 → 输入方式」中切换到其他方案。";
    g->meta_text = meta;
    SetWindowTextW(g->meta_lbl, g->meta_text.c_str());

    g->problems_text = w(np::join(p->problems, "\n"));
    SetWindowTextW(g->problems_lbl, g->problems_text.c_str());

    ShowWindow(g->btn_primary, SW_SHOW);
    if (!p->usable()) {
      SetWindowTextW(g->btn_primary, L"不可用");
      EnableWindow(g->btn_primary, FALSE);
    } else if (in_use) {
      SetWindowTextW(g->btn_primary, L"使用中");
      EnableWindow(g->btn_primary, FALSE);
    } else if (nova_store::is_enabled(*p)) {
      SetWindowTextW(g->btn_primary, L"停用插件");
      EnableWindow(g->btn_primary, !g->busy_task ? TRUE : FALSE);
    } else {
      SetWindowTextW(g->btn_primary, L"启用插件");
      EnableWindow(g->btn_primary, !g->busy_task ? TRUE : FALSE);
    }

    if (me && has_market_update(*p)) {
      const bool ver_incompatible =
          !me->min_nova_version.empty() && nm::version_less(np::kNovaVersion, me->min_nova_version);
      if (ver_incompatible) {
        SetWindowTextW(g->btn_update, (L"需 Nova " + w(me->min_nova_version)).c_str());
        EnableWindow(g->btn_update, FALSE);
      } else {
        SetWindowTextW(g->btn_update, (L"更新到 v" + w(me->version)).c_str());
        EnableWindow(g->btn_update, !g->busy_task ? TRUE : FALSE);
      }
      ShowWindow(g->btn_update, SW_SHOW);
    } else {
      ShowWindow(g->btn_update, SW_HIDE);
    }

    ShowWindow(g->btn_open_dir, SW_SHOW);
    EnableWindow(g->btn_open_dir, !p->dir.empty() ? TRUE : FALSE);

    const std::string hp = !p->homepage.empty() ? p->homepage : (me ? me->homepage : "");
    ShowWindow(g->btn_homepage, SW_SHOW);
    EnableWindow(g->btn_homepage, is_http_url(hp) ? TRUE : FALSE);

    if (!p->builtin) {
      ShowWindow(g->btn_uninstall, SW_SHOW);
      EnableWindow(g->btn_uninstall, !g->busy_task ? TRUE : FALSE);
    } else {
      ShowWindow(g->btn_uninstall, SW_HIDE);
    }

    rebuild_setting_ctrls(p);

    const std::string& rdoc = !p->readme.empty() ? p->readme : (me ? me->readme : "");
    if (rdoc.empty()) {
      SetWindowTextW(g->readme_edit, L"该插件未提供说明文档（README.md）。");
    } else {
      SetWindowTextW(g->readme_edit, normalize_crlf(rdoc).c_str());
    }
    layout();
    return;
  }

  // 「插件市场」模式
  clear_setting_ctrls();
  const nm::MarketEntry* e = selected_market();
  if (!e) {
    SetWindowTextW(g->title_lbl, L"Nova 插件市场");
    if (g->fetching_market) {
      g->desc_text = L"正在连接插件市场同步最新插件列表，请稍候…";
    } else if (!g->market_loaded) {
      g->desc_text = L"尚未加载市场索引，请点击右上角「刷新市场」或检查「源设置…」。";
    } else {
      g->desc_text = L"没有匹配的插件，请尝试调整分类或搜索关键词。";
    }
    g->meta_text.clear();
    g->problems_text.clear();
    SetWindowTextW(g->desc_lbl, g->desc_text.c_str());
    SetWindowTextW(g->meta_lbl, L"");
    SetWindowTextW(g->problems_lbl, L"");

    SetWindowTextW(g->btn_primary, L"一键安装");
    ShowWindow(g->btn_primary, SW_SHOW);
    EnableWindow(g->btn_primary, FALSE);
    ShowWindow(g->btn_update, SW_HIDE);
    ShowWindow(g->btn_open_dir, SW_HIDE);
    ShowWindow(g->btn_homepage, SW_SHOW);
    EnableWindow(g->btn_homepage, FALSE);
    ShowWindow(g->btn_uninstall, SW_HIDE);
    SetWindowTextW(g->readme_edit, L"在左侧选择一个市场插件以查看详细介绍与安装信息。");
    layout();
    return;
  }

  const np::Plugin* inst = find_installed_plugin(e->id);
  SetWindowTextW(g->title_lbl, w(e->name).c_str());
  g->desc_text = w(e->description);
  SetWindowTextW(g->desc_lbl, g->desc_text.c_str());

  std::wstring meta = L"版本：v" + (e->version.empty() ? L"—" : w(e->version)) +
                      L" · 类型：" + w(e->type_name()) +
                      L" · 作者：" + (e->author.empty() ? L"未知" : w(e->author)) +
                      L" · 许可：" + (e->license.empty() ? L"未注明" : w(e->license)) +
                      L" · ID：" + w(e->id);
  meta += L"\n包体积：" + format_size(e->size);
  if (!e->min_nova_version.empty())
    meta += L" · 最低要求：Nova " + w(e->min_nova_version);
  if (inst && !inst->version.empty())
    meta += L" · 本地已装：v" + w(inst->version);
  if (!e->sha256.empty())
    meta += L"\nSHA-256：" + w(e->sha256);
  g->meta_text = meta;
  SetWindowTextW(g->meta_lbl, g->meta_text.c_str());

  g->problems_text.clear();
  SetWindowTextW(g->problems_lbl, L"");

  ShowWindow(g->btn_primary, SW_SHOW);
  const bool incompatible =
      !e->min_nova_version.empty() && nm::version_less(np::kNovaVersion, e->min_nova_version);
  if (incompatible) {
    SetWindowTextW(g->btn_primary, (L"需 Nova " + w(e->min_nova_version)).c_str());
    EnableWindow(g->btn_primary, FALSE);
  } else if (inst) {
    const bool can_update =
        !e->version.empty() && (inst->version.empty() ? !inst->builtin : nm::version_less(inst->version, e->version));
    if (can_update) {
      SetWindowTextW(g->btn_primary, (L"更新到 v" + w(e->version)).c_str());
      EnableWindow(g->btn_primary, !g->busy_task ? TRUE : FALSE);
    } else {
      SetWindowTextW(g->btn_primary, L"已安装 · 查看设置");
      EnableWindow(g->btn_primary, TRUE);
    }
  } else {
    SetWindowTextW(g->btn_primary, L"一键安装");
    EnableWindow(g->btn_primary, !g->busy_task ? TRUE : FALSE);
  }

  ShowWindow(g->btn_update, SW_HIDE);
  ShowWindow(g->btn_open_dir, SW_HIDE);
  ShowWindow(g->btn_uninstall, SW_HIDE);
  ShowWindow(g->btn_homepage, SW_SHOW);
  EnableWindow(g->btn_homepage, is_http_url(e->homepage) ? TRUE : FALSE);

  if (e->readme.empty()) {
    SetWindowTextW(g->readme_edit, normalize_crlf(e->description).c_str());
  } else {
    SetWindowTextW(g->readme_edit, normalize_crlf(e->readme).c_str());
  }
  layout();
}

void populate_list(const std::string& preferred_id = "") {
  if (!g || !g->list_box)
    return;

  std::string keep_id = preferred_id;
  if (keep_id.empty()) {
    if (g->mode == ViewMode::kInstalled) {
      if (const np::Plugin* p = selected_installed())
        keep_id = p->id;
    } else {
      if (const nm::MarketEntry* e = selected_market())
        keep_id = e->id;
    }
  }

  const std::string cat = current_category_filter();
  const std::wstring q = current_query_lower();

  SendMessageW(g->list_box, WM_SETREDRAW, FALSE, 0);
  SendMessageW(g->list_box, LB_RESETCONTENT, 0, 0);

  HDC dc = GetDC(g->list_box);
  HGDIOBJ old_font = SelectObject(dc, g->font);
  int max_extent = 0;
  int select_row = -1;

  auto measure_item = [&](const std::wstring& txt) {
    SIZE sz = {};
    if (GetTextExtentPoint32W(dc, txt.c_str(), static_cast<int>(txt.size()), &sz)) {
      if (sz.cx + g->px(24) > max_extent)
        max_extent = sz.cx + g->px(24);
    }
  };

  if (g->mode == ViewMode::kInstalled) {
    for (size_t i = 0; i < g->plugins.size(); ++i) {
      const auto& p = g->plugins[i];
      if (!matches_installed_filter(p, cat, q))
        continue;
      const std::wstring text = installed_list_label(p);
      measure_item(text);
      const int row = static_cast<int>(SendMessageW(g->list_box, LB_ADDSTRING, 0, (LPARAM)text.c_str()));
      if (row >= 0) {
        SendMessageW(g->list_box, LB_SETITEMDATA, row, static_cast<LPARAM>(i));
        if (p.id == keep_id && select_row < 0)
          select_row = row;
      }
    }
  } else {
    for (size_t i = 0; i < g->registry.plugins.size(); ++i) {
      const auto& e = g->registry.plugins[i];
      if (!matches_market_filter(e, cat, q))
        continue;
      const std::wstring text = market_list_label(e);
      measure_item(text);
      const int row = static_cast<int>(SendMessageW(g->list_box, LB_ADDSTRING, 0, (LPARAM)text.c_str()));
      if (row >= 0) {
        SendMessageW(g->list_box, LB_SETITEMDATA, row, static_cast<LPARAM>(i));
        if (e.id == keep_id && select_row < 0)
          select_row = row;
      }
    }
  }

  SelectObject(dc, old_font);
  ReleaseDC(g->list_box, dc);

  SendMessageW(g->list_box, LB_SETHORIZONTALEXTENT, max_extent, 0);
  const int total_rows = static_cast<int>(SendMessageW(g->list_box, LB_GETCOUNT, 0, 0));
  if (select_row < 0 && total_rows > 0)
    select_row = 0;
  if (select_row >= 0)
    SendMessageW(g->list_box, LB_SETCURSEL, select_row, 0);

  SendMessageW(g->list_box, WM_SETREDRAW, TRUE, 0);
  InvalidateRect(g->list_box, NULL, TRUE);
  update_details();
}

void refresh_installed_data(const std::string& preferred_id = "") {
  g->last_plugins_gen = nova::plugins_gen();
  g->plugins = nova_store::scan();
  populate_list(preferred_id);
}

void switch_mode(ViewMode target, const std::string& preferred_id = "") {
  g->mode = target;
  Button_SetCheck(g->mode_installed_btn,
                  target == ViewMode::kInstalled ? BST_CHECKED : BST_UNCHECKED);
  Button_SetCheck(g->mode_market_btn,
                  target == ViewMode::kMarket ? BST_CHECKED : BST_UNCHECKED);
  populate_list(preferred_id);
}

// MARK: - 异步市场拉取、下载安装与本地包导入

void start_fetch_registry() {
  if (!g || g->fetching_market)
    return;
  g->fetching_market = true;
  sync_toolbar_busy_state();
  set_status(L"正在从插件市场同步索引…", false);
  if (g->mode == ViewMode::kMarket && !g->market_loaded)
    update_details();

  if (g->fetch_worker.joinable())
    g->fetch_worker.join();
  HWND hwnd = g->hwnd;
  g->fetch_worker = std::thread([hwnd] {
    auto* outcome = new nm::FetchRegistryOutcome(nm::FetchRegistry());
    if (!PostMessageW(hwnd, WM_NOVA_MARKET_FETCHED, 0, reinterpret_cast<LPARAM>(outcome)))
      delete outcome;
  });
}

void finish_fetch_registry(nm::FetchRegistryOutcome* raw) {
  std::unique_ptr<nm::FetchRegistryOutcome> r(raw);
  if (g->fetch_worker.joinable())
    g->fetch_worker.join();
  g->fetching_market = false;
  sync_toolbar_busy_state();

  if (!r->ok) {
    set_status(r->error, true);
    update_details();
    return;
  }

  g->registry = std::move(r->registry);
  g->succeeded_base = r->succeeded_base;
  g->market_loaded = true;

  std::wstring msg = L"已同步插件市场（共 " + std::to_wstring(g->registry.plugins.size()) + L" 款插件";
  if (!g->registry.updated_at.empty())
    msg += L"，更新于 " + w(g->registry.updated_at);
  msg += L"）。";
  if (!g->busy_task)
    set_status(msg, false);

  populate_list();
}

bool confirm_model_risk(const std::string& name,
                        const std::string& author,
                        const std::string& license,
                        int64_t size_bytes) {
  const std::wstring text =
      L"这个语言模型将由输入法引擎直接加载运行，请确认它来自你信任的来源。\n\n"
      L"· 来源不明的模型文件可能存在安全风险。\n"
      L"· 模型体积越大，占用内存越多，推理耗时也可能增加。\n"
      L"· 安装后默认处于停用状态，可在「已安装」页面随时启用或停用。\n\n"
      L"名称：" + (name.empty() ? L"未命名" : w(name)) +
      L"　作者：" + (author.empty() ? L"未知" : w(author)) +
      L"　许可：" + (license.empty() ? L"未注明" : w(license)) +
      L"　大小：" + format_size(size_bytes) +
      L"\n\n是否继续下载/导入该模型插件？";
  return MessageBoxW(g->hwnd, text.c_str(), L"确认语言模型插件",
                     MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES;
}

void start_market_install(const nm::MarketEntry& entry) {
  if (!g)
    return;
  if (g->busy_task) {
    set_status(L"当前有安装或导入任务正在进行，请稍候。", true);
    return;
  }
  if (entry.type == "model") {
    if (!confirm_model_risk(entry.name, entry.author, entry.license, entry.size))
      return;
  }

  g->busy_task = true;
  sync_toolbar_busy_state();
  update_details();
  set_status(L"准备下载「" + w(entry.name) + L"」…", false);

  if (g->task_worker.joinable())
    g->task_worker.join();
  HWND hwnd = g->hwnd;
  const nm::MarketEntry copy = entry;
  const std::string base = g->succeeded_base;
  g->task_worker = std::thread([hwnd, copy, base] {
    auto* outcome = new nm::InstallOutcome(nm::DownloadAndInstall(
        copy, base,
        [hwnd](uint64_t, uint64_t, const std::wstring& txt) {
          auto* heap_txt = new std::wstring(txt);
          if (!PostMessageW(hwnd, WM_NOVA_TASK_PROGRESS, 0, reinterpret_cast<LPARAM>(heap_txt)))
            delete heap_txt;
        }));
    if (!PostMessageW(hwnd, WM_NOVA_MARKET_INSTALLED, 0, reinterpret_cast<LPARAM>(outcome)))
      delete outcome;
  });
}

void finish_market_install(nm::InstallOutcome* raw) {
  std::unique_ptr<nm::InstallOutcome> r(raw);
  if (g->task_worker.joinable())
    g->task_worker.join();
  g->busy_task = false;
  sync_toolbar_busy_state();

  set_status(r->message, !r->ok);
  if (!r->ok) {
    update_details();
    return;
  }
  const std::string keep = (g->mode == ViewMode::kInstalled) ? r->installed_id : "";
  refresh_installed_data(keep);
}

void run_local_import_worker(const std::wstring& path) {
  if (g->task_worker.joinable())
    g->task_worker.join();
  HWND hwnd = g->hwnd;
  g->task_worker = std::thread([hwnd, path] {
    auto* outcome = new nova_store::ImportOutcome(
        nova_store::import_plugin(fs::path(path)));
    if (!PostMessageW(hwnd, WM_NOVA_LOCAL_IMPORTED, 0, reinterpret_cast<LPARAM>(outcome)))
      delete outcome;
  });
}

void start_local_import(const std::wstring& path) {
  if (!g || path.empty())
    return;
  if (g->busy_task) {
    set_status(L"当前有下载或导入任务正在进行，请稍候。", true);
    return;
  }
  g->busy_task = true;
  sync_toolbar_busy_state();
  update_details();
  set_status(L"正在校验本地插件包…", false);

  if (g->task_worker.joinable())
    g->task_worker.join();
  HWND hwnd = g->hwnd;
  g->task_worker = std::thread([hwnd, path] {
    const auto preview = nova_store::inspect_plugin(fs::path(path));
    if (preview.is_model) {
      auto* req = new LocalModelConfirm{path, preview};
      if (!PostMessageW(hwnd, WM_NOVA_MODEL_CONFIRM, 0, reinterpret_cast<LPARAM>(req)))
        delete req;
      return;
    }
    auto* outcome = new nova_store::ImportOutcome(
        nova_store::import_plugin(fs::path(path)));
    if (!PostMessageW(hwnd, WM_NOVA_LOCAL_IMPORTED, 0, reinterpret_cast<LPARAM>(outcome)))
      delete outcome;
  });
}

void handle_local_model_confirm(LocalModelConfirm* raw) {
  std::unique_ptr<LocalModelConfirm> req(raw);
  if (g->task_worker.joinable())
    g->task_worker.join();

  const auto& p = req->preview;
  if (!confirm_model_risk(p.name, p.author, p.license, p.model_size_bytes)) {
    g->busy_task = false;
    sync_toolbar_busy_state();
    update_details();
    set_status(L"已取消导入语言模型插件。", false);
    return;
  }
  set_status(L"正在校验并导入语言模型插件…", false);
  run_local_import_worker(req->path);
}

void finish_local_import(nova_store::ImportOutcome* raw) {
  std::unique_ptr<nova_store::ImportOutcome> r(raw);
  if (g->task_worker.joinable())
    g->task_worker.join();
  g->busy_task = false;
  sync_toolbar_busy_state();

  std::wstring msg = r->message;
  if (r->ok && r->plugin.type == "aux" && u8tow(r->plugin.id) == nova::aux() &&
      u8tow(r->plugin.id) != nova::kNativeAux) {
    msg += L"\n当前正在使用该辅助码，请在「Nova 星语 设置 → 高级 → 重新加载设置」更新词库。";
  }
  set_status(msg, !r->ok);
  if (!r->ok) {
    update_details();
    return;
  }
  notify_server();
  // 确保过滤条件不会把刚导入的插件筛掉
  ComboBox_SetCurSel(g->category_combo, 0);
  SetWindowTextW(g->search_edit, L"");
  g->last_plugins_gen = nova::plugins_gen();
  g->plugins = nova_store::scan();
  switch_mode(ViewMode::kInstalled, r->plugin.id);
}

void choose_local_file() {
  wchar_t file[MAX_PATH * 4] = {};
  OPENFILENAMEW ofn = {sizeof(ofn)};
  ofn.hwndOwner = g->hwnd;
  ofn.lpstrFilter =
      L"Nova 插件包（*.novaplugin;*.zip;manifest.yaml）\0"
      L"*.novaplugin;*.zip;manifest.yaml\0所有文件（*.*）\0*.*\0";
  ofn.lpstrFile = file;
  ofn.nMaxFile = static_cast<DWORD>(std::size(file));
  ofn.lpstrTitle = L"导入本地 Nova 插件包";
  ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER;
  if (GetOpenFileNameW(&ofn))
    start_local_import(file);
}

// MARK: - 已安装插件开关与卸载动作

void toggle_selected_installed() {
  const np::Plugin* sel = selected_installed();
  if (!sel || !sel->usable() || g->busy_task)
    return;
  const np::Plugin p = *sel;
  if (nova_store::in_use(p, g->plugins, "")) {
    set_status(L"「" + w(p.name) + L"」当前正在使用，请先在设置页切换其他方案后再停用。", true);
    return;
  }
  const bool next_on = !nova_store::is_enabled(p);
  if (!nova_store::set_enabled(p, next_on, g->plugins)) {
    set_status(L"切换插件状态失败。", true);
    return;
  }
  g->last_plugins_gen = nova::plugins_gen();
  notify_server();
  populate_list(p.id);

  if (p.type == "model") {
    set_status(next_on ? (L"已启用语言模型「" + w(p.name) + L"」，立即生效。")
                       : (L"已停用语言模型「" + w(p.name) + L"」，已切回默认模型。"),
               false);
  } else if (p.type == "shuangpin" || p.type == "table" || p.type == "aux") {
    set_status((next_on ? L"已启用「" : L"已停用「") + w(p.name) + L"」" +
                   (next_on ? L"，可在「Nova 星语 设置 → 输入方式」中选用。"
                            : L"，已从「输入方式」候选中隐藏。"),
               false);
  } else {
    set_status((next_on ? L"已启用「" : L"已停用「") + w(p.name) + L"」，立即生效。", false);
  }
}

void uninstall_selected() {
  const np::Plugin* sel = selected_installed();
  if (!sel || sel->builtin || g->busy_task)
    return;
  const np::Plugin p = *sel;
  const std::wstring hint =
      p.overrides
          ? L"卸载后将自动恢复同名的内置方案。"
          : (p.type == "model"
                 ? L"若该语言模型正在启用，卸载后将自动切回默认语言模型。"
                 : L"若当前正在使用该方案，卸载后将切回自然码双拼。");
  const std::wstring ask = L"确定卸载插件「" + w(p.name) + L"」吗？\n\n" + hint;
  if (MessageBoxW(g->hwnd, ask.c_str(), L"卸载插件",
                  MB_OKCANCEL | MB_ICONWARNING | MB_DEFBUTTON2) != IDOK) {
    return;
  }

  const std::string layout_before = wtou8(nova::layout());
  std::wstring msg;
  const bool ok = nova_store::delete_plugin(p, &msg);
  set_status(msg, !ok);
  if (!ok)
    return;

  refresh_installed_data();
  if ((p.type == "shuangpin" || p.type == "table") && layout_before == p.id &&
      !nova_store::find(g->plugins, p.id, p.type)) {
    nova::set_layout(L"zrm");
  }
  notify_server();
}

void jump_to_installed_plugin(const std::string& plugin_id) {
  ComboBox_SetCurSel(g->category_combo, 0);
  SetWindowTextW(g->search_edit, L"");
  switch_mode(ViewMode::kInstalled, plugin_id);
}

// MARK: - 模态「源设置…」对话框

struct SourceDlgState {
  HWND hwnd = NULL;
  HWND edit = NULL;
  bool accepted = false;
  std::wstring result_url;
};

LRESULT CALLBACK source_dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  auto* st = reinterpret_cast<SourceDlgState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  switch (msg) {
    case WM_NCCREATE: {
      const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lp);
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
      return TRUE;
    }
    case WM_COMMAND: {
      if (!st)
        break;
      const int id = LOWORD(wp);
      if (HIWORD(wp) != BN_CLICKED)
        break;
      if (id == IDC_SRC_RESET) {
        SetWindowTextW(st->edit, L"");
        SetFocus(st->edit);
        return 0;
      }
      if (id == IDOK) {
        const int len = GetWindowTextLengthW(st->edit);
        std::wstring val;
        if (len > 0) {
          val.resize(len + 1, L'\0');
          GetWindowTextW(st->edit, val.data(), len + 1);
          val.resize(wcsnlen(val.c_str(), val.size()));
        }
        const std::string u8 = np::trim(wtou8(val));
        if (!u8.empty() && !is_http_url(u8)) {
          MessageBoxW(hwnd, L"自定义源地址须以 https:// 或 http:// 开头，或留空使用默认官方源。",
                      L"源设置", MB_OK | MB_ICONWARNING);
          return 0;
        }
        st->result_url = u8tow(u8);
        st->accepted = true;
        SendMessageW(hwnd, WM_CLOSE, 0, 0);
        return 0;
      }
      if (id == IDCANCEL) {
        SendMessageW(hwnd, WM_CLOSE, 0, 0);
        return 0;
      }
      break;
    }
    case WM_CLOSE: {
      HWND owner = GetWindow(hwnd, GW_OWNER);
      if (owner)
        EnableWindow(owner, TRUE);
      DestroyWindow(hwnd);
      return 0;
    }
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

void show_source_settings_dialog() {
  if (!g || !g->hwnd)
    return;

  HINSTANCE inst = GetModuleHandleW(NULL);
  static bool registered = false;
  if (!registered) {
    WNDCLASSEXW wc = {sizeof(wc)};
    wc.lpfnWndProc = source_dlg_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
    wc.lpszClassName = kSourceDlgClass;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_NOVA_PLUGINS));
    RegisterClassExW(&wc);
    registered = true;
  }

  SourceDlgState st;
  const std::wstring before = nm::custom_registry_url();

  const int w_px = g->px(480);
  const int h_px = g->px(210);
  RECT r = {0, 0, w_px, h_px};
  const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
  AdjustWindowRectEx(&r, style, FALSE, WS_EX_DLGMODALFRAME);
  const int win_w = r.right - r.left;
  const int win_h = r.bottom - r.top;

  RECT owner_rc = {};
  GetWindowRect(g->hwnd, &owner_rc);
  const int x = owner_rc.left + ((owner_rc.right - owner_rc.left) - win_w) / 2;
  const int y = owner_rc.top + ((owner_rc.bottom - owner_rc.top) - win_h) / 2;

  HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, kSourceDlgClass, L"插件市场源设置",
                             style, x, y, win_w, win_h, g->hwnd, NULL, inst, &st);
  if (!dlg)
    return;
  st.hwnd = dlg;

  auto add_c = [&](const wchar_t* cls, const wchar_t* txt, DWORD cstyle,
                   int cx, int cy, int cw, int ch, int id, HFONT f) {
    HWND c = CreateWindowExW(0, cls, txt, WS_CHILD | WS_VISIBLE | cstyle,
                             g->px(cx), g->px(cy), g->px(cw), g->px(ch),
                             dlg, (HMENU)(INT_PTR)id, inst, NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)f, TRUE);
    return c;
  };

  add_c(L"STATIC", L"自定义市场源地址（可选）：", SS_LEFT, 16, 14, 448, 20, 0, g->bold);
  add_c(L"STATIC",
        L"留空时默认依次自动尝试官方源（GitHub Raw → jsDelivr CDN → Fastly CDN）。\n"
        L"也可填写镜像仓库根地址或完整的 registry.json 地址：",
        SS_LEFT, 16, 38, 448, 38, 0, g->font);

  st.edit = add_c(L"EDIT", before.c_str(), ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP,
                  16, 84, 448, 26, IDC_SRC_EDIT, g->font);
  SendMessageW(st.edit, EM_SETCUEBANNER, TRUE,
               (LPARAM)L"https://raw.githubusercontent.com/nova-ime/nova-plugins/main");

  add_c(L"STATIC", L"注册表位置：HKCU\\Software\\Nova\\NovaPluginRegistryUrl",
        SS_LEFT, 16, 118, 448, 18, 0, g->font);

  add_c(L"BUTTON", L"恢复默认官方源", BS_PUSHBUTTON | WS_TABSTOP,
        16, 162, 128, 30, IDC_SRC_RESET, g->font);
  add_c(L"BUTTON", L"保存", BS_DEFPUSHBUTTON | WS_TABSTOP,
        284, 162, 86, 30, IDOK, g->font);
  add_c(L"BUTTON", L"取消", BS_PUSHBUTTON | WS_TABSTOP,
        378, 162, 86, 30, IDCANCEL, g->font);

  EnableWindow(g->hwnd, FALSE);
  ShowWindow(dlg, SW_SHOW);
  SetFocus(st.edit);

  MSG msg;
  while (IsWindow(dlg) && GetMessageW(&msg, NULL, 0, 0) > 0) {
    if (IsDialogMessageW(dlg, &msg))
      continue;
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  if (!IsWindow(dlg) && !IsWindowEnabled(g->hwnd))
    EnableWindow(g->hwnd, TRUE);
  SetForegroundWindow(g->hwnd);

  if (st.accepted && st.result_url != before) {
    nm::set_custom_registry_url(st.result_url);
    g->succeeded_base.clear();
    start_fetch_registry();
  }
}

// MARK: - 字体与主窗口创建

void recreate_fonts(int dpi) {
  if (g->font)
    DeleteObject(g->font);
  if (g->bold)
    DeleteObject(g->bold);
  if (g->title_font)
    DeleteObject(g->title_font);

  LOGFONTW lf = {};
  lf.lfHeight = -MulDiv(9, dpi, 72);
  lf.lfQuality = CLEARTYPE_QUALITY;
  wcscpy_s(lf.lfFaceName, L"Microsoft YaHei UI");
  g->font = CreateFontIndirectW(&lf);
  lf.lfWeight = FW_BOLD;
  g->bold = CreateFontIndirectW(&lf);
  lf.lfHeight = -MulDiv(12, dpi, 72);
  g->title_font = CreateFontIndirectW(&lf);
}

void apply_fonts_to_all() {
  if (!g)
    return;
  const HWND normal_ctrls[] = {
      g->mode_installed_btn, g->mode_market_btn, g->category_combo,
      g->search_edit, g->refresh_btn, g->source_btn, g->import_btn,
      g->list_box, g->desc_lbl, g->meta_lbl, g->problems_lbl,
      g->status_edit, g->btn_primary, g->btn_update, g->btn_open_dir,
      g->btn_homepage, g->btn_uninstall, g->readme_edit};
  for (HWND c : normal_ctrls) {
    if (c)
      SendMessageW(c, WM_SETFONT, (WPARAM)g->font, TRUE);
  }
  if (g->title_lbl)
    SendMessageW(g->title_lbl, WM_SETFONT, (WPARAM)g->title_font, TRUE);
  if (g->settings_hdr)
    SendMessageW(g->settings_hdr, WM_SETFONT, (WPARAM)g->bold, TRUE);
  for (auto& sc : g->setting_ctrls) {
    if (sc.label)
      SendMessageW(sc.label, WM_SETFONT, (WPARAM)g->font, TRUE);
    if (sc.control)
      SendMessageW(sc.control, WM_SETFONT, (WPARAM)g->font, TRUE);
    if (sc.value_lbl)
      SendMessageW(sc.value_lbl, WM_SETFONT, (WPARAM)g->font, TRUE);
    if (sc.hint_lbl)
      SendMessageW(sc.hint_lbl, WM_SETFONT, (WPARAM)g->font, TRUE);
  }
}

void build_controls() {
  g->mode_installed_btn = create_ctrl(
      L"BUTTON", L"已安装",
      BS_AUTORADIOBUTTON | BS_PUSHLIKE | WS_TABSTOP | WS_GROUP,
      IDC_MODE_INSTALLED);
  g->mode_market_btn = create_ctrl(
      L"BUTTON", L"插件市场",
      BS_AUTORADIOBUTTON | BS_PUSHLIKE | WS_TABSTOP,
      IDC_MODE_MARKET);
  Button_SetCheck(g->mode_installed_btn, BST_CHECKED);

  g->category_combo = create_ctrl(
      WC_COMBOBOXW, L"",
      CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP | WS_GROUP,
      IDC_CATEGORY);
  for (const auto& cat : kCategories)
    ComboBox_AddString(g->category_combo, cat.label);
  ComboBox_SetCurSel(g->category_combo, 0);

  g->search_edit = create_ctrl(
      L"EDIT", L"",
      ES_AUTOHSCROLL | WS_TABSTOP | WS_BORDER,
      IDC_SEARCH);
  SendMessageW(g->search_edit, EM_SETCUEBANNER, TRUE,
               (LPARAM)L"搜索插件名称、ID 或说明…");

  g->refresh_btn = create_ctrl(L"BUTTON", L"刷新市场",
                               BS_PUSHBUTTON | WS_TABSTOP, IDC_REFRESH_MARKET);
  g->source_btn = create_ctrl(L"BUTTON", L"源设置…",
                              BS_PUSHBUTTON | WS_TABSTOP, IDC_SOURCE_SETTINGS);
  g->import_btn = create_ctrl(L"BUTTON", L"导入本地包…",
                              BS_PUSHBUTTON | WS_TABSTOP, IDC_IMPORT_LOCAL);

  g->list_box = create_ctrl(
      L"LISTBOX", L"",
      LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_HSCROLL | WS_BORDER | WS_TABSTOP,
      IDC_LIST);

  g->title_lbl = create_ctrl(L"STATIC", L"Nova 插件中心",
                             SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS, 0, g->title_font);
  g->desc_lbl = create_ctrl(L"STATIC", L"", SS_LEFT | SS_NOPREFIX);
  g->meta_lbl = create_ctrl(L"STATIC", L"", SS_LEFT | SS_NOPREFIX);
  g->problems_lbl = create_ctrl(L"STATIC", L"", SS_LEFT | SS_NOPREFIX);

  g->btn_primary = create_ctrl(L"BUTTON", L"启用插件",
                               BS_PUSHBUTTON | WS_TABSTOP, IDC_BTN_PRIMARY);
  g->btn_update = create_ctrl(L"BUTTON", L"更新",
                              BS_PUSHBUTTON | WS_TABSTOP, IDC_BTN_UPDATE);
  ShowWindow(g->btn_update, SW_HIDE);
  g->btn_open_dir = create_ctrl(L"BUTTON", L"打开目录",
                                BS_PUSHBUTTON | WS_TABSTOP, IDC_BTN_OPEN_DIR);
  g->btn_homepage = create_ctrl(L"BUTTON", L"项目主页",
                                BS_PUSHBUTTON | WS_TABSTOP, IDC_BTN_HOMEPAGE);
  g->btn_uninstall = create_ctrl(L"BUTTON", L"卸载",
                                 BS_PUSHBUTTON | WS_TABSTOP, IDC_BTN_UNINSTALL);

  g->status_edit = create_ctrl(
      L"EDIT", L"准备就绪。支持拖放 .novaplugin 文件直接导入。",
      ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL | WS_BORDER,
      IDC_STATUS);

  g->settings_hdr = create_ctrl(L"STATIC", L"插件设置",
                                SS_LEFT | SS_NOPREFIX, 0, g->bold);
  ShowWindow(g->settings_hdr, SW_HIDE);

  g->readme_edit = create_ctrl(
      L"EDIT", L"",
      ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL | WS_BORDER | WS_TABSTOP,
      IDC_README);

  DragAcceptFiles(g->hwnd, TRUE);
  refresh_installed_data();
}

LRESULT CALLBACK main_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_GETMINMAXINFO: {
      if (g) {
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
        RECT r = {0, 0, g->px(780), g->px(500)};
        AdjustWindowRectEx(&r, WS_OVERLAPPEDWINDOW, FALSE, 0);
        mmi->ptMinTrackSize.x = r.right - r.left;
        mmi->ptMinTrackSize.y = r.bottom - r.top;
      }
      return 0;
    }
    case WM_DPICHANGED: {
      if (g) {
        g->dpi = HIWORD(wp);
        recreate_fonts(g->dpi);
        apply_fonts_to_all();
        const RECT* suggested = reinterpret_cast<const RECT*>(lp);
        if (suggested) {
          SetWindowPos(hwnd, NULL, suggested->left, suggested->top,
                       suggested->right - suggested->left,
                       suggested->bottom - suggested->top,
                       SWP_NOZORDER | SWP_NOACTIVATE);
        }
        layout();
      }
      return 0;
    }
    case WM_ACTIVATE: {
      if (LOWORD(wp) != WA_INACTIVE && g && !g->busy_task &&
          nova::plugins_gen() != g->last_plugins_gen) {
        refresh_installed_data();
      }
      break;
    }
    case WM_SIZE:
      layout();
      return 0;
    case WM_DROPFILES: {
      HDROP drop = reinterpret_cast<HDROP>(wp);
      wchar_t file[MAX_PATH * 4] = {};
      if (DragQueryFileW(drop, 0, file, static_cast<UINT>(std::size(file))) > 0)
        start_local_import(file);
      DragFinish(drop);
      return 0;
    }
    case WM_HSCROLL: {
      if (g && lp && !g->settings_plugin_id.empty()) {
        HWND src = reinterpret_cast<HWND>(lp);
        for (auto& sc : g->setting_ctrls) {
          if (sc.control == src && sc.spec.type == "slider") {
            const int pos = static_cast<int>(SendMessageW(src, TBM_GETPOS, 0, 0));
            const double val = static_cast<double>(pos) / sc.slider_scale;
            const std::string formatted = format_slider_val(sc.spec, val);
            std::wstring vtext = w(formatted);
            if (!sc.spec.unit.empty())
              vtext += L" " + w(sc.spec.unit);
            if (sc.value_lbl)
              SetWindowTextW(sc.value_lbl, vtext.c_str());
            const bool done = LOWORD(wp) != TB_THUMBTRACK;
            save_single_setting(g->settings_plugin_id, sc.spec.key, formatted, done);
            return 0;
          }
        }
      }
      break;
    }
    case WM_COMMAND: {
      if (!g)
        break;
      const int id = LOWORD(wp);
      const int code = HIWORD(wp);

      if (id == IDC_SEARCH && code == EN_CHANGE) {
        populate_list();
        return 0;
      }
      if (id == IDC_CATEGORY && code == CBN_SELCHANGE) {
        populate_list();
        return 0;
      }
      if (id == IDC_LIST && code == LBN_SELCHANGE) {
        update_details();
        return 0;
      }
      if (id >= IDC_SETTING_BASE &&
          id < IDC_SETTING_BASE + static_cast<int>(g->setting_ctrls.size()) &&
          !g->settings_plugin_id.empty()) {
        auto& sc = g->setting_ctrls[id - IDC_SETTING_BASE];
        if (sc.spec.type == "bool" && code == BN_CLICKED) {
          const bool on = Button_GetCheck(sc.control) == BST_CHECKED;
          save_single_setting(g->settings_plugin_id, sc.spec.key, on ? "true" : "false", true);
          return 0;
        }
        if (sc.spec.type == "select" && code == CBN_SELCHANGE) {
          const int sel = static_cast<int>(SendMessageW(sc.control, CB_GETCURSEL, 0, 0));
          if (sel >= 0 && static_cast<size_t>(sel) < sc.spec.options.size()) {
            save_single_setting(g->settings_plugin_id, sc.spec.key,
                                sc.spec.options[sel].value, true);
          }
          return 0;
        }
      }

      if (code != BN_CLICKED)
        break;

      if (id == IDC_MODE_INSTALLED) {
        if (g->mode != ViewMode::kInstalled)
          switch_mode(ViewMode::kInstalled);
      } else if (id == IDC_MODE_MARKET) {
        if (g->mode != ViewMode::kMarket) {
          switch_mode(ViewMode::kMarket);
          if (!g->market_loaded && !g->fetching_market)
            start_fetch_registry();
        }
      } else if (id == IDC_REFRESH_MARKET) {
        start_fetch_registry();
      } else if (id == IDC_SOURCE_SETTINGS) {
        show_source_settings_dialog();
      } else if (id == IDC_IMPORT_LOCAL) {
        choose_local_file();
      } else if (id == IDC_BTN_PRIMARY) {
        if (g->mode == ViewMode::kInstalled) {
          toggle_selected_installed();
        } else if (const nm::MarketEntry* e = selected_market()) {
          const np::Plugin* inst = find_installed_plugin(e->id);
          const bool can_update =
              inst && !e->version.empty() &&
              (inst->version.empty() ? !inst->builtin : nm::version_less(inst->version, e->version));
          if (inst && !can_update) {
            jump_to_installed_plugin(e->id);
          } else {
            start_market_install(*e);
          }
        }
      } else if (id == IDC_BTN_UPDATE) {
        if (const np::Plugin* p = selected_installed()) {
          if (const nm::MarketEntry* me = find_market_entry(p->id))
            start_market_install(*me);
        }
      } else if (id == IDC_BTN_OPEN_DIR) {
        if (const np::Plugin* p = selected_installed()) {
          if (!p->dir.empty()) {
            ShellExecuteW(NULL, L"open", p->dir.c_str(), NULL, NULL, SW_SHOWNORMAL);
          }
        }
      } else if (id == IDC_BTN_HOMEPAGE) {
        std::string hp;
        if (g->mode == ViewMode::kInstalled) {
          if (const np::Plugin* p = selected_installed()) {
            hp = p->homepage;
            if (hp.empty()) {
              if (const nm::MarketEntry* me = find_market_entry(p->id))
                hp = me->homepage;
            }
          }
        } else if (const nm::MarketEntry* e = selected_market()) {
          hp = e->homepage;
        }
        if (is_http_url(hp))
          ShellExecuteW(NULL, L"open", w(hp).c_str(), NULL, NULL, SW_SHOWNORMAL);
      } else if (id == IDC_BTN_UNINSTALL) {
        uninstall_selected();
      }
      return 0;
    }
    case WM_COPYDATA: {
      const auto* cds = reinterpret_cast<const COPYDATASTRUCT*>(lp);
      if (cds && cds->dwData == kCopyImportMagic && cds->lpData &&
          cds->cbData >= sizeof(wchar_t)) {
        const size_t max_chars = cds->cbData / sizeof(wchar_t);
        const auto* raw = static_cast<const wchar_t*>(cds->lpData);
        const std::wstring path(raw, wcsnlen(raw, max_chars));
        if (!path.empty())
          start_local_import(path);
        return TRUE;
      }
      break;
    }
    case WM_NOVA_MARKET_FETCHED:
      finish_fetch_registry(reinterpret_cast<nm::FetchRegistryOutcome*>(lp));
      return 0;
    case WM_NOVA_TASK_PROGRESS: {
      std::unique_ptr<std::wstring> txt(reinterpret_cast<std::wstring*>(lp));
      if (txt)
        set_status(*txt, false);
      return 0;
    }
    case WM_NOVA_MARKET_INSTALLED:
      finish_market_install(reinterpret_cast<nm::InstallOutcome*>(lp));
      return 0;
    case WM_NOVA_MODEL_CONFIRM:
      handle_local_model_confirm(reinterpret_cast<LocalModelConfirm*>(lp));
      return 0;
    case WM_NOVA_LOCAL_IMPORTED:
      finish_local_import(reinterpret_cast<nova_store::ImportOutcome*>(lp));
      return 0;
    case WM_CTLCOLORSTATIC: {
      HDC dc = reinterpret_cast<HDC>(wp);
      HWND ctrl = reinterpret_cast<HWND>(lp);
      if (g && ctrl == g->readme_edit) {
        SetBkColor(dc, GetSysColor(COLOR_WINDOW));
        SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
        return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
      }
      if (g && ctrl == g->status_edit) {
        SetBkColor(dc, GetSysColor(COLOR_WINDOW));
        SetTextColor(dc, g->status_is_error ? RGB(0xC0, 0x20, 0x20)
                                            : GetSysColor(COLOR_WINDOWTEXT));
        return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
      }
      SetBkMode(dc, TRANSPARENT);
      if (g && ctrl == g->problems_lbl)
        SetTextColor(dc, RGB(0xC0, 0x20, 0x20));
      else
        SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
      return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
    }
    case WM_CLOSE: {
      if (g && g->busy_task) {
        MessageBoxW(hwnd, L"正在下载或安装校验插件，请等待完成后再关闭窗口。",
                    L"Nova 插件中心", MB_OK | MB_ICONINFORMATION);
        return 0;
      }
      DestroyWindow(hwnd);
      return 0;
    }
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

HWND find_running_window() {
  for (int i = 0; i < 12; ++i) {
    HWND wnd = FindWindowW(kWindowClass, NULL);
    if (wnd)
      return wnd;
    Sleep(50);
  }
  return NULL;
}

void activate_window(HWND wnd) {
  if (!wnd)
    return;
  if (IsIconic(wnd))
    ShowWindow(wnd, SW_RESTORE);
  SetForegroundWindow(wnd);
}

bool forward_import_to_existing(const std::wstring& path) {
  HWND wnd = find_running_window();
  if (!wnd)
    return false;
  DWORD pid = 0;
  GetWindowThreadProcessId(wnd, &pid);
  AllowSetForegroundWindow(pid);
  COPYDATASTRUCT cds = {
      kCopyImportMagic,
      static_cast<DWORD>((path.size() + 1) * sizeof(wchar_t)),
      const_cast<wchar_t*>(path.c_str()),
  };
  DWORD_PTR res = 0;
  SendMessageTimeoutW(wnd, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&cds),
                      SMTO_ABORTIFHUNG, 5000, &res);
  activate_window(wnd);
  return res != 0;
}

}  // namespace

namespace nova_plugins_app {

int RunApp(const std::wstring& initial_import_path) {
  HANDLE mutex = CreateMutexW(NULL, TRUE, kMutexName);
  if (!mutex)
    return 1;
  if (GetLastError() == ERROR_ALREADY_EXISTS) {
    if (!initial_import_path.empty()) {
      forward_import_to_existing(initial_import_path);
    } else {
      activate_window(find_running_window());
    }
    CloseHandle(mutex);
    return 0;
  }

  INITCOMMONCONTROLSEX icc = {
      sizeof(icc),
      ICC_STANDARD_CLASSES | ICC_BAR_CLASSES | ICC_TAB_CLASSES | ICC_LISTVIEW_CLASSES,
  };
  InitCommonControlsEx(&icc);

  HINSTANCE inst = GetModuleHandleW(NULL);
  WNDCLASSEXW wc = {sizeof(wc)};
  wc.lpfnWndProc = main_wnd_proc;
  wc.hInstance = inst;
  wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
  wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
  wc.lpszClassName = kWindowClass;
  wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_NOVA_PLUGINS));
  wc.hIconSm = LoadIconW(inst, MAKEINTRESOURCEW(IDI_NOVA_PLUGINS));
  RegisterClassExW(&wc);

  auto app = std::make_unique<AppWindow>();
  g = app.get();
  {
    HDC sdc = GetDC(NULL);
    g->dpi = GetDeviceCaps(sdc, LOGPIXELSY);
    ReleaseDC(NULL, sdc);
  }
  recreate_fonts(g->dpi);

  RECT r = {0, 0, g->px(960), g->px(640)};
  const DWORD style = WS_OVERLAPPEDWINDOW;
  AdjustWindowRectEx(&r, style, FALSE, 0);
  g->hwnd = CreateWindowExW(0, kWindowClass, L"Nova 插件中心", style,
                            CW_USEDEFAULT, CW_USEDEFAULT,
                            r.right - r.left, r.bottom - r.top,
                            NULL, NULL, inst, NULL);
  if (!g->hwnd) {
    if (g->font)
      DeleteObject(g->font);
    if (g->bold)
      DeleteObject(g->bold);
    if (g->title_font)
      DeleteObject(g->title_font);
    g = nullptr;
    CloseHandle(mutex);
    return 1;
  }

  build_controls();
  ShowWindow(g->hwnd, SW_SHOW);
  SetForegroundWindow(g->hwnd);

  // 启动后自动后台拉取一次插件市场索引，方便检查更新与快速浏览市场
  start_fetch_registry();

  if (!initial_import_path.empty())
    start_local_import(initial_import_path);

  MSG msg;
  while (GetMessageW(&msg, NULL, 0, 0) > 0) {
    if (IsDialogMessageW(g->hwnd, &msg))
      continue;
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }

  if (g->fetch_worker.joinable())
    g->fetch_worker.join();
  if (g->task_worker.joinable())
    g->task_worker.join();
  if (g->font)
    DeleteObject(g->font);
  if (g->bold)
    DeleteObject(g->bold);
  if (g->title_font)
    DeleteObject(g->title_font);
  g = nullptr;
  CloseHandle(mutex);
  return 0;
}

}  // namespace nova_plugins_app
