#pragma once

#include <windows.h>
#include <initializer_list>

namespace nova_theme {

// Each receiver resolves the committed selection itself. Polling still
// covers hosts whose integrity level prevents cross-process messages.
constexpr UINT kThemeChanged = WM_APP + 0x351;

inline void notify_change(HWND sender = nullptr) {
  for (const auto cls :
       {L"NovaSettingsWindow", L"NovaPluginsCenterWindow", L"WeaselPanel"}) {
    HWND window = nullptr;
    while ((window = FindWindowExW(nullptr, window, cls, nullptr))) {
      if (window != sender)
        PostMessageW(window, kThemeChanged, 0, 0);
    }
  }
}

}  // namespace nova_theme
