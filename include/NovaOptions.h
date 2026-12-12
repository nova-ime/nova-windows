#pragma once
// Nova 的输入方式和开关（全角、英文标点、全拼补全、模糊音）。存在
// HKCU\Software\Nova 下，安装器写初值， 托盘菜单和语言栏菜单改它；WeaselServer
// 每建一个会话就把它设给 Rime（RimeWithWeasel.cpp）。 对应 Mac 版
// sources/NovaSettings.swift 里的 NovaOptions。
//
// 输入方式（NovaLayout）是双拼插件的 id（zrm flypy mspy sogou abc …，见
// nova-macos docs/plugins.md）或 quanpin。 服务按它设开关
// zrm、quanpin（其余旧单选开关 flypy mspy sogou 一律关）和会话属性
// nova_layout、 nova_layout_dir、nova_plugins_gen，lua/nova_quanpin.lua
// 按插件的 keys.tsv 换成自然码。
// 托盘菜单只列原来的四种双拼和全拼（kLayouts）；别的方案在设置窗口里选。
// 这个头文件也给 WeaselTSF（输入法
// DLL，在别的程序里跑）用，只读写注册表，不扫插件文件夹。
#include <windows.h>
#include <cstring>
#include <iterator>
#include <string>
#include <utility>
#include <vector>
#include <resource.h>
#include <WeaselConstants.h>

