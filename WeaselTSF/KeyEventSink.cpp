#include "stdafx.h"
#include "WeaselIPC.h"
#include "WeaselTSF.h"
#include <KeyEvent.h>
#include <NovaDiagLog.h>
#include "CandidateList.h"
#include "ResponseParser.h"
#include <NovaOptions.h>
#include <NovaKeyHook.h>
#include <NovaLetterJumpReinject.h>
#include <resource.h>
#include <shellapi.h>
#include <string>

static weasel::KeyEvent prevKeyEvent;
static BOOL prevfEaten = FALSE;
static int keyCountToSimulate = 0;

// Nova (nova-macos#27): with Caps Lock on, a single tap of Shift turns Caps
// Lock off and switches back to Chinese. The decision is nova::CapsShiftTap
// (include/NovaCapsShift.h, same rules as macOS: any other key, another
// modifier, both Shifts or holding >= 500 ms cancels). Off by default
// (registry NovaCapsShiftToChinese); does nothing while Caps Lock is off.
// On a tap: the Shift release is eaten (so ascii_composer does not toggle),
// a synthetic Caps Lock press is injected with SendInput from this (the app's)
// thread, that Caps Lock goes to Rime as usual, and after its release we set
// ascii_mode off. The synthetic keys are recognised so they neither cancel nor
// start a tap.
static bool IsShiftKey(WPARAM vk) {
  return vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT;
}

static bool IsOtherModifier(WPARAM vk) {
  return vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL ||
         vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU || vk == VK_LWIN ||
         vk == VK_RWIN || vk == VK_CAPITAL;
}

bool WeaselTSF::_NovaCapsShift(WPARAM wParam, LPARAM lParam, BOOL* pfEaten) {
  const ULONGLONG now = GetTickCount64();
  const bool up = (lParam & 0x80000000) != 0;
  if (_novaSynthDown || _novaSynthUp) {
    if (now - _novaSynthTime > 1000)
      _novaSynthDown = _novaSynthUp = false;  // never arrived (focus moved)
    else if (wParam == VK_CAPITAL)
      return false;  // our own Caps Lock: see _NovaCapsShiftAfterKey
  }
  // Same event delivered twice (test + real), or auto-repeat of a held key.
  if (wParam == _novaLastW && lParam == _novaLastL)
    return false;
  _novaLastW = wParam;
  _novaLastL = lParam;
  if (!up && (lParam & 0x40000000))
    return false;

  const bool caps_on = (_lpbKeyState[VK_CAPITAL] & 0x01) != 0;
  if (!caps_on && !_novaCapsTap.pending())
    return false;
  const bool other = ((_lpbKeyState[VK_CONTROL] | _lpbKeyState[VK_MENU] |
                       _lpbKeyState[VK_LWIN] | _lpbKeyState[VK_RWIN]) &
                      0x80) != 0;
  if (IsShiftKey(wParam)) {
    const UINT scan = (lParam >> 16) & 0xFF;
    const bool right = wParam == VK_RSHIFT || scan == 0x36;
    const auto key = right ? nova::CapsShiftTap::kRightShift
                           : nova::CapsShiftTap::kLeftShift;
    // Is any Shift still down after this event?
    const bool other_shift =
        (_lpbKeyState[right ? VK_LSHIFT : VK_RSHIFT] & 0x80) != 0;
    const bool shift_down = !up || other_shift;
    const bool enabled = nova::caps_shift_to_chinese();
    if (_novaCapsTap.modifier(key, shift_down, other, caps_on, enabled, now) !=
        nova::CapsShiftTap::kCapsOffToChinese)
      return false;
    INPUT inputs[2] = {};
    inputs[0].type = INPUT_KEYBOARD;
    inputs[0].ki.wVk = VK_CAPITAL;
    inputs[1] = inputs[0];
    inputs[1].ki.dwFlags = KEYEVENTF_KEYUP;
    _novaSynthDown = _novaSynthUp = true;
    _novaSynthTime = now;
    if (::SendInput(2, inputs, sizeof(INPUT)) != 2) {
      // Blocked (e.g. UIPI): leave the Shift release to the normal path.
      _novaSynthDown = _novaSynthUp = false;
      return false;
    }
    *pfEaten = TRUE;
    return true;
  }
  if (IsOtherModifier(wParam)) {
    _novaCapsTap.modifier(nova::CapsShiftTap::kOther, false, other, caps_on,
                          false, now);
    return false;
  }
  if (!up)
    _novaCapsTap.key_down();
  return false;
}

// After the synthetic Caps Lock went through Rime: back to Chinese.
void WeaselTSF::_NovaCapsShiftAfterKey(WPARAM wParam, LPARAM lParam) {
  if (wParam != VK_CAPITAL || !(_novaSynthDown || _novaSynthUp))
    return;
  if (!(lParam & 0x80000000)) {
    _novaSynthDown = false;
    return;
  }
  _novaSynthDown = _novaSynthUp = false;
  m_client.TrayCommand(ID_WEASELTRAY_DISABLE_ASCII);
  // Refresh the language bar with the new status.
  if (m_client.Echo()) {
    m_client.ProcessKeyEvent(0);
    weasel::ResponseParser parser(NULL, NULL, &_status, NULL, &_cand->style());
    if (m_client.GetResponseData(std::ref(parser)))
      _UpdateLanguageBar(_status);
  }
}

