#include "stdafx.h"
#include "WeaselTSF.h"
#include "EditSession.h"
#include "ResponseParser.h"
#include "CandidateList.h"
#include <NovaOptions.h>
#include <NovaDiagLog.h>
#include <cstdlib>

BOOL WeaselTSF::_StartCompositionSync(TfEditCookie ec, ITfContext* pContext) {
  if (!pContext)
    return FALSE;
  _inputRcSet = false;
  _cand->StartUI();

  com_ptr<ITfInsertAtSelection> pInsertAtSelection;
  com_ptr<ITfRange> pRangeComposition;
  if (pContext->QueryInterface(IID_ITfInsertAtSelection,
                               (LPVOID*)&pInsertAtSelection) != S_OK ||
      !pInsertAtSelection) {
    return FALSE;
  }
  if (pInsertAtSelection->InsertTextAtSelection(ec, TF_IAS_QUERYONLY, NULL, 0,
                                                &pRangeComposition) != S_OK ||
      !pRangeComposition) {
    return FALSE;
  }

  // Keep backward/forward gravity so starting composition at an equation or
  // object boundary in PowerPoint/Word does not pull caret inside the object
  // (#1921).
  pRangeComposition->SetGravity(ec, TF_GRAVITY_BACKWARD, TF_GRAVITY_FORWARD);

  com_ptr<ITfContextComposition> pContextComposition;
  com_ptr<ITfComposition> pComposition;
  if (pContext->QueryInterface(IID_ITfContextComposition,
                               (LPVOID*)&pContextComposition) != S_OK ||
      !pContextComposition) {
    return FALSE;
  }
  if ((pContextComposition->StartComposition(ec, pRangeComposition, this,
                                             &pComposition) == S_OK) &&
      (pComposition != NULL)) {
    _SetComposition(pComposition);

    // Only collapse and reset selection when replacing a non-empty selection;
    // skipping redundant SetSelection on an already-empty range avoids PPT
    // equation-block suction (#1921).
    BOOL fEmpty = FALSE;
    if (FAILED(pRangeComposition->IsEmpty(ec, &fEmpty)) || !fEmpty) {
      TF_SELECTION tfSelection;
      pRangeComposition->Collapse(ec, TF_ANCHOR_END);
      tfSelection.range = pRangeComposition;
      tfSelection.style.ase = TF_AE_NONE;
      tfSelection.style.fInterimChar = FALSE;
      pContext->SetSelection(ec, 1, &tfSelection);
    }
    return TRUE;
  }
  return FALSE;
}

BOOL WeaselTSF::_InsertTextSync(TfEditCookie ec,
                                ITfContext* pContext,
                                const std::wstring& text) {
  if (!pContext || _pComposition == nullptr)
    return FALSE;
  com_ptr<ITfRange> pRange;
  if (FAILED(_pComposition->GetRange(&pRange)) || !pRange)
    return FALSE;
  if (FAILED(pRange->SetText(ec, 0, text.c_str(),
                             static_cast<LONG>(text.length()))))
    return FALSE;

  pRange->Collapse(ec, TF_ANCHOR_END);
  TF_SELECTION tfSelection;
  tfSelection.range = pRange;
  tfSelection.style.ase = TF_AE_NONE;
  tfSelection.style.fInterimChar = FALSE;
  pContext->SetSelection(ec, 1, &tfSelection);
  return TRUE;
}

void WeaselTSF::_EndCompositionSync(TfEditCookie ec,
                                    ITfContext* pContext,
                                    BOOL clear,
                                    BOOL endUI) {
  com_ptr<ITfComposition> pComposition = _pComposition;
  if (endUI)
    _cand->EndUI();
  if (pComposition == nullptr || !pContext)
    return;

  _ClearCompositionDisplayAttributes(ec, pContext);

  com_ptr<ITfRange> pCompositionRange;
  if (clear && pComposition->GetRange(&pCompositionRange) == S_OK &&
      pCompositionRange) {
    pCompositionRange->SetText(ec, 0, L"", 0);
  }

  // Drop ownership before EndComposition() so synchronous
  // OnCompositionTerminated from the host is recognized as our own closure.
  if (_IsCurrentComposition(pComposition))
    _FinalizeComposition();
  pComposition->EndComposition(ec);
}

BOOL WeaselTSF::_ShowInlinePreeditSync(
    TfEditCookie ec,
    ITfContext* pContext,
    const std::shared_ptr<weasel::Context>& context) {
  if (!pContext || !context || _pComposition == nullptr)
    return FALSE;
  const std::wstring& preedit = context->preedit.str;
  com_ptr<ITfRange> pRangeComposition;
  if (_pComposition->GetRange(&pRangeComposition) != S_OK || !pRangeComposition)
    return FALSE;
  if (pRangeComposition->SetText(ec, 0, preedit.c_str(),
                                 static_cast<LONG>(preedit.length())) != S_OK)
    return FALSE;

  int sel_cursor = -1;
  for (size_t i = 0; i < context->preedit.attributes.size(); i++) {
    if (context->preedit.attributes.at(i).type == weasel::HIGHLIGHTED) {
      sel_cursor = context->preedit.attributes.at(i).range.cursor;
      break;
    }
  }

  _SetCompositionDisplayAttributes(ec, pContext, pRangeComposition);

  LONG cch = 0;
  TF_SELECTION tfSelection;
  if (sel_cursor < 0) {
    pRangeComposition->Collapse(ec, TF_ANCHOR_END);
  } else {
    pRangeComposition->Collapse(ec, TF_ANCHOR_START);
    pRangeComposition->ShiftStart(ec, sel_cursor, &cch, NULL);
  }
  tfSelection.range = pRangeComposition;
  tfSelection.style.ase = TF_AE_NONE;
  tfSelection.style.fInterimChar = FALSE;
  pContext->SetSelection(ec, 1, &tfSelection);
  return TRUE;
}