namespace nova {

struct Layout {
  UINT menu_id;
  const char* option;
  const wchar_t* key;
};

inline const Layout kLayouts[] = {
    {ID_NOVA_LAYOUT_ZRM, "zrm", L"zrm"},
    {ID_NOVA_LAYOUT_FLYPY, "flypy", L"flypy"},
    {ID_NOVA_LAYOUT_MSPY, "mspy", L"mspy"},
    {ID_NOVA_LAYOUT_SOGOU, "sogou", L"sogou"},
    {ID_NOVA_LAYOUT_QUANPIN, "quanpin", L"quanpin"},
};

struct Toggle {
  UINT menu_id;
  const char* option;
  const wchar_t* value_name;
  // 注册表里没设过时的值。不写就是关。
  bool default_on;
};

inline const Toggle kToggles[] = {
    {ID_NOVA_FULL_SHAPE, "full_shape", L"NovaFullShape"},
    {ID_NOVA_ASCII_PUNCT, "ascii_punct", L"NovaAsciiPunct"},
    // 中英混输：整串是一个英文词时出英文（lua/nova_english.lua）。默认开。
    {ID_NOVA_ENGLISH, "english", L"NovaEnglish", true},
    // 双拼简拼（末尾单打声母当简拼）和始终列出最后一个词的备选（默认关）。
    {ID_NOVA_SP_ABBREV, "sp_abbrev", L"NovaSpAbbrev"},
    {ID_NOVA_LAST_ALTS, "last_alts", L"NovaLastAlts"},
    // 全拼补全和模糊音只在全拼下生效，都默认关（没设过就是关）。和 Mac 版
    // NovaOptions.toggles 同名。
    {ID_NOVA_QUANPIN_PARTIAL, "quanpin_partial", L"NovaQuanpinPartial"},
    {ID_NOVA_FUZZY_ZCS, "fuzzy_zcs", L"NovaFuzzyZcs"},
    {ID_NOVA_FUZZY_NASAL, "fuzzy_nasal", L"NovaFuzzyNasal"},
    {ID_NOVA_FUZZY_NL, "fuzzy_nl", L"NovaFuzzyNl"},
    {ID_NOVA_FUZZY_FH, "fuzzy_fh", L"NovaFuzzyFh"},
    {ID_NOVA_FUZZY_RL, "fuzzy_rl", L"NovaFuzzyRl"},
};

// 插件 id 的写法：小写字母、数字、- 和 _，最多 64 个（和 include/NovaPlugins.h
// 的 valid_id 一样）。
inline bool valid_plugin_id(const std::wstring& id) {
  if (id.empty() || id.size() > 64)
    return false;
  for (wchar_t c : id)
    if (!((c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9') || c == L'_' ||
          c == L'-'))
      return false;
  return true;
}

// 存着的打法：双拼插件 id 或
// quanpin。没设过（或写法不对）就是自然码。插件还在不在、能不能用由
// 服务和设置窗口查（nova_plugins::find_usable），这里不管。
inline std::wstring layout() {
  wchar_t buf[80] = {0};
  DWORD len = sizeof(buf);
  if (RegGetValueW(HKEY_CURRENT_USER, WEASEL_REG_KEY, L"NovaLayout",
                   RRF_RT_REG_SZ, NULL, buf, &len) == ERROR_SUCCESS &&
      valid_plugin_id(buf))
    return buf;
  return L"zrm";
}

inline void set_layout(const wchar_t* key) {
  RegSetKeyValueW(HKEY_CURRENT_USER, WEASEL_REG_KEY, L"NovaLayout", REG_SZ, key,
                  (DWORD)((wcslen(key) + 1) * sizeof(wchar_t)));
}

// 仍保留在本体设置界面的核心开关；已迁入插件市场的旧开关（sp_abbrev、last_alts、
// quanpin_partial、fuzzy_*）统一固定下发关闭，避免 1.0.5.5
// 升级用户残留界面无法关闭的幽灵开关。
inline bool is_core_toggle(const char* option) {
  return option &&
         (strcmp(option, "full_shape") == 0 ||
          strcmp(option, "ascii_punct") == 0 || strcmp(option, "english") == 0);
}

inline bool toggle(const Toggle& t) {
  if (!is_core_toggle(t.option))
    return false;
  DWORD v = 0, len = sizeof(v);
  if (RegGetValueW(HKEY_CURRENT_USER, WEASEL_REG_KEY, t.value_name,
                   RRF_RT_REG_DWORD, NULL, &v, &len) != ERROR_SUCCESS)
    return t.default_on;
  return v != 0;
}

inline void set_toggle(const Toggle& t, bool on) {
  DWORD v = on ? 1 : 0;
  RegSetKeyValueW(HKEY_CURRENT_USER, WEASEL_REG_KEY, t.value_name, REG_DWORD,
                  &v, sizeof(v));
}

// 注册表里的字符串值，没有就是空串。
inline std::wstring reg_string(const wchar_t* name) {
  wchar_t buf[2048] = {0};
  DWORD len = sizeof(buf);
  if (RegGetValueW(HKEY_CURRENT_USER, WEASEL_REG_KEY, name, RRF_RT_REG_SZ, NULL,
                   buf, &len) == ERROR_SUCCESS)
    return buf;
  return L"";
}

// 空串就删掉这个值。
inline void set_reg_string(const wchar_t* name, const std::wstring& value) {
  if (value.empty()) {
    RegDeleteKeyValueW(HKEY_CURRENT_USER, WEASEL_REG_KEY, name);
    return;
  }
  RegSetKeyValueW(HKEY_CURRENT_USER, WEASEL_REG_KEY, name, REG_SZ,
                  value.c_str(), (DWORD)((value.size() + 1) * sizeof(wchar_t)));
}

// 辅助码：辅助码插件的 id（aux-zrm aux-flypy aux-moqi aux-tiger …），存在
// NovaAux，没设过就是自然码形码。 1.0.5.4 及以前存的是 zrm flypy
// moqi，迁移（migrate_plugins）换成 aux- 开头的；没迁移前读到也照样认。
// 换辅助码要重新编译词库，由设置窗口（WeaselDeployer /nova，见
// WeaselDeployer/NovaAux.cpp）来做，这里只读。
constexpr wchar_t kNativeAux[] = L"aux-zrm";

inline std::wstring legacy_aux_id(const std::wstring& v) {
  if (v == L"zrm" || v == L"flypy" || v == L"moqi")
    return L"aux-" + v;
  return v;
}

inline std::wstring aux() {
  const std::wstring v = legacy_aux_id(reg_string(L"NovaAux"));
  return valid_plugin_id(v) ? v : kNativeAux;
}

inline DWORD reg_dword(const wchar_t* name, DWORD fallback) {
  DWORD v = 0, len = sizeof(v);
  if (RegGetValueW(HKEY_CURRENT_USER, WEASEL_REG_KEY, name, RRF_RT_REG_DWORD,
                   NULL, &v, &len) != ERROR_SUCCESS)
    return fallback;
  return v;
}

inline void set_reg_dword(const wchar_t* name, DWORD v) {
  RegSetKeyValueW(HKEY_CURRENT_USER, WEASEL_REG_KEY, name, REG_DWORD, &v,
                  sizeof(v));
}

// MARK: 插件开关（docs/plugins.md「开关的默认值」）
// 只记用户动过的：HKCU\Software\Nova\NovaPluginsEnabled 下每个插件 id 一个
// DWORD（1 开 0 关）。 没动过的按
// nova_plugins::default_on（内置）或默认开（导入的）。
constexpr wchar_t kPluginsEnabledKey[] = WEASEL_REG_KEY L"\\NovaPluginsEnabled";

// 用户动过的开关：id（UTF-16）→ 开/关。
inline std::vector<std::pair<std::wstring, bool>> plugin_choices() {
  std::vector<std::pair<std::wstring, bool>> out;
  HKEY key;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, kPluginsEnabledKey, 0, KEY_READ, &key) !=
      ERROR_SUCCESS)
    return out;
  for (DWORD i = 0;; ++i) {
    wchar_t name[128];
    DWORD name_len = (DWORD)std::size(name), type = 0, value = 0,
          size = sizeof(value);
    const LSTATUS st = RegEnumValueW(key, i, name, &name_len, NULL, &type,
                                     (LPBYTE)&value, &size);
    if (st == ERROR_MORE_DATA)
      continue;  // 不是 DWORD 的长值，跳过
    if (st != ERROR_SUCCESS)
      break;
    if (type == REG_DWORD)
      out.emplace_back(name, value != 0);
  }
  RegCloseKey(key);
  return out;
}