void WeaselTSF::_ProcessKeyEvent(WPARAM wParam, LPARAM lParam, BOOL* pfEaten) {
  // when _IsKeyboardDisabled don't eat the key,
  // when keyboard closable and keyboard closed, don't eat the key
  if ((_isToOpenClose && !_IsKeyboardOpen()) || _IsKeyboardDisabled()) {
    *pfEaten = FALSE;
    return;
  }

  // if server connection is Not OK, don't eat it.
  if (!_EnsureServerConnected()) {
    *pfEaten = FALSE;
    return;
  }
  weasel::KeyEvent ke;
  GetKeyboardState(_lpbKeyState);

  // Detect mouse clicks while Shift is held (Shift+Click range select, #1970):
  // clear prior mouse button transition flags on Shift press, and suppress BOTH
  // OnTestKeyUp and OnKeyUp of Shift release if any mouse button was clicked.
  if (IsShiftKey(wParam)) {
    const bool isUp = (lParam & 0x80000000) != 0;
    const ULONGLONG now = ::GetTickCount64();
    if (!isUp) {
      if (!_shiftHeld) {
        const SHORT lb = ::GetAsyncKeyState(VK_LBUTTON);
        const SHORT rb = ::GetAsyncKeyState(VK_RBUTTON);
        const SHORT mb = ::GetAsyncKeyState(VK_MBUTTON);
        _shiftHeld = true;
        _shiftMouseClicked = ((lb | rb | mb) & 0x8000) != 0;
      }
    } else {
      if (_shiftSuppressW == wParam && _shiftSuppressL == lParam &&
          (now - _shiftSuppressTick) < 100) {
        *pfEaten = FALSE;
        return;
      }
      if (_shiftHeld) {
        const SHORT lb = ::GetAsyncKeyState(VK_LBUTTON);
        const SHORT rb = ::GetAsyncKeyState(VK_RBUTTON);
        const SHORT mb = ::GetAsyncKeyState(VK_MBUTTON);
        const bool mouseUsed =
            _shiftMouseClicked || (((lb | rb | mb) & 0x8001) != 0);
        _shiftHeld = false;
        _shiftMouseClicked = false;
        if (mouseUsed) {
          _shiftSuppressW = wParam;
          _shiftSuppressL = lParam;
          _shiftSuppressTick = now;
          _novaCapsTap.key_down();
          *pfEaten = FALSE;
          return;
        }
      }
    }
  }

  if (_NovaCapsShift(wParam, lParam, pfEaten))
    return;
  // 即时造短语快捷键：仅在预编辑态生效，经 IPC 由服务端（脱离宿主沙箱）启动
  // WeaselDeployer.exe /addphrase。
  if ((_status.composing || _IsComposing()) && (lParam & 0x80000000) == 0) {
    const auto hk = nova::add_phrase_hotkey();
    if (hk.enabled() && static_cast<UINT>(wParam) == hk.vk) {
      UINT cur_mod = 0;
      if (_lpbKeyState[VK_CONTROL] & 0x80)
        cur_mod |= MOD_CONTROL;
      if (_lpbKeyState[VK_MENU] & 0x80)
        cur_mod |= MOD_ALT;
      if (_lpbKeyState[VK_SHIFT] & 0x80)
        cur_mod |= MOD_SHIFT;
      if (cur_mod == (hk.mod & (MOD_CONTROL | MOD_ALT | MOD_SHIFT))) {
        ::AllowSetForegroundWindow(ASFW_ANY);
        if (m_client.NovaAction(weasel::NOVA_ACT_ADD_PHRASE, 0)) {
          *pfEaten = TRUE;
          return;
        }
      }
    }
  }
  if (!ConvertKeyEvent(static_cast<UINT>(wParam), lParam, _lpbKeyState, ke)) {
    /* Unknown key event */
    *pfEaten = FALSE;
  } else {
    // cheet key code when vertical auto reverse happened, swap up and down
    if (_cand->GetIsReposition()) {
      if (ke.keycode == ibus::Up)
        ke.keycode = ibus::Down;
      else if (ke.keycode == ibus::Down)
        ke.keycode = ibus::Up;
    }
    if (!keyCountToSimulate) {
      // 真 UI-less 模式（宿主在 UpdateUIElement 中实际自绘 1..9
      // 普通候选列表，看不到 Nova 词块树）：
      // 纯数字键直接按当前页列表选词，避免被 nova_tree_keys
      // 吞掉（nova-windows#13）。
      if (_cand->IsUILess() && _status.composing &&
          ke.mask == ibus::NULL_MASK && ke.keycode >= '1' &&
          ke.keycode <= '9') {
        const size_t cand_count = _cand->CandidateCount();
        const size_t idx = static_cast<size_t>(ke.keycode - '1');
        if (idx < cand_count) {
          m_client.NovaAction(weasel::NOVA_ACT_SELECT, static_cast<int>(idx));
          *pfEaten = TRUE;
        } else {
          *pfEaten = (BOOL)m_client.ProcessKeyEvent(ke);
        }
      } else {
        *pfEaten = (BOOL)m_client.ProcessKeyEvent(ke);
        // 高负载或低帧率窗口会将连续长按退格合并进 lParam 低 16 位
        // repeatCount（nova-windows#7）： 编码态下按合并次数补发退格（上限 8
        // 次防卡顿），让长按 Backspace 顺畅连续删码。
        if (*pfEaten && _status.composing && wParam == VK_BACK &&
            !(ke.mask & ibus::RELEASE_MASK)) {
          const int repeatCount = static_cast<int>(lParam & 0xFFFF);
          if (repeatCount > 1) {
            const int extra = (repeatCount < 8 ? repeatCount : 8) - 1;
            for (int i = 0; i < extra; ++i) {
              if (!m_client.ProcessKeyEvent(ke))
                break;
            }
          }
        }
      }
    }

    if (_novaLetterJumpWindow && (wParam == VK_CAPITAL || wParam == VK_ESCAPE)) {
      // The previous key may be typed text; only retain whether it was Caps.
      const WPARAM data = static_cast<unsigned>(wParam) |
          ((static_cast<unsigned>(ke.mask) & 0xffffu) << 8) |
          ((*pfEaten ? 1u : 0u) << 24) |
          ((prevKeyEvent.keycode == ibus::Caps_Lock ? 1u : 0u) << 25) |
          ((prevfEaten ? 1u : 0u) << 26) |
          (((GetKeyState(VK_CAPITAL) & 0x01) ? 1u : 0u) << 27) |
          ((_committed ? 1u : 0u) << 28) |
          ((_status.composing ? 1u : 0u) << 29) |
          ((static_cast<unsigned>(keyCountToSimulate) & 3u) << 30);
      nova::keyhook::PostDiagnostic(_novaLetterJumpWindow, nova::keyhook::kTsfCapsDiagnosticMessage,
                   data, lParam);
    }
    if (ke.keycode == ibus::Caps_Lock) {
      if (prevKeyEvent.keycode == ibus::Caps_Lock && prevfEaten == TRUE &&
          (ke.mask & ibus::RELEASE_MASK) && (!keyCountToSimulate)) {
        const bool capsOn = (GetKeyState(VK_CAPITAL) & 0x01) != 0;
        const bool replayCaps = _committed || (!*pfEaten && _status.composing);
        if (_novaLetterJumpWindow)
          nova::keyhook::PostDiagnostic(_novaLetterJumpWindow, nova::keyhook::kTsfCapsDiagnosticMessage,
                       1, static_cast<LPARAM>((capsOn ? 1u : 0u) |
                                             (replayCaps ? 2u : 0u)));
        if (capsOn && replayCaps) {
          keyCountToSimulate = 2;
          INPUT inputs[2];
          inputs[0].type = INPUT_KEYBOARD;
          inputs[0].ki = {VK_CAPITAL, 0, 0, 0, 0};
          inputs[1].type = INPUT_KEYBOARD;
          inputs[1].ki = {VK_CAPITAL, 0, KEYEVENTF_KEYUP, 0, 0};
          const UINT sent =
              ::SendInput(sizeof(inputs) / sizeof(INPUT), inputs, sizeof(INPUT));
          if (_novaLetterJumpWindow)
            nova::keyhook::PostDiagnostic(_novaLetterJumpWindow, nova::keyhook::kTsfCapsDiagnosticMessage,
                         2, static_cast<LPARAM>(sent));
        }
        *pfEaten = TRUE;
      }
      if (keyCountToSimulate)
        keyCountToSimulate--;
    }

    prevfEaten = *pfEaten;
    prevKeyEvent = ke;
  }
  _NovaCapsShiftAfterKey(wParam, lParam);
}

namespace {
// Ctrl、Alt 的通用键和左右键分别配对，扩展位由调用方处理。
int LetterJumpModifierSlot(WPARAM key) {
  constexpr WPARAM keys[] = {VK_CONTROL, VK_LCONTROL, VK_RCONTROL,
                             VK_MENU, VK_LMENU, VK_RMENU};
  for (std::size_t i = 0; i < std::size(keys); ++i) {
    if (key == keys[i])
      return static_cast<int>(i);
  }
  return -1;
}

GUID LetterJumpGuid(unsigned group, unsigned letter) {
  GUID guid = {
      0xc9215a60, 0x47d3, 0x4e72, {0x8c, 0x6e, 0xb5, 0x91, 0xb2, 0x60, 0, 0}};
  guid.Data4[6] = static_cast<BYTE>(group);
  guid.Data4[7] = static_cast<BYTE>(letter);
  return guid;
}

UINT LetterJumpNativeModifiers(unsigned modifier) {
  return ((modifier & nova::tsf::kControl) ? TF_MOD_CONTROL : 0u) |
         ((modifier & nova::tsf::kAlt) ? TF_MOD_ALT : 0u);
}
}  // namespace

unsigned WeaselTSF::_LetterJumpPhysicalModifiers() {
  BYTE state[256] = {};
  if (!GetKeyboardState(state))
    return nova::tsf::kWindows;
  unsigned modifiers = 0;
  if ((state[VK_CONTROL] | state[VK_LCONTROL] | state[VK_RCONTROL]) & 0x80)
    modifiers |= nova::tsf::kControl;
  if ((state[VK_MENU] | state[VK_LMENU] | state[VK_RMENU]) & 0x80)
    modifiers |= nova::tsf::kAlt;
  if ((state[VK_SHIFT] | state[VK_LSHIFT] | state[VK_RSHIFT]) & 0x80)
    modifiers |= nova::tsf::kShift;
  if ((state[VK_LWIN] | state[VK_RWIN]) & 0x80)
    modifiers |= nova::tsf::kWindows;
  // Right Alt with Ctrl is conservatively left to AltGr text input.
  if ((state[VK_RMENU] & 0x80) && (modifiers & nova::tsf::kControl))
    modifiers |= nova::tsf::kAltGr;
  return modifiers;
}

bool WeaselTSF::_LetterJumpAuthorized(ITfContext* pContext) {
  if (!_novaKeyCapture.valid || !_novaLetterJumpHasFocus ||
      _novaLetterJumpAborted || _pThreadMgr == nullptr || pContext == nullptr ||
      pContext != _novaLetterJumpContext || !_status.composing ||
      _status.ascii_mode || _IsKeyboardDisabled() ||
      (_isToOpenClose && !_IsKeyboardOpen()))
    return false;
  com_ptr<ITfDocumentMgr> document;
  com_ptr<ITfContext> top;
  return _pThreadMgr->GetFocus(&document) == S_OK && document != nullptr &&
         document->GetTop(&top) == S_OK && top == pContext;
}

