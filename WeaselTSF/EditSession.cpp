#include "stdafx.h"
#include "WeaselTSF.h"
#include "CandidateList.h"
#include "ResponseParser.h"

STDMETHODIMP WeaselTSF::DoEditSession(TfEditCookie ec) {
  struct EditScope {
    bool& flag;
    explicit EditScope(bool& f) : flag(f) { flag = true; }
    ~EditScope() { flag = false; }
  } edit_scope(_inDoEditSession);

  try {
    // get commit string from server
    std::wstring commit;
    weasel::Config config;
    auto context = std::make_shared<weasel::Context>();
    weasel::ResponseParser parser(&commit, context.get(), &_status, &config,
                                  &_cand->style());

    bool ok = m_client.GetResponseData(std::ref(parser));

    _novaKeyCapture = ok && _status.composing
                          ? nova::ParseKeyCapture(context->nova.key_capture)
                          : nova::KeyCapture{};
    _RefreshLetterJumpKeyHook();
    _RefreshLetterJumpPreservedKeys();
    _UpdateLanguageBar(_status);

    if (ok && _status.composing) {
      _pendingUIContext = context;
      _pendingUIStatus = _status;
      _hasPendingUI = true;
    }

    if (ok && _pEditSessionContext) {
      _inlinePreedit = config.inline_preedit;
      bool compositionEnded = false;
      if (!commit.empty()) {
        // Execute Start -> InsertText -> EndComposition synchronously using the
        // already-granted edit cookie `ec`, eliminating nested async
        // edit-session races that dropped commits in Word/Office (#1573, #1508,
        // #1861, #1802).
        if (!_IsComposing()) {
          _StartCompositionSync(ec, _pEditSessionContext);
        }
        _InsertTextSync(ec, _pEditSessionContext, commit);
        _EndCompositionSync(ec, _pEditSessionContext, FALSE,
                            !_status.composing);
        compositionEnded = true;
        _committed = TRUE;
      } else {
        _committed = FALSE;
      }

      if (_status.composing && (compositionEnded || !_IsComposing())) {
        _StartCompositionSync(ec, _pEditSessionContext);
      } else if (!_status.composing && _IsComposing()) {
        _EndCompositionSync(ec, _pEditSessionContext, TRUE, TRUE);
        compositionEnded = true;
      }
      if (!_status.composing && compositionEnded) {
        _justFinishedSelfEdit = true;
      }

      // UI-less 宿主（全屏游戏注册了 ITfUIElementSink 返回 _pbShow = FALSE）：
      // 把预编辑同步进 TSF composition，保证无论真 UI-less 还是关闭了 FSO
      // 的传统独占全屏，
      // 游戏聊天框内都能直接看到正在输入的拼音字母（nova-windows#13）。
      if (_IsComposing() && (config.inline_preedit || _cand->HasUILessSink())) {
        _ShowInlinePreeditSync(ec, _pEditSessionContext, context);
      }
    }

    if (_oopUI) {
      // Out-of-process rendering (NovaServer.exe owns the single D2D/DComp
      // panel): UpdateUI first updates ITfCandidateListUIElement with zero
      // local GPU/HWND allocation so we know immediately whether a game claimed
      // true UI-less.
      _hasPendingUI = false;
      _pendingUIContext.reset();
      _UpdateUI(*context, _status);
      if (ok && _status.composing && _pEditSessionContext &&
          !_cand->IsUILess()) {
        _UpdateCompositionWindowSync(ec, _pEditSessionContext);
      }
      return S_OK;
    }

    if (_cand->IsConfirmedTrueUILess()) {
      // 已确认宿主实际拉取并自绘候选（真
      // UI-less），无需等待窗口定位，直接推送给 ITfUIElementSink。
      _hasPendingUI = false;
      _pendingUIContext.reset();
      _UpdateUI(*context, _status);
      return S_OK;
    }

    // Position the panel synchronously on `ec` before flushing pending UI so
    // frame 1 never flashes at the previous caret or previous monitor (#2001,
    // #1651).
    if (ok && _status.composing && _pEditSessionContext) {
      if (!_UpdateCompositionWindowSync(ec, _pEditSessionContext))
        _FlushPendingUI();
    } else {
      _hasPendingUI = false;
      _pendingUIContext.reset();
      _UpdateUI(*context, _status);
    }

    return S_OK;
  } catch (...) {
    _novaKeyCapture = {};
    _RefreshLetterJumpKeyHook();
    _RefreshLetterJumpPreservedKeys();
    return E_FAIL;
  }
}