inline void set_plugin_enabled(const std::wstring& id, bool on) {
  DWORD v = on ? 1 : 0;
  RegSetKeyValueW(HKEY_CURRENT_USER, kPluginsEnabledKey, id.c_str(), REG_DWORD,
                  &v, sizeof(v));
}

// 删掉导入的插件后忘掉它的开关（有同 id 的内置插件时不调：开关归内置的）。
inline void forget_plugin(const std::wstring& id) {
  RegDeleteKeyValueW(HKEY_CURRENT_USER, kPluginsEnabledKey, id.c_str());
}

// 导入、删除一次加一。设给 Rime 的会话属性
// nova_plugins_gen，lua/nova_quanpin.lua 看到变了就重读双拼表。
inline DWORD plugins_gen() {
  return reg_dword(L"NovaPluginsGen", 0);
}

inline void bump_plugins_gen() {
  set_reg_dword(L"NovaPluginsGen", plugins_gen() + 1);
}

// 升级迁移（和 Mac 版 NovaPluginMigration
// 一样），两步各做一次，做完各记一个标记：
//   1. NovaAux 的 zrm flypy moqi 换成 aux-zrm aux-flypy
//   aux-moqi（打法的旧值和插件 id 同名，原样保留）。
//   2. 正在用的打法和辅助码记成开，哪怕是默认关的新内置方案。
// 设置窗口、部署、服务启动时都调；只读写注册表，很快。
inline void migrate_plugins() {
  if (!reg_dword(L"NovaPluginsMigrated", 0)) {
    const std::wstring old = reg_string(L"NovaAux");
    if (old == L"zrm" || old == L"flypy" || old == L"moqi")
      set_reg_string(L"NovaAux", legacy_aux_id(old));
    set_reg_dword(L"NovaPluginsMigrated", 1);
  }
  if (!reg_dword(L"NovaPluginsSwitchesMigrated", 0)) {
    for (const wchar_t* name : {L"NovaLayout", L"NovaAux"}) {
      const std::wstring id = reg_string(name);
      if (!id.empty() && id != L"quanpin" && valid_plugin_id(id))
        set_plugin_enabled(id, true);
    }
    set_reg_dword(L"NovaPluginsSwitchesMigrated", 1);
  }
}