void WeaselTSF::_ResetLetterJumpContext() {
  // 保留已吞下按键的配对状态，直到收到对应的抬起。
  _novaLetterJumpAborted = TRUE;
  _novaLetterJumpContext = nullptr;
  _novaKeyCapture = {};
  _RefreshLetterJumpKeyHook();
  _RefreshLetterJumpPreservedKeys();
}

void WeaselTSF::_RefreshLetterJumpKeyHook() {
  const unsigned mask = _novaKeyCapture.letters.to_ulong();
  LetterJumpHookState state;
  state.armed = _LetterJumpArmed();
  // 没有跳转窗口就没人接钩子消息:武装只会白吞按键。
  state.enabled = _novaKeyCapture.valid && _novaKeyCapture.hook &&
                  _novaLetterJumpWindow != nullptr;
  state.configured = _novaKeyCapture.tsfModifier();
  state.scope = _novaKeyCapture.scope;
  state.candidateMask = mask;
  if (state == _novaLetterJumpHookState)
    return;
  if (!nova::keyhook::UpdateArmed(_novaLetterJumpWindow, state.armed,
                                  state.configured, state.scope,
                                  state.candidateMask, state.enabled))
    return;
  _novaLetterJumpHookState = state;
  // 预热钩子线程：等到第一次按下修饰键才建线程，会让首个组合键明显变慢。
  if (state.enabled)
    nova::keyhook::Start(_novaLetterJumpWindow);

}

// 最高优先级模式:钩子吞掉了修饰键边沿时,把这条边沿登记给补注入状态机,
// 这样"字母没命中"的路径会补一条完整的快捷键给应用。
void WeaselTSF::_NovaNoteHookOwnedEdge() {
  const unsigned owned =
      nova::keyhook::OwnedEdgeMask().load(std::memory_order_relaxed);
  // 仅回收从钩子导入的边沿，TSF 拦下的按键仍需配对。
  for (std::size_t slot = 0; slot < nova::tsf::LetterJumpReinject::kEdgeSlots;
       ++slot) {
    const unsigned bit = 1u << slot;
    const unsigned group = slot < 6 ? nova::keyhook::kCtrl : nova::keyhook::kAlt;
    if ((_novaHookOwnedSlots & bit) != 0 && (owned & group) == 0) {
      _novaReinject.ClearOwnedEdge(slot);
      _novaHookOwnedSlots &= ~bit;
    }
  }
  if (!owned || _novaReinject.OwnsAnyEdge())
    return;
  const unsigned vk = nova::keyhook::OwnedEdgeVk();
  const bool extended = nova::keyhook::OwnedEdgeExtended();
  const int slot = LetterJumpModifierSlot(vk);
  if (slot < 0)
    return;
  const std::size_t index =
      static_cast<std::size_t>(slot) * 2 + (extended ? 1 : 0);
  _novaReinject.NoteOwnedEdge(index, vk, extended);
  _novaHookOwnedSlots |= 1u << index;
}

