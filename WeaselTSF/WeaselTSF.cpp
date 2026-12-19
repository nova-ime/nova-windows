#include "stdafx.h"

#include <WeaselIPCData.h>
#include <NovaDiagLog.h>
#include <NovaLoaderLock.h>
#include <atomic>
#include <thread>
#include <shellapi.h>
#include <tlhelp32.h>
#include "WeaselTSF.h"
#include <NovaKeyHook.h>
#include <NovaLetterJumpTSF.h>
#include "CandidateList.h"
#include "LanguageBar.h"
#include "Compartment.h"
#include "ResponseParser.h"

// 进程内还活着几个带跳转窗口的 TSF 实例。低层钩子是进程级的，最后一个
// 实例停用前不能拆，否则同进程别的窗口会突然失去键盘钩子。
static std::atomic<int> g_novaLetterJumpInstances{0};

static void error_message(const WCHAR* msg) {
  static DWORD next_tick = 0;
  DWORD now = GetTickCount();
  if (now > next_tick) {
    next_tick = now + 10000;  // (ms)
    MessageBox(NULL, msg, get_weasel_ime_name().c_str(), MB_ICONERROR | MB_OK);
  }
}

WeaselTSF::WeaselTSF() {
  _cRef = 1;

  _dwThreadMgrEventSinkCookie = TF_INVALID_COOKIE;

  _dwTextEditSinkCookie = TF_INVALID_COOKIE;
  _dwTextLayoutSinkCookie = TF_INVALID_COOKIE;
  _dwThreadFocusSinkCookie = TF_INVALID_COOKIE;
  _fTestKeyDownPending = FALSE;
  _fTestKeyUpPending = FALSE;

  _fCUASWorkaroundTested = _fCUASWorkaroundEnabled = FALSE;

  _cand = new CCandidateList(this);

  DllAddRef();
}

WeaselTSF::~WeaselTSF() {
  DllRelease();
}

STDMETHODIMP WeaselTSF::QueryInterface(REFIID riid, void** ppvObject) {
  if (ppvObject == NULL)
    return E_INVALIDARG;

  *ppvObject = NULL;

  if (IsEqualIID(riid, IID_IUnknown) ||
      IsEqualIID(riid, IID_ITfTextInputProcessor))
    *ppvObject = (ITfTextInputProcessor*)this;
  else if (IsEqualIID(riid, IID_ITfTextInputProcessorEx))
    *ppvObject = (ITfTextInputProcessorEx*)this;
  else if (IsEqualIID(riid, IID_ITfThreadMgrEventSink))
    *ppvObject = (ITfThreadMgrEventSink*)this;
  else if (IsEqualIID(riid, IID_ITfTextEditSink))
    *ppvObject = (ITfTextEditSink*)this;
  else if (IsEqualIID(riid, IID_ITfTextLayoutSink))
    *ppvObject = (ITfTextLayoutSink*)this;
  else if (IsEqualIID(riid, IID_ITfKeyEventSink))
    *ppvObject = (ITfKeyEventSink*)this;
  else if (IsEqualIID(riid, IID_ITfCompositionSink))
    *ppvObject = (ITfCompositionSink*)this;
  else if (IsEqualIID(riid, IID_ITfEditSession))
    *ppvObject = (ITfEditSession*)this;
  else if (IsEqualIID(riid, IID_ITfThreadFocusSink))
    *ppvObject = (ITfThreadFocusSink*)this;
  else if (IsEqualIID(riid, IID_ITfActiveLanguageProfileNotifySink))
    *ppvObject = (ITfActiveLanguageProfileNotifySink*)this;
  else if (IsEqualIID(riid, IID_ITfDisplayAttributeProvider))
    *ppvObject = (ITfDisplayAttributeProvider*)this;

  if (*ppvObject) {
    AddRef();
    return S_OK;
  }
  return E_NOINTERFACE;
}

STDMETHODIMP_(ULONG) WeaselTSF::AddRef() {
  return ++_cRef;
}

STDMETHODIMP_(ULONG) WeaselTSF::Release() {
  LONG cr = --_cRef;

  assert(_cRef >= 0);

  if (_cRef == 0)
    delete this;

  return cr;
}

STDMETHODIMP WeaselTSF::Activate(ITfThreadMgr* pThreadMgr,
                                 TfClientId tfClientId) {
  return ActivateEx(pThreadMgr, tfClientId, 0U);
}