// MARK: 前端自己处理的开关（不是 Rime 选项）
// 内嵌候选（nova-macos#26）：首选直接显示在输入框里。存在
// NovaInlineCandidate（DWORD）， 没设过时照旧按 weasel.yaml / 方案的
// style/inline_preedit；设过就按它：开 = inline_preedit + preedit_type
// preview。 返回 -1 没设过，0 关，1 开。
inline int inline_candidate() {
  const DWORD v = reg_dword(L"NovaInlineCandidate", 2);
  return v == 2 ? -1 : (v ? 1 : 0);
}

inline void set_inline_candidate(bool on) {
  set_reg_dword(L"NovaInlineCandidate", on ? 1 : 0);
}

// 大写锁定开着时单按 Shift：关掉大写锁定，切回中文（nova-macos#27）。默认关。
// 由输入法 DLL（WeaselTSF/KeyEventSink.cpp）处理，见 include/NovaCapsShift.h。
inline bool caps_shift_to_chinese() {
  return reg_dword(L"NovaCapsShiftToChinese", 0) != 0;
}

inline void set_caps_shift_to_chinese(bool on) {
  set_reg_dword(L"NovaCapsShiftToChinese", on ? 1 : 0);
}

// 自动展开备选：auto（默认）/ focus_only（仅焦点或辅码）/ off（关闭）。
inline std::wstring overview_mode() {
  // 备选展开策略已迁至插件市场（idle-reveal / last-word-alts），核心固定下发
  // auto，防止旧版残留幽灵配置。
  return L"auto";
}

inline void set_overview_mode(const std::wstring& mode) {
  const std::wstring v =
      (mode == L"focus_only" || mode == L"off") ? mode : L"auto";
  set_reg_string(L"NovaOverviewMode", v);
}

// 整句输入风格（对应 Mac 版 NovaOptions.inputStyle），设给会话属性
// nova_lm_input_style，nova_lm 每一键读： edit_as_you_go
// 一边输一边选（默认，显示过的字不再被后文改掉，只标橙）；pick_at_end
// 输入完再选（每一键都可以改整句）。
inline std::wstring input_style() {
  const std::wstring v = reg_string(L"NovaInputStyle");
  return v == L"pick_at_end" ? v : L"edit_as_you_go";
}

inline void set_input_style(const std::wstring& style) {
  set_reg_string(L"NovaInputStyle",
                 style == L"pick_at_end" ? style : L"edit_as_you_go");
}

// 自动改字范围（对应 Mac 版
// NovaOptions.autoFixChars）：一边输一边选时，后文还能自动改最近几个字，
// 设给会话属性 nova_lm_auto_fix。只认 2、3、4、6，默认 2。
inline DWORD auto_fix_chars() {
  const DWORD v = reg_dword(L"NovaAutoFixChars", 2);
  return (v == 2 || v == 3 || v == 4 || v == 6) ? v : 2;
}

inline void set_auto_fix_chars(DWORD chars) {
  set_reg_dword(L"NovaAutoFixChars",
                (chars == 3 || chars == 4 || chars == 6) ? chars : 2);
}

// 候选里的光标移动：每个动作从几组键里选一组，存在注册表字符串值
// NovaKey<动作>， 设给 Rime 的是 kb_<动作>_<预设>（lua/nova_hotkeys.lua），lua
// 认的预设全都设，选中的为真。 和 Mac 版 NovaOptions.hotkeyActions 对应：Mac 用
// Option，Windows 用 Ctrl。
struct HotkeyPreset {
  const char* id;
  const wchar_t* name;
};

struct HotkeyAction {
  const char* id;
  const wchar_t* value_name;
  const wchar_t* name;
  const HotkeyPreset* presets;
  size_t preset_count;
  const char* fallback;
  // lua 认的全部预设（包括这里不提供的），没选的都设成假。
  const char* const* rime_presets;
  size_t rime_preset_count;
};

