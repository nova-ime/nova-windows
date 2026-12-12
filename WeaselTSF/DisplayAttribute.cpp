#include "stdafx.h"

#include "WeaselTSF.h"

void WeaselTSF::_ClearCompositionDisplayAttributes(TfEditCookie ec,
                                                   _In_ ITfContext* pContext) {
  if (!_pComposition || !pContext)
    return;
  ITfRange* pRangeComposition = nullptr;
  ITfProperty* pDisplayAttributeProperty = nullptr;

  if (FAILED(_pComposition->GetRange(&pRangeComposition)) ||
      !pRangeComposition) {
    return;
  }

  if (SUCCEEDED(pContext->GetProperty(GUID_PROP_ATTRIBUTE,
                                      &pDisplayAttributeProperty))) {
    pDisplayAttributeProperty->Clear(ec, pRangeComposition);

    pDisplayAttributeProperty->Release();
  }

  pRangeComposition->Release();
}

BOOL WeaselTSF::_SetCompositionDisplayAttributes(TfEditCookie ec,
                                                 _In_ ITfContext* pContext,
                                                 ITfRange* pRangeComposition) {
  if (!pContext)
    return FALSE;
  ITfProperty* pDisplayAttributeProperty = nullptr;
  HRESULT hr = S_OK;
  bool ownedRange = false;

  if (pRangeComposition == nullptr) {
    if (!_pComposition)
      return FALSE;
    hr = _pComposition->GetRange(&pRangeComposition);
    ownedRange = SUCCEEDED(hr) && pRangeComposition != nullptr;
  }
  if (FAILED(hr) || pRangeComposition == nullptr) {
    return FALSE;
  }

  hr = E_FAIL;

  if (SUCCEEDED(pContext->GetProperty(GUID_PROP_ATTRIBUTE,
                                      &pDisplayAttributeProperty))) {
    VARIANT var;
    var.vt = VT_I4;  // we're going to set a TfGuidAtom
    var.lVal = _gaDisplayAttributeInput;

    hr = pDisplayAttributeProperty->SetValue(ec, pRangeComposition, &var);

    pDisplayAttributeProperty->Release();
  }

  if (ownedRange)
    pRangeComposition->Release();
  return (hr == S_OK);
}

BOOL WeaselTSF::_InitDisplayAttributeGuidAtom() {
  ITfCategoryMgr* pCategoryMgr = nullptr;
  HRESULT hr =
      CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER,
                       IID_ITfCategoryMgr, (void**)&pCategoryMgr);

  if (FAILED(hr)) {
    return FALSE;
  }

  hr = pCategoryMgr->RegisterGUID(c_guidDisplayAttributeInput,
                                  &_gaDisplayAttributeInput);
  if (FAILED(hr)) {
    goto Exit;
  }

Exit:
  pCategoryMgr->Release();

  return (hr == S_OK);
}