/* Start Composition */
class CStartCompositionEditSession : public CEditSession {
 public:
  CStartCompositionEditSession(com_ptr<WeaselTSF> pTextService,
                               com_ptr<ITfContext> pContext,
                               BOOL fCUASWorkaroundEnabled)
      : CEditSession(pTextService, pContext) {
    _fCUASWorkaroundEnabled = fCUASWorkaroundEnabled;
  }

  /* ITfEditSession */
  STDMETHODIMP DoEditSession(TfEditCookie ec);

 private:
  BOOL _fCUASWorkaroundEnabled;
};

STDMETHODIMP CStartCompositionEditSession::DoEditSession(TfEditCookie ec) {
  HRESULT hr = E_FAIL;
  com_ptr<ITfInsertAtSelection> pInsertAtSelection;
  com_ptr<ITfRange> pRangeComposition;
  if (_pContext->QueryInterface(IID_ITfInsertAtSelection,
                                (LPVOID*)&pInsertAtSelection) != S_OK) {
    _pTextService->_FlushPendingUI();
    return hr;
  }
  if (pInsertAtSelection->InsertTextAtSelection(ec, TF_IAS_QUERYONLY, NULL, 0,
                                                &pRangeComposition) != S_OK) {
    _pTextService->_FlushPendingUI();
    return hr;
  }

  com_ptr<ITfContextComposition> pContextComposition;
  com_ptr<ITfComposition> pComposition;
  if (_pContext->QueryInterface(IID_ITfContextComposition,
                                (LPVOID*)&pContextComposition) != S_OK) {
    _pTextService->_FlushPendingUI();
    return hr;
  }
  if ((pContextComposition->StartComposition(
           ec, pRangeComposition, _pTextService, &pComposition) == S_OK) &&
      (pComposition != NULL)) {
    _pTextService->_SetComposition(pComposition);

    /* set selection */
    TF_SELECTION tfSelection;
    pRangeComposition->Collapse(ec, TF_ANCHOR_END);
    tfSelection.range = pRangeComposition;
    tfSelection.style.ase = TF_AE_NONE;
    tfSelection.style.fInterimChar = FALSE;
    _pContext->SetSelection(ec, 1, &tfSelection);

    // 首键刚建起 TSF composition
    // 时补写一次行内预编辑，让首字母立即出现在宿主输入框中。
    _pTextService->_ShowPendingInlinePreedit(_pContext);

    // The old composition's range is still visible while its asynchronous
    // end session is pending. Position only after the new composition has
    // actually been created, not from the response handler's stale range.
    if (!_pTextService->_UpdateCompositionWindow(_pContext))
      _pTextService->_FlushPendingUI();
    hr = S_OK;
  } else {
    _pTextService->_FlushPendingUI();
  }

  return hr;
}

void WeaselTSF::_StartComposition(com_ptr<ITfContext> pContext,
                                  BOOL fCUASWorkaroundEnabled) {
  // Nova 最高优先级模式:组字状态变化时刷新钩子状态。
  _RefreshLetterJumpKeyHook();
  com_ptr<CStartCompositionEditSession> pStartCompositionEditSession;
  pStartCompositionEditSession.Attach(
      new CStartCompositionEditSession(this, pContext, fCUASWorkaroundEnabled));
  _inputRcSet = false;
  _cand->StartUI();
  if (pStartCompositionEditSession != nullptr && pContext != nullptr) {
    HRESULT hr = E_FAIL;
    HRESULT hrSession = pContext->RequestEditSession(
        _tfClientId, pStartCompositionEditSession,
        TF_ES_ASYNCDONTCARE | TF_ES_READWRITE, &hr);
    if (FAILED(hrSession) || (hrSession != TF_S_ASYNC && FAILED(hr))) {
      _FlushPendingUI();
    }
  } else {
    _FlushPendingUI();
  }
}

/* End Composition */
class CEndCompositionEditSession : public CEditSession {
 public:
  CEndCompositionEditSession(com_ptr<WeaselTSF> pTextService,
                             com_ptr<ITfContext> pContext,
                             com_ptr<ITfComposition> pComposition,
                             BOOL clear = TRUE)
      : CEditSession(pTextService, pContext), _clear(clear) {
    _pComposition = pComposition;
  }

  /* ITfEditSession */
  STDMETHODIMP DoEditSession(TfEditCookie ec);

 private:
  com_ptr<ITfComposition> _pComposition;
  BOOL _clear;
};

STDMETHODIMP CEndCompositionEditSession::DoEditSession(TfEditCookie ec) {
  /* Clear the dummy text we set before, if any. */
  if (_pComposition == nullptr)
    return S_OK;
  // Avoid null pointer dereference
  if (!_pTextService || !_pContext)
    return S_OK;

  _pTextService->_ClearCompositionDisplayAttributes(ec, _pContext);

  com_ptr<ITfRange> pCompositionRange;
  if (_clear && _pComposition->GetRange(&pCompositionRange) == S_OK)
    pCompositionRange->SetText(ec, 0, L"", 0);

  // Drop ownership before EndComposition(). Some applications notify
  // OnCompositionTerminated synchronously while the old composition ends.
  // Keeping it as the current composition makes that normal notification
  // look like an external abort and can clear a new Rime composition during
  // auto-commit.
  if (_pTextService && _pTextService->_IsCurrentComposition(_pComposition))
    _pTextService->_FinalizeComposition();
  _pComposition->EndComposition(ec);
  return S_OK;
}