inline const HotkeyPreset kArrowPresets[] = {{"plain", L"← →"},
                                             {"ctrl", L"Ctrl+← →"},
                                             {"shift", L"Shift+← →"}};
inline const HotkeyPreset kFocusPresets[] = {{"tab", L"Tab / Shift+Tab"},
                                             {"plain", L"→ / ←"},
                                             {"ctrl", L"Ctrl+→ / Ctrl+←"},
                                             {"shift", L"Shift+→ / Shift+←"}};
inline const HotkeyPreset kResizePresets[] = {
    {"brackets", L"[ ]"},
    {"comma", L", .（这时 , . 不翻页）"}};
inline const char* const kRimeArrow[] = {"plain", "alt", "ctrl", "shift"};
inline const char* const kRimeFocus[] = {"tab", "shift", "alt", "ctrl",
                                         "plain"};
inline const char* const kRimeResize[] = {"brackets", "comma", "shift"};

inline const HotkeyAction kHotkeys[] = {
    {"letter", L"NovaKeyLetter", L"移一个字母", kArrowPresets,
     std::size(kArrowPresets), "plain", kRimeArrow, std::size(kRimeArrow)},
    {"syllable", L"NovaKeySyllable", L"移一个音节", kArrowPresets,
     std::size(kArrowPresets), "ctrl", kRimeArrow, std::size(kRimeArrow)},
    {"focus", L"NovaKeyFocus", L"移到后一个 / 前一个词", kFocusPresets,
     std::size(kFocusPresets), "tab", kRimeFocus, std::size(kRimeFocus)},
    {"resize", L"NovaKeyResize", L"候选列中词组切分调整", kResizePresets,
     std::size(kResizePresets), "brackets", kRimeResize,
     std::size(kRimeResize)},
};

// 选中的预设下标；注册表没设过或值不认识就是默认。
inline size_t hotkey(const HotkeyAction& a) {
  const std::wstring v = reg_string(a.value_name);
  for (size_t i = 0; i < a.preset_count; ++i)
    if (v == std::wstring(a.presets[i].id,
                          a.presets[i].id + strlen(a.presets[i].id)))
      return i;
  for (size_t i = 0; i < a.preset_count; ++i)
    if (strcmp(a.presets[i].id, a.fallback) == 0)
      return i;
  return 0;
}

// 被别的动作占着时返回那个动作，不改。
inline const HotkeyAction* set_hotkey(const HotkeyAction& a, size_t preset) {
  if (preset >= a.preset_count)
    return nullptr;
  const char* id = a.presets[preset].id;
  for (const auto& other : kHotkeys)
    if (&other != &a && strcmp(other.presets[hotkey(other)].id, id) == 0)
      return &other;
  set_reg_string(a.value_name, std::wstring(id, id + strlen(id)));
  return nullptr;
}

// 菜单命令是 Nova 的选项就改注册表并返回 true。
inline bool handle_menu(UINT id) {
  for (const auto& l : kLayouts)
    if (l.menu_id == id) {
      set_layout(l.key);
      return true;
    }
  for (const auto& t : kToggles)
    if (t.menu_id == id) {
      set_toggle(t, !toggle(t));
      return true;
    }
  return false;
}

// 弹出菜单前按注册表打勾。CheckMenuItem 按命令号找，子菜单里的也找得到。
inline void check_menu(HMENU menu) {
  // 用的是菜单里没有的方案（智能ABC、导入的……）时一项都不勾。
  const std::wstring cur = layout();
  UINT cur_id = 0;
  for (const auto& l : kLayouts)
    if (cur == l.key)
      cur_id = l.menu_id;
  if (cur_id)
    CheckMenuRadioItem(menu, ID_NOVA_LAYOUT_ZRM, ID_NOVA_LAYOUT_QUANPIN, cur_id,
                       MF_BYCOMMAND);
  else
    for (const auto& l : kLayouts)
      CheckMenuItem(menu, l.menu_id, MF_BYCOMMAND | MF_UNCHECKED);
  for (const auto& t : kToggles)
    CheckMenuItem(menu, t.menu_id,
                  MF_BYCOMMAND | (toggle(t) ? MF_CHECKED : MF_UNCHECKED));
}

