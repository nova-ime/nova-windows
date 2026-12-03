#include "stdafx.h"
#include "NovaPluginsWindow.h"
#include "NovaPluginStore.h"
#include "resource.h"
#include <NovaOptions.h>
#include <WeaselIPC.h>
#include <WeaselUtility.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace np = nova_plugins;

namespace {

constexpr wchar_t kClass[] = L"NovaPluginsWindow";
constexpr wchar_t kMutex[] = L"NovaPluginsWindowExclusiveMutex";
constexpr UINT WM_NOVA_MODEL_CONFIRM = WM_APP + 1;  // lParam: ModelConfirmRequest*
constexpr UINT WM_NOVA_IMPORTED = WM_APP + 2;       // lParam: nova_store::ImportOutcome*
constexpr ULONG_PTR kCopyImport = 0x4E4F5641;       // WM_COPYDATA dwData：要导入的插件路径

enum : int {
  IDC_SEARCH = 3100,
  IDC_LIST = 3101,
  IDC_PLUGIN_IMPORT = 3102,
  IDC_OPEN_FOLDER = 3103,
  IDC_OPEN_HOMEPAGE = 3104,
  IDC_OPEN_PLUGIN_DIR = 3105,
  IDC_DELETE = 3106,
  IDC_README = 3107,
  IDC_STATUS = 3108,
  IDC_SETTING_BASE = 3200,
};

struct SettingCtrl {
  np::PluginSetting spec;
  HWND label = NULL;
  HWND control = NULL;
  HWND value_lbl = NULL;
  HWND hint_lbl = NULL;
  int slider_scale = 10;
};

struct ModelConfirmRequest {
  std::wstring path;
  nova_store::ImportPreview preview;
};

struct Window {
  HWND hwnd = NULL;
  HFONT font = NULL;
  HFONT bold = NULL;
  HFONT title_font = NULL;
  int dpi = 96;

  // 左侧面板
  HWND search = NULL;
  HWND list = NULL;
  HWND import_btn = NULL;
  HWND open_folder_btn = NULL;

  // 右侧详情面板
  HWND title = NULL;
  HWND desc = NULL;
  HWND meta = NULL;
  HWND problems = NULL;
  HWND open_homepage_btn = NULL;
  HWND open_plugin_dir_btn = NULL;
  HWND delete_btn = NULL;
  HWND settings_hdr = NULL;
  std::string settings_plugin_id;
  std::vector<SettingCtrl> setting_ctrls;
  HWND readme = NULL;
  HWND status = NULL;

  std::wstring desc_text;
  std::wstring meta_text;
  std::wstring problems_text;

  std::vector<np::Plugin> plugins;
  bool status_error = false;
  bool populating = false;
  bool importing = false;
  std::thread import_worker;