void WeaselTSF::_EndComposition(com_ptr<ITfContext> pContext,
                                BOOL clear,
                                BOOL endUI) {
  CEndCompositionEditSession* pEditSession;
  HRESULT hr;
  com_ptr<ITfComposition> pComposition = _pComposition;

  if (endUI)
    _cand->EndUI();
  if ((pEditSession = new CEndCompositionEditSession(
           this, pContext, pComposition, clear)) != NULL) {
    pContext->RequestEditSession(_tfClientId, pEditSession,
                                 TF_ES_ASYNCDONTCARE | TF_ES_READWRITE, &hr);
    pEditSession->Release();
  }
}

/* Get Text Extent */
class CGetTextExtentEditSession : public CEditSession {
 public:
  CGetTextExtentEditSession(com_ptr<WeaselTSF> pTextService,
                            com_ptr<ITfContext> pContext,
                            com_ptr<ITfContextView> pContextView,
                            com_ptr<ITfComposition> pComposition,
                            bool enhancedPosition)
      : CEditSession(pTextService, pContext) {
    _pContextView = pContextView;
    _pComposition = pComposition;
    _enhancedPosition = enhancedPosition;
  }

  /* ITfEditSession */
  STDMETHODIMP DoEditSession(TfEditCookie ec);

 private:
  com_ptr<ITfContextView> _pContextView;
  com_ptr<ITfComposition> _pComposition;
  bool _enhancedPosition;
};

