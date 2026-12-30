#pragma once
#include <ctfutb.h>

// The hosted Windows session does not own a registered foreground keyboard
// or an Explorer language bar. Supply only those registrations locally and
// leave the actual compartments and their notifications to Windows.
class TestHost final : public ITfThreadMgr,
                       public ITfKeystrokeMgr,
                       public ITfLangBarItemMgr {
 public:
  explicit TestHost(ITfThreadMgr* system) : system_(system) {}
  STDMETHODIMP QueryInterface(REFIID iid, void** out) override {
    if (!out)
      return E_POINTER;
    if (iid == IID_IUnknown || iid == IID_ITfThreadMgr)
      *out = static_cast<ITfThreadMgr*>(this);
    else if (iid == IID_ITfKeystrokeMgr)
      *out = static_cast<ITfKeystrokeMgr*>(this);
    else if (iid == IID_ITfLangBarItemMgr)
      *out = static_cast<ITfLangBarItemMgr*>(this);
    else
      return system_->QueryInterface(iid, out);
    AddRef();
    return S_OK;
  }
  // Stack-owned. Its lifetime encloses the test TIP's activation.
  STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
  STDMETHODIMP_(ULONG) Release() override { return --refs_; }
  STDMETHODIMP GetFocus(ITfDocumentMgr** out) override {
    *out = nullptr;
    return S_FALSE;
  }
  STDMETHODIMP AdviseKeyEventSink(TfClientId, ITfKeyEventSink*, BOOL) override {
    return S_OK;
  }
  STDMETHODIMP UnadviseKeyEventSink(TfClientId) override { return S_OK; }
  STDMETHODIMP AddItem(ITfLangBarItem*) override { return S_OK; }
  STDMETHODIMP RemoveItem(ITfLangBarItem*) override { return S_OK; }

#define UNUSED_TSF(name, ...) \
  STDMETHODIMP name(__VA_ARGS__) override { return E_NOTIMPL; }
  UNUSED_TSF(Activate, TfClientId*)
  UNUSED_TSF(Deactivate)
  UNUSED_TSF(CreateDocumentMgr, ITfDocumentMgr**)
  UNUSED_TSF(EnumDocumentMgrs, IEnumTfDocumentMgrs**)
  UNUSED_TSF(SetFocus, ITfDocumentMgr*)
  UNUSED_TSF(AssociateFocus, HWND, ITfDocumentMgr*, ITfDocumentMgr**)
  UNUSED_TSF(IsThreadFocus, BOOL*)
  UNUSED_TSF(GetFunctionProvider, REFCLSID, ITfFunctionProvider**)
  UNUSED_TSF(EnumFunctionProviders, IEnumTfFunctionProviders**)
  UNUSED_TSF(GetGlobalCompartment, ITfCompartmentMgr**)
  UNUSED_TSF(GetForeground, CLSID*)
  UNUSED_TSF(TestKeyDown, WPARAM, LPARAM, BOOL*)
  UNUSED_TSF(TestKeyUp, WPARAM, LPARAM, BOOL*)
  UNUSED_TSF(KeyDown, WPARAM, LPARAM, BOOL*)
  UNUSED_TSF(KeyUp, WPARAM, LPARAM, BOOL*)
  UNUSED_TSF(GetPreservedKey, ITfContext*, const TF_PRESERVEDKEY*, GUID*)
  UNUSED_TSF(IsPreservedKey, REFGUID, const TF_PRESERVEDKEY*, BOOL*)
  UNUSED_TSF(PreserveKey,
             TfClientId,
             REFGUID,
             const TF_PRESERVEDKEY*,
             const WCHAR*,
             ULONG)
  UNUSED_TSF(UnpreserveKey, REFGUID, const TF_PRESERVEDKEY*)
  UNUSED_TSF(SetPreservedKeyDescription, REFGUID, const WCHAR*, ULONG)
  UNUSED_TSF(GetPreservedKeyDescription, REFGUID, BSTR*)
  UNUSED_TSF(SimulatePreservedKey, ITfContext*, REFGUID, BOOL*)
  UNUSED_TSF(EnumItems, IEnumTfLangBarItems**)
  UNUSED_TSF(GetItem, REFGUID, ITfLangBarItem**)
  UNUSED_TSF(AdviseItemSink, ITfLangBarItemSink*, DWORD*, REFGUID)
  UNUSED_TSF(UnadviseItemSink, DWORD)
  UNUSED_TSF(GetItemFloatingRect, DWORD, REFGUID, RECT*)
  UNUSED_TSF(GetItemsStatus, ULONG, const GUID*, DWORD*)
  UNUSED_TSF(GetItemNum, ULONG*)
  UNUSED_TSF(GetItems,
             ULONG,
             ITfLangBarItem**,
             TF_LANGBARITEMINFO*,
             DWORD*,
             ULONG*)
  UNUSED_TSF(AdviseItemsSink, ULONG, ITfLangBarItemSink**, const GUID*, DWORD*)
  UNUSED_TSF(UnadviseItemsSink, ULONG, DWORD*)
#undef UNUSED_TSF
 private:
  ITfThreadMgr* system_;
  ULONG refs_ = 1;
};