// 最高优先级模式:钩子的跳转请求经消息窗口回到 UI 线程。
LRESULT CALLBACK WeaselTSF::_NovaLetterJumpWindowProc(HWND hwnd,
                                                      UINT message,
                                                      WPARAM wParam,
                                                      LPARAM lParam) {
  WeaselTSF* self =
      reinterpret_cast<WeaselTSF*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (message == nova::keyhook::kHookDiagnosticMessage) {
    const unsigned data = static_cast<unsigned>(wParam);
    const unsigned reason = data == 0 ? static_cast<unsigned>(lParam) : data >> 26;
    if (wParam == 0 && reason == nova::keyhook::kHookDiagRateLimited) {
      nova_diag::Write(nova_diag::Format(
          "keyboard diagnostic rate-limited (64 posts / 5 sec) tick=%lu",
          static_cast<unsigned long>(GetMessageTime())));
      return 0;
    }
    if (reason == nova::keyhook::kHookDiagUninstalled) {
      nova_diag::Write(nova_diag::Format(
          "keyboard hook.uninstalled event_live=0 event_unhooks=%u event_tick=%lu delivered_tick=%lu",
          data & 0x03ffffffu, static_cast<unsigned long>(static_cast<DWORD>(lParam)),
          static_cast<unsigned long>(GetMessageTime())));
      nova::keyhook::LogDiagnosticCounters("current-after-uninstalled", hwnd);
      return 0;
    }
    if (wParam == 0 && reason == nova::keyhook::kHookDiagInstalled) {
      const DWORD hookTid = nova::keyhook::HookThreadId();
      DWORD ownerPid = 0;
      const DWORD ownerTid = GetWindowThreadProcessId(hwnd, &ownerPid);
      HWND foreground = GetForegroundWindow();
      DWORD foregroundPid = 0;
      const DWORD foregroundTid =
          foreground ? GetWindowThreadProcessId(foreground, &foregroundPid) : 0;
      const HDESK hookDesktop = hookTid ? GetThreadDesktop(hookTid) : nullptr;
      const HDESK ownerDesktop = ownerTid ? GetThreadDesktop(ownerTid) : nullptr;
      const HDESK foregroundDesktop =
          foregroundTid ? GetThreadDesktop(foregroundTid) : nullptr;
      const HDESK initialDesktop = nova::keyhook::HookThreadInitialDesktop();
      auto desktopName = [](HDESK desktop) {
        wchar_t name[128] = {};
        DWORD required = 0;
        if (desktop == nullptr || !GetUserObjectInformationW(
                desktop, UOI_NAME, name, sizeof(name), &required))
          return std::string("unknown");
        char utf8[384] = {};
        if (WideCharToMultiByte(CP_UTF8, 0, name, -1, utf8, sizeof(utf8), nullptr, nullptr) == 0)
          return std::string("unknown");
        return std::string(utf8);
      };
      const std::string hookName = desktopName(hookDesktop);
      const std::string initialName = desktopName(initialDesktop);
      const std::string ownerName = desktopName(ownerDesktop);
      const std::string foregroundName = desktopName(foregroundDesktop);
      nova_diag::Write(nova_diag::Format(
          "keyboard hook.install-context hook_tid=%lu rebound=%d initial_desktop=0x%p(%s) owner=0x%p owner_pid=%lu owner_tid=%lu owner_desktop=0x%p(%s) foreground=0x%p foreground_pid=%lu foreground_tid=%lu foreground_desktop=0x%p(%s) hook_desktop=0x%p(%s) same_owner=%d same_foreground=%d",
          static_cast<unsigned long>(hookTid),
          nova::keyhook::HookThreadDesktopRebound(), reinterpret_cast<void*>(initialDesktop),
          initialName.c_str(), reinterpret_cast<void*>(hwnd),
          static_cast<unsigned long>(ownerPid), static_cast<unsigned long>(ownerTid),
          reinterpret_cast<void*>(ownerDesktop), ownerName.c_str(),
          reinterpret_cast<void*>(foreground), static_cast<unsigned long>(foregroundPid),
          static_cast<unsigned long>(foregroundTid), reinterpret_cast<void*>(foregroundDesktop),
          foregroundName.c_str(), reinterpret_cast<void*>(hookDesktop), hookName.c_str(),
          hookDesktop != nullptr && hookDesktop == ownerDesktop,
          hookDesktop != nullptr && hookDesktop == foregroundDesktop));
      nova_diag::Write(nova_diag::Format(
          "keyboard hook installed owner=0x%p tick=%lu",
          reinterpret_cast<void*>(hwnd), static_cast<unsigned long>(GetMessageTime())));
      nova::keyhook::LogDiagnosticCounters("installed-message", hwnd);
      return 0;
    }
    const char* reasonText = "unknown";
    switch (reason) {
      case nova::keyhook::kHookDiagBypassed: reasonText = "injected_bypass"; break;
      case nova::keyhook::kHookDiagSnapshotUnavailable: reasonText = "snapshot_unavailable"; break;
      case nova::keyhook::kHookDiagUnarmed: reasonText = "unarmed"; break;
      case nova::keyhook::kHookDiagNoModifier: reasonText = "no_modifier"; break;
      case nova::keyhook::kHookDiagModifierMismatch: reasonText = "modifier_mismatch"; break;
      case nova::keyhook::kHookDiagScopeMiss: reasonText = "scope_miss"; break;
      case nova::keyhook::kHookDiagDecisionPass: reasonText = "decision_pass"; break;
      case nova::keyhook::kHookDiagJumpPostFailed: reasonText = "jump_post_failed"; break;
      case nova::keyhook::kHookDiagSwallowed: reasonText = "swallowed"; break;
      case nova::keyhook::kHookDiagAltEdgePass: reasonText = "alt_edge_pass"; break;
      case nova::keyhook::kHookDiagAltRearmPostFailed: reasonText = "alt_rearm_post_failed"; break;
      case nova::keyhook::kHookDiagAltEdgeSwallowed: reasonText = "alt_edge_swallowed"; break;
      case nova::keyhook::kHookDiagAltRearmPosted: reasonText = "alt_rearm_posted"; break;
    }
    const unsigned vk = data & 0xffu;
    const char* keyName = vk == 'W' ? "W" : vk == 'J' ? "J" : "Alt";
    nova_diag::Write(nova_diag::Format(
        "keyboard hook %s: %s flags=0x%02X physical=0x%X owned=0x%X event_tick=%lu tick=%lu",
        keyName, reasonText, (data >> 8) & 0xffu, (data >> 16) & 31u,
        (data >> 21) & 31u, static_cast<unsigned long>(static_cast<DWORD>(lParam)),
        static_cast<unsigned long>(GetMessageTime())));
    return 0;
  }
  if (message == nova::keyhook::kHookKeyDiagnosticMessage) {
    const unsigned data = static_cast<unsigned>(wParam);
    nova_diag::Write(nova_diag::Format(
        "keyboard hook key vk=0x%02X flags=0x%02X scan=0x%02X extra_kind=%u event_tick=%lu tick=%lu",
        data & 0xffu, (data >> 8) & 0xffu, (data >> 16) & 0xffu,
        (data >> 24) & 3u, static_cast<unsigned long>(static_cast<DWORD>(lParam)),
        static_cast<unsigned long>(GetMessageTime())));
    return 0;
  }
  if (message == nova::keyhook::kTsfCapsDiagnosticMessage) {
    if (wParam == 1 || wParam == 2) {
      nova_diag::Write(nova_diag::Format(
          "tsf.caps-%s value=0x%X tick=%lu",
          wParam == 1 ? "release" : "replay-sent",
          static_cast<unsigned>(lParam), static_cast<unsigned long>(GetMessageTime())));
    } else {
      const unsigned data = static_cast<unsigned>(wParam);
      nova_diag::Write(nova_diag::Format(
          "tsf.key vk=0x%02X lp=0x%X mask=0x%X eaten=%u prev_caps=%u prev_eaten=%u caps=%u committed=%u composing=%u sim=%u tick=%lu",
          data & 0xffu, static_cast<unsigned>(lParam), (data >> 8) & 0xffffu,
          (data >> 24) & 1u, (data >> 25) & 1u, (data >> 26) & 1u,
          (data >> 27) & 1u, (data >> 28) & 1u, (data >> 29) & 1u,
          (data >> 30) & 3u, static_cast<unsigned long>(GetMessageTime())));
    }
    return 0;
  }
  if (message == nova::keyhook::kTsfRouteDiagnosticMessage) {
    const unsigned data = static_cast<unsigned>(wParam);
    const char* const stages[] = {
        "unknown", "entry", "synthetic_pass", "synthetic_eaten",
        "held_key_up", "unowned_key_up", "held_edge_fallthrough",
        "held_dispatch_replay", "held_continuation", "modifier_mismatch_replay",
        "modifier_mismatch_fallthrough", "modifier_not_down", "authorized",
        "outside_scope", "unauthorized", "unaccepted_replay",
        "unaccepted_fallthrough", "dispatch_failed_replay",
        "dispatch_accepted", "already_claimed"};
    const unsigned stage = (data >> 8) & 31u;
    nova_diag::Write(nova_diag::Format(
        "tsf.route key=%c phase=%s edge=%s stage=%s eaten=%d configured=%u physical=0x%X scope=%u armed=%u hook=%u tick=%lu",
        static_cast<char>(data & 0xffu), (data & (1u << 13)) ? "real" : "test",
        (data & (1u << 14)) ? "up" : "down",
        stage < sizeof(stages) / sizeof(stages[0]) ? stages[stage] : "unknown",
        static_cast<int>((data >> 15) & 3u) - 1, (data >> 17) & 7u,
        (data >> 20) & 31u, (data >> 25) & 3u, (data >> 28) & 1u,
        (data >> 27) & 1u, static_cast<unsigned long>(GetMessageTime())));
    return 0;
  }
  if (message == nova::keyhook::kTsfPreservedDiagnosticMessage) {
    const unsigned data = static_cast<unsigned>(lParam);
    nova_diag::Write(nova_diag::Format(
        "tsf.preserved key=%c modifier=%u physical=0x%X continuation=%u authorized=%u claimed=%u attempted=%u accepted=%u replay_attempted=%u eaten=%u tick=%lu",
        static_cast<char>(wParam), data & 3u, (data >> 2) & 31u,
        (data >> 7) & 1u, (data >> 8) & 1u, (data >> 9) & 1u,
        (data >> 10) & 1u, (data >> 11) & 1u, (data >> 12) & 1u,
        (data >> 13) & 1u, static_cast<unsigned long>(GetMessageTime())));
    nova::keyhook::LogDiagnosticCounters("preserved-message", hwnd);
    return 0;
  }
  if (message == nova::keyhook::kTsfReplayDiagnosticMessage) {
    const unsigned data = static_cast<unsigned>(lParam);
    nova_diag::Write(nova_diag::Format(
        "tsf.replay key=%c requested=%u sent=%u tick=%lu",
        static_cast<char>(wParam), data & 0xffffu, (data >> 16) & 0xffffu,
        static_cast<unsigned long>(GetMessageTime())));
    return 0;
  }
  if (message == nova::keyhook::kTsfJumpDiagnosticMessage) {
    const unsigned data = static_cast<unsigned>(wParam);
    nova_diag::Write(nova_diag::Format(
        "tsf.jump key=%c modifier=%u context=%u authorized=%u in_set=%u scope=%u dispatch_attempted=%u dispatched=%u replay_attempted=%u result_tick=%lu",
        static_cast<char>(data & 0xffu), (data >> 8) & 3u,
        (data >> 10) & 1u, (data >> 11) & 1u, (data >> 12) & 1u,
        (data >> 13) & 3u, (data >> 15) & 1u, (data >> 16) & 1u,
        (data >> 17) & 1u, static_cast<unsigned long>(static_cast<DWORD>(lParam))));
    return 0;
  }
  if (message == nova::keyhook::kJumpMessage) {
    if (self != NULL)
      self->_NovaLetterJumpChord(static_cast<int>(wParam));
    return 0;
  }
  return DefWindowProcW(hwnd, message, wParam, lParam);
}

// 保留键和钩子回调都可能先于 Test 到达。只补发有修饰键的完整组合。
bool WeaselTSF::_NovaReplayLetter(unsigned key) {
  _NovaNoteHookOwnedEdge();
  if (!_novaReinject.OwnsAnyEdge())
    return false;
  const auto events = _novaReinject.BuildChord(key, false);
  _novaReinject.ExpectSent(events, GetTickCount64());
  _NovaSendChord(events);
  return true;
}