bool WeaselTSF::_QueryCompositionPositionSync(TfEditCookie ec,
                                              ITfContext* pContext,
                                              ITfContextView* pContextView,
                                              ITfComposition* pComposition,
                                              bool enhancedPosition,
                                              bool* needAsyncRetry) {
  if (needAsyncRetry)
    *needAsyncRetry = false;
  if (!pContext || !pContextView)
    return false;

  com_ptr<ITfInsertAtSelection> pInsertAtSelection;
  RECT rc = {};
  BOOL fClipped = FALSE;
  TF_SELECTION selection = {};
  ULONG nSelection = 0;

  if (FAILED(pContext->QueryInterface(IID_ITfInsertAtSelection,
                                      (LPVOID*)&pInsertAtSelection))) {
    _FlushPendingUI();
    return false;
  }
  if (FAILED(pContext->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &selection,
                                    &nSelection))) {
    _FlushPendingUI();
    return false;
  }
  com_ptr<ITfRange> pSelectionRange;
  pSelectionRange.Attach(selection.range);

  // Nova: keep the position taken when this input started, inline or not.
  // Without inline preedit the composition is empty, so its start is still
  // the caret where this input began.
  const bool fixed = pComposition != nullptr;
  if (fixed && _inputRcSet) {
    _SetCompositionPosition(_inputRc);
    return true;
  }

  HWND refWnd = NULL;
  {
    HWND viewWnd = NULL;
    if (pContextView->GetWnd(&viewWnd) == S_OK && viewWnd)
      refWnd = ::GetAncestor(viewWnd, GA_ROOT);
  }
  if (!refWnd)
    refWnd = ::GetForegroundWindow();
  RECT wr = {};
  const bool hasWr = refWnd && ::GetWindowRect(refWnd, &wr) &&
                     (wr.right > wr.left) && (wr.bottom > wr.top);

  auto in_window = [&](const RECT& r) -> bool {
    if (r.left == 0 && r.top == 0 && r.right == 0 && r.bottom == 0)
      return false;
    if (r.left <= -10000 || r.top <= -10000 || r.left >= 30000 ||
        r.top >= 30000)
      return false;
    if (!hasWr)
      return true;
    constexpr LONG kMargin = 64;
    return r.left >= wr.left - kMargin && r.left <= wr.right + kMargin &&
           r.top >= wr.top - kMargin && r.top <= wr.bottom + kMargin;
  };
  auto is_corner_point = [&](const RECT& r) -> bool {
    if (!hasWr || r.bottom > r.top || r.right > r.left)
      return false;
    return (std::abs(r.left - wr.left) <= 2 && std::abs(r.top - wr.top) <= 2) ||
           (std::abs(r.left - wr.right) <= 2 &&
            std::abs(r.top - wr.bottom) <= 2);
  };

  com_ptr<ITfRange> pRange;
  if (pComposition != nullptr && pComposition->GetRange(&pRange) == S_OK) {
    pRange->Collapse(ec, TF_ANCHOR_START);
  } else {
    pRange = pSelectionRange;
  }

  HRESULT hrExt = E_FAIL;
  bool gotRect = false;
  bool zeroHeightTsf = false;
  RECT zeroHeightRc = {};
  if (pRange) {
    hrExt = pContextView->GetTextExt(ec, pRange, &rc, &fClipped);
    if (hrExt == S_OK && in_window(rc) && !is_corner_point(rc)) {
      if (rc.bottom > rc.top) {
        gotRect = true;
      } else {
        zeroHeightTsf = true;
        zeroHeightRc = rc;
      }
    }
  }

  // 部分宿主（如 WPS / Qt / RichEdit）对折叠的 0 宽区间返回失败或 0 高度坐标；
  // 若组合区间有文本，改查完整组合区间矩形以获取真实行首位置。
  if (!gotRect && pComposition != nullptr) {
    com_ptr<ITfRange> pFullRange;
    RECT rcFull = {};
    BOOL fClippedFull = FALSE;
    if (pComposition->GetRange(&pFullRange) == S_OK && pFullRange) {
      HRESULT hrFull =
          pContextView->GetTextExt(ec, pFullRange, &rcFull, &fClippedFull);
      if (hrFull == S_OK && in_window(rcFull) && !is_corner_point(rcFull) &&
          rcFull.bottom > rcFull.top) {
        rc = rcFull;
        hrExt = hrFull;
        gotRect = true;
      } else if (hrFull == TS_E_NOLAYOUT) {
        hrExt = hrFull;
      }
    }
  }

  if (gotRect) {
    if (enhancedPosition && hasWr) {
      if (rc.left < wr.left || rc.left > wr.right || rc.top < wr.top ||
          rc.top > wr.bottom) {
        POINT pt = {};
        bool hasCaret = ::GetCaretPos(&pt);
        int offsetx = wr.left - rc.left + (hasCaret ? pt.x : 0);
        int offsety = wr.top - rc.top + (hasCaret ? pt.y : 0);
        rc.left += offsetx;
        rc.right += offsetx;
        rc.top += offsety;
        rc.bottom += offsety;
      }
    }
    if (fixed) {
      _inputRc = rc;
      _inputRcSet = true;
    }
    nova_diag::LogIfChanged("tsf.pos", "tsf",
                            nova_diag::Format("rc=(%ld,%ld,%ld,%ld)", rc.left,
                                              rc.top, rc.right, rc.bottom));
    _SetCompositionPosition(rc);
    return true;
  }

  if (hrExt == TS_E_NOLAYOUT && needAsyncRetry)
    *needAsyncRetry = true;

  // 自绘输入框（如 WPS、搜索栏、微信、游戏窗口）GetTextExt 可能失败、返回 0
  // 高度或界外坐标： 依次尝试 Win32 GUITHREADINFO 光标、GetFocus+GetCaretPos、0
  // 高度 TSF 坐标、最后才兜底前景窗底部； 兜底坐标不锁
  // _inputRcSet，便于宿主随后触发 OnLayoutChange 时立即纠正到真实光标处。
  RECT fallback = {};
  bool haveCaret = false;
  bool haveFallback = false;
  const char* src = "none";

  GUITHREADINFO gti = {};
  gti.cbSize = sizeof(gti);
  if (::GetGUIThreadInfo(::GetCurrentThreadId(), &gti) && gti.hwndCaret) {
    fallback = gti.rcCaret;
    ::MapWindowPoints(gti.hwndCaret, HWND_DESKTOP,
                      reinterpret_cast<LPPOINT>(&fallback), 2);
    if (in_window(fallback) && !is_corner_point(fallback)) {
      if (fallback.bottom <= fallback.top)
        fallback.bottom = fallback.top + 20;
      haveCaret = true;
      haveFallback = true;
      src = "gti";
    }
  }
  if (!haveCaret) {
    HWND focusWnd = ::GetFocus();
    POINT pt = {};
    if (focusWnd && ::GetCaretPos(&pt)) {
      ::ClientToScreen(focusWnd, &pt);
      RECT cr = {pt.x, pt.y, pt.x + 1, pt.y + 20};
      if (in_window(cr) && !(pt.x == 0 && pt.y == 0)) {
        fallback = cr;
        haveCaret = true;
        haveFallback = true;
        src = "caret";
      }
    }
  }
  if (!haveCaret && zeroHeightTsf) {
    fallback = zeroHeightRc;
    fallback.bottom = fallback.top + 20;
    haveCaret = true;
    haveFallback = true;
    src = "tsf0";
  }
  if (!haveFallback && hasWr) {
    fallback.left = wr.left + 24;
    fallback.right = fallback.left + 1;
    fallback.top = (wr.bottom > wr.top + 80) ? (wr.bottom - 80) : wr.top;
    fallback.bottom = fallback.top + 20;
    haveFallback = true;
    src = "win_fallback";
  }

  nova_diag::LogIfChanged(
      "tsf.pos", src,
      nova_diag::Format("hr=0x%08lx ext=(%ld,%ld,%ld,%ld) fb=(%ld,%ld,%ld,%ld)",
                        static_cast<unsigned long>(hrExt), rc.left, rc.top,
                        rc.right, rc.bottom, fallback.left, fallback.top,
                        fallback.right, fallback.bottom));
  if (haveCaret && fixed && hrExt != TS_E_NOLAYOUT) {
    _inputRc = fallback;
    _inputRcSet = true;
  }
  if (haveFallback) {
    _SetCompositionPosition(fallback);
  } else if (_oopUI) {
    POINT pt = {100, 100};
    ::GetCursorPos(&pt);
    RECT cursorRc = {pt.x, pt.y, pt.x + 1, pt.y + 20};
    _SetCompositionPosition(cursorRc);
  } else {
    _FlushPendingUI();
  }
  return true;
}

BOOL WeaselTSF::_UpdateCompositionWindowSync(TfEditCookie ec,
                                             ITfContext* pContext) {
  if (!pContext)
    return FALSE;
  com_ptr<ITfContextView> pContextView;
  if (pContext->GetActiveView(&pContextView) != S_OK || !pContextView)
    return FALSE;
  bool needAsyncRetry = false;
  const bool ok = _QueryCompositionPositionSync(
      ec, pContext, pContextView, _pComposition,
      _cand->style().enhanced_position, &needAsyncRetry);
  if (needAsyncRetry) {
    // Host deferred layout until after DoEditSession exits (TS_E_NOLAYOUT):
    // queue an async read session to snap to the laid-out caret immediately.
    _UpdateCompositionWindow(pContext);
  }
  return ok ? TRUE : FALSE;
}

STDMETHODIMP CGetTextExtentEditSession::DoEditSession(TfEditCookie ec) {
  _pTextService->_QueryCompositionPositionSync(
      ec, _pContext, _pContextView, _pComposition, _enhancedPosition);
  return S_OK;
}