STDMETHODIMP WeaselTSF::Deactivate() {
  bool lastJumpInstance = false;
  if (_novaLetterJumpWindow != nullptr) {
    nova::keyhook::UpdateArmed(_novaLetterJumpWindow, false, 0, 0, 0, false);
    SetWindowLongPtrW(_novaLetterJumpWindow, GWLP_USERDATA, 0);
    DestroyWindow(_novaLetterJumpWindow);
    _novaLetterJumpWindow = nullptr;
    lastJumpInstance = g_novaLetterJumpInstances.fetch_sub(1) <= 1;
  }
  // Nova 最高优先级模式:只有进程内最后一个实例停用时才卸载低层钩子。
  if (lastJumpInstance)
    nova::keyhook::Stop();
  try {
    if (!nova_win::IsLoaderLockHeld())
      m_client.EndSession();

    _InitTextEditSink(com_ptr<ITfDocumentMgr>());

    _UninitThreadMgrEventSink();

    _UninitKeyEventSink();
    _UninitPreservedKey();

    _UninitLanguageBar();

    _UninitCompartment();

    _UninitThreadFocusSink();

    if (_pThreadMgr && _dwActiveLangProfileSinkCookie != TF_INVALID_COOKIE) {
      com_ptr<ITfSource> pSource;
      if (SUCCEEDED(_pThreadMgr->QueryInterface(&pSource)) && pSource)
        pSource->UnadviseSink(_dwActiveLangProfileSinkCookie);
      _dwActiveLangProfileSinkCookie = TF_INVALID_COOKIE;
    }

    _pThreadMgr = NULL;

    _tfClientId = TF_CLIENTID_NULL;

    _cand->DestroyAll();
    _UninitOutOfProcessUI();
  } catch (...) {
  }

  return S_OK;
}

STDMETHODIMP WeaselTSF::ActivateEx(ITfThreadMgr* pThreadMgr,
                                   TfClientId tfClientId,
                                   DWORD dwFlags) {
  LoadWeaselLogLevelFromRegistry();
  // Nova 最高优先级模式:建一个只收消息的窗口(钩子线程用它请 UI 线程执行跳转),
  // 并启动专用钩子线程。
  if (_novaLetterJumpWindow == NULL) {
    WNDCLASSEXW wc = {sizeof(wc)};
    wc.lpfnWndProc = &WeaselTSF::_NovaLetterJumpWindowProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"NovaLetterJumpWindow";
    RegisterClassExW(&wc);
    _novaLetterJumpWindow = CreateWindowExW(
        0, L"NovaLetterJumpWindow", L"NovaLetterJumpWindow", WS_POPUP, 0, 0, 0,
        0, HWND_MESSAGE, NULL, wc.hInstance, NULL);
    if (_novaLetterJumpWindow != NULL) {
      SetWindowLongPtrW(_novaLetterJumpWindow, GWLP_USERDATA,
                        reinterpret_cast<LONG_PTR>(this));
      g_novaLetterJumpInstances.fetch_add(1);
    }
  }
  com_ptr<ITfDocumentMgr> pDocMgrFocus;
  _activateFlags = dwFlags;

  _pThreadMgr = pThreadMgr;
  _tfClientId = tfClientId;

  {
    std::wstring toggleIme{};
    RegGetStringValue(HKEY_CURRENT_USER, L"Software\\Nova",
                      L"ToggleImeOnOpenClose", toggleIme);
    _isToOpenClose = (toggleIme == L"yes");
  }

  if (!_InitThreadMgrEventSink())
    goto ExitError;

  if ((_pThreadMgr->GetFocus(&pDocMgrFocus) == S_OK) &&
      (pDocMgrFocus != NULL)) {
    _InitTextEditSink(pDocMgrFocus);
  }

  if (!_InitKeyEventSink())
    goto ExitError;

  // if (!_InitDisplayAttributeGuidAtom())
  //	goto ExitError;
  //	some app might init failed because it not provide DisplayAttributeInfo,
  // like some opengl stuff
  _InitDisplayAttributeGuidAtom();

  if (!_InitPreservedKey())
    goto ExitError;

  if (!_InitLanguageBar())
    goto ExitError;

  if (!_IsKeyboardOpen())
    _SetKeyboardOpen(TRUE);

  if (!_InitCompartment())
    goto ExitError;
  if (!_InitThreadFocusSink())
    goto ExitError;

  {
    com_ptr<ITfSource> pSource;
    if (SUCCEEDED(_pThreadMgr->QueryInterface(&pSource)) && pSource) {
      pSource->AdviseSink(IID_ITfActiveLanguageProfileNotifySink,
                          (ITfActiveLanguageProfileNotifySink*)this,
                          &_dwActiveLangProfileSinkCookie);
    }
  }

  _InitOutOfProcessUI();
  _EnsureServerConnected();
  _needSurroundingSync = true;
  _hadExternalEdit = false;
  _focusResetPending = true;

  return S_OK;

ExitError:
  Deactivate();
  return E_FAIL;
}

