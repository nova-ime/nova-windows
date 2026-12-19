#include "stdafx.h"
#include "WeaselTSF.h"

STDMETHODIMP WeaselTSF::OnInitDocumentMgr(ITfDocumentMgr* pDocMgr) {
  return S_OK;
}

STDMETHODIMP WeaselTSF::OnUninitDocumentMgr(ITfDocumentMgr* pDocMgr) {
  return S_OK;
}

STDMETHODIMP WeaselTSF::OnSetFocus(ITfDocumentMgr* pDocMgrFocus,
                                   ITfDocumentMgr* pDocMgrPrevFocus) {
  // 定位：失焦时清掉本次组字的归属，重新按新焦点登记保留键。
  _ResetLetterJumpContext();
  if (pDocMgrFocus != pDocMgrPrevFocus) {
    _needSurroundingSync = true;
    _hadExternalEdit = false;
    _focusResetPending = true;
    // 仅在真正离开所有编辑文档（失焦到非编辑区）时发 FocusOut 立即重置 LM
    // 上文； 同应用内切框由 _focusResetPending 下次同步 "-"
    // 重置，避免误杀会话与面板。
    if (pDocMgrFocus == nullptr) {
      m_client.FocusOut();
    }
  }
  _InitTextEditSink(pDocMgrFocus);

  com_ptr<ITfDocumentMgr> pCompDocMgr;
  com_ptr<ITfContext> pTfContext =
      _pEditSessionContext ? _pEditSessionContext : _GetUIContextDocument();
  if (pTfContext != nullptr) {
    pTfContext->GetDocumentMgr(&pCompDocMgr);
  }

  // 同线程内切换输入框 / 标签页 / 失焦到非编辑控件（rime/weasel#1473、#1635）：
  // 旧逻辑只做
  // _HideUI()，把未上屏编码留在服务端成为「孤儿编码」，切到新框打字会拼接旧串，
  // 切回原文档还会把空面板无条件 _ShowUI()
  // 出来。此处在离开原编辑文档时彻底清理编码。
  if (_status.composing || _IsComposing()) {
    if (pDocMgrFocus == nullptr ||
        (pCompDocMgr != nullptr && pCompDocMgr != pDocMgrFocus) ||
        (pCompDocMgr == nullptr && pDocMgrFocus != pDocMgrPrevFocus)) {
      _LeaveComposition();
      return S_OK;
    }
  }

  if (pCompDocMgr != nullptr && pCompDocMgr != pDocMgrFocus) {
    _HideUI();
  } else if (_status.composing) {
    _ShowUI();
  }

  return S_OK;
}

STDMETHODIMP WeaselTSF::OnPushContext(ITfContext* pContext) {
  _ResetLetterJumpContext();
  return S_OK;
}

STDMETHODIMP WeaselTSF::OnPopContext(ITfContext* pContext) {
  _ResetLetterJumpContext();
  return S_OK;
}

BOOL WeaselTSF::_InitThreadMgrEventSink() {
  ITfSource* pSource;
  if (_pThreadMgr->QueryInterface(IID_ITfSource, (void**)&pSource) != S_OK)
    return FALSE;
  if (pSource->AdviseSink(IID_ITfThreadMgrEventSink,
                          (ITfThreadMgrEventSink*)this,
                          &_dwThreadMgrEventSinkCookie) != S_OK) {
    _dwThreadMgrEventSinkCookie = TF_INVALID_COOKIE;
    pSource->Release();
    return FALSE;
  }
  pSource->Release();
  return TRUE;
}

void WeaselTSF::_UninitThreadMgrEventSink() {
  ITfSource* pSource;
  if (_dwThreadMgrEventSinkCookie == TF_INVALID_COOKIE)
    return;
  if (SUCCEEDED(_pThreadMgr->QueryInterface(IID_ITfSource, (void**)&pSource))) {
    pSource->UnadviseSink(_dwThreadMgrEventSinkCookie);
    pSource->Release();
  }
  _dwThreadMgrEventSinkCookie = TF_INVALID_COOKIE;
}