// 即时造短语快捷键（仅在预编辑态生效；vk == 0 表示禁用；默认 Ctrl+Shift+;，避开
// Alt 防误唤菜单快捷键提示）。
struct AddPhraseHotkey {
  static constexpr UINT kDefaultVk = VK_OEM_1;
  static constexpr UINT kDefaultMod = MOD_CONTROL | MOD_SHIFT;
  UINT vk = kDefaultVk;
  UINT mod = kDefaultMod;
  bool enabled() const {
    return vk != 0 && (mod & (MOD_CONTROL | MOD_ALT)) != 0;
  }
};

inline AddPhraseHotkey add_phrase_hotkey() {
  AddPhraseHotkey hk;
  HKEY h = NULL;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, WEASEL_REG_KEY, 0, KEY_READ, &h) ==
      ERROR_SUCCESS) {
    DWORD v = 0, sz = sizeof(v), type = 0;
    if (RegQueryValueExW(h, L"AddPhraseHotkeyVk", nullptr, &type, (LPBYTE)&v,
                         &sz) == ERROR_SUCCESS &&
        type == REG_DWORD) {
      hk.vk = static_cast<UINT>(v);
    }
    sz = sizeof(v);
    if (RegQueryValueExW(h, L"AddPhraseHotkeyMod", nullptr, &type, (LPBYTE)&v,
                         &sz) == ERROR_SUCCESS &&
        type == REG_DWORD) {
      hk.mod = static_cast<UINT>(v);
    }
    RegCloseKey(h);
  }
  return hk;
}

inline void set_add_phrase_hotkey(UINT vk, UINT mod) {
  HKEY h = NULL;
  if (RegCreateKeyExW(HKEY_CURRENT_USER, WEASEL_REG_KEY, 0, nullptr, 0,
                      KEY_WRITE, nullptr, &h, nullptr) == ERROR_SUCCESS) {
    DWORD v1 = vk, v2 = mod;
    RegSetValueExW(h, L"AddPhraseHotkeyVk", 0, REG_DWORD, (const BYTE*)&v1,
                   sizeof(v1));
    RegSetValueExW(h, L"AddPhraseHotkeyMod", 0, REG_DWORD, (const BYTE*)&v2,
                   sizeof(v2));
    RegCloseKey(h);
  }
}

inline std::wstring format_add_phrase_hotkey(const AddPhraseHotkey& hk) {
  if (!hk.enabled())
    return L"已禁用";
  std::wstring s;
  if (hk.mod & MOD_CONTROL)
    s += L"Ctrl+";
  if (hk.mod & MOD_ALT)
    s += L"Alt+";
  if (hk.mod & MOD_SHIFT)
    s += L"Shift+";
  if ((hk.vk >= 'A' && hk.vk <= 'Z') || (hk.vk >= '0' && hk.vk <= '9')) {
    s.push_back(static_cast<wchar_t>(hk.vk));
  } else {
    const wchar_t* oem = nullptr;
    switch (hk.vk) {
      case VK_OEM_1:
        oem = L";";
        break;
      case VK_OEM_7:
        oem = L"'";
        break;
      case VK_OEM_COMMA:
        oem = L",";
        break;
      case VK_OEM_PERIOD:
        oem = L".";
        break;
      case VK_OEM_2:
        oem = L"/";
        break;
      case VK_OEM_MINUS:
        oem = L"-";
        break;
      case VK_OEM_PLUS:
        oem = L"=";
        break;
      case VK_OEM_4:
        oem = L"[";
        break;
      case VK_OEM_6:
        oem = L"]";
        break;
      default:
        break;
    }
    if (oem) {
      s += oem;
    } else {
      wchar_t buf[32] = {};
      UINT sc = MapVirtualKeyW(hk.vk, MAPVK_VK_TO_VSC);
      if (GetKeyNameTextW(static_cast<LONG>(sc << 16), buf, 32) > 0)
        s += buf;
      else
        s += L"VK(" + std::to_wstring(hk.vk) + L")";
    }
  }
  return s;
}

}  // namespace nova