// 最高优先级模式:钩子吞掉了字母之后,由 UI 线程执行跳转(与普通按键路径
// 同一线程)。
void WeaselTSF::_NovaLetterJumpChord(int letterIndex) {
  if (letterIndex < 0 || letterIndex > 25)
    return;
  const unsigned key = static_cast<unsigned>('A' + letterIndex);
  com_ptr<ITfContext> context = _novaLetterJumpContext;
  const bool hasContext = context != nullptr;
  const bool authorized = hasContext && _LetterJumpAuthorized(context);
  const bool inSet = _novaKeyCapture.captures(letterIndex);
  const auto logJump = [&](bool attempted, bool dispatched, bool replayed) {
    if (_novaLetterJumpWindow && (key == 'W' || key == 'J')) {
      const WPARAM data = key | ((_novaKeyCapture.tsfModifier() & 3u) << 8) |
          ((hasContext ? 1u : 0u) << 10) | ((authorized ? 1u : 0u) << 11) |
          ((inSet ? 1u : 0u) << 12) | ((_novaKeyCapture.scope & 3u) << 13) |
          ((attempted ? 1u : 0u) << 15) | ((dispatched ? 1u : 0u) << 16) |
          ((replayed ? 1u : 0u) << 17);
      nova::keyhook::PostDiagnostic(_novaLetterJumpWindow,
          nova::keyhook::kTsfJumpDiagnosticMessage, data, GetTickCount());
    }
  };
  if (!hasContext || !authorized || !inSet) {
    const bool replayed = _NovaReplayLetter(key);
    logJump(false, false, replayed);
    return;
  }
  const bool dispatched = _DispatchLetterJump(context, key);
  const bool replayed = dispatched ? false : _NovaReplayLetter(key);
  logJump(true, dispatched, replayed);
}

// 修饰键可能投递到另一个上下文。只检查组字状态，派发字母时再核对焦点。
bool WeaselTSF::_LetterJumpArmed() {
  return _novaKeyCapture.valid &&
         (_novaKeyCapture.scope == 1 || _novaKeyCapture.letters.any()) &&
         _novaLetterJumpHasFocus && !_novaLetterJumpAborted &&
         _status.composing && !_status.ascii_mode && !_IsKeyboardDisabled() &&
         !(_isToOpenClose && !_IsKeyboardOpen());
}

bool WeaselTSF::_DispatchLetterJump(ITfContext* pContext,
                                    WPARAM key) {
  if (!_LetterJumpAuthorized(pContext))
    return false;
  _fTestKeyDownPending = FALSE;
  _fTestKeyUpPending = FALSE;
  // Preserve the original chord even when the hook owned its modifier edges.
  const bool accepted = m_client.ProcessKeyEvent(
      weasel::KeyEvent(static_cast<UINT>('a' + key - 'A'),
                       _novaKeyCapture.modifier));
  if (accepted)
    _UpdateComposition(pContext, true);
  return accepted;
}

