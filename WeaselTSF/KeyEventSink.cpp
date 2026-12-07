#include "stdafx.h"
#include "WeaselIPC.h"
#include "WeaselTSF.h"
#include <KeyEvent.h>
#include "CandidateList.h"
#include "ResponseParser.h"
#include <NovaOptions.h>
#include <resource.h>
#include <shellapi.h>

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
  // 即时造短语快捷键：仅在预编辑态生效，由独立进程 WeaselDeployer.exe /addphrase 弹极简小窗。
  if (_status.composing && (lParam & 0x80000000) == 0 && _cand) {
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
        const std::wstring wtext = _cand->FirstCandidateText();
        if (!wtext.empty()) {
          wchar_t tmp_dir[MAX_PATH] = {}, tmp_file[MAX_PATH] = {}, mod_path[MAX_PATH] = {};
          if (GetTempPathW(MAX_PATH, tmp_dir) > 0 &&
              GetTempFileNameW(tmp_dir, L"nvp", 0, tmp_file) > 0 &&
              GetModuleFileNameW(g_hInst, mod_path, MAX_PATH) > 0) {
            int n = WideCharToMultiByte(CP_UTF8, 0, wtext.c_str(), (int)wtext.size(),
                                        nullptr, 0, nullptr, nullptr);
            if (n > 0) {
              std::string u8(n, '\0');
              WideCharToMultiByte(CP_UTF8, 0, wtext.c_str(), (int)wtext.size(),
                                  u8.data(), n, nullptr, nullptr);
              HANDLE hf = CreateFileW(tmp_file, GENERIC_WRITE, 0, nullptr,
                                      CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
              if (hf != INVALID_HANDLE_VALUE) {
                DWORD written = 0;
                WriteFile(hf, u8.data(), static_cast<DWORD>(u8.size()), &written, nullptr);
                CloseHandle(hf);
              }
            }
            std::wstring dir(mod_path);
            size_t slash = dir.find_last_of(L"\\/");
            if (slash != std::wstring::npos)
              dir.resize(slash + 1);
            std::wstring exe = dir + L"WeaselDeployer.exe";
            std::wstring params = L"/addphrase \"" + std::wstring(tmp_file) + L"\"";
            ShellExecuteW(NULL, L"open", exe.c_str(), params.c_str(), NULL, SW_SHOWNORMAL);
            *pfEaten = TRUE;
            return;
          }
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
      // 真 UI-less 模式（宿主在 UpdateUIElement 中实际自绘 1..9 普通候选列表，看不到 Nova 词块树）：
      // 纯数字键直接按当前页列表选词，避免被 nova_tree_keys 吞掉（nova-windows#13）。
      if (_cand->IsUILess() && _status.composing && ke.mask == ibus::NULL_MASK &&
          ke.keycode >= '1' && ke.keycode <= '9') {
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
        // 高负载或低帧率窗口会将连续长按退格合并进 lParam 低 16 位 repeatCount（nova-windows#7）：
        // 编码态下按合并次数补发退格（上限 8 次防卡顿），让长按 Backspace 顺畅连续删码。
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

    if (ke.keycode == ibus::Caps_Lock) {
      if (prevKeyEvent.keycode == ibus::Caps_Lock && prevfEaten == TRUE &&
          (ke.mask & ibus::RELEASE_MASK) && (!keyCountToSimulate)) {
        if ((GetKeyState(VK_CAPITAL) & 0x01)) {
          if (_committed || (!*pfEaten && _status.composing)) {
            keyCountToSimulate = 2;
            INPUT inputs[2];
            inputs[0].type = INPUT_KEYBOARD;
            inputs[0].ki = {VK_CAPITAL, 0, 0, 0, 0};
            inputs[1].type = INPUT_KEYBOARD;
            inputs[1].ki = {VK_CAPITAL, 0, KEYEVENTF_KEYUP, 0, 0};
            ::SendInput(sizeof(inputs) / sizeof(INPUT), inputs, sizeof(INPUT));
          }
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

STDMETHODIMP WeaselTSF::OnSetFocus(BOOL fForeground) {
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
      _AbortComposition();
    }
  } catch (...) {
  }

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
  try {
    _fTestKeyUpPending = FALSE;
    const ULONGLONG now = ::GetTickCount64();
    // 仅当同一虚拟键在短时间窗口内重复探测（如 Word x64 连续发两次 OnTestKeyDown）才复用结果；
    // 防止魔兽世界、Qt、Java 等宿主发了 OnTestKeyDown 却不调 OnKeyDown 时吞掉下一颗真实按键（rime/weasel#983）。
    if (_fTestKeyDownPending && wParam == _testKeyDownWParam &&
        (now - _testKeyDownTick) < 200) {
      *pfEaten = TRUE;
      return S_OK;
    }
    _fTestKeyDownPending = FALSE;
    const bool wasComposing = _status.composing || _IsComposing();
    if (!wasComposing && _needSurroundingSync &&
        wParam >= 'A' && wParam <= 'Z' &&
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
      _UpdateComposition(pContext);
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
      if (!wasComposing && _needSurroundingSync &&
          wParam >= 'A' && wParam <= 'Z' &&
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
        _UpdateComposition(pContext);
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
      _UpdateComposition(pContext);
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
        _UpdateComposition(pContext);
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
  *pfEaten = FALSE;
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
  return TRUE;
#if 0
	com_ptr<ITfKeystrokeMgr> pKeystrokeMgr;
	if (_pThreadMgr->QueryInterface(pKeystrokeMgr.GetAddressOf()) != S_OK)
	{
		return FALSE;
	}
	TF_PRESERVEDKEY preservedKeyImeMode;

	/* Define SHIFT ONLY for now */
	preservedKeyImeMode.uVKey = VK_SHIFT;
	preservedKeyImeMode.uModifiers = TF_MOD_ON_KEYUP;

	auto hr = pKeystrokeMgr->PreserveKey(
		_tfClientId,
		GUID_IME_MODE_PRESERVED_KEY,
		&preservedKeyImeMode, L"", 0);
	
	return SUCCEEDED(hr);
#endif
}

void WeaselTSF::_UninitPreservedKey() {}