/* Composition Window Handling */
BOOL WeaselTSF::_UpdateCompositionWindow(com_ptr<ITfContext> pContext) {
  if (!pContext)
    return FALSE;
  com_ptr<ITfContextView> pContextView;
  if (pContext->GetActiveView(&pContextView) != S_OK)
    return FALSE;
  com_ptr<CGetTextExtentEditSession> pEditSession;
  pEditSession.Attach(
      new CGetTextExtentEditSession(this, pContext, pContextView, _pComposition,
                                    _cand->style().enhanced_position));
  if (pEditSession == NULL) {
    return FALSE;
  }
  HRESULT hr = E_FAIL;
  HRESULT hrSession = pContext->RequestEditSession(
      _tfClientId, pEditSession, TF_ES_ASYNCDONTCARE | TF_ES_READ, &hr);
  return SUCCEEDED(hrSession) && (hrSession == TF_S_ASYNC || SUCCEEDED(hr));
}

void WeaselTSF::_SetCompositionPosition(const RECT& rc) {
  RECT sendRc = rc;
  if (_oopUI) {
    // Convert logical coordinates from DPI-unaware / System-DPI-aware host
    // apps into physical screen coordinates for Per-Monitor-V2 NovaServer.exe.
    using LTPFPMDPI = BOOL(WINAPI*)(HWND, LPPOINT);
    if (HMODULE user32 = ::GetModuleHandleW(L"user32.dll")) {
      auto fn = reinterpret_cast<LTPFPMDPI>(
          ::GetProcAddress(user32, "LogicalToPhysicalPointForPerMonitorDPI"));
      HWND refWnd = _GetFocusedContextWindow();
      if (!refWnd)
        refWnd = ::GetForegroundWindow();
      if (fn && refWnd) {
        POINT lt = {sendRc.left, sendRc.top};
        POINT rb = {sendRc.right, sendRc.bottom};
        if (fn(refWnd, &lt) && fn(refWnd, &rb))
          sendRc = {lt.x, lt.y, rb.x, rb.y};
      }
    }
    m_client.UpdateInputPosition(sendRc);
    return;
  }
  m_client.UpdateInputPosition(sendRc);
  _cand->UpdateInputPosition(rc);
  _FlushPendingUI();
}

void WeaselTSF::_ShowPendingInlinePreedit(com_ptr<ITfContext> pContext) {
  if (_pendingUIContext &&
      (_inlinePreedit || (_cand && _cand->HasUILessSink()))) {
    _ShowInlinePreedit(pContext, _pendingUIContext);
  }
}

void WeaselTSF::_FlushPendingUI() {
  if (!_hasPendingUI || !_pendingUIContext)
    return;
  auto context = std::move(_pendingUIContext);
  auto status = _pendingUIStatus;
  _hasPendingUI = false;
  _UpdateUI(*context, status);
}

/* Inline Preedit */
class CInlinePreeditEditSession : public CEditSession {
 public:
  CInlinePreeditEditSession(com_ptr<WeaselTSF> pTextService,
                            com_ptr<ITfContext> pContext,
                            com_ptr<ITfComposition> pComposition,
                            const std::shared_ptr<weasel::Context> context)
      : CEditSession(pTextService, pContext),
        _pComposition(pComposition),
        _context(context) {}

  /* ITfEditSession */
  STDMETHODIMP DoEditSession(TfEditCookie ec);

 private:
  com_ptr<ITfComposition> _pComposition;
  const std::shared_ptr<weasel::Context> _context;
};

STDMETHODIMP CInlinePreeditEditSession::DoEditSession(TfEditCookie ec) {
  std::wstring preedit = _context->preedit.str;

  com_ptr<ITfRange> pRangeComposition;
  if (_pComposition == nullptr)
    return E_FAIL;
  if ((_pComposition->GetRange(&pRangeComposition)) != S_OK)
    return E_FAIL;

  if ((pRangeComposition->SetText(ec, 0, preedit.c_str(),
                                  static_cast<LONG>(preedit.length()))) != S_OK)
    return E_FAIL;

  /* TODO: Check the availability and correctness of these values */
  int sel_cursor = -1;
  for (size_t i = 0; i < _context->preedit.attributes.size(); i++) {
    if (_context->preedit.attributes.at(i).type == weasel::HIGHLIGHTED) {
      sel_cursor = _context->preedit.attributes.at(i).range.cursor;
      break;
    }
  }

  _pTextService->_SetCompositionDisplayAttributes(ec, _pContext,
                                                  pRangeComposition);

  /* Set caret */
  LONG cch;
  TF_SELECTION tfSelection;
  if (sel_cursor < 0) {
    pRangeComposition->Collapse(ec, TF_ANCHOR_END);
  } else {
    pRangeComposition->Collapse(ec, TF_ANCHOR_START);
    pRangeComposition->ShiftStart(ec, sel_cursor, &cch, NULL);
  }
  tfSelection.range = pRangeComposition;
  tfSelection.style.ase = TF_AE_NONE;
  tfSelection.style.fInterimChar = FALSE;
  _pContext->SetSelection(ec, 1, &tfSelection);

  return S_OK;
}

BOOL WeaselTSF::_ShowInlinePreedit(
    com_ptr<ITfContext> pContext,
    const std::shared_ptr<weasel::Context> context) {
  com_ptr<CInlinePreeditEditSession> pEditSession;
  pEditSession.Attach(
      new CInlinePreeditEditSession(this, pContext, _pComposition, context));
  if (pEditSession != NULL) {
    HRESULT hr;
    pContext->RequestEditSession(_tfClientId, pEditSession,
                                 TF_ES_ASYNCDONTCARE | TF_ES_READWRITE, &hr);
  }
  return TRUE;
}