bool WeaselTSF::_RouteLetterJumpKey(ITfContext* pContext,
                                    WPARAM wParam,
                                    LPARAM lParam,
                                    BOOL* pfEaten,
                                    bool realEvent) {
  // Nova 最高优先级模式:状态变化时装/拆低层钩子(状态没变时这里是纯比较)。
  _RefreshLetterJumpKeyHook();
  const unsigned configured = _novaKeyCapture.tsfModifier();
  // 钩子吞掉修饰键按下后，这个修饰键没有进输入队列，本线程的键盘状态里也就
  // 看不到它。把钩子自维护的边沿并进来，这类字母才照常判定：未命中时走整条
  // 补注入，而不是把裸字母漏给应用（约定见 NovaKeyHook.h 的 OwnedEdgeMask）。
  const unsigned physical =
      _LetterJumpPhysicalModifiers() | nova::keyhook::OwnedEdgeMask().load(
                                           std::memory_order_relaxed);
  // Registrations follow the latest plugin snapshot.
  _RefreshLetterJumpPreservedKeys();
  const bool keyUp = (static_cast<ULONG_PTR>(lParam) & 0x80000000u) != 0;
  const bool diagnosticAltLetter =
      (wParam == 'W' || wParam == 'J') &&
      (((static_cast<ULONG_PTR>(lParam) & 0x20000000u) != 0) ||
       (physical & nova::tsf::kAlt) != 0);
  enum : unsigned {
    kEntry = 1, kSyntheticPass, kSyntheticEaten, kHeldKeyUp, kUnownedKeyUp,
    kHeldFallthrough, kHeldReplay, kHeldContinuation, kMismatchReplay,
    kMismatchFallthrough, kModifierNotDown, kAuthorized, kOutsideScope,
    kUnauthorized, kUnacceptedReplay, kUnacceptedFallthrough,
    kDispatchReplay, kDispatchAccepted, kAlreadyClaimed
  };
  const auto logRoute = [&](unsigned stage, int eaten) {
    if (diagnosticAltLetter && _novaLetterJumpWindow) {
      const WPARAM data = static_cast<unsigned>(wParam) | (stage << 8) |
          ((realEvent ? 1u : 0u) << 13) | ((keyUp ? 1u : 0u) << 14) |
          (static_cast<unsigned>(eaten + 1) << 15) | ((configured & 7u) << 17) |
          ((physical & 31u) << 20) | ((_novaKeyCapture.scope & 3u) << 25) |
          ((_novaLetterJumpHookState.enabled ? 1u : 0u) << 27) |
          ((_novaLetterJumpHookState.armed ? 1u : 0u) << 28);
      nova::keyhook::PostDiagnostic(_novaLetterJumpWindow, nova::keyhook::kTsfRouteDiagnosticMessage,
                   data, 0);
    }
  };
  logRoute(kEntry, -1);
  // Nova 定位修饰键边沿归属：六个 vk 全部覆盖（Ctrl/Alt 各左右两侧）。
  // 槽位按 (vk, extended) 组合编号，每组独立配对：左 Ctrl 的 down 不会被
  // 右 Ctrl 的 up 吃掉，反之亦然。
  const bool modifierRepeat =
      (static_cast<ULONG_PTR>(lParam) & 0x40000000u) != 0;
  const bool modifierExtended =
      (static_cast<ULONG_PTR>(lParam) & 0x01000000u) != 0;
  const ULONGLONG now = GetTickCount64();
  // Nova 合成事件护栏：补注入的按键会回到本进程的回调。它们不能再参与定位判定，
  // 也不能再触发一次补注入（否则就是「注入 → 被吞 → 再注入」的循环）。
  // 1 = 合成事件的 Test 阶段：原样交给应用；2 = 合成事件的 Real 阶段：Test 阶段
  // 已经交付，吞掉以免重复投递；0 = 不是合成事件。
  const int synthetic = _novaReinject.MatchSynthetic(
      static_cast<unsigned>(wParam), modifierExtended, keyUp, realEvent, now);
  if (synthetic == 1) {
    // 应用必须收到注入的那一份；Rime 收不到（return true 短路普通路径）。
    *pfEaten = FALSE;
    logRoute(kSyntheticPass, 0);
    return true;
  }
  if (synthetic == 2) {
    *pfEaten = TRUE;
    logRoute(kSyntheticEaten, 1);
    return true;
  }
  const int modifierSlot = LetterJumpModifierSlot(wParam);
  if (modifierSlot >= 0) {
    const unsigned modifierGroup =
        modifierSlot < 3 ? nova::tsf::kControl : nova::tsf::kAlt;
    const int slot = modifierSlot * 2 + (modifierExtended ? 1 : 0);
    bool& bypass = _novaModifierEdgeBypass[slot];
    if (!keyUp && !modifierRepeat && (configured & modifierGroup) != 0 &&
        _LetterJumpArmed())
      nova::keyhook::OnModifierPressed(modifierGroup);
    bool& judged = _novaModifierEdgeJudged[slot];
    // 抬起、重复按下和 Real 阶段沿用首次判定，避免应用只收到半个组合键。
    if (keyUp || (judged && (modifierRepeat || bypass || realEvent))) {
      if (bypass) {
        *pfEaten = TRUE;
        if (keyUp) {
          judged = false;
          if (realEvent) {
            bypass = false;
            _novaReinject.ClearOwnedEdge(static_cast<std::size_t>(slot));
          }
        }
        return true;
      }
      return false;
    }
    const bool rightAlt =
        wParam == VK_RMENU || (wParam == VK_MENU && modifierExtended);
    const bool altGrChord = rightAlt && (physical & nova::tsf::kControl) != 0;
    const unsigned physicalWithKey = physical | modifierGroup;
    // 钩子已经接管输入时，这条修饰键边沿归钩子所有。两层都吞会让后续字母
    // 读到 physical=0 而漏成裸字母，所以备用捕获只在钩子未启用时生效。
    const bool owned = !altGrChord && (configured & modifierGroup) != 0 &&
                       (physicalWithKey & ~configured) == 0 &&
                       _LetterJumpArmed() &&
                       !_novaLetterJumpHookState.enabled;
    judged = true;
    bypass = owned;
    if (owned) {
      // 记住这次被吞掉的修饰键按下（vk + extended）：补注入时原样复现同一侧。
      _novaReinject.NoteOwnedEdge(static_cast<std::size_t>(slot),
                                  static_cast<unsigned>(wParam),
                                  modifierExtended);
      *pfEaten = TRUE;
      return true;
    }
    _novaReinject.ClearOwnedEdge(static_cast<std::size_t>(slot));
    return false;
  }
  _NovaNoteHookOwnedEdge();
  // Nova 补注入：输入法占住了修饰键边沿（应用没看到它的 down/up），而当前键
  // 不构成定位命中 —— 应用绝不能收到裸键，必须补一条完整的快捷键。
  const auto reinjectChord = [&](WPARAM key) -> bool {
    if (!_novaReinject.OwnsAnyEdge())
      return false;  // 没有被吞掉的修饰键：应用本来就拿到了完整组合
    if (_novaReinject.HoldsKey(static_cast<unsigned>(key), modifierExtended,
                               now)) {
      // 同一个物理按下的第二个阶段（Test → Real）：只吞掉，不再注入一次。
      return true;
    }
    const std::vector<nova::tsf::LetterJumpChordEvent> events =
        _novaReinject.BuildChord(static_cast<unsigned>(key), modifierExtended);
    if (events.empty())
      return false;
    _novaReinject.HoldKey(static_cast<unsigned>(key), modifierExtended, now);
    _novaReinject.ExpectSent(events, now);
    _NovaSendChord(events);
    return true;
  };
  // 已补发完整组合，物理抬起不能再传给应用。
  if (keyUp && _novaReinject.HoldsKey(static_cast<unsigned>(wParam),
                                      modifierExtended, now)) {
    *pfEaten = TRUE;
    if (realEvent)
      _novaReinject.ReleaseHeldKey(static_cast<unsigned>(wParam),
                                   modifierExtended);
    return true;
  }
  if (wParam < 'A' || wParam > 'Z') {
    const bool foreignModifier = wParam == VK_SHIFT || wParam == VK_LSHIFT ||
                                 wParam == VK_RSHIFT || wParam == VK_LWIN ||
                                 wParam == VK_RWIN || wParam == VK_CAPITAL;
    if (!keyUp && !foreignModifier && reinjectChord(wParam)) {
      // 武装状态下被吞掉修饰键 + 非字母键：整条快捷键成对放行给应用。
      *pfEaten = TRUE;
      return true;
    }
    return false;
  }
  const unsigned letter = static_cast<unsigned>(wParam - 'A');
  const std::uint32_t keyInfo = static_cast<std::uint32_t>(lParam);
  if (keyUp) {
    if (_novaLetterJumpDispatch.held(letter)) {
      *pfEaten = TRUE;
      if (realEvent)
        _novaLetterJumpDispatch.release(letter, keyInfo);
      logRoute(kHeldKeyUp, 1);
      return true;
    }
    // 定位不持有这次抬起：不吞、不派发，键继续走普通路径。
    logRoute(kUnownedKeyUp, 0);
    return false;
  }
  const auto phase = realEvent ? nova::tsf::LetterJumpDispatch::Phase::Real
                               : nova::tsf::LetterJumpDispatch::Phase::Test;
  const auto rejectJump = [&]() {
    _novaLetterJumpDispatch.release(letter, keyInfo);
    *pfEaten = reinjectChord(wParam);
  };
  if (_novaLetterJumpDispatch.held(letter)) {
    // 丢失抬起后，松开修饰键再按同一字母应当作为普通按键处理。
    const bool repeatEdge = (keyInfo & 0x40000000u) != 0;
    const bool continuation =
        _novaLetterJumpDispatch.sameKey(letter, keyInfo) &&
        (repeatEdge || nova::tsf::ExactLetterJumpModifier(
                           _novaLetterJumpDispatch.modifier(letter), physical));
    if (!continuation) {
      _novaLetterJumpDispatch.release(letter);
      // 落到下面的「全新按下」判定。
    } else {
      if (!nova::tsf::ExactLetterJumpModifier(
              _novaLetterJumpDispatch.modifier(letter), physical) &&
          !_novaLetterJumpDispatch.paired(letter, phase, keyInfo)) {
        *pfEaten = FALSE;
        logRoute(kHeldFallthrough, 0);
        return true;
      }
      const bool fresh = _novaLetterJumpDispatch.claim(
          letter, phase, keyInfo, _novaLetterJumpDispatch.modifier(letter));
      *pfEaten = TRUE;
      const bool stillAuthorized =
          _LetterJumpAuthorized(pContext) &&
          _novaLetterJumpDispatch.modifier(letter) == configured &&
          nova::tsf::ExactLetterJumpModifier(configured, physical) &&
          _novaKeyCapture.captures(letter);
      if (fresh && stillAuthorized &&
          !_DispatchLetterJump(pContext, wParam)) {
        rejectJump();
        logRoute(kHeldReplay, *pfEaten);
        return true;
      }
      logRoute(kHeldContinuation, *pfEaten);
      return true;  // Previously eaten down cannot leak its Real/repeat edge.
    }
  }
  if (!nova::tsf::ExactLetterJumpModifier(configured, physical)) {
    if (physical & (nova::tsf::kControl | nova::tsf::kAlt)) {
      // 修饰键被输入法吞掉了，但这个键的组合对不上（多一个 Shift/Win/AltGr）：
      // 也不能把裸键放给应用 —— 补一条完整的快捷键。
      if (reinjectChord(wParam)) {
        *pfEaten = TRUE;
        logRoute(kMismatchReplay, 1);
        return true;
      }
      *pfEaten = FALSE;  // Preserve extra Shift/Win/AltGr in the official path.
      logRoute(kMismatchFallthrough, 0);
      return true;
    }
    logRoute(kModifierNotDown, -1);
    return false;
  }
  // ITfKeyEventSink Test/Real is authoritative for consumption; PreserveKey is
  // an optional early callback route and may fail for host-reserved Alt chords.
  const bool authorized = _LetterJumpAuthorized(pContext);
  const bool allowed = _novaKeyCapture.captures(letter);
  *pfEaten = authorized && allowed;
  logRoute(authorized ? (allowed ? kAuthorized : kOutsideScope)
                      : kUnauthorized,
           *pfEaten);
  if (!*pfEaten) {
    // 这个键本来要进应用，而输入法吞掉了修饰键 —— 绝不能让裸字母进应用：
    // 补一条完整的快捷键回去（scope 1 授权时字母已被吞掉，不会走到这里）。
    if (reinjectChord(wParam)) {
      *pfEaten = TRUE;
      logRoute(kUnacceptedReplay, 1);
      return true;
    }
    logRoute(kUnacceptedFallthrough, 0);
    return true;
  }
  const bool claimed =
      _novaLetterJumpDispatch.claim(letter, phase, keyInfo, configured);
  if (claimed && !_DispatchLetterJump(pContext, wParam)) {
    rejectJump();
    logRoute(kDispatchReplay, *pfEaten);
    return true;
  }
  logRoute(claimed ? kDispatchAccepted : kAlreadyClaimed, *pfEaten);
  return true;
}