STDMETHODIMP WeaselTSF::OnSetThreadFocus() {
  _novaLetterJumpHasFocus = TRUE;
  try {
    std::wstring _ToggleImeOnOpenClose{};
    RegGetStringValue(HKEY_CURRENT_USER, L"Software\\Nova",
                      L"ToggleImeOnOpenClose", _ToggleImeOnOpenClose);
    _isToOpenClose = (_ToggleImeOnOpenClose == L"yes");
    if (m_client.Echo()) {
      m_client.ProcessKeyEvent(0);
      weasel::ResponseParser parser(NULL, NULL, &_status, NULL,
                                    &_cand->style());
      bool ok = m_client.GetResponseData(std::ref(parser));
      if (ok)
        _UpdateLanguageBar(_status);
    }
  } catch (...) {
  }
  return S_OK;
}
STDMETHODIMP WeaselTSF::OnKillThreadFocus() {
  _novaLetterJumpHasFocus = FALSE;
  try {
    _AbortComposition();
  } catch (...) {
  }
  return S_OK;
}
BOOL WeaselTSF::_InitThreadFocusSink() {
  com_ptr<ITfSource> pSource;
  if (FAILED(_pThreadMgr->QueryInterface(&pSource)))
    return FALSE;
  if (FAILED(pSource->AdviseSink(IID_ITfThreadFocusSink,
                                 (ITfThreadFocusSink*)this,
                                 &_dwThreadFocusSinkCookie)))
    return FALSE;
  return TRUE;
}
void WeaselTSF::_UninitThreadFocusSink() {
  if (!_pThreadMgr || _dwThreadFocusSinkCookie == TF_INVALID_COOKIE)
    return;
  com_ptr<ITfSource> pSource;
  if (FAILED(_pThreadMgr->QueryInterface(&pSource)))
    return;
  pSource->UnadviseSink(_dwThreadFocusSinkCookie);
  _dwThreadFocusSinkCookie = TF_INVALID_COOKIE;
}

STDMETHODIMP WeaselTSF::OnActivated(REFCLSID clsid,
                                    REFGUID guidProfile,
                                    BOOL isActivated) {
  if (!IsEqualCLSID(clsid, c_clsidTextService)) {
    return S_OK;
  }

  if (!isActivated) {
    _novaLetterJumpAborted = TRUE;
    _novaKeyCapture = {};
    _RefreshLetterJumpKeyHook();
    _RefreshLetterJumpPreservedKeys();
  }
  try {
    if (isActivated) {
      _ShowLanguageBar(TRUE);
      if (m_client.Echo()) {
        m_client.ProcessKeyEvent(0);
        weasel::ResponseParser parser(NULL, NULL, &_status, NULL,
                                      &_cand->style());
        m_client.GetResponseData(std::ref(parser));
      }
      _UpdateLanguageBar(_status);
    } else {
      if (_oopUI && _status.composing)
        _AbortComposition();
      _DeleteCandidateList();
      _ShowLanguageBar(FALSE);
    }
  } catch (...) {
  }
  return S_OK;
}

static bool IsCurrentProcessAppContainer() {
  HANDLE token = nullptr;
  if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token))
    return false;
  DWORD isAppContainer = 0;
  DWORD retLen = 0;
  const BOOL ok =
      ::GetTokenInformation(token, TokenIsAppContainer, &isAppContainer,
                            sizeof(isAppContainer), &retLen);
  ::CloseHandle(token);
  return ok && isAppContainer != 0;
}

static bool IsInProcessUIOverride() {
  DWORD val = 0;
  DWORD sz = sizeof(val);
  DWORD type = 0;
  if (::RegGetValueW(HKEY_CURRENT_USER, L"Software\\Nova", L"NovaInProcessUI",
                     RRF_RT_REG_DWORD, &type, &val, &sz) == ERROR_SUCCESS) {
    return val != 0;
  }
  std::wstring str;
  if (RegGetStringValue(HKEY_CURRENT_USER, L"Software\\Nova",
                        L"NovaInProcessUI", str)) {
    return str == L"1" || str == L"yes" || str == L"true";
  }
  return false;
}