  int px(int dip) const { return MulDiv(dip, dpi, 96); }
};

Window* g = nullptr;

std::wstring w(const std::string& s) {
  return u8tow(s);
}

void notify_server() {
  weasel::Client client;
  if (client.Connect())
    client.TrayCommand(ID_NOVA_OPTIONS_CHANGED);
}

std::wstring format_mb(int64_t bytes) {
  if (bytes <= 0)
    return L"未知";
  wchar_t buf[64] = {0};
  const double mb = static_cast<double>(bytes) / (1024.0 * 1024.0);
  if (mb < 0.1)
    swprintf_s(buf, L"%.2f MB", mb);
  else
    swprintf_s(buf, L"%.1f MB", mb);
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

std::wstring to_lower_ascii(std::wstring s) {
  for (wchar_t& c : s) {
    if (c >= L'A' && c <= L'Z')
      c = wchar_t(c - L'A' + L'a');
  }
  return s;
}

bool contains_ci(const std::string& haystack_utf8, const std::wstring& needle_lower) {
  if (needle_lower.empty())
    return true;
  const std::wstring hay = to_lower_ascii(w(haystack_utf8));
  return hay.find(needle_lower) != std::wstring::npos;
}

bool matches_filter(const np::Plugin& p, const std::wstring& query_lower) {
  if (query_lower.empty())
    return true;
  return contains_ci(p.name, query_lower) ||
         contains_ci(p.id, query_lower) ||
         contains_ci(p.type, query_lower) ||
         contains_ci(p.type_name(), query_lower) ||
         contains_ci(p.description, query_lower) ||
         contains_ci(p.author, query_lower);
}

bool is_http_url(const std::string& url) {
  return np::starts_with(url, "http://") || np::starts_with(url, "https://");
}

HWND create_ctrl(const wchar_t* cls,
                 const wchar_t* text,
                 DWORD style,
                 int id = 0,
                 HFONT font = NULL,
                 DWORD ex_style = 0) {
  HWND c = CreateWindowExW(ex_style, cls, text, WS_CHILD | WS_VISIBLE | style,
                           0, 0, 0, 0, g->hwnd, (HMENU)(INT_PTR)id,
                           GetModuleHandle(NULL), NULL);
  SendMessageW(c, WM_SETFONT, (WPARAM)(font ? font : g->font), TRUE);
  return c;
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

void move_ctrl(HWND c, int x, int y, int width, int height) {
  SetWindowPos(c, NULL, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
}

void layout() {
  if (!g || !g->hwnd || !g->list)
    return;
  RECT rc = {};
  GetClientRect(g->hwnd, &rc);
  const int cw = rc.right - rc.left;
  const int ch = rc.bottom - rc.top;
  if (cw <= 0 || ch <= 0)
    return;

  const int m = g->px(12);
  const int gap = g->px(12);
  const int btn_h = g->px(28);
  const int search_h = g->px(26);
  const int left_w = (std::min)(g->px(330), (std::max)(g->px(240), cw / 2 - m));
  const int right_x = m + left_w + gap;
  const int right_w = (std::max)(g->px(200), cw - right_x - m);

  // 左侧面板：搜索框 + 列表 + 底部按钮
  move_ctrl(g->search, m, m, left_w, search_h);
  const int left_btn_y = ch - m - btn_h;
  const int list_y = m + search_h + g->px(8);
  const int list_h = (std::max)(g->px(100), left_btn_y - g->px(8) - list_y);
  move_ctrl(g->list, m, list_y, left_w, list_h);

  const int import_w = g->px(110);
  const int folder_w = g->px(136);
  move_ctrl(g->import_btn, m, left_btn_y, import_w, btn_h);
  move_ctrl(g->open_folder_btn, m + left_w - folder_w, left_btn_y, folder_w, btn_h);

  // 右侧面板：标题 + 描述 + 元信息 + 问题 + 操作按钮 + README + 状态栏
  HDC dc = GetDC(g->hwnd);
  int y = m;

  const int title_h = g->px(26);
  move_ctrl(g->title, right_x, y, right_w, title_h);
  y += title_h + g->px(4);

  if (!g->desc_text.empty()) {
    const int desc_h = (std::min)(g->px(56), measure_text_height(dc, g->font, g->desc_text, right_w));
    move_ctrl(g->desc, right_x, y, right_w, desc_h);
    ShowWindow(g->desc, SW_SHOW);
    y += desc_h + g->px(6);
  } else {
    ShowWindow(g->desc, SW_HIDE);
  }

  if (!g->meta_text.empty()) {
    const int meta_h = (std::min)(g->px(150), measure_text_height(dc, g->font, g->meta_text, right_w));
    move_ctrl(g->meta, right_x, y, right_w, meta_h);
    ShowWindow(g->meta, SW_SHOW);
    y += meta_h + g->px(8);
  } else {
    ShowWindow(g->meta, SW_HIDE);
  }

  if (!g->problems_text.empty()) {
    const int prob_h = (std::min)(g->px(96), measure_text_height(dc, g->font, g->problems_text, right_w));
    move_ctrl(g->problems, right_x, y, right_w, prob_h);
    ShowWindow(g->problems, SW_SHOW);
    y += prob_h + g->px(8);
  } else {
    ShowWindow(g->problems, SW_HIDE);
  }

  ReleaseDC(g->hwnd, dc);

  const int hp_w = g->px(92);
  const int dir_w = g->px(124);
  const int del_w = g->px(76);
  const int b_gap = g->px(8);
  move_ctrl(g->open_homepage_btn, right_x, y, hp_w, btn_h);
  move_ctrl(g->open_plugin_dir_btn, right_x + hp_w + b_gap, y, dir_w, btn_h);
  move_ctrl(g->delete_btn, right_x + hp_w + b_gap + dir_w + b_gap, y, del_w, btn_h);
  y += btn_h + g->px(10);

  if (!g->setting_ctrls.empty()) {
    HDC sdc = GetDC(g->hwnd);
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
        const int lbl_w = g->px(110);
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
        const int hh = (std::min)(g->px(42), measure_text_height(sdc, g->font, htxt, right_w - g->px(16)));
        move_ctrl(sc.hint_lbl, right_x + g->px(16), y, right_w - g->px(16), hh);
        y += hh + g->px(4);
      }
    }
    ReleaseDC(g->hwnd, sdc);
    y += g->px(4);
  } else if (g->settings_hdr) {
    ShowWindow(g->settings_hdr, SW_HIDE);
  }

  const int status_h = g->px(56);
  const int status_y = ch - m - status_h;
  const int readme_h = (std::max)(g->px(80), status_y - g->px(8) - y);
  move_ctrl(g->readme, right_x, y, right_w, readme_h);
  move_ctrl(g->status, right_x, status_y, right_w, status_h);

  InvalidateRect(g->hwnd, NULL, TRUE);
}

std::wstring plugin_state_label(const np::Plugin& p) {
  if (!p.usable())
    return L"不可用";
  if (nova_store::in_use(p, g->plugins, ""))
    return L"正在使用";
  if (nova_store::is_enabled(p))
    return L"已启用";
  return L"未启用";
}

const np::Plugin* selected_plugin() {
  if (!g || !g->list)
    return nullptr;
  const int i = ListView_GetNextItem(g->list, -1, LVNI_SELECTED);
  if (i < 0)
    return nullptr;
  LVITEMW item = {LVIF_PARAM};
  item.iItem = i;
  if (!ListView_GetItem(g->list, &item))
    return nullptr;
  const size_t index = (size_t)item.lParam;
  return index < g->plugins.size() ? &g->plugins[index] : nullptr;
}

void set_status(const std::wstring& text, bool error) {
  g->status_error = error;
  SetWindowTextW(g->status, normalize_crlf(wtou8(text)).c_str());
  InvalidateRect(g->status, NULL, TRUE);
}

void clear_setting_ctrls() {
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
  char buf[64] = {0};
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
  if (!p || !p->usable() || p->settings.empty()) {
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

void update_details() {
  const np::Plugin* p = selected_plugin();
  if (!p) {
    clear_setting_ctrls();
    SetWindowTextW(g->title, L"Nova 插件");
    g->desc_text = L"在左侧选择一个插件查看详情与说明文档。内置插件只能开关，不能删除。";
    g->meta_text.clear();
    g->problems_text.clear();
    SetWindowTextW(g->desc, g->desc_text.c_str());
    SetWindowTextW(g->meta, L"");
    SetWindowTextW(g->problems, L"");
    EnableWindow(g->open_homepage_btn, FALSE);
    EnableWindow(g->open_plugin_dir_btn, FALSE);
    EnableWindow(g->delete_btn, FALSE);
    SetWindowTextW(g->readme, L"请在左侧选择一个插件查看说明文档。");
    layout();
    return;
  }

  SetWindowTextW(g->title, w(p->name).c_str());
  g->desc_text = w(p->description);
  SetWindowTextW(g->desc, g->desc_text.c_str());

  const std::wstring origin =
      p->builtin ? L"内置" : (p->overrides ? L"已导入（替换内置）" : L"已导入");
  std::wstring meta = L"ID：" + w(p->id) + L"　类型：" + w(p->type_name());
  if (!p->version.empty())
    meta += L"　版本：" + w(p->version);
  meta += L"\n来源：" + origin;
  if (!p->source.empty())
    meta += L"（" + w(p->source) + L"）";
  meta += L"\n作者：" + (p->author.empty() ? L"未知" : w(p->author)) +
          L"　许可：" + (p->license.empty() ? L"未注明" : w(p->license));
  if (p->type == "model") {
    meta += L"\n模型架构：" + w(p->model_arch.empty() ? "gpt2" : p->model_arch) +
            L"　体积：" + format_mb(p->model_size_bytes);
    if (!p->model_eval.empty())
      meta += L"\n评测成绩：" + w(p->model_eval);
    if (!p->model_tau.empty() || !p->model_repick_tau.empty()) {
      meta += L"\n参数：";
      bool first = true;
      if (!p->model_tau.empty()) {
        meta += L"tau=" + w(p->model_tau);
        first = false;
      }
      if (!p->model_repick_tau.empty()) {
        if (!first)
          meta += L"　";
        meta += L"repick_tau=" + w(p->model_repick_tau);
      }
    }
  }
  if (p->usable() && nova_store::in_use(*p, g->plugins, ""))
    meta += L"\n正在使用，先在「输入方式」里换一个再关。";
  g->meta_text = meta;
  SetWindowTextW(g->meta, g->meta_text.c_str());

  g->problems_text = w(np::join(p->problems, "\n"));
  SetWindowTextW(g->problems, g->problems_text.c_str());

  EnableWindow(g->open_homepage_btn, is_http_url(p->homepage) ? TRUE : FALSE);
  EnableWindow(g->open_plugin_dir_btn, !p->dir.empty() ? TRUE : FALSE);
  EnableWindow(g->delete_btn, !p->builtin ? TRUE : FALSE);

  rebuild_setting_ctrls(p);

  if (p->readme.empty()) {
    SetWindowTextW(g->readme, L"该插件未提供说明文档（README.md）。");
  } else {
    SetWindowTextW(g->readme, normalize_crlf(p->readme).c_str());
  }
  layout();
}

std::wstring current_query_lower() {
  const int len = GetWindowTextLengthW(g->search);
  if (len <= 0)
    return L"";
  std::wstring buf(len + 1, L'\0');
  GetWindowTextW(g->search, buf.data(), len + 1);
  buf.resize(wcsnlen(buf.c_str(), buf.size()));
  // 去掉首尾空白
  size_t a = 0, b = buf.size();
  while (a < b && (buf[a] == L' ' || buf[a] == L'\t'))
    ++a;
  while (b > a && (buf[b - 1] == L' ' || buf[b - 1] == L'\t'))
    --b;
  return to_lower_ascii(buf.substr(a, b - a));
}

void sync_list_states() {
  g->populating = true;
  const int count = ListView_GetItemCount(g->list);
  for (int row = 0; row < count; ++row) {
    LVITEMW item = {LVIF_PARAM};
    item.iItem = row;
    if (!ListView_GetItem(g->list, &item))
      continue;
    const size_t idx = (size_t)item.lParam;
    if (idx >= g->plugins.size())
      continue;
    const auto& p = g->plugins[idx];
    const bool in_use = nova_store::in_use(p, g->plugins, "");
    const bool checked = p.usable() && (in_use || nova_store::is_enabled(p));
    ListView_SetCheckState(g->list, row, checked);
    const std::wstring state = plugin_state_label(p);
    ListView_SetItemText(g->list, row, 2, (LPWSTR)state.c_str());
  }
  g->populating = false;
}

void populate_list(const std::string& preferred_key = "") {
  std::string keep = preferred_key;
  if (keep.empty()) {
    if (const np::Plugin* p = selected_plugin())
      keep = p->key();
  }
  const std::wstring query = current_query_lower();

  g->populating = true;
  ListView_DeleteAllItems(g->list);
  int row = 0;
  int select = -1;
  for (size_t i = 0; i < g->plugins.size(); ++i) {
    const auto& p = g->plugins[i];
    if (!matches_filter(p, query))
      continue;
    const bool in_use = nova_store::in_use(p, g->plugins, "");
    const std::wstring name = w(p.name);
    LVITEMW item = {LVIF_TEXT | LVIF_PARAM};
    item.iItem = row;
    item.pszText = (LPWSTR)name.c_str();
    item.lParam = (LPARAM)i;
    const int at = ListView_InsertItem(g->list, &item);
    const std::wstring type = w(p.type_name());
    const std::wstring state = plugin_state_label(p);
    ListView_SetItemText(g->list, at, 1, (LPWSTR)type.c_str());
    ListView_SetItemText(g->list, at, 2, (LPWSTR)state.c_str());
    ListView_SetCheckState(g->list, at,
                           p.usable() && (in_use || nova_store::is_enabled(p)));
    if (p.key() == keep)
      select = at;
    ++row;
  }
  if (select < 0 && row > 0)
    select = 0;
  if (select >= 0) {
    ListView_SetItemState(g->list, select, LVIS_SELECTED | LVIS_FOCUSED,
                          LVIS_SELECTED | LVIS_FOCUSED);
    ListView_EnsureVisible(g->list, select, FALSE);
  }
  g->populating = false;
  update_details();
}

void refresh_plugins(const std::string& preferred_key = "") {
  g->plugins = nova_store::scan();
  populate_list(preferred_key);
}

// MARK: - 导入与删除

void run_import_worker(const std::wstring& path) {
  if (g->import_worker.joinable())
    g->import_worker.join();
  HWND hwnd = g->hwnd;
  g->import_worker = std::thread([hwnd, path] {
    auto* outcome = new nova_store::ImportOutcome(
        nova_store::import_plugin(std::filesystem::path(path)));
    if (!PostMessageW(hwnd, WM_NOVA_IMPORTED, 0, (LPARAM)outcome))
      delete outcome;
  });
}

void start_import(const std::wstring& path) {
  if (g->importing) {
    set_status(L"正在校验上一个插件，等它做完再导入。", true);
    return;
  }
  g->importing = true;
  EnableWindow(g->import_btn, FALSE);
  set_status(L"正在校验…", false);
  if (g->import_worker.joinable())
    g->import_worker.join();
  HWND hwnd = g->hwnd;
  g->import_worker = std::thread([hwnd, path] {
    const auto preview = nova_store::inspect_plugin(std::filesystem::path(path));
    if (preview.is_model) {
      auto* req = new ModelConfirmRequest{path, preview};
      if (!PostMessageW(hwnd, WM_NOVA_MODEL_CONFIRM, 0, (LPARAM)req))
        delete req;
      return;
    }
    auto* outcome = new nova_store::ImportOutcome(
        nova_store::import_plugin(std::filesystem::path(path)));
    if (!PostMessageW(hwnd, WM_NOVA_IMPORTED, 0, (LPARAM)outcome))
      delete outcome;
  });
}

void handle_model_confirm(ModelConfirmRequest* raw_req) {
  std::unique_ptr<ModelConfirmRequest> req(raw_req);
  if (g->import_worker.joinable())
    g->import_worker.join();

  const auto& p = req->preview;
  const std::wstring text =
      L"这个模型不是 Nova 官方提供的，请确认它来自你信任的来源。\n\n"
      L"· 模型文件由 Nova 直接读取并运行。来源不明的文件可能有安全风险。\n"
      L"· 模型越大，占用的内存越多，打字也可能变慢。Nova 不会替你限制。\n"
      L"· 模型的许可、效果和安全性，由模型作者和你自己负责，与 Nova 无关。\n"
      L"· 建议先用 nova-eval 跑分，和默认模型比较后再决定。\n\n"
      L"模型：" + (p.name.empty() ? L"未命名" : w(p.name)) +
      L"  作者：" + (p.author.empty() ? L"未知" : w(p.author)) +
      L"  许可：" + (p.license.empty() ? L"未注明" : w(p.license)) +
      L"  大小：" + format_mb(p.model_size_bytes) +
      L"\n\n是否了解上述风险并继续导入？";

  const int answer = MessageBoxW(
      g->hwnd, text.c_str(), L"导入第三方模型",
      MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
  if (answer != IDYES) {
    g->importing = false;
    EnableWindow(g->import_btn, TRUE);
    set_status(L"已取消导入模型。", false);
    return;
  }

  set_status(L"正在校验并导入模型…", false);
  run_import_worker(req->path);
}

void finish_import(nova_store::ImportOutcome* outcome) {
  std::unique_ptr<nova_store::ImportOutcome> r(outcome);
  if (g->import_worker.joinable())
    g->import_worker.join();
  g->importing = false;
  EnableWindow(g->import_btn, TRUE);
  std::wstring msg = r->message;
  if (r->ok && r->plugin.type == "aux" && u8tow(r->plugin.id) == nova::aux() &&
      u8tow(r->plugin.id) != nova::kNativeAux) {
    msg += L"\n当前正在使用该辅助码，请在「设置 → 输入方式」或重新加载设置以更新词库。";
  }
  set_status(msg, !r->ok);
  if (!r->ok)
    return;
  refresh_plugins(r->plugin.key());
  notify_server();
}

void choose_import() {
  wchar_t file[MAX_PATH * 4] = {0};
  OPENFILENAMEW ofn = {sizeof(ofn)};
  ofn.hwndOwner = g->hwnd;
  ofn.lpstrFilter =
      L"Nova 插件（*.novaplugin、*.zip，或解开的文件夹里的 manifest.yaml）\0"
      L"*.novaplugin;*.zip;manifest.yaml\0所有文件\0*.*\0";
  ofn.lpstrFile = file;
  ofn.nMaxFile = (DWORD)std::size(file);
  ofn.lpstrTitle = L"导入插件";
  ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER;
  if (GetOpenFileNameW(&ofn))
    start_import(file);
}

void delete_selected() {
  const np::Plugin* sel = selected_plugin();
  if (!sel || sel->builtin)
    return;
  const np::Plugin p = *sel;
  const std::wstring hint =
      p.overrides
          ? L"删除后回到内置的同名方案。"
          : (p.type == "model"
                 ? L"如果正在启用该模型，删除后将切回默认语言模型。"
                 : L"正在用它的话，会换回自然码。");
  const std::wstring question = L"删除插件「" + w(p.name) + L"」？\n\n" + hint;
  if (MessageBoxW(g->hwnd, question.c_str(), L"Nova 插件",
                  MB_OKCANCEL | MB_ICONWARNING | MB_DEFBUTTON2) != IDOK)
    return;

  const std::string layout_before = wtou8(nova::layout());
  std::wstring message;
  const bool ok = nova_store::delete_plugin(p, &message);
  set_status(message, !ok);
  if (!ok)
    return;
  refresh_plugins();
  if ((p.type == "shuangpin" || p.type == "table") && layout_before == p.id &&
      !nova_store::find(g->plugins, p.id, p.type)) {
    nova::set_layout(L"zrm");
  }
  notify_server();
}

bool on_list_changing(const NMLISTVIEW* nm) {
  if (g->populating || !(nm->uChanged & LVIF_STATE) ||
      !((nm->uNewState ^ nm->uOldState) & LVIS_STATEIMAGEMASK))
    return false;
  if ((nm->uOldState & LVIS_STATEIMAGEMASK) == 0)
    return false;
  const size_t index = (size_t)nm->lParam;
  if (index >= g->plugins.size())
    return true;
  const auto& p = g->plugins[index];
  const bool on = ((nm->uNewState & LVIS_STATEIMAGEMASK) >> 12) == 2;
  if (!p.usable())
    return true;
  if (!on && nova_store::in_use(p, g->plugins, "")) {
    set_status(L"「" + w(p.name) + L"」正在使用，先在「输入方式」里换一个再关。", true);
    return true;
  }
  return false;
}

void on_list_changed(const NMLISTVIEW* nm) {
  if (g->populating || !(nm->uChanged & LVIF_STATE))
    return;
  if ((nm->uNewState ^ nm->uOldState) & LVIS_SELECTED) {
    update_details();
    return;
  }
  if (!((nm->uNewState ^ nm->uOldState) & LVIS_STATEIMAGEMASK) ||
      (nm->uOldState & LVIS_STATEIMAGEMASK) == 0)
    return;
  const size_t index = (size_t)nm->lParam;
  if (index >= g->plugins.size())
    return;
  const auto p = g->plugins[index];
  const bool on = ((nm->uNewState & LVIS_STATEIMAGEMASK) >> 12) == 2;
  if (!nova_store::set_enabled(p, on, g->plugins)) {
    sync_list_states();
    return;
  }
  notify_server();
  sync_list_states();
  update_details();

  if (p.type == "model") {
    set_status(on ? (L"已启用语言模型「" + w(p.name) + L"」，立即生效。")
                  : (L"已停用语言模型「" + w(p.name) + L"」，已切回默认模型。"),
               false);
  } else if (p.type == "shuangpin" || p.type == "table" || p.type == "aux") {
    set_status((on ? L"已打开「" : L"已关掉「") + w(p.name) + L"」" +
                   (on ? L"，可以在「输入方式」里选了。"
                       : L"，不再出现在「输入方式」里。"),
               false);
  } else {
    set_status((on ? L"已打开「" : L"已关掉「") + w(p.name) + L"」，立即生效。", false);
  }
}

void build() {
  // 左侧面板
  g->search = create_ctrl(L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP | WS_BORDER,
                          IDC_SEARCH);
  SendMessageW(g->search, EM_SETCUEBANNER, TRUE,
               (LPARAM)L"搜索名称、ID、类型、说明或作者…");

  g->list = create_ctrl(WC_LISTVIEWW, L"",
                        LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS |
                            WS_TABSTOP | WS_BORDER,
                        IDC_LIST);
  ListView_SetExtendedListViewStyle(
      g->list, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
  const struct {
    const wchar_t* title;
    int width;
  } columns[] = {{L"名称", 150}, {L"类型", 84}, {L"状态", 74}};
  for (int i = 0; i < (int)std::size(columns); ++i) {
    LVCOLUMNW col = {LVCF_TEXT | LVCF_WIDTH};
    col.pszText = (LPWSTR)columns[i].title;
    col.cx = g->px(columns[i].width);
    ListView_InsertColumn(g->list, i, &col);
  }

  g->import_btn = create_ctrl(L"BUTTON", L"导入插件…",
                              BS_PUSHBUTTON | WS_TABSTOP, IDC_PLUGIN_IMPORT);
  g->open_folder_btn = create_ctrl(L"BUTTON", L"打开插件文件夹",
                                   BS_PUSHBUTTON | WS_TABSTOP, IDC_OPEN_FOLDER);

  // 右侧详情面板
  g->title = create_ctrl(L"STATIC", L"Nova 插件",
                         SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS, 0,
                         g->title_font);
  g->desc = create_ctrl(L"STATIC", L"", SS_LEFT | SS_NOPREFIX);
  g->meta = create_ctrl(L"STATIC", L"", SS_LEFT | SS_NOPREFIX);
  g->problems = create_ctrl(L"STATIC", L"", SS_LEFT | SS_NOPREFIX);
  g->open_homepage_btn = create_ctrl(L"BUTTON", L"打开主页",
                                     BS_PUSHBUTTON | WS_TABSTOP,
                                     IDC_OPEN_HOMEPAGE);
  g->open_plugin_dir_btn = create_ctrl(L"BUTTON", L"打开所在文件夹",
                                       BS_PUSHBUTTON | WS_TABSTOP,
                                       IDC_OPEN_PLUGIN_DIR);
  g->delete_btn = create_ctrl(L"BUTTON", L"删除",
                              BS_PUSHBUTTON | WS_TABSTOP, IDC_DELETE);
  g->settings_hdr = create_ctrl(L"STATIC", L"插件设置",
                                SS_LEFT | SS_NOPREFIX, 0, g->bold);
  ShowWindow(g->settings_hdr, SW_HIDE);
  g->readme = create_ctrl(L"EDIT", L"",
                          ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL |
                              WS_VSCROLL | WS_BORDER | WS_TABSTOP,
                          IDC_README);
  g->status = create_ctrl(L"EDIT", L"",
                          ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL |
                              WS_VSCROLL | WS_BORDER,
                          IDC_STATUS);

  refresh_plugins();
}

LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_GETMINMAXINFO: {
      if (g) {
        MINMAXINFO* mmi = (MINMAXINFO*)lp;
        RECT r = {0, 0, g->px(720), g->px(460)};
        AdjustWindowRectEx(&r, WS_OVERLAPPEDWINDOW, FALSE, 0);
        mmi->ptMinTrackSize.x = r.right - r.left;
        mmi->ptMinTrackSize.y = r.bottom - r.top;
      }
      return 0;
    }
    case WM_SIZE:
      layout();
      return 0;
    case WM_NOTIFY: {
      const NMHDR* n = (const NMHDR*)lp;
      if (n->idFrom == IDC_LIST && n->code == LVN_ITEMCHANGING)
        return on_list_changing((const NMLISTVIEW*)lp) ? TRUE : FALSE;
      if (n->idFrom == IDC_LIST && n->code == LVN_ITEMCHANGED)
        on_list_changed((const NMLISTVIEW*)lp);
      break;
    }
    case WM_HSCROLL: {
      if (g && lp && !g->settings_plugin_id.empty()) {
        HWND src = (HWND)lp;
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
      const int id = LOWORD(wp);
      const int code = HIWORD(wp);
      if (id == IDC_SEARCH && code == EN_CHANGE) {
        populate_list();
        return 0;
      }
      if (g && id >= IDC_SETTING_BASE &&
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
      if (id == IDC_PLUGIN_IMPORT) {
        choose_import();
      } else if (id == IDC_OPEN_FOLDER) {
        std::error_code ec;
        std::filesystem::create_directories(nova_store::user_dir(), ec);
        ShellExecuteW(NULL, L"open", nova_store::user_dir().c_str(), NULL, NULL,
                      SW_SHOWNORMAL);
      } else if (id == IDC_OPEN_HOMEPAGE) {
        if (const np::Plugin* p = selected_plugin()) {
          if (is_http_url(p->homepage)) {
            ShellExecuteW(NULL, L"open", w(p->homepage).c_str(), NULL, NULL,
                          SW_SHOWNORMAL);
          }
        }
      } else if (id == IDC_OPEN_PLUGIN_DIR) {
        if (const np::Plugin* p = selected_plugin()) {
          if (!p->dir.empty()) {
            ShellExecuteW(NULL, L"open", p->dir.c_str(), NULL, NULL,
                          SW_SHOWNORMAL);
          }
        }
      } else if (id == IDC_DELETE) {
        delete_selected();
      }
      return 0;
    }
    case WM_COPYDATA: {
      const COPYDATASTRUCT* cds = (const COPYDATASTRUCT*)lp;
      if (cds && cds->dwData == kCopyImport && cds->lpData &&
          cds->cbData >= sizeof(wchar_t)) {
        const size_t max_chars = cds->cbData / sizeof(wchar_t);
        const wchar_t* raw = (const wchar_t*)cds->lpData;
        const std::wstring path(raw, wcsnlen(raw, max_chars));
        if (!path.empty())
          start_import(path);
        return TRUE;
      }
      break;
    }
    case WM_NOVA_MODEL_CONFIRM:
      handle_model_confirm((ModelConfirmRequest*)lp);
      return 0;
    case WM_NOVA_IMPORTED:
      finish_import((nova_store::ImportOutcome*)lp);
      return 0;
    case WM_CTLCOLORSTATIC: {
      HDC dc = (HDC)wp;
      HWND ctrl = (HWND)lp;
      if (g && ctrl == g->readme) {
        SetBkColor(dc, GetSysColor(COLOR_WINDOW));
        SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
        return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
      }
      if (g && ctrl == g->status) {
        SetBkColor(dc, GetSysColor(COLOR_WINDOW));
        SetTextColor(dc, g->status_error ? RGB(0xC0, 0x20, 0x20)
                                         : GetSysColor(COLOR_WINDOWTEXT));
        return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
      }
      SetBkMode(dc, TRANSPARENT);
      if (g && ctrl == g->problems)
        SetTextColor(dc, RGB(0xC0, 0x20, 0x20));
      else
        SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
      return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
    }
    case WM_CLOSE:
      if (g && g->importing) {
        MessageBoxW(hwnd, L"插件还在校验，做完以后再关闭窗口。", L"Nova 插件",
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

HWND find_existing_window() {
  for (int i = 0; i < 10; ++i) {
    HWND wnd = FindWindowW(kClass, NULL);
    if (wnd)
      return wnd;
    Sleep(50);
  }
  return NULL;
}

}  // namespace

namespace nova_plugins_window {

bool Activate() {
  HWND wnd = FindWindowW(kClass, NULL);
  if (!wnd)
    return false;
  if (IsIconic(wnd))
    ShowWindow(wnd, SW_RESTORE);
  SetForegroundWindow(wnd);
  return true;
}

bool ForwardImport(const std::wstring& path) {
  HWND wnd = find_existing_window();
  if (!wnd)
    return false;
  DWORD pid = 0;
  GetWindowThreadProcessId(wnd, &pid);
  AllowSetForegroundWindow(pid);
  COPYDATASTRUCT cds = {kCopyImport,
                        (DWORD)((path.size() + 1) * sizeof(wchar_t)),
                        (PVOID)path.c_str()};
  DWORD_PTR result = 0;
  if (!SendMessageTimeoutW(wnd, WM_COPYDATA, 0, (LPARAM)&cds, SMTO_ABORTIFHUNG,
                           5000, &result) ||
      !result)
    return false;
  Activate();
  return true;
}

int Show(const std::wstring& import_path) {
  HANDLE hMutex = CreateMutexW(NULL, TRUE, kMutex);
  if (!hMutex)
    return 1;
  if (GetLastError() == ERROR_ALREADY_EXISTS) {
    if (!import_path.empty()) {
      ForwardImport(import_path);
    } else if (!Activate()) {
      HWND wnd = find_existing_window();
      if (wnd) {
        if (IsIconic(wnd))
          ShowWindow(wnd, SW_RESTORE);
        SetForegroundWindow(wnd);
      }
    }
    CloseHandle(hMutex);
    return 0;
  }

  INITCOMMONCONTROLSEX icc = {
      sizeof(icc),
      ICC_STANDARD_CLASSES | ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES};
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
  lf.lfHeight = -MulDiv(12, g->dpi, 72);
  g->title_font = CreateFontIndirectW(&lf);

  RECT r = {0, 0, g->px(900), g->px(600)};
  const DWORD style = WS_OVERLAPPEDWINDOW;
  AdjustWindowRectEx(&r, style, FALSE, 0);
  g->hwnd = CreateWindowExW(0, kClass, L"Nova 插件", style, CW_USEDEFAULT,
                            CW_USEDEFAULT, r.right - r.left, r.bottom - r.top,
                            NULL, NULL, inst, NULL);
  if (!g->hwnd) {
    DeleteObject(g->font);
    DeleteObject(g->bold);
    DeleteObject(g->title_font);
    g = nullptr;
    CloseHandle(hMutex);
    return 1;
  }

  build();
  ShowWindow(g->hwnd, SW_SHOW);
  SetForegroundWindow(g->hwnd);
  if (!import_path.empty())
    start_import(import_path);

  MSG msg;
  while (GetMessageW(&msg, NULL, 0, 0) > 0) {
    if (IsDialogMessageW(g->hwnd, &msg))
      continue;
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }

  if (g->import_worker.joinable())
    g->import_worker.join();
  DeleteObject(g->font);
  DeleteObject(g->bold);
  DeleteObject(g->title_font);
  g = nullptr;
  CloseHandle(hMutex);
  return 0;
}

}  // namespace nova_plugins_window
