#pragma once

#include "Globals.h"
#include <WeaselIPC.h>
#include <WeaselIPCData.h>
#include <NovaCapsShift.h>
#include <NovaLetterJumpTSF.h>
#include <NovaKeyCapture.h>
#include <NovaLetterJumpReinject.h>

class CCandidateList;
class CLangBarItemButton;
class CCompartmentEventSink;

class WeaselTSF : public ITfTextInputProcessorEx,
                  public ITfThreadMgrEventSink,
                  public ITfTextEditSink,
                  public ITfTextLayoutSink,
                  public ITfKeyEventSink,
                  public ITfCompositionSink,
                  public ITfThreadFocusSink,
                  public ITfActiveLanguageProfileNotifySink,
                  public ITfEditSession,
                  public ITfDisplayAttributeProvider {
 public:
  WeaselTSF();
  ~WeaselTSF();

  /* IUnknown */
  STDMETHODIMP QueryInterface(REFIID riid, void** ppvObject);
  STDMETHODIMP_(ULONG) AddRef();
  STDMETHODIMP_(ULONG) Release();

  /* ITfTextInputProcessor */
  STDMETHODIMP Activate(ITfThreadMgr* pThreadMgr, TfClientId tfClientId);
  STDMETHODIMP Deactivate();

  /* ITfTextInputProcessorEx */
  STDMETHODIMP ActivateEx(ITfThreadMgr* pThreadMgr,
                          TfClientId tfClientId,
                          DWORD dwFlags);

  /* ITfThreadMgrEventSink */
  STDMETHODIMP OnInitDocumentMgr(ITfDocumentMgr* pDocMgr);
  STDMETHODIMP OnUninitDocumentMgr(ITfDocumentMgr* pDocMgr);
  STDMETHODIMP OnSetFocus(ITfDocumentMgr* pDocMgrFocus,
                          ITfDocumentMgr* pDocMgrPrevFocus);
  STDMETHODIMP OnPushContext(ITfContext* pContext);
  STDMETHODIMP OnPopContext(ITfContext* pContext);

  /* ITfTextEditSink */
  STDMETHODIMP OnEndEdit(ITfContext* pic,
                         TfEditCookie ecReadOnly,
                         ITfEditRecord* pEditRecord);

  /* ITfTextLayoutSink */
  STDMETHODIMP OnLayoutChange(ITfContext* pContext,
                              TfLayoutCode lcode,
                              ITfContextView* pContextView);

  /* ITfKeyEventSink */
  STDMETHODIMP OnSetFocus(BOOL fForeground);
  STDMETHODIMP OnTestKeyDown(ITfContext* pContext,
                             WPARAM wParam,
                             LPARAM lParam,
                             BOOL* pfEaten);
  STDMETHODIMP OnKeyDown(ITfContext* pContext,
                         WPARAM wParam,
                         LPARAM lParam,
                         BOOL* pfEaten);
  STDMETHODIMP OnTestKeyUp(ITfContext* pContext,
                           WPARAM wParam,
                           LPARAM lParam,
                           BOOL* pfEaten);
  STDMETHODIMP OnKeyUp(ITfContext* pContext,
                       WPARAM wParam,
                       LPARAM lParam,
                       BOOL* pfEaten);
  STDMETHODIMP OnPreservedKey(ITfContext* pContext,
                              REFGUID rguid,
                              BOOL* pfEaten);

  // ITfThreadFocusSink
  STDMETHODIMP OnSetThreadFocus();
  STDMETHODIMP OnKillThreadFocus();

  /* ITfCompositionSink */
  STDMETHODIMP OnCompositionTerminated(TfEditCookie ecWrite,
                                       ITfComposition* pComposition);

  /* ITfEditSession */
  STDMETHODIMP DoEditSession(TfEditCookie ec);

  /* ITfActiveLanguageProfileNotifySink */
  STDMETHODIMP OnActivated(REFCLSID clsid,
                           REFGUID guidProfile,
                           BOOL isActivated);

  // ITfDisplayAttributeProvider
  STDMETHODIMP EnumDisplayAttributeInfo(
      __RPC__deref_out_opt IEnumTfDisplayAttributeInfo** ppEnum);
  STDMETHODIMP GetDisplayAttributeInfo(
      __RPC__in REFGUID guidInfo,
      __RPC__deref_out_opt ITfDisplayAttributeInfo** ppInfo);

  ///* ITfCompartmentEventSink */
  // STDMETHODIMP OnChange(_In_ REFGUID guid);

  /* Compartments */
  BOOL _IsKeyboardDisabled();
  BOOL _IsKeyboardOpen();
  HRESULT _SetKeyboardOpen(BOOL fOpen);
  HRESULT _GetCompartmentDWORD(DWORD& value, const GUID guid);
  HRESULT _SetCompartmentDWORD(const DWORD& value, const GUID guid);

  /* Composition */
  void _StartComposition(com_ptr<ITfContext> pContext,
                         BOOL fCUASWorkaroundEnabled);
  void _EndComposition(com_ptr<ITfContext> pContext,
                       BOOL clear,
                       BOOL endUI = TRUE);
  BOOL _ShowInlinePreedit(com_ptr<ITfContext> pContext,
                          const std::shared_ptr<weasel::Context> context);
  void _UpdateComposition(com_ptr<ITfContext> pContext,
                          bool keyboardInput = false);
  void _ShowPendingInlinePreedit(com_ptr<ITfContext> pContext);
  // Synchronous atomic transaction helpers operating directly on an active
  // DoEditSession(ec) write lock (eliminates nested async edit-session races).
  BOOL _StartCompositionSync(TfEditCookie ec, ITfContext* pContext);
  BOOL _InsertTextSync(TfEditCookie ec,
                       ITfContext* pContext,
                       const std::wstring& text);
  void _EndCompositionSync(TfEditCookie ec,
                           ITfContext* pContext,
                           BOOL clear,
                           BOOL endUI = TRUE);
  BOOL _ShowInlinePreeditSync(TfEditCookie ec,
                              ITfContext* pContext,
                              const std::shared_ptr<weasel::Context>& context);
  bool _QueryCompositionPositionSync(TfEditCookie ec,
                                     ITfContext* pContext,
                                     ITfContextView* pContextView,
                                     ITfComposition* pComposition,
                                     bool enhancedPosition,
                                     bool* needAsyncRetry = nullptr);
  BOOL _UpdateCompositionWindowSync(TfEditCookie ec, ITfContext* pContext);
  BOOL _IsComposing();
  BOOL _IsCurrentComposition(ITfComposition* pComposition);
  void _SetComposition(com_ptr<ITfComposition> pComposition);
  void _SetCompositionPosition(const RECT& rc);
  BOOL _UpdateCompositionWindow(com_ptr<ITfContext> pContext);
  // Nova: with inline preedit the panel stays at the caret where this input
  // started (the start of the composition) until the input is committed or
  // cleared; the next input takes the new caret. Same as macOS.
  bool _inlinePreedit = false;
  bool _inputRcSet = false;
  bool _inDoEditSession = false;
  bool _needSurroundingSync = true;
  bool _hadExternalEdit = false;
  bool _focusResetPending = true;
  bool _justFinishedSelfEdit = false;
  void _SyncSurroundingContext(ITfContext* pContext);
  bool _shiftHeld = false;
  bool _shiftMouseClicked = false;
  WPARAM _shiftSuppressW = 0;
  LPARAM _shiftSuppressL = 0;
  ULONGLONG _shiftSuppressTick = 0;
  RECT _inputRc{};
  // Publish UI data after the composition position has been updated.
  void _FlushPendingUI();
  void _FinalizeComposition();
  void _AbortComposition(bool clear = true);
  void _LeaveComposition();
  bool _TakePendingCommit(std::wstring& commit);
  void _FinishLeave();

  /* Language bar */
  HWND _GetFocusedContextWindow();
  void _HandleLangBarMenuSelect(UINT wID);

  /* IPC */
  bool _EnsureServerConnected();

  /* UI */
  void _UpdateUI(const weasel::Context& ctx, const weasel::Status& status);
  void _StartUI();
  void _EndUI();
  void _ShowUI();
  void _HideUI();
  com_ptr<ITfContext> _GetUIContextDocument();

  /* Display Attribute */
  void _ClearCompositionDisplayAttributes(TfEditCookie ec,
                                          _In_ ITfContext* pContext);
  BOOL _SetCompositionDisplayAttributes(TfEditCookie ec,
                                        _In_ ITfContext* pContext,
                                        ITfRange* pRangeComposition);
  BOOL _InitDisplayAttributeGuidAtom();

  com_ptr<ITfThreadMgr> _GetThreadMgr() { return _pThreadMgr; }
  void HandleNovaAction(int kind, int value);
  void HandleUICallback(size_t* const sel,
                        size_t* const hov,
                        bool* const next,
                        bool* const scroll_next);

 private:
  /* ui callback functions private */
  void _SelectCandidateOnCurrentPage(const size_t index);
  void _HandleMouseHoverEvent(const size_t index);
  void _HandleMousePageEvent(bool* const nextPage, bool* const scrollNextPage);
  /* TSF Related */
  BOOL _InitThreadMgrEventSink();
  void _UninitThreadMgrEventSink();
  // ITfThreadFocusSink
  BOOL _InitThreadFocusSink();
  void _UninitThreadFocusSink();
  DWORD _dwThreadFocusSinkCookie;
  DWORD _dwActiveLangProfileSinkCookie = TF_INVALID_COOKIE;
  bool _inCompartmentUpdate = false;

  BOOL _InitTextEditSink(com_ptr<ITfDocumentMgr> pDocMgr);

  BOOL _InitKeyEventSink();
  void _UninitKeyEventSink();
  void _ProcessKeyEvent(WPARAM wParam, LPARAM lParam, BOOL* pfEaten);

  BOOL _InitPreservedKey();
  void _UninitPreservedKey();
  void _RefreshLetterJumpPreservedKeys();
  void _ResetLetterJumpContext();
  bool _NovaReplayLetter(unsigned key);
  bool _DispatchLetterJump(ITfContext* pContext, WPARAM key);
  bool _LetterJumpAuthorized(ITfContext* pContext);
  bool _LetterJumpArmed();
  unsigned _LetterJumpPhysicalModifiers();
  bool _RouteLetterJumpKey(ITfContext* pContext,
                           WPARAM wParam,
                           LPARAM lParam,
                           BOOL* pfEaten,
                           bool realEvent);
  // Nova 补注入：把一条完整的快捷键（修饰键 down → 键 down → 键 up → 修饰键
  // up） 用 SendInput 送回应用。一批之内自平衡，不给应用留下按住的修饰键。
  void _NovaSendChord(
      const std::vector<nova::tsf::LetterJumpChordEvent>& events);

  BOOL _InitLanguageBar();
  void _UninitLanguageBar();
  void _UpdateLanguageBar(weasel::Status stat);
  void _ShowLanguageBar(BOOL show);
  void _EnableLanguageBar(BOOL enable);

  BOOL _InsertText(com_ptr<ITfContext> pContext, const std::wstring& ext);

  void _DeleteCandidateList();

  BOOL _InitCompartment();
  void _UninitCompartment();
  HRESULT _HandleCompartment(REFGUID guidCompartment);

  void _Reconnect();
  std::wstring _GetRootDir();
  void _InitOutOfProcessUI();
  void _UninitOutOfProcessUI();
  void _OnServerSyncUI();
  static LRESULT CALLBACK _SyncWndProc(HWND hwnd,
                                       UINT uMsg,
                                       WPARAM wParam,
                                       LPARAM lParam);

  bool isImmersive() const {
    return (_activateFlags & TF_TMF_IMMERSIVEMODE) != 0;
  }

  com_ptr<ITfThreadMgr> _pThreadMgr;
  TfClientId _tfClientId;
  DWORD _dwThreadMgrEventSinkCookie;

  com_ptr<ITfContext> _pTextEditSinkContext;
  DWORD _dwTextEditSinkCookie, _dwTextLayoutSinkCookie;
  BYTE _lpbKeyState[256];
  BOOL _fTestKeyDownPending, _fTestKeyUpPending;
  com_ptr<ITfKeystrokeMgr> _novaLetterJumpMgr;
  bool _novaLetterJumpOwned[3][26] = {};
  BOOL _novaLetterJumpHasFocus = FALSE;
  BOOL _novaLetterJumpAborted = TRUE;
  com_ptr<ITfContext> _novaLetterJumpContext;
  nova::tsf::LetterJumpDispatch _novaLetterJumpDispatch;
  nova::KeyCapture _novaKeyCapture;
  DWORD _novaLetterJumpAppliedModifier = static_cast<DWORD>(-1);
  DWORD _novaLetterJumpAppliedScope = static_cast<DWORD>(-1);
  std::bitset<26> _novaLetterJumpAppliedLetters;
  BOOL _novaLetterJumpRegistrationRetry = TRUE;
  // Nova 字母定位的修饰键边沿闩锁（六个 vk：Ctrl/Alt 各左右两侧）。
  // 槽位编号 = vk 序号（Ctrl: 0/1/2，Alt: 3/4/5）× extended
  // 位（0=左/通用，1=右）， 共 12 组；每个 (vk, extended) 组合各自独立记录，
  // 所以「左 Ctrl 的 down」永远不会被「右 Ctrl 的 up」配对吃掉。
  // _novaModifierEdgeBypass 为真表示：这一次按下已经被输入法吞掉
  // （应用看不到它的 down/up），因此配对的 up 也必须由输入法吞掉。
  // _novaModifierEdgeJudged 为真表示：这一次按下的归属已经判定过，
  // Real 阶段必须沿用同一判定，不能在一次按下的中途翻转归属。
  bool _novaModifierEdgeBypass[12] = {};
  bool _novaModifierEdgeJudged[12] = {};

  // Nova 最高优先级模式:把「武装状态 + 候选集合 + 配置修饰键」发布给低层钩子。
  // 只在有候选框的窗口期装上钩子,组字结束就拆掉;默认关闭(插件 capture opt-in)。
  struct LetterJumpHookState {
    bool armed = false;
    bool enabled = false;
    unsigned configured = 0;
    unsigned scope = 0;
    unsigned candidateMask = 0;
    bool operator==(const LetterJumpHookState& other) const {
      return armed == other.armed && enabled == other.enabled &&
             configured == other.configured && scope == other.scope &&
             candidateMask == other.candidateMask;
    }
  };
  void _RefreshLetterJumpKeyHook();
  // 钩子吞掉字母后,钩子线程用自定义消息请 UI 线程执行跳转(TSF 上下文只能在
  // UI 线程操作)。
  void _NovaLetterJumpChord(int letterIndex);
  static LRESULT CALLBACK _NovaLetterJumpWindowProc(HWND hwnd,
                                                    UINT message,
                                                    WPARAM wParam,
                                                    LPARAM lParam);
  HWND _novaLetterJumpWindow = nullptr;
  // 钩子吞掉了修饰键边沿:TSF 层补注入整条快捷键时要知道。
  void _NovaNoteHookOwnedEdge();
  LetterJumpHookState _novaLetterJumpHookState;
  // Nova 补注入状态机：被吞掉的修饰键边沿、等待抬起的物理键、合成事件队列。
  nova::tsf::LetterJumpReinject _novaReinject;
  // 从低层钩子导入补注入状态机的边沿槽位；钩子关闭时保留 TSF 自己的边沿。
  unsigned _novaHookOwnedSlots = 0;
  WPARAM _testKeyDownWParam = 0;
  ULONGLONG _testKeyDownTick = 0;
  WPARAM _testKeyUpWParam = 0;
  ULONGLONG _testKeyUpTick = 0;

  com_ptr<ITfContext> _pEditSessionContext;
  std::wstring _editSessionText;

  com_ptr<CCompartmentEventSink> _pKeyboardCompartmentSink;
  com_ptr<CCompartmentEventSink> _pConvertionCompartmentSink;

  com_ptr<ITfComposition> _pComposition;

  com_ptr<CLangBarItemButton> _pLangBarButton;

  com_ptr<CCandidateList> _cand;

  LONG _cRef;  // COM ref count

  /* CUAS Candidate Window Position Workaround */
  BOOL _fCUASWorkaroundTested, _fCUASWorkaroundEnabled;

  /* Weasel Related */
  weasel::Client m_client;
  DWORD _activateFlags;
  bool _oopUI = false;
  HWND _syncWnd = nullptr;
  UINT _syncUIMsg = 0;

  /* IME status */
  weasel::Status _status;

  // guidatom for the display attibute.
  TfGuidAtom _gaDisplayAttributeInput;
  BOOL _async_edit = false;
  BOOL _committed = false;
  BOOL _isToOpenClose = false;
  std::shared_ptr<weasel::Context> _pendingUIContext;
  weasel::Status _pendingUIStatus;
  bool _hasPendingUI = false;

  // Nova: Caps Lock on + single Shift tap turns Caps Lock off and switches back
  // to Chinese (nova-macos#27, include/NovaCapsShift.h). Returns true when the
  // key event was consumed by this feature.
  bool _NovaCapsShift(WPARAM wParam, LPARAM lParam, BOOL* pfEaten);
  void _NovaCapsShiftAfterKey(WPARAM wParam, LPARAM lParam);
  nova::CapsShiftTap _novaCapsTap;
  // Last event fed to _novaCapsTap: OnTestKeyDown + OnKeyDown can deliver the
  // same key event twice when it is not eaten.
  WPARAM _novaLastW = 0;
  LPARAM _novaLastL = 0;
  // The synthetic Caps Lock press we sent: still expecting its down / up.
  bool _novaSynthDown = false, _novaSynthUp = false;
  ULONGLONG _novaSynthTime = 0;
};