LRESULT CALLBACK WeaselTSF::_SyncWndProc(HWND hwnd,
                                         UINT uMsg,
                                         WPARAM wParam,
                                         LPARAM lParam) {
  try {
    if (uMsg == WM_NCCREATE) {
      auto* self = static_cast<WeaselTSF*>(
          reinterpret_cast<LPCREATESTRUCTW>(lParam)->lpCreateParams);
      ::SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(self));
      return TRUE;
    }
    auto* self =
        reinterpret_cast<WeaselTSF*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (uMsg == WM_NCDESTROY) {
      ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
      return ::DefWindowProcW(hwnd, uMsg, wParam, lParam);
    }
    if (self && self->_syncUIMsg && uMsg == self->_syncUIMsg) {
      self->_OnServerSyncUI();
      return 0;
    }
  } catch (...) {
  }
  return ::DefWindowProcW(hwnd, uMsg, wParam, lParam);
}

void WeaselTSF::_InitOutOfProcessUI() {
  _UninitOutOfProcessUI();
  // AppContainer/UWP processes sit in a higher Z-order band than a non-uiAccess
  // desktop process; keep the in-process UI fallback strictly for them (or when
  // explicitly overridden via HKCU\Software\Nova\NovaInProcessUI=1).
  const bool useInProcess = IsCurrentProcessAppContainer() || isImmersive() ||
                            IsInProcessUIOverride();
  if (useInProcess) {
    _oopUI = false;
    m_client.SetOutOfProcessUI(false, nullptr);
    if (_cand)
      _cand->SetOutOfProcessUI(false);
    nova_diag::LogIfChanged("tsf.uiMode", "in_process");
    return;
  }

  _syncUIMsg = ::RegisterWindowMessageW(NOVA_SYNC_UI_MSG_NAME);
  static const wchar_t* kSyncClass = L"NovaSyncHostWnd";
  WNDCLASSW wc = {};
  wc.lpfnWndProc = &WeaselTSF::_SyncWndProc;
  wc.hInstance = g_hInst;
  wc.lpszClassName = kSyncClass;
  ATOM atom = ::RegisterClassW(&wc);
  if (!atom && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
    _oopUI = false;
    m_client.SetOutOfProcessUI(false, nullptr);
    if (_cand)
      _cand->SetOutOfProcessUI(false);
    return;
  }

  _syncWnd = ::CreateWindowExW(0, kSyncClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE,
                               nullptr, g_hInst, this);
  if (_syncWnd && _syncUIMsg) {
    // Allow Medium-integrity NovaServer.exe to post sync notifications even
    // into elevated (Admin) desktop host apps across UIPI.
    using ChangeFilterExFn =
        BOOL(WINAPI*)(HWND, UINT, DWORD, PCHANGEFILTERSTRUCT);
    if (HMODULE user32 = ::GetModuleHandleW(L"user32.dll")) {
      auto fn = reinterpret_cast<ChangeFilterExFn>(
          ::GetProcAddress(user32, "ChangeWindowMessageFilterEx"));
      if (fn)
        fn(_syncWnd, _syncUIMsg, MSGFLT_ALLOW, nullptr);
    }
    _oopUI = true;
    m_client.SetOutOfProcessUI(true, _syncWnd);
    if (_cand)
      _cand->SetOutOfProcessUI(true);
    nova_diag::LogIfChanged("tsf.uiMode", "out_of_process");
  } else {
    _UninitOutOfProcessUI();
    nova_diag::LogIfChanged("tsf.uiMode", "in_process_fallback");
  }
}

void WeaselTSF::_UninitOutOfProcessUI() {
  _oopUI = false;
  m_client.SetOutOfProcessUI(false, nullptr);
  if (_cand)
    _cand->SetOutOfProcessUI(false);
  if (_syncWnd) {
    if (!nova_win::IsLoaderLockHeld() && ::IsWindow(_syncWnd))
      ::DestroyWindow(_syncWnd);
    _syncWnd = nullptr;
  }
}

