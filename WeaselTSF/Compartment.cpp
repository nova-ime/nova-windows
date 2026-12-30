#include "stdafx.h"
#include "WeaselTSF.h"
#include "Compartment.h"
#include <resource.h>
#include <functional>
#include "ResponseParser.h"
#include "CandidateList.h"
#include "LanguageBar.h"

STDMETHODIMP CCompartmentEventSink::QueryInterface(REFIID riid,
                                                   _Outptr_ void** ppvObj) {
  if (ppvObj == nullptr)
    return E_INVALIDARG;

  *ppvObj = nullptr;

  if (IsEqualIID(riid, IID_IUnknown) ||
      IsEqualIID(riid, IID_ITfCompartmentEventSink)) {
    *ppvObj = (CCompartmentEventSink*)this;
  }

  if (*ppvObj) {
    AddRef();
    return S_OK;
  }

  return E_NOINTERFACE;
}

STDMETHODIMP_(ULONG) CCompartmentEventSink::AddRef() {
  return ++_refCount;
}

STDMETHODIMP_(ULONG) CCompartmentEventSink::Release() {
  LONG cr = --_refCount;

  assert(_refCount >= 0);

  if (_refCount == 0) {
    delete this;
  }

  return cr;
}

STDMETHODIMP CCompartmentEventSink::OnChange(_In_ REFGUID guidCompartment) {
  return _callback(guidCompartment);
}

HRESULT CCompartmentEventSink::_Advise(_In_ com_ptr<IUnknown> punk,
                                       _In_ REFGUID guidCompartment) {
  HRESULT hr = S_OK;
  ITfCompartmentMgr* pCompartmentMgr = nullptr;
  ITfSource* pSource = nullptr;

  hr = punk->QueryInterface(IID_ITfCompartmentMgr, (void**)&pCompartmentMgr);
  if (FAILED(hr)) {
    return hr;
  }

  hr = pCompartmentMgr->GetCompartment(guidCompartment, &_compartment);
  if (SUCCEEDED(hr)) {
    hr = _compartment->QueryInterface(IID_ITfSource, (void**)&pSource);
    if (SUCCEEDED(hr)) {
      hr = pSource->AdviseSink(IID_ITfCompartmentEventSink, this, &_cookie);
      pSource->Release();
    }
  }

  pCompartmentMgr->Release();

  return hr;
}
HRESULT CCompartmentEventSink::_Unadvise() {
  HRESULT hr = S_OK;
  ITfSource* pSource = nullptr;

  hr = _compartment->QueryInterface(IID_ITfSource, (void**)&pSource);
  if (SUCCEEDED(hr)) {
    hr = pSource->UnadviseSink(_cookie);
    pSource->Release();
  }

  _compartment = nullptr;
  _cookie = 0;

  return hr;
}

BOOL WeaselTSF::_IsKeyboardDisabled() {
  ITfCompartmentMgr* pCompMgr = NULL;
  ITfDocumentMgr* pDocMgrFocus = NULL;
  ITfContext* pContext = NULL;
  BOOL fDisabled = FALSE;

  if ((_pThreadMgr->GetFocus(&pDocMgrFocus) != S_OK) ||
      (pDocMgrFocus == NULL)) {
    fDisabled = TRUE;
    goto Exit;
  }

  if ((pDocMgrFocus->GetTop(&pContext) != S_OK) || (pContext == NULL)) {
    fDisabled = TRUE;
    goto Exit;
  }

  if (pContext->QueryInterface(IID_ITfCompartmentMgr, (void**)&pCompMgr) ==
      S_OK) {
    ITfCompartment* pCompartmentDisabled;
    ITfCompartment* pCompartmentEmptyContext;

    /* Check GUID_COMPARTMENT_KEYBOARD_DISABLED */
    if (pCompMgr->GetCompartment(GUID_COMPARTMENT_KEYBOARD_DISABLED,
                                 &pCompartmentDisabled) == S_OK) {
      VARIANT var;
      if (pCompartmentDisabled->GetValue(&var) == S_OK) {
        if (var.vt == VT_I4)  // Even VT_EMPTY, GetValue() can succeed
          fDisabled = (BOOL)var.lVal;
      }
      pCompartmentDisabled->Release();
    }

    /* Check GUID_COMPARTMENT_EMPTYCONTEXT */
    if (pCompMgr->GetCompartment(GUID_COMPARTMENT_EMPTYCONTEXT,
                                 &pCompartmentEmptyContext) == S_OK) {
      VARIANT var;
      if (pCompartmentEmptyContext->GetValue(&var) == S_OK) {
        if (var.vt == VT_I4)  // Even VT_EMPTY, GetValue() can succeed
          fDisabled = (BOOL)var.lVal;
      }
      pCompartmentEmptyContext->Release();
    }
    pCompMgr->Release();
  }

Exit:
  if (pContext)
    pContext->Release();
  if (pDocMgrFocus)
    pDocMgrFocus->Release();
  return fDisabled;
}