/* Update Composition */
class CInsertTextEditSession : public CEditSession {
 public:
  CInsertTextEditSession(com_ptr<WeaselTSF> pTextService,
                         com_ptr<ITfContext> pContext,
                         com_ptr<ITfComposition> pComposition,
                         const std::wstring& text)
      : CEditSession(pTextService, pContext),
        _text(text),
        _pComposition(pComposition) {}

  /* ITfEditSession */
  STDMETHODIMP DoEditSession(TfEditCookie ec);

 private:
  std::wstring _text;
  com_ptr<ITfComposition> _pComposition;
};

STDMETHODIMP CInsertTextEditSession::DoEditSession(TfEditCookie ec) {
  com_ptr<ITfRange> pRange;
  TF_SELECTION tfSelection;
  HRESULT hRet = S_OK;

  if (_pComposition == nullptr)
    return E_FAIL;
  if (FAILED(_pComposition->GetRange(&pRange)))
    return E_FAIL;

  if (FAILED(pRange->SetText(ec, 0, _text.c_str(),
                             static_cast<LONG>(_text.length()))))
    return E_FAIL;

  /* update the selection to an insertion point just past the inserted text. */
  pRange->Collapse(ec, TF_ANCHOR_END);

  tfSelection.range = pRange;
  tfSelection.style.ase = TF_AE_NONE;
  tfSelection.style.fInterimChar = FALSE;

  _pContext->SetSelection(ec, 1, &tfSelection);

  return hRet;
}

BOOL WeaselTSF::_InsertText(com_ptr<ITfContext> pContext,
                            const std::wstring& text) {
  CInsertTextEditSession* pEditSession;
  HRESULT hr;

  if ((pEditSession = new CInsertTextEditSession(this, pContext, _pComposition,
                                                 text)) != NULL) {
    pContext->RequestEditSession(_tfClientId, pEditSession,
                                 TF_ES_ASYNCDONTCARE | TF_ES_READWRITE, &hr);
    pEditSession->Release();
  }

  return TRUE;
}

void WeaselTSF::_UpdateComposition(com_ptr<ITfContext> pContext,
                                   bool keyboardInput) {
  HRESULT hr;

  // 键盘事件能送到这个实例，说明它就是前台线程的输入法实例。Explorer 的
  // 焦点事件可能落在同进程的另一个 TSF 实例上，只靠 OnSetFocus 会让这里的
  // 焦点标志长期为假，进而让下面的中止标志永远清不掉、钩子永远不武装。
  // 只在按键注册仍在（未注销）时推断焦点：注销之后键盘输入不得恢复授权。
  if (keyboardInput && !_novaLetterJumpHasFocus && pContext &&
      _novaLetterJumpMgr != nullptr)
    _novaLetterJumpHasFocus = TRUE;
  if (keyboardInput && _novaLetterJumpHasFocus && _pThreadMgr && pContext &&
      (_novaLetterJumpAborted || _novaLetterJumpContext != pContext)) {
    // The text-edit sink can lag behind the focused context on first input.
    com_ptr<ITfDocumentMgr> document;
    com_ptr<ITfContext> top;
    if (_pThreadMgr->GetFocus(&document) == S_OK && document &&
        document->GetTop(&top) == S_OK && top == pContext) {
      _novaLetterJumpContext = pContext;
      _novaLetterJumpAborted = FALSE;
    }
  }
  _pEditSessionContext = pContext;

  _pEditSessionContext->RequestEditSession(
      _tfClientId, this, TF_ES_ASYNCDONTCARE | TF_ES_READWRITE, &hr);
  _async_edit = !!(hr == TF_S_ASYNC);
}

// 把离开输入框时取到的暂存文字写进文档（nova-windows#45）：有组字就替换组字区的文字
// （清掉下划线等显示属性），没有或写不进去就插在光标处。光标停在文字末尾。不结束组字。
static bool NovaWriteCommit(TfEditCookie ec,
                            ITfContext* pContext,
                            ITfComposition* pComposition,
                            const std::wstring& text) {
  if (!pContext)
    return false;
  com_ptr<ITfRange> pRange;
  if (pComposition && SUCCEEDED(pComposition->GetRange(&pRange)) && pRange) {
    com_ptr<ITfProperty> pDisplayAttribute;
    if (SUCCEEDED(
            pContext->GetProperty(GUID_PROP_ATTRIBUTE, &pDisplayAttribute)) &&
        pDisplayAttribute)
      pDisplayAttribute->Clear(ec, pRange);
    if (FAILED(pRange->SetText(ec, 0, text.c_str(),
                               static_cast<LONG>(text.length()))))
      pRange.Release();
  } else {
    pRange.Release();
  }
  if (!pRange) {
    com_ptr<ITfInsertAtSelection> pInsertAtSelection;
    if (pContext->QueryInterface(IID_ITfInsertAtSelection,
                                 (LPVOID*)&pInsertAtSelection) != S_OK ||
        !pInsertAtSelection ||
        FAILED(pInsertAtSelection->InsertTextAtSelection(
            ec, 0, text.c_str(), static_cast<LONG>(text.length()), &pRange)) ||
        !pRange)
      return false;
  }
  pRange->Collapse(ec, TF_ANCHOR_END);
  TF_SELECTION tfSelection;
  tfSelection.range = pRange;
  tfSelection.style.ase = TF_AE_NONE;
  tfSelection.style.fInterimChar = FALSE;
  pContext->SetSelection(ec, 1, &tfSelection);
  return true;
}