void WeaselTSF::_OnServerSyncUI() {
  if (!_oopUI || !m_client.Echo())
    return;
  m_client.ProcessKeyEvent(0);
  com_ptr<ITfContext> pContext = _pEditSessionContext;
  if (!pContext && _pThreadMgr) {
    com_ptr<ITfDocumentMgr> pDocMgr;
    if (SUCCEEDED(_pThreadMgr->GetFocus(&pDocMgr)) && pDocMgr)
      pDocMgr->GetTop(&pContext);
  }
  if (pContext) {
    _UpdateComposition(pContext);
  } else {
    weasel::ResponseParser parser(NULL, NULL, &_status, NULL,
                                  _cand ? &_cand->style() : NULL);
    if (m_client.GetResponseData(std::ref(parser)))
      _UpdateLanguageBar(_status);
  }
}

void WeaselTSF::_Reconnect() {
  try {
    m_client.Disconnect();
    m_client.Connect(NULL);
    m_client.StartSession();
    weasel::ResponseParser parser(NULL, NULL, &_status, NULL, &_cand->style());
    bool ok = m_client.GetResponseData(std::ref(parser));
    if (ok) {
      _UpdateLanguageBar(_status);
    }
  } catch (...) {
  }
}

static unsigned int retry = 0;

bool WeaselTSF::_EnsureServerConnected() {
  if (!m_client.Echo()) {
    _Reconnect();
    retry++;
    if (retry >= 6) {
      HANDLE hMutex = CreateMutex(NULL, TRUE, L"NovaDeployerExclusiveMutex");
      // 只数当前 Windows 会话里 Nova 安装目录的 NovaServer.exe（兼容多账户切换
      // #1533）。
      const std::wstring own_server = _GetRootDir() + L"\\NovaServer.exe";
      DWORD mySessionId = 0;
      const BOOL hasMySession =
          ProcessIdToSessionId(GetCurrentProcessId(), &mySessionId);
      const auto count_server_process = [&own_server, mySessionId,
                                         hasMySession]() -> int {
        int count = 0;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE)
          return 0;
        PROCESSENTRY32 pe;
        pe.dwSize = sizeof(pe);
        if (Process32First(snap, &pe)) {
          do {
            if (_wcsicmp(pe.szExeFile, L"NovaServer.exe") != 0)
              continue;
            if (hasMySession) {
              DWORD procSessionId = 0;
              if (ProcessIdToSessionId(pe.th32ProcessID, &procSessionId) &&
                  procSessionId != mySessionId)
                continue;
            }
            HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                      pe.th32ProcessID);
            if (!proc)
              continue;
            WCHAR image[MAX_PATH] = {0};
            DWORD size = _countof(image);
            if (QueryFullProcessImageNameW(proc, 0, image, &size) &&
                _wcsicmp(image, own_server.c_str()) == 0)
              count++;
            CloseHandle(proc);
          } while (Process32Next(snap, &pe));
        }
        CloseHandle(snap);
        return count;
      };
      if (!m_client.Echo() && GetLastError() != ERROR_ALREADY_EXISTS &&
          !count_server_process()) {
        std::wstring dir = _GetRootDir();
        com_ptr<WeaselTSF> self(this);
        std::thread th([dir, self]() {
          try {
            // Directly spawn NovaServer.exe broken away from host/Steam Job
            // Object (#1693).
            std::wstring exe = dir + L"\\NovaServer.exe";
            std::wstring cmd = L"\"" + exe + L"\"";
            STARTUPINFOW si = {};
            si.cb = sizeof(si);
            PROCESS_INFORMATION pi = {};
            BOOL started = CreateProcessW(
                exe.c_str(), &cmd[0], NULL, NULL, FALSE,
                CREATE_BREAKAWAY_FROM_JOB | DETACHED_PROCESS | CREATE_NO_WINDOW,
                NULL, dir.c_str(), &si, &pi);
            if (!started) {
              started = CreateProcessW(exe.c_str(), &cmd[0], NULL, NULL, FALSE,
                                       DETACHED_PROCESS | CREATE_NO_WINDOW,
                                       NULL, dir.c_str(), &si, &pi);
            }
            if (started) {
              CloseHandle(pi.hThread);
              CloseHandle(pi.hProcess);
            } else {
              ShellExecuteW(NULL, L"open",
                            (dir + L"\\start_service.bat").c_str(), NULL,
                            dir.c_str(), SW_HIDE);
            }
            // wait 500ms, then reconnect
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            if (self)
              self->_Reconnect();
          } catch (...) {
          }
        });
        th.detach();
      }
      if (hMutex) {
        CloseHandle(hMutex);
      }
      retry = 0;
    }
    return (m_client.Echo() != 0);
  } else {
    return true;
  }
}
