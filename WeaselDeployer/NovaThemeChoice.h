#pragma once

#include <NovaTheme.h>
#include <ktmw32.h>

#pragma comment(lib, "ktmw32.lib")

namespace nova_theme_ui {

struct Choice {
  std::wstring id, plugin_path;

  bool operator==(const Choice& other) const {
    return id == other.id &&
           nova_theme::paths_equal(plugin_path, other.plugin_path);
  }
};

struct Choices {
  Choice main, light, dark;

  static Choices read() {
    return {{nova_theme::selection(), nova_theme::selection_path()},
            {nova_theme::light_id(), nova_theme::light_path()},
            {nova_theme::dark_id(), nova_theme::dark_path()}};
  }

  bool automatic() const { return main.id == nova_theme::kAuto; }

  const Choice& shown(bool dark_mode) const {
    return automatic() ? (dark_mode ? dark : light) : main;
  }
};

// Commit the validated plugin paths and the matching slot IDs together.
// A reader must never see the new ID paired with the previous skin's path.
inline bool apply_choices(const Choices& choices) {
  HANDLE transaction = CreateTransaction(nullptr, nullptr, 0, 0, 0, 0, nullptr);
  if (transaction == INVALID_HANDLE_VALUE)
    return false;
  auto write = [&](const wchar_t* subkey, const wchar_t* name,
                   const std::wstring& value) {
    if (value.size() >= 2048)  // Limit of nova_theme::reg_string.
      return false;
    HKEY key = nullptr;
    if (RegCreateKeyTransactedW(HKEY_CURRENT_USER, subkey, 0, nullptr, 0,
                                KEY_SET_VALUE, nullptr, &key, nullptr,
                                transaction, nullptr) != ERROR_SUCCESS)
      return false;
    const auto status =
        value.empty()
            ? RegDeleteValueW(key, name)
            : RegSetValueExW(key, name, 0, REG_SZ,
                             reinterpret_cast<const BYTE*>(value.c_str()),
                             DWORD((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    return status == ERROR_SUCCESS ||
           (value.empty() && status == ERROR_FILE_NOT_FOUND);
  };
  auto save = [&](const wchar_t* name, const Choice& choice) {
    return nova_theme::valid_theme_id(choice.id) &&
           (choice.plugin_path.empty() ||
            write(nova_theme::kPluginPathsKey, choice.id.c_str(),
                  choice.plugin_path)) &&
           write(nova_theme::kRegKey, (std::wstring(name) + L"Path").c_str(),
                 choice.plugin_path) &&
           write(nova_theme::kRegKey, name, choice.id);
  };
  const bool ok =
      save(L"NovaTheme", choices.main) &&
      (!choices.automatic() || (save(L"NovaThemeLight", choices.light) &&
                                save(L"NovaThemeDark", choices.dark))) &&
      CommitTransaction(transaction);
  if (!ok)
    RollbackTransaction(transaction);
  CloseHandle(transaction);
  return ok;
}

}  // namespace nova_theme_ui