/* Composition State */
STDMETHODIMP WeaselTSF::OnCompositionTerminated(TfEditCookie ecWrite,
                                                ITfComposition* pComposition) {
  // NOTE:
  // This will be called when an edit session ended up with an empty composition
  // string, Even if it is closed normally. Silly M$.

  // EndComposition() may generate this callback for the composition we just
  // closed. Only an active, matching composition is an external termination.
  if (!_IsCurrentComposition(pComposition))
    return S_OK;

  if (_inDoEditSession) {
    _FinalizeComposition();
    return S_OK;
  }

  // A host may auto-close an empty non-inline composition right after an edit
  // session. However, if inline preedit was active (non-empty composition) or
  // the user clicked elsewhere (e.g. another Excel cell #1969), abort cleanly
  // so Rime's server state and candidate panel do not stay stuck as an orphan.
  if (_status.composing) {
    const bool mouseClicked =
        ((::GetAsyncKeyState(VK_LBUTTON) | ::GetAsyncKeyState(VK_RBUTTON)) &
         0x8001) != 0;
    _FinalizeComposition();
    if (_inlinePreedit || mouseClicked) {
      // 标点暂存：宿主自己结束了组字（WPF、Excel 换输入框，内嵌预编辑时切走）。
      // 先把暂存的前文和打的字母写进刚结束的组字区，和 _LeaveComposition 一样
      // （nova-windows#45）；没有暂存时照旧中止。宿主在打字中途自动关掉空组字
      // （非内嵌、没点鼠标）不走这里，暂存不会被提前上屏。
      std::wstring commit;
      if (_pEditSessionContext && _TakePendingCommit(commit)) {
        NovaWriteCommit(ecWrite, _pEditSessionContext, pComposition, commit);
        _FinishLeave();
        return S_OK;
      }
      _AbortComposition(false);
    }
    return S_OK;
  }

  _AbortComposition();
  return S_OK;
}

void WeaselTSF::_AbortComposition(bool clear) {
  _ResetLetterJumpContext();
  _hasPendingUI = false;
  _pendingUIContext.reset();
  _status.composing = false;
  m_client.ClearComposition();
  if (_IsComposing()) {
    _EndComposition(_pEditSessionContext, clear);
  } else {
    // The host may terminate the TSF composition before focus-loss cleanup.
    // End the candidate UI even when the composition pointer is already gone.
    _cand->EndUI();
  }
  _committed = TRUE;
  _cand->Destroy();
}

// 离开输入框时把标点暂存的文字写进原输入框（nova-windows#45）。
// 不读成员 _pComposition：发起前已经放掉了组字的所有权，这里用发起时的组字。
// 宿主已经关掉了组字（非内嵌预编辑时空组字会被自动关）就在光标处插入。
class CCommitOnLeaveEditSession : public CEditSession {
 public:
  CCommitOnLeaveEditSession(com_ptr<WeaselTSF> pTextService,
                            com_ptr<ITfContext> pContext,
                            com_ptr<ITfComposition> pComposition,
                            const std::wstring& text)
      : CEditSession(pTextService, pContext),
        _pComposition(pComposition),
        _text(text) {}

  /* ITfEditSession */
  STDMETHODIMP DoEditSession(TfEditCookie ec);

 private:
  com_ptr<ITfComposition> _pComposition;
  std::wstring _text;
};

STDMETHODIMP CCommitOnLeaveEditSession::DoEditSession(TfEditCookie ec) {
  if (!_pContext)
    return E_FAIL;
  NovaWriteCommit(ec, _pContext, _pComposition, _text);
  if (_pComposition)
    _pComposition->EndComposition(ec);
  return S_OK;
}

// 离开输入框（失焦、切到别的文档）时调用。有标点暂存时，服务端把暂存的前文和
// 打的字母作为 commit 返回，写进原输入框，和 macOS 的 commitComposition 一样
// （nova-windows#45）；没有暂存时照旧清空组字。
// - 应答立刻解析：edit session 可能异步晚执行，那时应答缓冲已经换成后面请求的。
// - 看 _status.composing 而不只看 _pComposition：非内嵌预编辑时宿主会自动关掉
//   空组字，这时服务端仍在组字、暂存也还在。
// - 发起后马上放掉组字的所有权：Alt+Tab 会接连触发 ThreadMgr 和 KeyEventSink 的
//   OnSetFocus，第二次进来看到「不在组字」，不会把刚写进去的文字清掉；
//   EndComposition 引起的 OnCompositionTerminated 也认得出不是外部中止。
void WeaselTSF::_LeaveComposition() {
  std::wstring commit;
  if ((_status.composing || _IsComposing()) && _pEditSessionContext &&
      _TakePendingCommit(commit)) {
    com_ptr<ITfComposition> pComposition = _pComposition;
    _FinalizeComposition();
    CCommitOnLeaveEditSession* pEditSession = new CCommitOnLeaveEditSession(
        this, _pEditSessionContext, pComposition, commit);
    if (pEditSession) {
      HRESULT hr;
      _pEditSessionContext->RequestEditSession(
          _tfClientId, pEditSession, TF_ES_ASYNCDONTCARE | TF_ES_READWRITE,
          &hr);
      pEditSession->Release();
    }
    _FinishLeave();
    return;
  }
  _AbortComposition();
}

// 有标点暂存时让服务端交出暂存的前文和打的字母（同时清空组字），立刻解析出来。
// 没有暂存返回 false，服务端什么都没动。
bool WeaselTSF::_TakePendingCommit(std::wstring& commit) {
  commit.clear();
  if (!m_client.NovaAction(weasel::NOVA_ACT_COMMIT_PENDING, 0))
    return false;
  weasel::ResponseParser parser(&commit, nullptr, &_status);
  return m_client.GetResponseData(std::ref(parser)) && !commit.empty();
}