BOOL WeaselTSF::_IsKeyboardOpen() {
  com_ptr<ITfCompartmentMgr> pCompMgr;
  BOOL fOpen = FALSE;

  if (_pThreadMgr->QueryInterface(&pCompMgr) == S_OK) {
    com_ptr<ITfCompartment> pCompartment;
    if (pCompMgr->GetCompartment(GUID_COMPARTMENT_KEYBOARD_OPENCLOSE,
                                 &pCompartment) == S_OK) {
      VARIANT var;
      if (pCompartment->GetValue(&var) == S_OK) {
        if (var.vt == VT_I4)  // Even VT_EMPTY, GetValue() can succeed
          fOpen = (BOOL)var.lVal;
      }
    }
  }
  return fOpen;
}

HRESULT WeaselTSF::_SetKeyboardOpen(BOOL fOpen) {
  HRESULT hr = E_FAIL;
  com_ptr<ITfCompartmentMgr> pCompMgr;

  if (_pThreadMgr && _pThreadMgr->QueryInterface(&pCompMgr) == S_OK) {
    com_ptr<ITfCompartment> pCompartment;
    if (pCompMgr->GetCompartment(GUID_COMPARTMENT_KEYBOARD_OPENCLOSE,
                                 &pCompartment) == S_OK &&
        pCompartment) {
      VARIANT var;
      var.vt = VT_I4;
      var.lVal = fOpen;
      hr = pCompartment->SetValue(_tfClientId, &var);
    }
  }

  return hr;
}

HRESULT WeaselTSF::_GetCompartmentDWORD(DWORD& value, const GUID guid) {
  HRESULT hr = E_FAIL;
  com_ptr<ITfCompartmentMgr> pComMgr;
  if (_pThreadMgr && _pThreadMgr->QueryInterface(&pComMgr) == S_OK) {
    com_ptr<ITfCompartment> pCompartment;
    if (pComMgr->GetCompartment(guid, &pCompartment) == S_OK && pCompartment) {
      VARIANT var;
      VariantInit(&var);
      if (pCompartment->GetValue(&var) == S_OK) {
        if (var.vt == VT_I4) {
          value = var.lVal;
          hr = S_OK;
        } else {
          hr = S_FALSE;
        }
        VariantClear(&var);
      }
    }
  }
  return hr;
}

HRESULT WeaselTSF::_SetCompartmentDWORD(const DWORD& value, const GUID guid) {
  HRESULT hr = E_FAIL;
  com_ptr<ITfCompartmentMgr> pComMgr;
  if (_pThreadMgr && _pThreadMgr->QueryInterface(&pComMgr) == S_OK) {
    com_ptr<ITfCompartment> pCompartment;
    if (pComMgr->GetCompartment(guid, &pCompartment) == S_OK && pCompartment) {
      VARIANT var;
      var.vt = VT_I4;
      var.lVal = value;
      hr = pCompartment->SetValue(_tfClientId, &var);
    }
  }
  return hr;
}

BOOL WeaselTSF::_InitCompartment() {
  using namespace std::placeholders;

  auto callback = std::bind(&WeaselTSF::_HandleCompartment, this, _1);
  _pKeyboardCompartmentSink = new CCompartmentEventSink(callback);
  if (!_pKeyboardCompartmentSink)
    return FALSE;
  DWORD hr = _pKeyboardCompartmentSink->_Advise(
      (IUnknown*)_pThreadMgr, GUID_COMPARTMENT_KEYBOARD_OPENCLOSE);

  _pConvertionCompartmentSink = new CCompartmentEventSink(callback);
  if (!_pConvertionCompartmentSink)
    return FALSE;
  hr = _pConvertionCompartmentSink->_Advise(
      (IUnknown*)_pThreadMgr, GUID_COMPARTMENT_KEYBOARD_INPUTMODE_CONVERSION);
  return SUCCEEDED(hr);
}