// Nova 补注入：把一整条快捷键送回应用。修饰键的 vk 与 extended 位和被输入法
// 吞掉的那次按下完全一致（右 Alt = VK_RMENU + extended，左 Ctrl = VK_LCONTROL
// 无 extended）。一批之内完成「修饰键 down → 键 down → 键 up → 修饰键 up」，
// 绝不给应用留下按住的修饰键。
void WeaselTSF::_NovaSendChord(
    const std::vector<nova::tsf::LetterJumpChordEvent>& events) {
  if (events.empty())
    return;
  std::vector<INPUT> inputs;
  inputs.reserve(events.size());
  for (const auto& event : events) {
    INPUT input = {};
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = static_cast<WORD>(event.vk);
    input.ki.wScan =
        static_cast<WORD>(MapVirtualKeyW(event.vk, MAPVK_VK_TO_VSC));
    input.ki.dwExtraInfo = nova::keyhook::kChordReplayTag;
    input.ki.dwFlags = event.extended ? KEYEVENTF_EXTENDEDKEY : 0u;
    if (event.up)
      input.ki.dwFlags |= KEYEVENTF_KEYUP;
    inputs.push_back(input);
  }
  const UINT sent = ::SendInput(static_cast<UINT>(inputs.size()), inputs.data(),
                                sizeof(INPUT));
  if (_novaLetterJumpWindow) {
    for (const auto& event : events) {
      if ((event.vk == 'W' || event.vk == 'J') && !event.up) {
        const LPARAM counts = static_cast<LPARAM>((inputs.size() & 0xffffu) |
                                                   ((sent & 0xffffu) << 16));
        nova::keyhook::PostDiagnostic(_novaLetterJumpWindow, nova::keyhook::kTsfReplayDiagnosticMessage,
                     event.vk, counts);
        break;
      }
    }
  }
  if (sent == inputs.size())
    return;
  // 部分投递（例如 UIPI 拦截）：把抬起补发出去，绝不让应用卡住修饰键。
  std::vector<INPUT> release;
  for (const auto& input : inputs) {
    if (input.ki.dwFlags & KEYEVENTF_KEYUP)
      release.push_back(input);
  }
  if (!release.empty())
    ::SendInput(static_cast<UINT>(release.size()), release.data(),
                sizeof(INPUT));
}

void WeaselTSF::_RefreshLetterJumpPreservedKeys() {
  if (_novaLetterJumpMgr == nullptr)
    return;
  const unsigned wanted = _LetterJumpAuthorized(_novaLetterJumpContext)
                              ? _novaKeyCapture.tsfModifier()
                              : 0;
  const DWORD scope = _novaKeyCapture.scope;
  const auto& letters = _novaKeyCapture.letters;
  if (wanted == _novaLetterJumpAppliedModifier &&
      scope == _novaLetterJumpAppliedScope &&
      letters == _novaLetterJumpAppliedLetters &&
      !_novaLetterJumpRegistrationRetry)
    return;
  _novaLetterJumpAppliedModifier = wanted;
  _novaLetterJumpAppliedScope = scope;
  _novaLetterJumpAppliedLetters = letters;
  _novaLetterJumpRegistrationRetry = FALSE;
  for (unsigned group = 0; group < 3; ++group) {
    const unsigned modifier = group + 1;
    for (unsigned letter = 0; letter < 26; ++letter) {
      TF_PRESERVEDKEY key = {static_cast<UINT>('A' + letter),
                             LetterJumpNativeModifiers(modifier)};
      const GUID guid = LetterJumpGuid(group, letter);
      bool& owned = _novaLetterJumpOwned[group][letter];
      const bool wantedKey =
          wanted == modifier && (scope == 1 || letters[letter]);
      if (owned && !wantedKey) {
        if (SUCCEEDED(_novaLetterJumpMgr->UnpreserveKey(guid, &key))) {
          owned = false;
        } else {
          _novaLetterJumpRegistrationRetry = TRUE;
        }
      } else if (!owned && wantedKey) {
        if (SUCCEEDED(_novaLetterJumpMgr->PreserveKey(
                _tfClientId, guid, &key, L"Nova letter locator", 19))) {
          owned = true;
        } else {
          _novaLetterJumpRegistrationRetry = TRUE;
        }
      }
    }
  }
}

STDMETHODIMP WeaselTSF::OnSetFocus(BOOL fForeground) {
  _novaLetterJumpHasFocus = fForeground;
  if (!fForeground)
    _novaKeyCapture = {};
  _RefreshLetterJumpKeyHook();
  try {
    _needSurroundingSync = true;
    _hadExternalEdit = false;
    _focusResetPending = true;
    if (fForeground) {
      m_client.FocusIn();
      if (m_client.Echo()) {
        m_client.ProcessKeyEvent(0);
        weasel::ResponseParser parser(NULL, NULL, &_status, NULL,
                                      &_cand->style());
        if (m_client.GetResponseData(std::ref(parser)))
          _UpdateLanguageBar(_status);
      }
    } else {
      _shiftHeld = false;
      _shiftMouseClicked = false;
      m_client.FocusOut();
      _LeaveComposition();
    }
  } catch (...) {
  }

  _RefreshLetterJumpPreservedKeys();
  return S_OK;
}

/* Some apps sends strange OnTestKeyDown/OnKeyDown combinations:
 *  Some sends OnKeyDown() only. (QQ2012)
 *  Some sends multiple OnTestKeyDown() for a single key event. (MS WORD 2010
 * x64)
 *
 * We assume every key event will eventually cause a OnKeyDown() call.
 * We use _fTestKeyDownPending to omit multiple OnTestKeyDown() calls,
 *  and for OnKeyDown() to check if the key has already been sent to the server.
 */

STDMETHODIMP WeaselTSF::OnTestKeyDown(ITfContext* pContext,
                                      WPARAM wParam,
                                      LPARAM lParam,
                                      BOOL* pfEaten) {
  if (_RouteLetterJumpKey(pContext, wParam, lParam, pfEaten, false))
    return S_OK;
  try {
    _fTestKeyUpPending = FALSE;
    const ULONGLONG now = ::GetTickCount64();
    // 仅当同一虚拟键在短时间窗口内重复探测（如 Word x64 连续发两次
    // OnTestKeyDown）才复用结果； 防止魔兽世界、Qt、Java 等宿主发了
    // OnTestKeyDown 却不调 OnKeyDown 时吞掉下一颗真实按键（rime/weasel#983）。
    if (_fTestKeyDownPending && wParam == _testKeyDownWParam &&
        (now - _testKeyDownTick) < 200) {
      *pfEaten = TRUE;
      return S_OK;
    }
    _fTestKeyDownPending = FALSE;
    const bool wasComposing = _status.composing || _IsComposing();
    if (!wasComposing && _needSurroundingSync && wParam >= 'A' &&
        wParam <= 'Z' &&
        ((::GetKeyState(VK_CONTROL) | ::GetKeyState(VK_MENU) |
          ::GetKeyState(VK_LWIN) | ::GetKeyState(VK_RWIN)) &
         0x8000) == 0 &&
        !_status.ascii_mode) {
      _SyncSurroundingContext(pContext);
    }
    _ProcessKeyEvent(wParam, lParam, pfEaten);
    if (!wasComposing && !*pfEaten && !IsShiftKey(wParam) &&
        !IsOtherModifier(wParam)) {
      _needSurroundingSync = true;
      _hadExternalEdit = true;
    }
    // Skip TF_ES_READWRITE edit session on pure English pass-through keys
    // (improves game FPS #1500 & avoids Win11 24H2 copy-underline bug #1529).
    const bool isModeKey = IsShiftKey(wParam) || wParam == VK_CAPITAL;
    if (*pfEaten || _status.composing || _IsComposing() || isModeKey)
      _UpdateComposition(pContext, true);
    if (*pfEaten) {
      _fTestKeyDownPending = TRUE;
      _testKeyDownWParam = wParam;
      _testKeyDownTick = now;
    }
  } catch (...) {
    if (pfEaten)
      *pfEaten = FALSE;
  }
  return S_OK;
}

STDMETHODIMP WeaselTSF::OnKeyDown(ITfContext* pContext,
                                  WPARAM wParam,
                                  LPARAM lParam,
                                  BOOL* pfEaten) {
  if (_RouteLetterJumpKey(pContext, wParam, lParam, pfEaten, true))
    return S_OK;
  try {
    _fTestKeyUpPending = FALSE;
    const ULONGLONG now = ::GetTickCount64();
    const bool matchedPending = _fTestKeyDownPending &&
                                wParam == _testKeyDownWParam &&
                                (now - _testKeyDownTick) < 250;
    _fTestKeyDownPending = FALSE;
    if (matchedPending) {
      *pfEaten = TRUE;
    } else {
      const bool wasComposing = _status.composing || _IsComposing();
      if (!wasComposing && _needSurroundingSync && wParam >= 'A' &&
          wParam <= 'Z' &&
          ((::GetKeyState(VK_CONTROL) | ::GetKeyState(VK_MENU) |
            ::GetKeyState(VK_LWIN) | ::GetKeyState(VK_RWIN)) &
           0x8000) == 0 &&
          !_status.ascii_mode) {
        _SyncSurroundingContext(pContext);
      }
      _ProcessKeyEvent(wParam, lParam, pfEaten);
      if (!wasComposing && !*pfEaten && !IsShiftKey(wParam) &&
          !IsOtherModifier(wParam)) {
        _needSurroundingSync = true;
        _hadExternalEdit = true;
      }
      const bool isModeKey = IsShiftKey(wParam) || wParam == VK_CAPITAL;
      if (*pfEaten || _status.composing || _IsComposing() || isModeKey)
        _UpdateComposition(pContext, true);
    }
  } catch (...) {
    if (pfEaten)
      *pfEaten = FALSE;
  }
  return S_OK;
}