// 暂存文字已经交给文档以后收尾：只关面板、记状态，不再动文档和服务端。
void WeaselTSF::_FinishLeave() {
  _ResetLetterJumpContext();
  _hasPendingUI = false;
  _pendingUIContext.reset();
  _status.composing = false;
  _cand->EndUI();
  _committed = TRUE;
  _cand->Destroy();
}

void WeaselTSF::_FinalizeComposition() {
  _pComposition = nullptr;
}

void WeaselTSF::_SetComposition(com_ptr<ITfComposition> pComposition) {
  _pComposition = pComposition;
}

BOOL WeaselTSF::_IsComposing() {
  return _pComposition != NULL;
}

BOOL WeaselTSF::_IsCurrentComposition(ITfComposition* pComposition) {
  return _pComposition != nullptr && _pComposition == pComposition;
}

class CReadSurroundingEditSession : public CEditSession {
 public:
  CReadSurroundingEditSession(com_ptr<WeaselTSF> pTextService,
                              com_ptr<ITfContext> pContext)
      : CEditSession(pTextService, pContext) {}

  STDMETHODIMP DoEditSession(TfEditCookie ec) override {
    if (!_pContext)
      return E_FAIL;
    TF_STATUS tfStatus{};
    // Skip password-protected fields (TS_SS_PWPROTECTED == 0x2).
    if (SUCCEEDED(_pContext->GetStatus(&tfStatus)) &&
        (tfStatus.dwDynamicFlags & 0x2)) {
      return E_ACCESSDENIED;
    }
    TF_SELECTION tfSel{};
    ULONG cFetched = 0;
    if (_pContext->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &tfSel,
                                &cFetched) != S_OK ||
        cFetched != 1 || !tfSel.range) {
      return E_FAIL;
    }
    com_ptr<ITfRange> pSelRange;
    pSelRange.Attach(tfSel.range);

    com_ptr<ITfRange> pLeft;
    if (FAILED(pSelRange->Clone(&pLeft)) || !pLeft)
      return E_FAIL;
    pLeft->Collapse(ec, TF_ANCHOR_START);

    constexpr LONG kMaxChars = 500;
    LONG cchShifted = 0;
    if (FAILED(pLeft->ShiftStart(ec, -(kMaxChars + 1), &cchShifted, nullptr)))
      return E_FAIL;

    if (cchShifted == 0) {
      com_ptr<ITfRange> pRight;
      if (SUCCEEDED(pSelRange->Clone(&pRight)) && pRight) {
        pRight->Collapse(ec, TF_ANCHOR_START);
        LONG cchRight = 0;
        if (SUCCEEDED(pRight->ShiftEnd(ec, 1, &cchRight, nullptr)) &&
            cchRight > 0) {
          WCHAR ch = 0;
          ULONG nRight = 0;
          if (SUCCEEDED(pRight->GetText(ec, 0, &ch, 1, &nRight)) &&
              nRight > 0 && ch != 0)
            hasTextAfterStart = true;
        }
      }
      ok = true;
      return S_OK;
    }

    if (-cchShifted > kMaxChars) {
      leftTruncated = true;
      LONG stepFwd = 0;
      pLeft->ShiftStart(ec, (-cchShifted) - kMaxChars, &stepFwd, nullptr);
    }

    WCHAR buf[kMaxChars + 4] = {};
    ULONG cchOut = 0;
    if (FAILED(pLeft->GetText(ec, 0, buf, kMaxChars, &cchOut)))
      return E_FAIL;

    // Isolate current text region after any TS_CHAR_REGION (0x0000) boundary.
    size_t regionStart = 0;
    for (ULONG i = 0; i < cchOut; ++i) {
      if (buf[i] == L'\0') {
        regionStart = i + 1;
        leftTruncated = false;
      }
    }
    text.assign(buf + regionStart, cchOut - regionStart);
    if (!text.empty() && text.front() >= 0xDC00 && text.front() <= 0xDFFF)
      text.erase(text.begin());
    if (!text.empty() && text.back() >= 0xD800 && text.back() <= 0xDBFF)
      text.pop_back();
    ok = true;
    return S_OK;
  }

  bool ok = false;
  bool leftTruncated = false;
  bool hasTextAfterStart = false;
  std::wstring text;
};

void WeaselTSF::_SyncSurroundingContext(ITfContext* pContext) {
  const bool externalEdited = _hadExternalEdit;
  const bool focusReset = _focusResetPending;
  _needSurroundingSync = false;
  _hadExternalEdit = false;
  _focusResetPending = false;
  if (!pContext || _IsKeyboardDisabled()) {
    if (focusReset)
      m_client.StageSurroundingText(L"-");
    return;
  }
  com_ptr<CReadSurroundingEditSession> pRead;
  pRead.Attach(new CReadSurroundingEditSession(this, pContext));
  HRESULT hr = E_FAIL;
  HRESULT hrSession = pContext->RequestEditSession(
      _tfClientId, pRead, TF_ES_SYNC | TF_ES_READ, &hr);
  if (hrSession != S_OK || FAILED(hr) || !pRead->ok) {
    if (focusReset)
      m_client.StageSurroundingText(L"-");
    return;
  }
  if (pRead->text.empty()) {
    if (focusReset || externalEdited || pRead->hasTextAfterStart)
      m_client.StageSurroundingText(L"-");
    return;
  }
  std::wstring payload;
  if (pRead->leftTruncated) {
    payload.reserve(pRead->text.size() + 1);
    payload.push_back(L'\x1e');
    payload.append(pRead->text);
  } else {
    payload = std::move(pRead->text);
  }
  m_client.StageSurroundingText(payload);
}
