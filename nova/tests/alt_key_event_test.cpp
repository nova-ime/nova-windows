// Exercise the unmodified official translator: TSF supplies generic VK_MENU.
#include "../../WeaselTSF/KeyEvent.cpp"
#include <cstdio>
#include <initializer_list>

int main() {
  int checks = 0;
  for (bool extended : {false, true}) {
    for (bool control : {false, true}) {
      for (bool release : {false, true}) {
        BYTE state[256] = {};
        state[VK_MENU] = state[extended ? VK_RMENU : VK_LMENU] = release ? 0 : 0x80;
        if (control) state[VK_CONTROL] = 0x80;
        KeyInfo info(0);
        info.isExtended = extended;
        info.isKeyUp = release;
        weasel::KeyEvent event;
        const UINT mask = (release ? ibus::RELEASE_MASK : ibus::ALT_MASK) |
                          (control ? ibus::CONTROL_MASK : 0);
        // Upstream normalizes both Alt sides to Alt_L; locator must accept it.
        if (!ConvertKeyEvent(VK_MENU, info, state, event) ||
            event.keycode != ibus::Alt_L || event.mask != mask) {
          std::fprintf(stderr, "Alt translation failed: extended=%d ctrl=%d up=%d code=%u mask=%u\n",
                       extended, control, release, event.keycode, event.mask);
          return 1;
        }
        ++checks;
      }
    }
  }
  std::printf("Official Alt translation: %d checks passed\n", checks);
  return 0;
}