STDMETHODIMP WeaselTSF::OnTestKeyUp(ITfContext* pContext,
                                    WPARAM wParam,
                                    LPARAM lParam,
                                    BOOL* pfEaten) {
  if (_RouteLetterJumpKey(pContext, wParam, lParam, pfEaten, false))
    return S_OK;
  try {
    _fTestKeyDownPending = FALSE;
    const ULONGLONG now = ::GetTickCount64();
    if (_fTestKeyUpPending && wParam == _testKeyUpWParam &&
        (now - _testKeyUpTick) < 200) {
      *pfEaten = TRUE;
      return S_OK;
    }
    _fTestKeyUpPending = FALSE;
    _ProcessKeyEvent(wParam, lParam, pfEaten);
    const bool isModeKey = IsShiftKey(wParam) || wParam == VK_CAPITAL;
    if (*pfEaten || _status.composing || _IsComposing() || isModeKey)
      _UpdateComposition(pContext, true);
    if (*pfEaten) {
      _fTestKeyUpPending = TRUE;
      _testKeyUpWParam = wParam;
      _testKeyUpTick = now;
    }
  } catch (...) {
    if (pfEaten)
      *pfEaten = FALSE;
  }
  return S_OK;
}

STDMETHODIMP WeaselTSF::OnKeyUp(ITfContext* pContext,
                                WPARAM wParam,
                                LPARAM lParam,
                                BOOL* pfEaten) {
  if (_RouteLetterJumpKey(pContext, wParam, lParam, pfEaten, true))
    return S_OK;
  try {
    _fTestKeyDownPending = FALSE;
    const ULONGLONG now = ::GetTickCount64();
    const bool matchedPending = _fTestKeyUpPending &&
                                wParam == _testKeyUpWParam &&
                                (now - _testKeyUpTick) < 250;
    _fTestKeyUpPending = FALSE;
    if (matchedPending) {
      *pfEaten = TRUE;
    } else {
      _ProcessKeyEvent(wParam, lParam, pfEaten);
      const bool isModeKey = IsShiftKey(wParam) || wParam == VK_CAPITAL;
      if (!_async_edit &&
          (*pfEaten || _status.composing || _IsComposing() || isModeKey))
        _UpdateComposition(pContext, true);
    }
  } catch (...) {
    if (pfEaten)
      *pfEaten = FALSE;
  }
  return S_OK;
}

STDMETHODIMP WeaselTSF::OnPreservedKey(ITfContext* pContext,
                                       REFGUID rguid,
                                       BOOL* pfEaten) {
  _RefreshLetterJumpPreservedKeys();
  *pfEaten = FALSE;
  for (unsigned group = 0; group < 3; ++group) {
    for (unsigned letter = 0; letter < 26; ++letter) {
      if (!IsEqualGUID(rguid, LetterJumpGuid(group, letter)))
        continue;
      const unsigned modifier = group + 1;
      const unsigned physical = _LetterJumpPhysicalModifiers();
      const bool continuation =
          _novaLetterJumpDispatch.held(letter) &&
          _novaLetterJumpDispatch.modifier(letter) == modifier &&
          nova::tsf::ExactLetterJumpModifier(modifier, physical);
      const bool authorized = nova::tsf::CanDispatchPreservedLetterJump(
          _novaLetterJumpOwned[group][letter],
          _LetterJumpAuthorized(pContext) &&
              modifier == _novaKeyCapture.tsfModifier() &&
              _novaKeyCapture.captures(letter),
          modifier, physical);
      const bool diagnosticKey = (modifier & nova::tsf::kAlt) != 0 &&
          (letter == ('W' - 'A') || letter == ('J' - 'A'));
      const auto logPreserved = [&](bool claimed, bool attempted,
                                    bool accepted, bool replayed) {
        if (diagnosticKey && _novaLetterJumpWindow) {
          const LPARAM data = (modifier & 3u) | ((physical & 31u) << 2) |
              ((continuation ? 1u : 0u) << 7) | ((authorized ? 1u : 0u) << 8) |
              ((claimed ? 1u : 0u) << 9) | ((attempted ? 1u : 0u) << 10) |
              ((accepted ? 1u : 0u) << 11) | ((replayed ? 1u : 0u) << 12) |
              ((*pfEaten ? 1u : 0u) << 13);
          nova::keyhook::PostDiagnostic(_novaLetterJumpWindow,
                       nova::keyhook::kTsfPreservedDiagnosticMessage,
                       'A' + letter, data);
        }
      };
      if (!continuation && !authorized) {
        logPreserved(false, false, false, false);
        return S_OK;
      }
      *pfEaten = TRUE;
      const bool claimed = _novaLetterJumpDispatch.claim(
          letter, nova::tsf::LetterJumpDispatch::Phase::Preserved, 0, modifier);
      const bool dispatched = claimed && authorized;
      bool dispatchAccepted = false;
      bool replayed = false;
      if (dispatched) {
        dispatchAccepted = _DispatchLetterJump(pContext, 'A' + letter);
        if (!dispatchAccepted) {
          replayed = _NovaReplayLetter('A' + letter);
          *pfEaten = replayed;
          // 补发后保留这次按下，后续 Test/Real 不能再次派发。
          if (!*pfEaten)
            _novaLetterJumpDispatch.release(letter);
        }
      }
      logPreserved(claimed, dispatched, dispatchAccepted, replayed);
      return S_OK;
    }
  }
  // 未知 GUID 没有对应的定位快捷键。
  return S_OK;
}

BOOL WeaselTSF::_InitKeyEventSink() {
  com_ptr<ITfKeystrokeMgr> pKeystrokeMgr;
  HRESULT hr;

  if (_pThreadMgr->QueryInterface(&pKeystrokeMgr) != S_OK)
    return FALSE;

  hr = pKeystrokeMgr->AdviseKeyEventSink(_tfClientId, (ITfKeyEventSink*)this,
                                         TRUE);

  return (hr == S_OK);
}

void WeaselTSF::_UninitKeyEventSink() {
  com_ptr<ITfKeystrokeMgr> pKeystrokeMgr;

  if (_pThreadMgr->QueryInterface(&pKeystrokeMgr) != S_OK)
    return;

  pKeystrokeMgr->UnadviseKeyEventSink(_tfClientId);
}

BOOL WeaselTSF::_InitPreservedKey() {
  // A failed cleanup still belongs to the old manager; never reuse that ledger
  // with another manager or silently abandon successful registrations.
  _UninitPreservedKey();
  if (_novaLetterJumpMgr != nullptr)
    return FALSE;
  const bool initialized =
      _pThreadMgr->QueryInterface(&_novaLetterJumpMgr) == S_OK;
  _novaLetterJumpAppliedModifier = static_cast<DWORD>(-1);
  _novaLetterJumpRegistrationRetry = TRUE;
  return initialized;
}

void WeaselTSF::_UninitPreservedKey() {
  _novaLetterJumpHasFocus = FALSE;
  _novaLetterJumpAborted = TRUE;
  _novaKeyCapture = {};
  _RefreshLetterJumpKeyHook();
  _novaLetterJumpDispatch.clear();
  _novaLetterJumpAppliedScope = static_cast<DWORD>(-1);
  _novaLetterJumpAppliedLetters = {};
  for (int slot = 0; slot < 12; ++slot) {
    _novaModifierEdgeBypass[slot] = false;
    _novaModifierEdgeJudged[slot] = false;
  }
  _novaReinject.Clear();
  _novaHookOwnedSlots = 0;
  _RefreshLetterJumpPreservedKeys();
  for (const auto& group : _novaLetterJumpOwned)
    for (bool owned : group)
      if (owned)
        return;
  _novaLetterJumpMgr = nullptr;
  _novaLetterJumpAppliedModifier = static_cast<DWORD>(-1);
  _novaLetterJumpRegistrationRetry = TRUE;
}
