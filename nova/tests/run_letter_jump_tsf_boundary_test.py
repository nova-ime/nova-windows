"""Compile actual TSF letter-jump authorization and preserved-key lifecycle methods.

Run from a VS Developer Prompt for x64 or x86. COM, keyboard state and option
reads are faked at their boundaries; no IME is registered or installed.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / "WeaselTSF/KeyEventSink.cpp"
COMPOSITION = ROOT / "WeaselTSF/Composition.cpp"
POLICY = ROOT / "include/NovaLetterJumpTSF.h"
BUILD = ROOT / "build/letter-jump-tsf-boundary"

HARNESS = r'''#include <windows.h>
#include <msctf.h>
#include <atlbase.h>
#include <cassert>
#include <array>
#include <atomic>
#include <string_view>
#include <cstdio>
#include <map>
#include <string>
#include <vector>
#include <cstring>
#include <cstdlib>
#include <NovaLetterJumpReinject.h>
#include <NovaKeyCapture.h>
#define GetKeyboardState FakeGetKeyboardState
#define ITfContext FakeITfContext
#define ITfDocumentMgr FakeITfDocumentMgr
#define ITfKeystrokeMgr FakeITfKeystrokeMgr
#define ITfThreadMgr FakeITfThreadMgr

// Small owning-shape stand-in for the repository com_ptr. COM interfaces below
// are borrowed test objects, so releasing them is intentionally a no-op.
template<class T> struct com_ptr {
  T* p = nullptr;
  com_ptr() = default;
  com_ptr(T* v) : p(v) {}
  com_ptr& operator=(T* v) { p=v; return *this; }
  T* operator->() const { return p; }
  operator T*() const { return p; }
  bool operator==(std::nullptr_t) const { return p==nullptr; }
  bool operator!=(std::nullptr_t) const { return p!=nullptr; }
};
struct ITfContext {
  unsigned editRequests=0;
  HRESULT RequestEditSession(TfClientId, void*, DWORD, HRESULT* result) {
    ++editRequests; *result=S_OK; return S_OK;
  }
};
struct ITfDocumentMgr {
  ITfContext* top=nullptr; HRESULT topHr=S_OK;
  HRESULT GetTop(com_ptr<ITfContext>* out) { if(FAILED(topHr))return topHr; *out=top; return topHr; }
};
struct ITfKeystrokeMgr {
  bool preserveFail[3][26]{}; bool unpreserveFail[3][26]{};
  bool present[3][26]{}; unsigned preserveCalls=0, unpreserveCalls=0;
  static int group(REFGUID g) { return static_cast<int>(g.Data4[6]); }
  static int letter(REFGUID g) { return static_cast<int>(g.Data4[7]); }
  HRESULT PreserveKey(TfClientId, REFGUID g, const TF_PRESERVEDKEY*, const WCHAR*, ULONG) {
    ++preserveCalls; int x=group(g), y=letter(g); if(x<0||x>2||y<0||y>25)return E_INVALIDARG;
    if(preserveFail[x][y])return E_FAIL; present[x][y]=true; return S_OK;
  }
  HRESULT UnpreserveKey(REFGUID g, const TF_PRESERVEDKEY*) {
    ++unpreserveCalls; int x=group(g), y=letter(g); if(x<0||x>2||y<0||y>25)return E_INVALIDARG;
    if(unpreserveFail[x][y])return E_FAIL; present[x][y]=false; return S_OK;
  }
};
struct ITfThreadMgr {
  ITfKeystrokeMgr* keys=nullptr; ITfDocumentMgr* focus=nullptr;
  HRESULT queryHr=S_OK, focusHr=S_OK;
  HRESULT QueryInterface(com_ptr<ITfKeystrokeMgr>* out) { if(FAILED(queryHr))return queryHr; *out=keys; return keys?S_OK:E_NOINTERFACE; }
  HRESULT GetFocus(com_ptr<ITfDocumentMgr>* out) { if(FAILED(focusHr))return focusHr; *out=focus; return S_OK; }
};
static BYTE keyboard[256]{}; static bool keyboardOk=true;
static DWORD configuredOption=4, configuredScope=1; static bool disabled=false, keyboardOpen=true;

static BOOL FakeGetKeyboardState(PBYTE out) { if(!keyboardOk)return FALSE; std::memcpy(out,keyboard,256); return TRUE; }
static bool IsKeyboardDisabled() { return disabled; }
__POLICY__
namespace nova { namespace keyhook {
  inline std::atomic<unsigned>& OwnedEdgeMask() { static std::atomic<unsigned> mask{0}; return mask; }
  inline unsigned OwnedEdgeVk() { return 0; }
  inline bool OwnedEdgeExtended() { return false; }
  inline void OnModifierPressed(unsigned) {}
  inline bool UpdateArmed(HWND, bool, unsigned, unsigned, unsigned, bool) { return true; }
  inline bool Start(HWND) { return true; }
  inline void Stop() {}
  inline bool PostDiagnostic(HWND, UINT, WPARAM, LPARAM) { return false; }
  constexpr unsigned kJumpMessage = 0x8000 + 0x51;
  constexpr unsigned kTsfRouteDiagnosticMessage = WM_APP + 0x53;
  constexpr unsigned kTsfPreservedDiagnosticMessage = WM_APP + 0x56;
}  // namespace keyhook
}  // namespace nova
namespace weasel {
struct KeyEvent { unsigned key, mask; KeyEvent(unsigned k,unsigned m):key(k),mask(m){} };
}
class WeaselTSF {
 public:
  TfClientId _tfClientId=7;
  com_ptr<ITfThreadMgr> _pThreadMgr;
  com_ptr<ITfKeystrokeMgr> _novaLetterJumpMgr;
  bool _novaLetterJumpOwned[3][26]{};
  nova::KeyCapture _novaKeyCapture;
  DWORD _novaLetterJumpAppliedModifier=static_cast<DWORD>(-1);
  DWORD _novaLetterJumpAppliedScope=static_cast<DWORD>(-1);
  std::bitset<26> _novaLetterJumpAppliedLetters;
  BOOL _novaLetterJumpRegistrationRetry=TRUE;
  // H2: 修饰键边沿闩锁，按 (vk, extended) 组合独立记账（12 组）。
  bool _novaModifierEdgeBypass[12]{};
  bool _novaModifierEdgeJudged[12]{};
  // J: 补注入状态机与注入批次记录（生产实现用 SendInput，测试只记录批次）。
  nova::tsf::LetterJumpReinject _novaReinject;
  unsigned _novaHookOwnedSlots=0;
  std::vector<std::vector<nova::tsf::LetterJumpChordEvent>> chords;
  void _NovaSendChord(const std::vector<nova::tsf::LetterJumpChordEvent>& events){chords.push_back(events);}
  BOOL _novaLetterJumpHasFocus=FALSE, _novaLetterJumpAborted=TRUE;
  com_ptr<ITfContext> _novaLetterJumpContext;
  com_ptr<ITfContext> _pTextEditSinkContext, _pEditSessionContext;
  BOOL _async_edit=FALSE, _fTestKeyDownPending=FALSE, _fTestKeyUpPending=FALSE;
  unsigned dispatches=0;
  struct KeyEventClient {
    unsigned* dispatches;
    bool ProcessKeyEvent(weasel::KeyEvent) { ++*dispatches; return true; }
  } m_client{&dispatches};
  void _ProcessKeyEvent(WPARAM, LPARAM, BOOL* eaten) { ++dispatches; *eaten=TRUE; }
  nova::tsf::LetterJumpDispatch _novaLetterJumpDispatch;
  struct { bool composing=false, ascii_mode=false, keyboardInput=false; } _status;
  bool _isToOpenClose=false;
  bool _IsKeyboardDisabled() { return IsKeyboardDisabled(); }
  bool _IsKeyboardOpen() { return keyboardOpen; }
  unsigned _LetterJumpPhysicalModifiers();
  bool _LetterJumpAuthorized(ITfContext*);
  bool _LetterJumpArmed();
  void _RefreshLetterJumpPreservedKeys();
  void _ResetLetterJumpContext();
  bool _RouteLetterJumpKey(ITfContext*, WPARAM, LPARAM, BOOL*, bool);
  bool _NovaReplayLetter(unsigned key);
  bool _DispatchLetterJump(ITfContext*, WPARAM);
  void _UpdateComposition(com_ptr<ITfContext> pContext, bool keyboardInput=false);
  STDMETHODIMP OnPreservedKey(ITfContext*, REFGUID, BOOL*);
  BOOL _InitPreservedKey();
  void _UninitPreservedKey();
  // Nova 最高优先级模式:钩子状态发布(测试里不需要真实钩子)。
  struct LetterJumpHookState {
    bool armed=false; bool enabled=false; unsigned configured=0; unsigned scope=0; unsigned candidateMask=0;
    bool operator==(const LetterJumpHookState& o) const {
      return armed==o.armed&&enabled==o.enabled&&configured==o.configured&&scope==o.scope&&candidateMask==o.candidateMask; }
  };
  LetterJumpHookState _novaLetterJumpHookState;
  HWND _novaLetterJumpWindow = HWND_MESSAGE;
  void _RefreshLetterJumpKeyHook();
  void _NovaNoteHookOwnedEdge(){}
};
// 槽位编号与生产实现一致：vk 序号（Ctrl:0/1/2，Alt:3/4/5）× extended 位。
static int edgeSlot(WPARAM vk,bool extended){
  int base=-1;
  switch(vk){case VK_CONTROL:base=0;break;case VK_LCONTROL:base=1;break;case VK_RCONTROL:base=2;break;case VK_MENU:base=3;break;case VK_LMENU:base=4;break;case VK_RMENU:base=5;break;default:break;}
  if(base<0)return -1;
  return base*2+(extended?1:0);
}
// @HELPERS@
// @METHODS@
static void check(bool v,const char* why){if(!v){std::fprintf(stderr,"FAIL: %s\n",why);std::exit(2);}}
static ITfContext ctx1,ctx2; static ITfDocumentMgr doc;
static void setup(WeaselTSF& ime,ITfThreadMgr& tm,ITfKeystrokeMgr& km) {
  ime._pThreadMgr=&tm; tm.keys=&km; tm.focus=&doc; doc.top=&ctx1;
  ime._novaLetterJumpContext=&ctx1; ime._novaLetterJumpHasFocus=TRUE;
  ime._pTextEditSinkContext=&ctx1;
  ime._novaLetterJumpAborted=FALSE; ime._status.composing=true;
  ime._status.ascii_mode=false; ime._isToOpenClose=false; disabled=false; keyboardOpen=true;
  configuredOption=4; configuredScope=1; ime._novaKeyCapture={true,4,1,(1u<<26)-1,false};
  std::memset(keyboard,0,sizeof(keyboard)); keyboard[VK_CONTROL]=0x80;
}
static void publish(WeaselTSF& ime) {
  ime._novaKeyCapture={true,configuredOption,configuredScope,(1u<<26)-1,false};
}
int main(){
  // Only configured group is registered: 26 keys, and a second refresh is stable.
  { WeaselTSF i; ITfThreadMgr t; ITfKeystrokeMgr k; setup(i,t,k); check(i._InitPreservedKey(),"manager initialization"); i._novaLetterJumpHasFocus=TRUE;i._novaLetterJumpAborted=FALSE;publish(i);i._RefreshLetterJumpPreservedKeys();
    unsigned n=0; for(int g=0;g<3;++g)for(int l=0;l<26;++l){check(i._novaLetterJumpOwned[g][l]==(g==0),"only selected group ownership");check(k.present[g][l]==(g==0),"only selected group registration");n+=k.present[g][l];}
    check(n==26&&k.preserveCalls==26,"exactly 26 selected keys");i._RefreshLetterJumpPreservedKeys();check(k.preserveCalls==26,"idempotent refresh"); }
  // Default scope owns only the live w/u/m initials, and reacts to set/scope changes.
  { ITfThreadMgr t; ITfKeystrokeMgr k; WeaselTSF i; setup(i,t,k); configuredScope=0;
    check(i._InitPreservedKey(),"dynamic-scope manager initialization");i._novaLetterJumpHasFocus=TRUE;i._novaLetterJumpAborted=FALSE;publish(i);
    i._novaKeyCapture.letters = (1u << 22) | (1u << 20) | (1u << 12);
    i._RefreshLetterJumpPreservedKeys();
    for(int l=0;l<26;++l) check(k.present[0][l]==(l==22||l==20||l==12),"default scope registers only w/u/m");
    check(k.preserveCalls==3,"default scope registers three initials");i._RefreshLetterJumpPreservedKeys();check(k.preserveCalls==3,"same letter set is stable");
    i._novaKeyCapture.letters={};i._novaKeyCapture.letters[0]=i._novaKeyCapture.letters[2]=true;i._RefreshLetterJumpPreservedKeys();
    check(i._novaKeyCapture.letters[0]&&i._novaKeyCapture.letters[2]&&!i._novaKeyCapture.letters[22]&&k.present[0][0]&&k.present[0][2]&&!k.present[0][22],"same composition mode switch refreshes A-Z-any registrations immediately");
    i._novaKeyCapture.letters={};i._novaKeyCapture.letters[22]=i._novaKeyCapture.letters[20]=i._novaKeyCapture.letters[12]=true;i._RefreshLetterJumpPreservedKeys();
    check(i._novaKeyCapture.letters[22]&&i._novaKeyCapture.letters[20]&&i._novaKeyCapture.letters[12]&&!i._novaKeyCapture.letters[0]&&k.present[0][22]&&k.present[0][20]&&k.present[0][12]&&!k.present[0][0],"switch back refreshes syllable-initial registrations immediately");
    i._novaKeyCapture.letters[22]=i._novaKeyCapture.letters[20]=i._novaKeyCapture.letters[12]=false;i._novaKeyCapture.letters[0]=i._novaKeyCapture.letters[1]=true;
    i._RefreshLetterJumpPreservedKeys();check(k.present[0][0]&&k.present[0][1]&&!k.present[0][22]&&!k.present[0][20]&&!k.present[0][12],"changed initials unregister old and register new");
    configuredScope=1;i._novaKeyCapture.scope=1;i._RefreshLetterJumpPreservedKeys();for(int l=0;l<26;++l)check(k.present[0][l],"all-letter scope registers A-Z");
    configuredScope=0;i._novaKeyCapture.scope=0;i._RefreshLetterJumpPreservedKeys();for(int l=0;l<26;++l)check(k.present[0][l]==(l==0||l==1),"switching back restores current initials only"); }
  // Every independent live authorization failure denies permission.
  { ITfThreadMgr t; ITfKeystrokeMgr k; WeaselTSF i; setup(i,t,k); check(i._LetterJumpAuthorized(&ctx1),"authorized baseline");
    i._novaLetterJumpHasFocus=FALSE;check(!i._LetterJumpAuthorized(&ctx1),"focus denied");i._novaLetterJumpHasFocus=TRUE;
    i._novaLetterJumpAborted=TRUE;check(!i._LetterJumpAuthorized(&ctx1),"abort denied");i._novaLetterJumpAborted=FALSE;
    i._status.ascii_mode=true;check(!i._LetterJumpAuthorized(&ctx1),"ASCII denied");i._status.ascii_mode=false;
    i._status.composing=false;check(!i._LetterJumpAuthorized(&ctx1),"no composition denied");i._status.composing=true;
    disabled=true;check(!i._LetterJumpAuthorized(&ctx1),"disabled denied");disabled=false;
    i._isToOpenClose=true;keyboardOpen=false;check(!i._LetterJumpAuthorized(&ctx1),"closed denied");i._isToOpenClose=false;keyboardOpen=true;
    check(!i._LetterJumpAuthorized(&ctx2)&&!i._LetterJumpAuthorized(nullptr),"wrong/null context denied");
    doc.top=&ctx2;check(!i._LetterJumpAuthorized(&ctx1),"TSF focus context mismatch denied");doc.top=&ctx1;
    t.focusHr=E_FAIL;check(!i._LetterJumpAuthorized(&ctx1),"GetFocus failure denied");t.focusHr=S_OK;
    doc.topHr=E_FAIL;check(!i._LetterJumpAuthorized(&ctx1),"GetTop failure denied");doc.topHr=S_OK;
  }
  // Failed per-key Preserve and Unpreserve retain truthful ownership and retry.
  { ITfThreadMgr t; ITfKeystrokeMgr k; WeaselTSF i; setup(i,t,k); check(i._InitPreservedKey(),"init for partial failures");i._novaLetterJumpHasFocus=TRUE;i._novaLetterJumpAborted=FALSE;publish(i);
    k.preserveFail[0][2]=true;i._RefreshLetterJumpPreservedKeys();check(!i._novaLetterJumpOwned[0][2]&&!k.present[0][2],"failed preserve is not owned");
    k.preserveFail[0][2]=false;i._RefreshLetterJumpPreservedKeys();check(i._novaLetterJumpOwned[0][2]&&k.present[0][2],"failed preserve retried");
    configuredScope=0;i._novaKeyCapture.scope=0;i._novaKeyCapture.letters[3]=false;i._RefreshLetterJumpPreservedKeys();
    k.preserveFail[0][3]=true;i._novaKeyCapture.letters[3]=true;i._RefreshLetterJumpPreservedKeys();check(i._novaLetterJumpRegistrationRetry&&!k.present[0][3],"failed registration schedules refresh retry");
    k.preserveFail[0][3]=false;i._RefreshLetterJumpPreservedKeys();check(k.present[0][3]&&i._novaLetterJumpOwned[0][3],"next refresh retries failed registration");
    configuredScope=1;i._novaKeyCapture.scope=1;i._RefreshLetterJumpPreservedKeys();
    k.unpreserveFail[0][4]=true;configuredScope=0;i._novaKeyCapture.scope=0;i._novaKeyCapture.letters[4]=false;i._RefreshLetterJumpPreservedKeys();
    check(i._novaLetterJumpOwned[0][4]&&k.present[0][4],"failed unpreserve remains in ledger");
    BOOL eaten=TRUE;i.OnPreservedKey(&ctx1,LetterJumpGuid(0,4),&eaten);
    check(!eaten&&i.dispatches==0,"failed unpreserve ledger cannot authorize actual Preserved callback");
    k.unpreserveFail[0][4]=false;i._RefreshLetterJumpPreservedKeys();check(!i._novaLetterJumpOwned[0][4]&&!k.present[0][4],"failed unpreserve retried");
  }
  // A replacement manager cannot inherit/erase an old manager's failed ledger.
  { ITfThreadMgr oldT,newT; ITfKeystrokeMgr oldK,newK; WeaselTSF i; setup(i,oldT,oldK);check(i._InitPreservedKey(),"old manager init");i._novaLetterJumpHasFocus=TRUE;i._novaLetterJumpAborted=FALSE;publish(i);i._RefreshLetterJumpPreservedKeys();
    oldK.unpreserveFail[0][7]=true; i._pThreadMgr=&newT;newT.keys=&newK;
    check(!i._InitPreservedKey(),"manager switch blocked while cleanup incomplete");
    check(i._novaLetterJumpMgr==&oldK&&i._novaLetterJumpOwned[0][7]&&oldK.present[0][7],"old manager and ledger retained");
    check(newK.preserveCalls==0&&newK.unpreserveCalls==0,"new manager untouched before old cleanup");
    oldK.unpreserveFail[0][7]=false;check(i._InitPreservedKey(),"manager switch succeeds after retry");
    check(i._novaLetterJumpMgr==&newK&&!i._novaLetterJumpOwned[0][7]&&!oldK.present[0][7],"old registrations released before replacement");
    i._novaModifierEdgeBypass[edgeSlot(VK_MENU,true)]=true;i._novaModifierEdgeJudged[edgeSlot(VK_MENU,true)]=true;
    i._novaKeyCapture.letters[0]=true;i._novaLetterJumpAppliedScope=0;i._novaLetterJumpAppliedLetters[0]=true;
    check(i._novaLetterJumpDispatch.claim(0,nova::tsf::LetterJumpDispatch::Phase::Test,0,nova::tsf::kControl),"seed owned callback state before uninit");
    check(i._novaLetterJumpDispatch.held(0),"seeded callback owns a key before uninit");
    i._UninitPreservedKey();check(i._novaLetterJumpMgr==nullptr,"successful uninit clears manager");
    check(!i._novaModifierEdgeBypass[edgeSlot(VK_MENU,true)]&&!i._novaModifierEdgeJudged[edgeSlot(VK_MENU,true)],"uninit clears the stale modifier pairing");
    check(i._novaKeyCapture.letters.none()&&!i._novaKeyCapture.valid&&i._novaLetterJumpAppliedLetters.none(),"uninit clears dynamic candidate cache");
    check(!i._novaLetterJumpDispatch.held(0),"uninit clears callback pairing state");
  }
  // Stale response refreshes cannot undo invalidation; a new valid input can.
  { ITfThreadMgr t; ITfKeystrokeMgr k; WeaselTSF i; setup(i,t,k);
    check(i._InitPreservedKey(),"manager init for input restoration");
    i._novaLetterJumpHasFocus=TRUE;i._novaLetterJumpAborted=FALSE;publish(i);
    i._RefreshLetterJumpPreservedKeys();check(k.present[0][0],"initial registration before invalidation");
    for(unsigned cause=0;cause<3;++cause) {
      // Exercise abort, lost context, and their combined cleanup independently.
      i._novaLetterJumpAborted=cause!=1;
      i._novaLetterJumpContext=cause==0?&ctx1:nullptr;
      i._RefreshLetterJumpPreservedKeys();i._RefreshLetterJumpPreservedKeys();
      check(!i._LetterJumpAuthorized(&ctx1)&&!k.present[0][0],"old refresh cannot restore invalidated authorization");
      check(i._novaLetterJumpAborted==(cause!=1)&&
            static_cast<ITfContext*>(i._novaLetterJumpContext)==(cause==0?&ctx1:nullptr),"refresh does not rewrite invalidation state");
      unsigned requests=ctx1.editRequests;i._async_edit=TRUE;i._UpdateComposition(&ctx1,false);
      check(ctx1.editRequests==requests+1&&!i._async_edit&&i._pEditSessionContext==&ctx1,"non-keyboard update requests edit session at fake boundary");
      check(!i._LetterJumpAuthorized(&ctx1)&&!k.present[0][0]&&
            i._novaLetterJumpAborted==(cause!=1)&&
            static_cast<ITfContext*>(i._novaLetterJumpContext)==(cause==0?&ctx1:nullptr),"non-keyboard update cannot revive invalidated authorization");
      i._UpdateComposition(&ctx1,true);
      check(!i._novaLetterJumpAborted&&i._novaLetterJumpContext==&ctx1&&i._LetterJumpAuthorized(&ctx1),"new valid keyboard input restores authorization");
      i._RefreshLetterJumpPreservedKeys();check(k.present[0][0],"valid input permits registration again");
    }
    i._novaLetterJumpAborted=TRUE;i._novaLetterJumpContext=nullptr;i._novaLetterJumpHasFocus=FALSE;
    i._RefreshLetterJumpPreservedKeys();i._UpdateComposition(&ctx1,false);i._RefreshLetterJumpPreservedKeys();
    check(i._novaLetterJumpAborted&&i._novaLetterJumpContext==nullptr&&!k.present[0][0],"input without focus cannot restore authorization");
    i._novaLetterJumpHasFocus=TRUE;i._UpdateComposition(&ctx2,false);i._RefreshLetterJumpPreservedKeys();
    check(i._novaLetterJumpAborted&&i._novaLetterJumpContext==nullptr&&!k.present[0][0],"wrong input context cannot restore authorization");
    i._pTextEditSinkContext=&ctx2;doc.top=&ctx2;i._UpdateComposition(&ctx1,true);i._RefreshLetterJumpPreservedKeys();
    check(i._novaLetterJumpAborted&&i._novaLetterJumpContext==nullptr&&!k.present[0][0],"old input context stays invalid after context switch");
    i._UpdateComposition(&ctx2,true);i._RefreshLetterJumpPreservedKeys();
    check(!i._novaLetterJumpAborted&&i._novaLetterJumpContext==&ctx2&&i._LetterJumpAuthorized(&ctx2)&&k.present[0][0],"new focused input context restores authorization");
    i._UninitPreservedKey();i._UpdateComposition(&ctx2,true);i._RefreshLetterJumpPreservedKeys();
    check(i._novaLetterJumpAborted&&!i._LetterJumpAuthorized(&ctx2)&&i._novaLetterJumpMgr==nullptr,"input after uninit cannot restore authorization");
  }
  // A first keyboard update can arrive before the text-edit sink catches up.
  { ITfThreadMgr t; ITfKeystrokeMgr k; WeaselTSF i; setup(i,t,k);
    check(i._InitPreservedKey(), "manager init for cold focused input");
    i._novaLetterJumpHasFocus=TRUE;
    publish(i);
    i._novaKeyCapture.hook=true;
    for (ITfContext* sink : {static_cast<ITfContext*>(nullptr), &ctx2}) {
      i._pTextEditSinkContext=sink;
      i._novaLetterJumpAborted=TRUE;
      i._novaLetterJumpContext=nullptr;
      i._RefreshLetterJumpPreservedKeys();
      i._UpdateComposition(&ctx2,true);
      check(!i._LetterJumpArmed(), "stale keyboard input cannot arm capture");
      t.focusHr=E_FAIL;
      i._UpdateComposition(&ctx1,true);
      check(!i._LetterJumpArmed(), "unknown focus cannot arm capture");
      t.focusHr=S_OK;
      i._UpdateComposition(&ctx1,true);
      i._RefreshLetterJumpPreservedKeys();
      check(i._LetterJumpArmed()&&i._LetterJumpAuthorized(&ctx1)&&k.present[0][0],
            "first focused input arms capture and registers preserved keys");
    }
    i._UninitPreservedKey();
  }
  // Alt bypass retains the exact release identity and resets on a fresh press.
  { ITfThreadMgr t; ITfKeystrokeMgr k; WeaselTSF i; setup(i,t,k);
    configuredOption=8;i._novaKeyCapture.modifier=8;configuredScope=0;i._novaKeyCapture.scope=0;keyboard[VK_CONTROL]=0;keyboard[VK_MENU]=0x80;
    BOOL eaten=TRUE;
    check(i._RouteLetterJumpKey(&ctx1,VK_MENU,0,&eaten,false)&&eaten&&i._novaModifierEdgeBypass[edgeSlot(VK_MENU,false)],"configured Alt down is eaten by the IME and owned");
    const LPARAM up=static_cast<LPARAM>(0x80000000u);
    eaten=TRUE;check(i._RouteLetterJumpKey(&ctx1,VK_MENU,up,&eaten,false)&&eaten&&i._novaModifierEdgeBypass[edgeSlot(VK_MENU,false)],"eaten Test Alt-up keeps the ownership for the Real release");
    eaten=TRUE;check(i._RouteLetterJumpKey(&ctx1,VK_LMENU,0,&eaten,false)&&eaten&&i._novaModifierEdgeBypass[edgeSlot(VK_LMENU,false)],"fresh left-Alt down owns its own pairing slot");
    eaten=TRUE;check(i._RouteLetterJumpKey(&ctx1,VK_MENU,up,&eaten,true)&&eaten&&i._novaModifierEdgeBypass[edgeSlot(VK_LMENU,false)],"the eaten generic Alt release is eaten but cannot clear the other side's ownership");
    eaten=TRUE;check(i._RouteLetterJumpKey(&ctx1,VK_LMENU,up,&eaten,true)&&eaten&&!i._novaModifierEdgeBypass[edgeSlot(VK_LMENU,false)],"matching Real release is eaten and clears the ownership");
  }
  // Physical state aggregates left/right sides, rejects extras and AltGr.
  { WeaselTSF i; ITfThreadMgr t;ITfKeystrokeMgr k;setup(i,t,k);
    keyboard[VK_LCONTROL]=0x80;check(i._LetterJumpPhysicalModifiers()==nova::tsf::kControl,"left Ctrl");
    keyboard[VK_CONTROL]=0;keyboard[VK_RCONTROL]=0x80;check(i._LetterJumpPhysicalModifiers()==nova::tsf::kControl,"right Ctrl");
    keyboard[VK_RCONTROL]=0;keyboard[VK_LCONTROL]=0;keyboard[VK_CONTROL]=0;keyboard[VK_LMENU]=0x80;configuredOption=8;i._novaKeyCapture.modifier=8;check(i._LetterJumpPhysicalModifiers()==nova::tsf::kAlt,"left Alt");
    keyboard[VK_LMENU]=0;keyboard[VK_RMENU]=0x80;check(i._LetterJumpPhysicalModifiers()==nova::tsf::kAlt,"right Alt");
    configuredOption=4;keyboard[VK_CONTROL]=0x80;keyboard[VK_RMENU]=0;check(i._LetterJumpPhysicalModifiers()==nova::tsf::kControl,"Ctrl baseline");
    keyboard[VK_SHIFT]=0x80;check(!nova::tsf::ExactLetterJumpModifier(nova::tsf::kControl,i._LetterJumpPhysicalModifiers()),"Shift extra rejected");
    keyboard[VK_SHIFT]=0;keyboard[VK_LWIN]=0x80;check(!nova::tsf::ExactLetterJumpModifier(nova::tsf::kControl,i._LetterJumpPhysicalModifiers()),"Win extra rejected");
    keyboard[VK_LWIN]=0;keyboard[VK_RMENU]=0x80;check((i._LetterJumpPhysicalModifiers()&nova::tsf::kAltGr)!=0,"AltGr detected");
    check(!nova::tsf::ExactLetterJumpModifier(nova::tsf::kControl,i._LetterJumpPhysicalModifiers()),"AltGr rejected for Ctrl");
    keyboardOk=false;check(i._LetterJumpPhysicalModifiers()==nova::tsf::kWindows,"keyboard-state failure is conservative");keyboardOk=true;
  }
  // The armed predicate is the production weak predicate: it never looks at the
  // key context, so the Alt edge stays owned even when the host delivers it to
  // another context, and it never swallows Alt when the IME has no candidate box.
  { ITfThreadMgr t; ITfKeystrokeMgr k; WeaselTSF i; setup(i,t,k);
    configuredOption=8;i._novaKeyCapture.modifier=8;configuredScope=0;i._novaKeyCapture.scope=0;keyboard[VK_CONTROL]=0;keyboard[VK_MENU]=0x80;
    check(i._LetterJumpArmed(),"the armed predicate holds while the candidate box is up");
    i._novaLetterJumpHasFocus=FALSE;check(!i._LetterJumpArmed(),"armed predicate denied without focus");
    i._novaLetterJumpHasFocus=TRUE;i._novaLetterJumpAborted=TRUE;check(!i._LetterJumpArmed(),"armed predicate denied after an abort");
    i._novaLetterJumpAborted=FALSE;i._status.composing=FALSE;check(!i._LetterJumpArmed(),"armed predicate denied without a candidate box");
    i._status.composing=TRUE;i._status.ascii_mode=TRUE;check(!i._LetterJumpArmed(),"armed predicate denied in English mode");
    i._status.ascii_mode=FALSE;disabled=TRUE;check(!i._LetterJumpArmed(),"armed predicate denied with a disabled keyboard");
    disabled=FALSE;i._isToOpenClose=TRUE;keyboardOpen=FALSE;check(!i._LetterJumpArmed(),"armed predicate denied with a closed keyboard");
    i._isToOpenClose=FALSE;keyboardOpen=TRUE;
    // The Alt edge stays owned even when the host delivers it to another context.
    i._novaLetterJumpContext=nullptr;
    check(i._LetterJumpArmed(),"the armed predicate does not depend on the key context");
    BOOL eaten=FALSE;
    check(i._RouteLetterJumpKey(&ctx2,VK_MENU,0,&eaten,false)&&eaten,"an Alt edge delivered to another context is still eaten while armed");
  }
  // S5: an eaten Alt release survives a composition that ends in between, so the
  // application never sees a lone release.
  { ITfThreadMgr t; ITfKeystrokeMgr k; WeaselTSF i; setup(i,t,k);
    configuredOption=8;i._novaKeyCapture.modifier=8;configuredScope=0;i._novaKeyCapture.scope=0;keyboard[VK_CONTROL]=0;keyboard[VK_MENU]=0x80;
    BOOL eaten=FALSE;
    check(i._RouteLetterJumpKey(&ctx1,VK_MENU,0,&eaten,false)&&eaten,"an armed Alt down is eaten");
    i._novaLetterJumpHasFocus=FALSE;i._novaLetterJumpAborted=TRUE;i._status.composing=FALSE;
    const LPARAM up=static_cast<LPARAM>(0x80000000u);
    eaten=FALSE;check(i._RouteLetterJumpKey(&ctx1,VK_MENU,up,&eaten,false)&&eaten,"the eaten Alt release is still eaten after the composition ended");
    eaten=FALSE;check(i._RouteLetterJumpKey(&ctx1,VK_MENU,up,&eaten,true)&&eaten&&!i._novaModifierEdgeBypass[edgeSlot(VK_MENU,false)],"the matching Real release is eaten and finishes the pairing");
  }
  { ITfThreadMgr t; ITfKeystrokeMgr k; WeaselTSF i; setup(i,t,k);
    check(i._InitPreservedKey(), "manager init before context switch");
    i._novaLetterJumpHasFocus=TRUE;i._novaLetterJumpAborted=FALSE;
    i._novaKeyCapture=nova::ParseKeyCapture(L"v1,4,0,33554433,1,0");
    i._RefreshLetterJumpKeyHook();i._RefreshLetterJumpPreservedKeys();
    check(i._novaLetterJumpHookState.armed && i._novaLetterJumpHookState.candidateMask==33554433 &&
          k.present[0][0] && k.present[0][25] && !k.present[0][1], "hook and preserved keys share A/Z snapshot");
    i._ResetLetterJumpContext();
    check(!i._novaKeyCapture.valid && !i._novaLetterJumpHookState.armed &&
          i._novaLetterJumpContext==nullptr && !k.present[0][0] && !k.present[0][25],
          "context switch revokes the previous hook and preserved keys");
  }
  std::puts("PASS: extracted authorization, mode selector, physical modifiers, registration refresh, dispatch, Alt bypass and preserved-key lifecycle");
}
'''

def extract(source, name, prefix=r"(?:STDMETHODIMP|bool|unsigned|void|BOOL|GUID) WeaselTSF::"):
    match = re.search(r"^" + prefix + re.escape(name) + r"\([^{};]*\)\s*(?:const\s*)?\{", source, re.M)
    if not match:
        raise ValueError("missing production method: " + name)
    depth=1; i=match.end(); state="code"
    while i<len(source) and depth:
        c=source[i]; n=source[i+1] if i+1<len(source) else ""
        if state=="code":
            if c=="/" and n=="/": state="line";i+=2;continue
            if c=="/" and n=="*": state="block";i+=2;continue
            if c=='"': state="string"
            elif c=="'": state="char"
            elif c=="{": depth+=1
            elif c=="}": depth-=1
        elif state=="line":
            if c=="\n": state="code"
        elif state=="block":
            if c=="*" and n=="/": state="code";i+=2;continue
        elif state in ("string","char"):
            if c=="\\": i+=2;continue
            if (state=="string" and c=='"') or (state=="char" and c=="'"): state="code"
        i+=1
    if depth: raise ValueError("unbalanced production method: "+name)
    return source[match.start():i]

def main():
    ap=argparse.ArgumentParser(description=__doc__);ap.add_argument("--self-test",action="store_true");args=ap.parse_args()
    source=SOURCE.read_text(encoding="utf-8-sig");policy=POLICY.read_text(encoding="utf-8-sig")
    # 生产结构体被三处 harness 各自内联一份：字段不同步时只有 CI 编译才会发现，
    # 所以在这里用源码契约把它们钉在一起。
    def hook_state_fields(text):
        body=re.search(r"struct LetterJumpHookState \{(.*?)\n  \};",text,re.S)
        assert body,"LetterJumpHookState not found"
        return sorted(m[1] for m in re.findall(r"\b(bool|unsigned)\s+(\w+)\s*=",body.group(1)))
    production=hook_state_fields((ROOT/"WeaselTSF/WeaselTSF.h").read_text(encoding="utf-8-sig"))
    for stub in ("run_letter_jump_tsf_test.py",):
        assert hook_state_fields((ROOT/"nova/tests" / stub).read_text(encoding="utf-8-sig"))==production,stub
    assert hook_state_fields(HARNESS)==production,"boundary stub"
    names=("_LetterJumpPhysicalModifiers","_LetterJumpAuthorized","_LetterJumpArmed","_RefreshLetterJumpPreservedKeys","_InitPreservedKey","_UninitPreservedKey","_NovaReplayLetter","_DispatchLetterJump","_RouteLetterJumpKey","OnPreservedKey")
    methods="\n\n".join(extract(source,n) for n in names)
    methods+="\n\n"+extract(source,"_ResetLetterJumpContext")+"\n\n"+extract(source,"_RefreshLetterJumpKeyHook")
    methods+="\n\n"+extract(COMPOSITION.read_text(encoding="utf-8-sig"),"_UpdateComposition")
    helpers="\n\n".join((extract(source,"LetterJumpGuid",prefix=r"GUID "),extract(source,"LetterJumpNativeModifiers",prefix=r"UINT "),extract(source,"LetterJumpModifierSlot",prefix=r"int ")))
    code=HARNESS.replace("__POLICY__",policy).replace("// @HELPERS@",helpers).replace("// @METHODS@",methods)
    if args.self_test:
        assert "__POLICY__" not in code and "// @HELPERS@" not in code and "// @METHODS@" not in code
        for declaration in ("nova::tsf::LetterJumpDispatch _novaLetterJumpDispatch;",
                            "nova::KeyCapture _novaKeyCapture;",
                            "DWORD _novaLetterJumpAppliedScope=static_cast<DWORD>(-1);",
                            "std::bitset<26> _novaLetterJumpAppliedLetters;"):
            assert code.count(declaration)==1
        assert "_novaLetterJumpAltConsumed" not in code
        assert "_novaLetterJumpLetters" not in code and "_novaLetterJumpRaw" not in code
        assert "_RouteLetterJumpKey" in methods and "_RefreshLetterJumpPreservedKeys" in methods
        finish_leave=extract(COMPOSITION.read_text(encoding="utf-8-sig"),"_FinishLeave")
        assert finish_leave.index("_ResetLetterJumpContext();") < finish_leave.index("_cand->EndUI();")
        assert "class LetterJumpDispatch" in code
        assert code.index("class LetterJumpDispatch") < code.index("class WeaselTSF")
        assert "failed unpreserve ledger cannot authorize actual Preserved callback" in code
        print("PASS: source extraction/fixture checks only; native behavior not run")
        return
    compiler=shutil.which("cl")
    if not compiler: raise ValueError("cl required; run from the selected VS Developer Prompt")
    BUILD.mkdir(parents=True,exist_ok=True); cpp=BUILD/"letter_jump_tsf_boundary.cpp";exe=BUILD/"letter_jump_tsf_boundary.exe"
    cpp.write_text(code,encoding="utf-8");env=os.environ.copy();env.pop("CL",None);env.pop("_CL_",None)
    subprocess.run([compiler,"/nologo","/std:c++17","/EHsc","/W4","/WX","/utf-8","/UNDEBUG","/I"+str(ROOT/"include"),str(cpp),"/Fo"+str(BUILD/"test.obj"),"/Fe"+str(exe),"User32.lib","advapi32.lib"],cwd=ROOT,env=env,check=True,timeout=120)
    subprocess.run([str(exe)],cwd=ROOT,env=env,check=True,timeout=30)
if __name__=="__main__":main()