void WeaselTSF::_UninitCompartment() {
  _reopenPending = false;
  if (_pKeyboardCompartmentSink) {
    _pKeyboardCompartmentSink->_Unadvise();
    _pKeyboardCompartmentSink = NULL;
  }
  if (_pConvertionCompartmentSink) {
    _pConvertionCompartmentSink->_Unadvise();
    _pConvertionCompartmentSink = NULL;
  }
}

// ITfCompartment::SetValue returns E_UNEXPECTED inside OnChange. Reopen
// on the owning thread after notification, without toggling ASCII again.
void WeaselTSF::_ReopenKeyboard() {
  if (!_reopenPending || _inCompartmentUpdate || !_pThreadMgr)
    return;
  if (_isToOpenClose) {
    _reopenPending = false;
    return;
  }
  DWORD open = 0;
  if (_GetCompartmentDWORD(open, GUID_COMPARTMENT_KEYBOARD_OPENCLOSE) != S_OK)
    return;
  // A successful write may synchronously notify us with OPEN. That
  // notification only acknowledges the request and never switches mode.
  if (open || SUCCEEDED(_SetKeyboardOpen(TRUE)))
    _reopenPending = false;
}

HRESULT WeaselTSF::_HandleCompartment(REFGUID guidCompartment) {
  if (_inCompartmentUpdate)
    return S_OK;
  try {
    if (IsEqualGUID(guidCompartment, GUID_COMPARTMENT_KEYBOARD_OPENCLOSE)) {
      if (_isToOpenClose) {
        BOOL isOpen = _IsKeyboardOpen();
        // clear composition when close keyboard
        if (!isOpen) {
          _AbortComposition();
        }
        _EnableLanguageBar(isOpen);
        _UpdateLanguageBar(_status);
      } else {
        DWORD open = 0;
        if (_GetCompartmentDWORD(open, guidCompartment) != S_OK)
          return S_OK;
        if (open) {
          // Apps such as gVim write TRUE unconditionally (#1899, #1681).
          _reopenPending = false;
          return S_OK;
        }
        if (_reopenPending)
          return S_OK;
        _reopenPending = true;
        if (_syncWnd)
          ::PostMessageW(_syncWnd, kReopenKeyboard, 0, 0);
        if (!_EnsureServerConnected())
          return S_OK;
        if (_pLangBarButton && _pLangBarButton->IsLangBarDisabled())
          _EnableLanguageBar(true);

        // The TSF cache may predate a tray command or another client. A set
        // based on that stale bit would leave the first Ctrl+Space a no-op.
        if (m_client.NovaAction(weasel::NOVA_ACT_TOGGLE_ASCII, 0)) {
          weasel::ResponseParser parser(nullptr, nullptr, &_status);
          if (!m_client.GetResponseData(std::ref(parser)))
            return S_OK;
        } else if (m_client.Echo()) {
          // An older running NovaServer does not know this action yet.
          _status.ascii_mode = !_status.ascii_mode;
          _HandleLangBarMenuSelect(_status.ascii_mode
                                       ? ID_WEASELTRAY_ENABLE_ASCII
                                       : ID_WEASELTRAY_DISABLE_ASCII);
        } else {
          return S_OK;
        }
        if (_pEditSessionContext)
          m_client.ClearComposition();
        _UpdateLanguageBar(_status);
      }
    } else if (IsEqualGUID(guidCompartment,
                           GUID_COMPARTMENT_KEYBOARD_INPUTMODE_CONVERSION)) {
      BOOL isOpen = _IsKeyboardOpen();
      if (isOpen) {
        weasel::ResponseParser parser(NULL, NULL, &_status, NULL,
                                      &_cand->style());
        bool ok = m_client.GetResponseData(std::ref(parser));
        if (ok)
          _UpdateLanguageBar(_status);
      }
    }
  } catch (...) {
    _inCompartmentUpdate = false;
  }
  return S_OK;
}
