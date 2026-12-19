"""Compile production TSF locator callbacks and model host routing.

Run in a VS Developer Prompt for x64 or x86. COM/Rime are faked at explicit
boundaries; no IME is registered or installed.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / "WeaselTSF/KeyEventSink.cpp"
POLICY = ROOT / "include/NovaLetterJumpTSF.h"
BUILD = ROOT / "build/letter-jump-host-route"
HARNESS = r'''#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <atomic>
#include <initializer_list>
#include <NovaLetterJumpReinject.h>
#include <NovaKeyCapture.h>
static unsigned routeDiagnosticCount = 0;
static WPARAM lastRouteDiagnostic = 0;
static bool failDiagnosticPost = false;
static BOOL FakePostMessageW(HWND, UINT message, WPARAM data, LPARAM) {
  if (message == WM_APP + 0x53) { ++routeDiagnosticCount; lastRouteDiagnostic = data; }
  return failDiagnosticPost ? FALSE : TRUE;
}
static ULONGLONG testTick = 100;
static ULONGLONG FakeGetTickCount64(){return testTick;}
static SHORT FakeGetKeyState(int){return 0;}
#define GetTickCount64 FakeGetTickCount64
#define GetKeyState FakeGetKeyState
static bool IsShiftKey(WPARAM k){return k==VK_SHIFT||k==VK_LSHIFT||k==VK_RSHIFT;}
static bool IsOtherModifier(WPARAM k){return k==VK_CONTROL||k==VK_MENU||k==VK_LWIN||k==VK_RWIN||k==VK_CAPITAL;}
// @POLICY@
static unsigned configuredModifier=1, configuredScope=0, configuredMode=1;
namespace nova { namespace keyhook {
  enum : unsigned { kCtrl=1, kAlt=2, kShift=4, kWin=8, kAltGr=16 };
  inline std::atomic<unsigned>& OwnedEdgeMask() { static std::atomic<unsigned> mask{0}; return mask; }
  inline unsigned OwnedEdgeVk() { return 0; }
  inline bool OwnedEdgeExtended() { return false; }
  inline void OnModifierPressed(unsigned) {}
  inline bool UpdateArmed(HWND, bool, unsigned, unsigned, unsigned, bool) { return true; }
  inline bool Start(HWND) { return true; }
  inline void Stop() {}
  inline bool PostDiagnostic(HWND w, UINT m, WPARAM p, LPARAM l) { return FakePostMessageW(w,m,p,l)!=FALSE; }
  constexpr unsigned kJumpMessage = 0x8000 + 0x51;
  constexpr unsigned kTsfRouteDiagnosticMessage = WM_APP + 0x53;
  constexpr unsigned kTsfPreservedDiagnosticMessage = WM_APP + 0x56;
}  // namespace keyhook
}

namespace weasel {
struct KeyEvent { unsigned key, mask; KeyEvent(unsigned k,unsigned m):key(k),mask(m){} };
struct Client { unsigned calls=0,key=0,mask=0; bool accepted=true; bool ProcessKeyEvent(KeyEvent e){++calls;key=e.key;mask=e.mask;return accepted;} };
}
struct ITfContext {};
// @GUID@
class WeaselTSF {
 public:
  BOOL _fTestKeyDownPending=FALSE,_fTestKeyUpPending=FALSE,_async_edit=FALSE;
  bool _novaLetterJumpOwned[3][26]{};
  HWND _novaLetterJumpWindow = nullptr;
  nova::KeyCapture _novaKeyCapture;
  WeaselTSF(){publish();}
  void publish(){
    _novaKeyCapture=nova::ParseKeyCapture(L"v1,"+std::to_wstring(configuredModifier*4)+L","+std::to_wstring(configuredScope)+L",0,0,0");
  }
  struct {bool composing=false,ascii_mode=false;} _status;
  bool _needSurroundingSync=false,_hadExternalEdit=false;
  WPARAM _testKeyDownWParam=0,_testKeyUpWParam=0;
  ULONGLONG _testKeyDownTick=0,_testKeyUpTick=0;
  bool _IsComposing(){return false;}
  void _SyncSurroundingContext(ITfContext*){}
  nova::tsf::LetterJumpDispatch _novaLetterJumpDispatch;
  // H2: 修饰键边沿闩锁，按 (vk, extended) 组合独立记账（12 组）。
  bool _novaModifierEdgeBypass[12]{};
  bool _novaModifierEdgeJudged[12]{};
  // J: 补注入状态机与注入批次记录（生产实现用 SendInput，测试只记录批次）。
  nova::tsf::LetterJumpReinject _novaReinject;
  std::vector<std::vector<nova::tsf::LetterJumpChordEvent>> chords;
  void _NovaSendChord(const std::vector<nova::tsf::LetterJumpChordEvent>& events){chords.push_back(events);}
  unsigned physicalModifiers=1,calls=0,appKeys=0,refreshes=0;
  bool authorizedState=true, disabled=false, updateRevokes=false;
  weasel::Client m_client;
  bool _LetterJumpAuthorized(ITfContext*){return _novaKeyCapture.valid&&authorizedState&&!disabled;}
  // The armed predicate is the production weak predicate: focus, composition,
  // Chinese mode and a usable keyboard. It never looks at the key context.
  bool _LetterJumpArmed(){return _novaKeyCapture.valid&&authorizedState&&!disabled;}
  unsigned _LetterJumpPhysicalModifiers(){return physicalModifiers;}
  // PreserveKey lifecycle is exercised with real production methods in the boundary runner.
  void _RefreshLetterJumpPreservedKeys(){++refreshes;}
  void _UpdateComposition(ITfContext*,bool){if(updateRevokes){_novaKeyCapture.letters={};authorizedState=false;}}
  void _ProcessKeyEvent(WPARAM key,LPARAM,BOOL* eaten){++calls;*eaten=m_client.ProcessKeyEvent(weasel::KeyEvent(static_cast<unsigned>(key-'A'+'a'),configuredModifier==1?4:configuredModifier==2?8:12));}
  bool _NovaReplayLetter(unsigned key);
  bool _DispatchLetterJump(ITfContext*,WPARAM);
  bool _RouteLetterJumpKey(ITfContext*,WPARAM,LPARAM,BOOL*,bool);
  STDMETHODIMP OnTestKeyDown(ITfContext*,WPARAM,LPARAM,BOOL*);
  STDMETHODIMP OnKeyDown(ITfContext*,WPARAM,LPARAM,BOOL*);
  STDMETHODIMP OnTestKeyUp(ITfContext*,WPARAM,LPARAM,BOOL*);
  STDMETHODIMP OnKeyUp(ITfContext*,WPARAM,LPARAM,BOOL*);
  STDMETHODIMP OnPreservedKey(ITfContext*,REFGUID,BOOL*);
  // Nova 最高优先级模式:钩子状态发布(测试里不需要真实钩子)。
  struct LetterJumpHookState {
    bool armed=false; bool enabled=false; unsigned configured=0; unsigned scope=0; unsigned candidateMask=0;
    bool operator==(const LetterJumpHookState& o) const {
      return armed==o.armed&&enabled==o.enabled&&configured==o.configured&&scope==o.scope&&candidateMask==o.candidateMask; }
  };
  LetterJumpHookState _novaLetterJumpHookState;
  void _RefreshLetterJumpKeyHook(){}
  void _NovaNoteHookOwnedEdge();
  unsigned _novaHookOwnedSlots=0;
};
// @METHODS@
static void check(bool v,const char* why){if(!v){std::fprintf(stderr,"FAIL: %s\n",why);std::exit(2);}}
struct TestCandidateSets {
  std::bitset<26> any,initials;
  const std::bitset<26>& forMode(unsigned mode) const{return mode==0?any:initials;}
};
// 候选集合来自插件快照，这里直接给出两种模式（any/initials）的夹具。
static TestCandidateSets xiaoheCandidates(bool pending=false){
  TestCandidateSets sets;
  for(char c: {'w','u','f','m','e'})sets.any[c-'a']=true;
  for(char c: {'w','u','m'})sets.initials[c-'a']=true;
  if(pending){sets.any['b'-'a']=true;sets.initials['b'-'a']=true;}
  return sets;
}
static LPARAM down(unsigned scan,unsigned repeat=1,bool previous=false){return static_cast<LPARAM>((scan<<16)|(repeat&0xffff)|(previous?0x40000000u:0));}
// TestKeyDown eaten=false means the host forwards the chord to the app and does not call Real.
static void hostDown(WeaselTSF& ime,ITfContext& ctx,unsigned key,LPARAM info,bool callPreserved){
  BOOL eaten=FALSE; ime.OnTestKeyDown(&ctx,key,info,&eaten);
  if(!eaten){++ime.appKeys;return;}
  if(callPreserved){ime._novaLetterJumpOwned[configuredModifier-1][key-'A']=true;GUID guid=LetterJumpGuid(configuredModifier-1,key-'A');ime.OnPreservedKey(&ctx,guid,&eaten);check(eaten,"registered locator Preserved callback not eaten");}
  ime.OnKeyDown(&ctx,key,info,&eaten);check(eaten,"locator Real callback not eaten after accepted Test");
}
// 槽位编号与生产实现一致：vk 序号（Ctrl:0/1/2，Alt:3/4/5）× extended 位。
static int edgeSlot(WPARAM vk,bool extended){
  int base=-1;
  switch(vk){case VK_CONTROL:base=0;break;case VK_LCONTROL:base=1;break;case VK_RCONTROL:base=2;break;case VK_MENU:base=3;break;case VK_LMENU:base=4;break;case VK_RMENU:base=5;break;default:break;}
  if(base<0)return -1;
  return base*2+(extended?1:0);
}
// The application receives one edge per physical press. The locator route has to
// report pfEaten for both phases of that press; the application misses the edge
// only when the IME eats it in every phase. A bare modifier that the locator
// route leaves alone is not eaten by the ordinary path either, so it reaches
// the application unchanged.
static unsigned appPress(WeaselTSF& ime,ITfContext& ctx,WPARAM key,LPARAM info){
  BOOL testEaten=FALSE,realEaten=FALSE;
  ime._RouteLetterJumpKey(&ctx,key,info,&testEaten,false);
  ime._RouteLetterJumpKey(&ctx,key,info,&realEaten,true);
  return (testEaten&&realEaten)?0u:1u;
}
// 把注入回来的批次按宿主的方式回放：先 Test 阶段；没被吞掉就交给应用
// （按 TSF 契约，没被吞的键不会再有 Real 阶段）。
static unsigned appReplay(WeaselTSF& ime,ITfContext& ctx,const std::vector<nova::tsf::LetterJumpChordEvent>& events){
  unsigned received=0;
  for(const auto& event:events){
    const LPARAM info=static_cast<LPARAM>(event.up?0x80000000u:0u)|(event.extended?0x01000000u:0u);
    BOOL testEaten=FALSE;
    ime._RouteLetterJumpKey(&ctx,event.vk,info,&testEaten,false);
    if(!testEaten){++received;continue;}
    BOOL realEaten=FALSE;
    ime._RouteLetterJumpKey(&ctx,event.vk,info,&realEaten,true);
    if(!realEaten)++received;
  }
  return received;
}
int main(){
  ITfContext ctx;
  configuredModifier=1;configuredScope=0;configuredMode=1;
  // The plugin-selected mask feeds each callback order; the legacy factory is fixture input only.
  for(unsigned mod=1;mod<=2;++mod)for(unsigned mode: {0u,1u,2u})for(unsigned key: {'F','E'})for(unsigned order: {0u,1u,2u}){
    configuredModifier=mod;configuredScope=0;configuredMode=mode;
    WeaselTSF candidate;candidate.physicalModifiers=mod;candidate._novaKeyCapture.letters=xiaoheCandidates().forMode(configuredMode);
    const unsigned letter=key-'A';BOOL candidateEaten=FALSE;
    if(order==2){candidate._novaLetterJumpOwned[mod-1][letter]=true;candidate.OnPreservedKey(&ctx,LetterJumpGuid(mod-1,letter),&candidateEaten);check(!!candidateEaten==(mode==0),"Preserved f/e authorization follows mode-selected candidates");}
    hostDown(candidate,ctx,key,down(key=='F'?0x21:0x12),order==1);
    check(mode==0?candidate.m_client.calls==1&&candidate.appKeys==0:candidate.m_client.calls==0&&candidate.appKeys==1,"mode0 scope0 f/e eaten exactly once with zero app; mode1/2 f/e pass with zero engine");
  }
  // Exact physical modifiers apply independently to Ctrl and Alt.
  for(unsigned mod=1;mod<=2;++mod)for(unsigned mode: {0u,1u,2u}){
    configuredModifier=mod;configuredScope=0;configuredMode=mode;
    for(unsigned physical: {1u,2u,3u,mod|4u,mod|8u,mod|16u}){
      if(physical==mod)continue;
      WeaselTSF mismatch;mismatch.physicalModifiers=physical;mismatch._novaKeyCapture.letters=xiaoheCandidates().forMode(configuredMode);
      hostDown(mismatch,ctx,'W',down(0x11),false);check(mismatch.appKeys==1&&mismatch.m_client.calls==0,"extra or missing Ctrl/Alt/Shift/Win/AltGr never expands a configured chord");
    }
    for(unsigned reason: {0u,1u}){
      WeaselTSF gated;gated.physicalModifiers=mod;gated._novaKeyCapture.letters=xiaoheCandidates().forMode(configuredMode);gated.authorizedState=reason!=0;gated.disabled=reason==1;
      hostDown(gated,ctx,'W',down(0x11),false);check(gated.appKeys==1&&gated.m_client.calls==0,"all modifiers leave unauthorized or disabled candidate chords to app");
    }
    WeaselTSF miss;miss.physicalModifiers=mod;miss._novaKeyCapture.letters=xiaoheCandidates().forMode(configuredMode);hostDown(miss,ctx,'Z',down(0x2c),false);check(miss.appKeys==1&&miss.m_client.calls==0,"all modifiers forward scope0 miss without engine");
    WeaselTSF pending;pending.physicalModifiers=mod;pending._novaKeyCapture.letters=xiaoheCandidates(true).forMode(configuredMode);hostDown(pending,ctx,'B',down(0x30),false);check(pending.appKeys==0&&pending.m_client.calls==1,"all modifiers locate the pending one-key syllable b");
    configuredScope=1;WeaselTSF noop;noop.physicalModifiers=mod;noop._novaKeyCapture.letters=xiaoheCandidates().forMode(configuredMode);hostDown(noop,ctx,'Z',down(0x2c),true);check(noop.appKeys==0&&noop.m_client.calls==1,"all modifiers scope1 miss reaches plugin once");
  }
  configuredModifier=1;configuredScope=0;configuredMode=1;
  // A new plugin snapshot publishes its chosen mask; global settings alone cannot change routing.
  WeaselTSF modeSwitch;modeSwitch.physicalModifiers=1;modeSwitch._novaKeyCapture.letters=xiaoheCandidates().forMode(configuredMode);
  hostDown(modeSwitch,ctx,'F',down(0x21),false);check(modeSwitch.appKeys==1&&modeSwitch.m_client.calls==0,"mode1 f initially forwards");
  configuredMode=0;modeSwitch.publish();modeSwitch._novaKeyCapture.letters=xiaoheCandidates().forMode(configuredMode);BOOL modeEaten=FALSE;modeSwitch.OnTestKeyDown(&ctx,'F',down(0x21),&modeEaten);check(modeEaten&&modeSwitch.m_client.calls==1,"switch mode1 to mode0 without edit takes f immediately");
  configuredMode=2;modeSwitch.publish();modeSwitch._novaKeyCapture.letters=xiaoheCandidates().forMode(configuredMode);modeSwitch.OnKeyDown(&ctx,'F',down(0x21),&modeEaten);check(modeEaten&&modeSwitch.m_client.calls==1,"mode change after Test preserves Real debt without dispatch");
  modeSwitch.OnPreservedKey(&ctx,LetterJumpGuid(0,'F'-'A'),&modeEaten);check(modeEaten&&modeSwitch.m_client.calls==1,"mode change after Test preserves Preserved debt without dispatch");
  modeSwitch.OnKeyUp(&ctx,'F',static_cast<LPARAM>(0xc0210001u),&modeEaten);check(modeEaten&&!modeSwitch._novaLetterJumpDispatch.held('F'-'A'),"mode-change debt ends at matching release");
  hostDown(modeSwitch,ctx,'F',down(0x21),false);check(modeSwitch.appKeys==2&&modeSwitch.m_client.calls==1,"mode2 f forwards after owned release");
  configuredMode=0;modeSwitch.publish();modeSwitch._novaKeyCapture.letters=xiaoheCandidates().forMode(configuredMode);hostDown(modeSwitch,ctx,'E',down(0x12),true);check(modeSwitch.appKeys==2&&modeSwitch.m_client.calls==2,"mode0 e takes effect without another edit");
  for(unsigned mode: {0u,1u,2u}){
    configuredMode=mode;configuredScope=0;WeaselTSF pending;pending.physicalModifiers=1;pending._novaKeyCapture.letters=xiaoheCandidates(true).forMode(configuredMode);
    hostDown(pending,ctx,'B',down(0x30),false);check(pending.appKeys==0&&pending.m_client.calls==1,"pending one-key syllable b locates in every mode");
    configuredScope=1;WeaselTSF missing;missing.physicalModifiers=1;missing._novaKeyCapture.letters=xiaoheCandidates(true).forMode(configuredMode);hostDown(missing,ctx,'B',down(0x30),true);check(missing.appKeys==0&&missing.m_client.calls==1,"scope1 still locates the pending one-key syllable");
  }
  configuredModifier=1;configuredScope=0;configuredMode=1;
  // Current Xiaohe raw wwufme -> internal wzufme exposes only w/u/m.
  WeaselTSF xiaohe;xiaohe.physicalModifiers=1;xiaohe._novaKeyCapture.letters[22]=xiaohe._novaKeyCapture.letters[20]=xiaohe._novaKeyCapture.letters[12]=true;
  hostDown(xiaohe,ctx,'W',down(0x11),true);check(xiaohe.appKeys==0&&xiaohe.m_client.calls==1,"matching w initial dispatched once and blocked from app");
  WeaselTSF forwarded;forwarded.physicalModifiers=1;forwarded._novaKeyCapture.letters[22]=true;
  hostDown(forwarded,ctx,'Z',down(0x2c),true);check(forwarded.appKeys==1&&forwarded.m_client.calls==0,"noninitial Ctrl+Z is forwarded intact to editor");
  WeaselTSF noUndo;noUndo.physicalModifiers=1;noUndo._novaKeyCapture.letters[25]=true;
  hostDown(noUndo,ctx,'Z',down(0x2c),true);check(noUndo.appKeys==0&&noUndo.m_client.calls==1,"candidate-initial Ctrl+Z cannot activate editor undo");
  configuredScope=1;configuredModifier=2;WeaselTSF all;all.physicalModifiers=2;
  hostDown(all,ctx,'Z',down(0x2c),true);check(all.appKeys==0&&all.m_client.calls==1,"all-A-Z unmatched key reaches plugin once");
  configuredScope=0;configuredModifier=2;WeaselTSF alt;alt.physicalModifiers=2;alt._novaKeyCapture.letters[22]=true;
  BOOL eaten=FALSE;check(alt._RouteLetterJumpKey(&ctx,VK_MENU,0,&eaten,false)&&eaten,"armed Alt down is eaten by the IME and never shown to the application");
  hostDown(alt,ctx,'W',down(0x11),true);check(alt.appKeys==0&&alt.m_client.calls==1&&alt.m_client.mask==8,"Alt-only lowercase w locates without editor shortcut");
  WeaselTSF trace; trace.physicalModifiers=2; trace._novaKeyCapture.letters[22]=true;
  trace._novaLetterJumpWindow=HWND_MESSAGE; routeDiagnosticCount=0;
  BOOL traceEaten=FALSE; trace.OnTestKeyDown(&ctx,'W',down(0x11),&traceEaten);
  check(traceEaten && trace.m_client.calls==1 && routeDiagnosticCount>0 &&
        (lastRouteDiagnostic & 0xffu)=='W',
        "tracked Alt records W even without a context flag");
  failDiagnosticPost=true; WeaselTSF traceFailure; traceFailure.physicalModifiers=2;
  traceFailure._novaKeyCapture.letters[22]=true; traceFailure._novaLetterJumpWindow=HWND_MESSAGE;
  traceEaten=FALSE; traceFailure.OnTestKeyDown(&ctx,'W',down(0x11),&traceEaten);
  check(traceEaten && traceFailure.m_client.calls==1,"failed diagnostic post does not change dispatch");
  failDiagnosticPost=false;
  check(alt._RouteLetterJumpKey(&ctx,VK_MENU,static_cast<LPARAM>(0x80000000u),&eaten,false)&&eaten,"armed Alt release is eaten in the Test phase too");
  alt.authorizedState=false;alt.physicalModifiers=0;check(alt._RouteLetterJumpKey(&ctx,VK_MENU,static_cast<LPARAM>(0x80000000u),&eaten,true)&&eaten&&alt.m_client.calls==1,"eaten Alt release stays eaten after authorization changes");
  // Test -> Real without Preserved is the authoritative route.
  configuredModifier=1;configuredScope=0;WeaselTSF direct;direct.physicalModifiers=1;direct._novaKeyCapture.letters[22]=true;
  hostDown(direct,ctx,'W',down(0x11),false);check(direct.m_client.calls==1&&direct.appKeys==0,"Test/Real locator path works without Preserved");
  // If TSF also sends Preserved after Test, one physical down still dispatches once.
  WeaselTSF mixed;mixed.physicalModifiers=1;mixed._novaKeyCapture.letters[22]=true;
  hostDown(mixed,ctx,'W',down(0x11),true);check(mixed.m_client.calls==1&&mixed.appKeys==0,"Test/Preserved/Real mixed path dispatches once");
  // Preserved-first callback path pairs with subsequent Test/Real.
  WeaselTSF pfirst;pfirst.physicalModifiers=1;pfirst._novaKeyCapture.letters[22]=true;pfirst._novaLetterJumpOwned[0][22]=true;BOOL pEaten=FALSE;
  pfirst.OnPreservedKey(&ctx,LetterJumpGuid(0,22),&pEaten);check(pEaten&&pfirst.m_client.calls==1,"Preserved-only initial dispatch");
  pfirst.OnTestKeyDown(&ctx,'W',down(0x11),&pEaten);check(pEaten,"Preserved-first Test remains consumed");pfirst.OnKeyDown(&ctx,'W',down(0x11),&pEaten);check(pEaten&&pfirst.m_client.calls==1&&pfirst.appKeys==0,"Preserved/Test/Real single dispatch no host leak");
  WeaselTSF repeat;repeat.physicalModifiers=1;repeat._novaKeyCapture.letters[22]=true;
  hostDown(repeat,ctx,'W',down(0x11),false);hostDown(repeat,ctx,'W',down(0x11,2,true),false);check(repeat.m_client.calls==2&&repeat.appKeys==0,"held physical repeat dispatches again, never leaks");
  // Ctrl and Alt are the two supported exact physical combinations.
  for(unsigned mod=1;mod<=2;++mod){configuredModifier=mod;configuredScope=0;WeaselTSF chord;chord.physicalModifiers=mod;chord._novaKeyCapture.letters[22]=true;hostDown(chord,ctx,'W',down(0x11),false);check(chord.appKeys==0&&chord.m_client.calls==1,"each configured modifier dispatches and blocks the app");}
  // Scope zero forwards a miss; scope one sends misses to the plugin.
  configuredModifier=1;configuredScope=0;WeaselTSF dynamicMiss;dynamicMiss.physicalModifiers=1;dynamicMiss._novaKeyCapture.letters[22]=true;hostDown(dynamicMiss,ctx,'Z',down(0x2c),false);check(dynamicMiss.appKeys==1&&dynamicMiss.m_client.calls==0,"dynamic miss reaches app, never Rime");
  configuredScope=1;WeaselTSF allMiss;allMiss.physicalModifiers=1;hostDown(allMiss,ctx,'Z',down(0x2c),false);check(allMiss.appKeys==0&&allMiss.m_client.calls==1,"scope one miss is delivered to plugin");
  // A hit remains owned through status/scope changes until the real key-up.
  configuredScope=0;WeaselTSF changed;changed.physicalModifiers=1;changed._novaKeyCapture.letters[22]=true;BOOL changedEaten=FALSE;
  changed.OnTestKeyDown(&ctx,'W',down(0x11),&changedEaten);check(changedEaten&&changed.m_client.calls==1,"Test hit is dispatched once");
  changed._novaKeyCapture.letters[22]=false;changed.authorizedState=false;
  changed.OnKeyDown(&ctx,'W',down(0x11),&changedEaten);check(changedEaten&&changed.m_client.calls==1&&changed.appKeys==0,"Real callback pays consumed down debt after authorization changes");
  changed.authorizedState=true;changed.OnKeyUp(&ctx,'W',static_cast<LPARAM>(static_cast<unsigned long>(down(0x12))|0x80000000ul),&changedEaten);check(changedEaten&&changed._novaLetterJumpDispatch.held(22),"wrong-scan key-up cannot release consumed down debt");
  changed.OnKeyUp(&ctx,'W',static_cast<LPARAM>(static_cast<unsigned long>(down(0x11)|0x01000000u)|0x80000000ul),&changedEaten);check(changedEaten&&changed._novaLetterJumpDispatch.held(22),"wrong-extended key-up cannot release consumed down debt");
  changed.OnKeyUp(&ctx,'W',static_cast<LPARAM>(static_cast<unsigned long>(down(0x11))|0x80000000ul),&changedEaten);check(changedEaten&&!changed._novaLetterJumpDispatch.held(22),"matching Real key-up releases debt");
  changed._novaKeyCapture.letters[22]=true;hostDown(changed,ctx,'W',down(0x11),false);check(changed.m_client.calls==2,"same key dispatches again after real key-up");
  // A held key's repeat has bit 30 with an unchanged repeatCount of one.
  WeaselTSF held;held.physicalModifiers=1;held._novaKeyCapture.letters[22]=true;hostDown(held,ctx,'W',down(0x11),false);hostDown(held,ctx,'W',down(0x11,1,true),false);hostDown(held,ctx,'W',down(0x11,1,true),false);check(held.m_client.calls==3&&held.appKeys==0,"identical bit30 repeat lParams with count one dispatch each time");
  // Extra Shift, Win, or AltGr bits preserve the host chord without Rime.
  for(unsigned extra: {4u,8u,16u}){WeaselTSF guarded;guarded.physicalModifiers=1|extra;guarded._novaKeyCapture.letters[22]=true;hostDown(guarded,ctx,'W',down(0x11),false);check(guarded.appKeys==1&&guarded.m_client.calls==0,"extra modifier is left to official host path");}
  // The optional Preserved registration is only a route hint; failures do not change Test/Real ownership.
  WeaselTSF unregistered;unregistered.physicalModifiers=1;unregistered._novaKeyCapture.letters[22]=true;hostDown(unregistered,ctx,'W',down(0x11),false);check(unregistered.appKeys==0&&unregistered.m_client.calls==1,"missing Preserved registration does not disable Test/Real");
  GUID unknown=LetterJumpGuid(0,0);unknown.Data4[7]=99;BOOL unknownEaten=TRUE;unregistered.OnPreservedKey(&ctx,unknown,&unknownEaten);check(!unknownEaten,"unknown GUID is never consumed");
  // Alt bypass stays paired and out of Rime even after authorization changes.
  configuredModifier=2;configuredScope=0;WeaselTSF altPair;altPair.physicalModifiers=2;BOOL altEaten=TRUE;
  check(altPair._RouteLetterJumpKey(&ctx,VK_MENU,0,&altEaten,false)&&altEaten,"armed Alt down is eaten by the IME");altPair.authorizedState=false;
  check(altPair._RouteLetterJumpKey(&ctx,VK_MENU,static_cast<LPARAM>(0x80000000u),&altEaten,true)&&altEaten&&altPair.m_client.calls==0,"eaten Alt release stays eaten after authorization loss");
  // FALSE Test-up need not be followed by Real-up; a fresh Alt press is a new host event.
  for(unsigned change: {0u,1u,2u}){
    configuredModifier=2;configuredScope=0;configuredMode=1;WeaselTSF staleAlt;staleAlt.physicalModifiers=2;BOOL staleEaten=TRUE;
    staleAlt.OnTestKeyDown(&ctx,VK_MENU,down(0x38),&staleEaten);check(staleEaten&&staleAlt._novaModifierEdgeBypass[edgeSlot(VK_MENU,false)]&&staleAlt.m_client.calls==0,"authorized Alt Test-down is eaten by the IME");
    staleAlt.OnTestKeyUp(&ctx,VK_MENU,static_cast<LPARAM>(0xc0380001u),&staleEaten);check(staleEaten&&staleAlt._novaModifierEdgeBypass[edgeSlot(VK_MENU,false)]&&staleAlt.m_client.calls==0,"eaten Alt Test-up may finish without Real-up");
    configuredModifier=change==0?1u:2u;staleAlt.publish();staleAlt.authorizedState=change!=1;staleAlt.disabled=change==2;staleAlt.physicalModifiers=0;
    staleAlt.OnTestKeyDown(&ctx,VK_MENU,down(0x38),&staleEaten);check(staleEaten&&!staleAlt._novaModifierEdgeBypass[edgeSlot(VK_MENU,false)]&&staleAlt.m_client.calls==1,"fresh bare Alt down clears the stale ownership and reaches the ordinary handler");
    staleAlt.OnKeyDown(&ctx,VK_MENU,down(0x38),&staleEaten);check(staleEaten&&staleAlt.m_client.calls==1,"fresh bare Alt Real-down uses ordinary pending guard");
    staleAlt.OnTestKeyUp(&ctx,VK_MENU,static_cast<LPARAM>(0xc0380001u),&staleEaten);check(staleEaten&&staleAlt.m_client.calls==2,"fresh bare Alt up reaches ordinary handler after stale Test-up");
    staleAlt.OnKeyUp(&ctx,VK_MENU,static_cast<LPARAM>(0xc0380001u),&staleEaten);check(staleEaten&&staleAlt.m_client.calls==2,"fresh bare Alt Real-up uses ordinary pending guard");
  }
  configuredModifier=2;WeaselTSF repeatedAlt;repeatedAlt.physicalModifiers=2;BOOL repeatAltEaten=TRUE;
  repeatedAlt.OnTestKeyDown(&ctx,VK_MENU,down(0x38),&repeatAltEaten);check(repeatAltEaten&&repeatedAlt._novaModifierEdgeBypass[edgeSlot(VK_MENU,false)],"Alt Test-down arms the eaten ownership");
  repeatedAlt.OnKeyDown(&ctx,VK_MENU,down(0x38),&repeatAltEaten);check(repeatAltEaten&&repeatedAlt._novaModifierEdgeBypass[edgeSlot(VK_MENU,false)]&&repeatedAlt.m_client.calls==0,"armed Alt Test/Real down is idempotent");
  repeatedAlt.authorizedState=false;repeatedAlt.physicalModifiers=0;
  check(repeatedAlt._RouteLetterJumpKey(&ctx,VK_MENU,down(0x38,1,true),&repeatAltEaten,false)&&repeatAltEaten&&repeatedAlt._novaModifierEdgeBypass[edgeSlot(VK_MENU,false)],"Alt repeat bit30 keeps the eaten ownership after authorization loss");
  repeatedAlt.OnTestKeyUp(&ctx,VK_MENU,static_cast<LPARAM>(0xc0380001u),&repeatAltEaten);check(repeatAltEaten&&repeatedAlt._novaModifierEdgeBypass[edgeSlot(VK_MENU,false)]&&repeatedAlt.m_client.calls==0,"same Alt Test-up keeps the ownership for the Real release");
  repeatedAlt.OnKeyUp(&ctx,VK_MENU,static_cast<LPARAM>(0xc0380001u),&repeatAltEaten);check(repeatAltEaten&&!repeatedAlt._novaModifierEdgeBypass[edgeSlot(VK_MENU,false)]&&repeatedAlt.m_client.calls==0,"same Alt Real-up is eaten and finishes the pairing");
  configuredModifier=1;configuredScope=0;WeaselTSF denied;denied.physicalModifiers=1;denied._novaKeyCapture.letters[22]=true;denied.authorizedState=false;hostDown(denied,ctx,'W',down(0x11),false);check(denied.appKeys==1&&denied.m_client.calls==0,"unauthorized chord is not claimed or dispatched");
  configuredModifier=1;configuredScope=0;
  WeaselTSF realOnly;realOnly.physicalModifiers=1;realOnly._novaKeyCapture.letters[22]=true;BOOL realEaten=FALSE;realOnly.OnKeyDown(&ctx,'W',down(0x11),&realEaten);check(realEaten&&realOnly.m_client.calls==1,"Real-only dispatches once");
  WeaselTSF trp;trp.physicalModifiers=1;trp._novaKeyCapture.letters[22]=true;hostDown(trp,ctx,'W',down(0x11),false);trp.OnPreservedKey(&ctx,LetterJumpGuid(0,22),&realEaten);check(realEaten&&trp.m_client.calls==1,"T/R/P single dispatch");
  WeaselTSF duplicateTest;duplicateTest.physicalModifiers=1;duplicateTest._novaKeyCapture.letters[22]=true;duplicateTest.OnTestKeyDown(&ctx,'W',down(0x11),&realEaten);duplicateTest.OnTestKeyDown(&ctx,'W',down(0x11),&realEaten);duplicateTest.OnKeyDown(&ctx,'W',down(0x11),&realEaten);check(realEaten&&duplicateTest.m_client.calls==1,"same physical Test probe does not double dispatch");
  WeaselTSF sync;sync.physicalModifiers=1;sync._novaKeyCapture.letters[22]=true;sync.updateRevokes=true;hostDown(sync,ctx,'W',down(0x11),false);check(!sync.authorizedState&&!sync._novaKeyCapture.letters[22]&&sync.m_client.calls==1&&sync.appKeys==0,"Test synchronous response revokes letters/status but Real stays eaten");
  // No sleeps or tick changes: true consecutive ordinary n keys still use the official pending guard.
  WeaselTSF official;official.physicalModifiers=0;hostDown(official,ctx,'N',down(0x31),false);hostDown(official,ctx,'I',down(0x17),false);check(official.m_client.calls==2&&official.m_client.key=='i',"official plain ni remains ordered and unduplicated");
  WeaselTSF ordinary;ordinary.physicalModifiers=0;hostDown(ordinary,ctx,'N',down(0x31),false);hostDown(ordinary,ctx,'N',down(0x31),false);check(ordinary.m_client.calls==2,"same-tick ordinary nn are distinct completed Test/Real pairs");
  WeaselTSF ordinaryProbe;ordinaryProbe.physicalModifiers=0;ordinaryProbe.OnTestKeyDown(&ctx,'N',down(0x31),&realEaten);ordinaryProbe.OnTestKeyDown(&ctx,'N',down(0x31),&realEaten);ordinaryProbe.OnKeyDown(&ctx,'N',down(0x31),&realEaten);check(ordinaryProbe.m_client.calls==1,"ordinary duplicate Test retains official pending protection");
  WeaselTSF released;released.physicalModifiers=1;released._novaKeyCapture.letters[22]=true;hostDown(released,ctx,'W',down(0x11),false);released.OnTestKeyUp(&ctx,'W',static_cast<LPARAM>(0xc0110001u),&realEaten);check(realEaten&&released._novaLetterJumpDispatch.held(22),"Test key-up retains debt for Real");released.OnKeyUp(&ctx,'W',static_cast<LPARAM>(0xc0110001u),&realEaten);check(realEaten&&!released._novaLetterJumpDispatch.held(22),"Real key-up clears matching debt");hostDown(released,ctx,'W',down(0x11),false);check(released.m_client.calls==2,"same-tick fresh press after key-up dispatches again");
  configuredModifier=2;WeaselTSF altRelease;altRelease.physicalModifiers=2;altRelease._novaKeyCapture.letters[22]=true;hostDown(altRelease,ctx,'W',static_cast<LPARAM>(0x20110001u),false);altRelease.physicalModifiers=0;altRelease.OnKeyUp(&ctx,'W',static_cast<LPARAM>(0xc0110001u),&realEaten);check(realEaten&&!altRelease._novaLetterJumpDispatch.held(22),"Alt release clears debt despite changed bit29 context");hostDown(altRelease,ctx,'W',down(0x11),false);check(altRelease.m_client.calls==2,"ordinary W after Alt release is not swallowed by stale token");
  // ---------------------------------------------------------------------
  // S1: while the IME is armed the locator chord belongs to the IME only.
  // The application receives neither the modifier edge nor the letter.
  configuredModifier=2;configuredScope=0;configuredMode=1;
  WeaselTSF armed;armed.physicalModifiers=2;armed._novaKeyCapture.letters[22]=true;
  unsigned armedEdges=0;
  armedEdges+=appPress(armed,ctx,VK_MENU,down(0x38));
  check(armedEdges==0,"an armed Alt down never reaches the application");
  hostDown(armed,ctx,'W',down(0x11),false);
  check(armed.appKeys==0&&armed.m_client.calls==1,"the in-set letter is dispatched by the IME and never reaches the application");
  armedEdges+=appPress(armed,ctx,VK_MENU,static_cast<LPARAM>(down(0x38)|0x80000000u));
  check(armedEdges==0,"an armed Alt release never reaches the application");
  check(!armed._novaModifierEdgeBypass[edgeSlot(VK_MENU,false)],"the eaten Alt pairing is finished after the Real release");
  // S2: not armed, the application keeps the Alt edges exactly as before.
  configuredModifier=2;configuredScope=0;
  WeaselTSF unarmed;unarmed.physicalModifiers=2;unarmed.authorizedState=false;unarmed._novaKeyCapture.letters[22]=true;
  unsigned openEdges=0;
  openEdges+=appPress(unarmed,ctx,VK_MENU,down(0x38));
  openEdges+=appPress(unarmed,ctx,VK_MENU,static_cast<LPARAM>(down(0x38)|0x80000000u));
  check(openEdges==2,"an unarmed Alt down and release still reach the application");
  check(!unarmed._novaModifierEdgeBypass[edgeSlot(VK_MENU,false)],"an unarmed Alt press is not owned by the IME");
  // S5: an Alt down eaten by the IME keeps its release when the composition
  // ends in between: the application never sees a lone release.
  configuredModifier=2;configuredScope=0;
  WeaselTSF ended;ended.physicalModifiers=2;
  unsigned endedEdges=0;
  endedEdges+=appPress(ended,ctx,VK_MENU,down(0x38));
  ended.authorizedState=false;ended.physicalModifiers=0;
  endedEdges+=appPress(ended,ctx,VK_MENU,static_cast<LPARAM>(down(0x38)|0x80000000u));
  check(endedEdges==0,"an eaten Alt down keeps its release after the composition ended");
  check(!ended._novaModifierEdgeBypass[edgeSlot(VK_MENU,false)],"the eaten Alt pairing ends with the Real release");
  // S5: Shift, Win and AltGr are never taken by the IME.
  configuredModifier=2;configuredScope=0;
  for(unsigned extra: {6u,10u,19u}){
    WeaselTSF extraAlt;extraAlt.physicalModifiers=extra;
    check(appPress(extraAlt,ctx,VK_MENU,down(0x38))==1,"Shift, Win and AltGr chords are never taken by the IME");
  }
  // S3: scope 0 keeps the in-set letter inside the IME and leaves the rest to
  // the application; scope 1 consumes every letter.
  configuredModifier=2;configuredScope=0;
  WeaselTSF scopeZero;scopeZero.physicalModifiers=2;scopeZero._novaKeyCapture.letters[22]=true;
  hostDown(scopeZero,ctx,'W',down(0x11),false);
  hostDown(scopeZero,ctx,'Z',down(0x2c),false);
  check(scopeZero.appKeys==1&&scopeZero.m_client.calls==1,"scope 0 eats the in-set letter and leaves the out-of-set letter alone");
  configuredScope=1;
  WeaselTSF scopeOne;scopeOne.physicalModifiers=2;
  hostDown(scopeOne,ctx,'Z',down(0x2c),false);
  check(scopeOne.appKeys==0&&scopeOne.m_client.calls==1,"scope 1 consumes every letter without reaching the application");
  configuredScope=0;
  // S5: left and right Alt are paired with their own release.
  configuredModifier=2;configuredScope=0;
  for(WPARAM side: {WPARAM(VK_LMENU),WPARAM(VK_RMENU)}){
    WeaselTSF oneSide;oneSide.physicalModifiers=2;
    unsigned sideEdges=0;
    sideEdges+=appPress(oneSide,ctx,side,down(0x38));
    sideEdges+=appPress(oneSide,ctx,side,static_cast<LPARAM>(down(0x38)|0x80000000u));
    check(sideEdges==0,"left and right Alt are eaten completely while armed");
  }
  // H2: the configured Ctrl edge belongs to the IME while armed, exactly
  // like the configured Alt edge. An unconfigured modifier is left alone.
  configuredModifier=1;configuredScope=0;
  WeaselTSF ctrlEdge;ctrlEdge.physicalModifiers=1;ctrlEdge._novaKeyCapture.letters[22]=true;
  check(appPress(ctrlEdge,ctx,VK_CONTROL,down(0x1d))==0,"the armed Ctrl edge is eaten by the IME");
  hostDown(ctrlEdge,ctx,'W',down(0x11),false);
  check(ctrlEdge.appKeys==0&&ctrlEdge.m_client.calls==1,"the Ctrl+letter chord stays inside the IME");
  configuredModifier=1;configuredScope=0;
  // ---------------------------------------------------------------------
  // H2: the modifier edge ownership is generalized to the configured
  // modifier set, both sides of Ctrl and Alt, all six vk.
  // ---------------------------------------------------------------------
  // 1) configured Alt: while armed the application receives 0 Alt edges.
  configuredModifier=2;configuredScope=0;configuredMode=1;
  {WeaselTSF t;t.physicalModifiers=2;unsigned edges=0;
   edges+=appPress(t,ctx,VK_MENU,down(0x38));
   edges+=appPress(t,ctx,VK_MENU,static_cast<LPARAM>(down(0x38)|0x80000000u));
   check(edges==0,"configured Alt: an armed Alt down and release never reach the application");}
  // 2) not armed: the application keeps the Alt edges exactly as before.
  {WeaselTSF t;t.physicalModifiers=2;t.authorizedState=false;unsigned edges=0;
   edges+=appPress(t,ctx,VK_MENU,down(0x38));
   edges+=appPress(t,ctx,VK_MENU,static_cast<LPARAM>(down(0x38)|0x80000000u));
   check(edges==2,"an unarmed Alt down and release still reach the application");}
  // 3) configured Ctrl: while armed the application receives 0 Ctrl edges.
  configuredModifier=1;configuredScope=0;
  {WeaselTSF t;t.physicalModifiers=1;unsigned edges=0;
   edges+=appPress(t,ctx,VK_CONTROL,down(0x1d));
   edges+=appPress(t,ctx,VK_CONTROL,static_cast<LPARAM>(down(0x1d)|0x80000000u));
   check(edges==0,"configured Ctrl: an armed Ctrl down and release never reach the application");}
  // 4) not armed: the application keeps the Ctrl edges exactly as before.
  {WeaselTSF t;t.physicalModifiers=1;t.authorizedState=false;unsigned edges=0;
   edges+=appPress(t,ctx,VK_CONTROL,down(0x1d));
   edges+=appPress(t,ctx,VK_CONTROL,static_cast<LPARAM>(down(0x1d)|0x80000000u));
   check(edges==2,"an unarmed Ctrl down and release still reach the application");}
  // 5) Legacy Ctrl+Alt is invalid: neither modifier edge is taken over.
  configuredModifier=3;configuredScope=0;
  {WeaselTSF t;unsigned edges=0;
   t.physicalModifiers=1;edges+=appPress(t,ctx,VK_CONTROL,down(0x1d));
   t.physicalModifiers=3;edges+=appPress(t,ctx,VK_MENU,down(0x38));
   t.physicalModifiers=3;edges+=appPress(t,ctx,VK_CONTROL,static_cast<LPARAM>(down(0x1d)|0x80000000u));
   t.physicalModifiers=3;edges+=appPress(t,ctx,VK_MENU,static_cast<LPARAM>(down(0x38)|0x80000000u));
   check(edges==4&&!t._novaKeyCapture.valid,"configured Ctrl+Alt: invalid plugin capture leaves both modifier edges and releases to app");}
  // 6) a foreign modifier in the chord (Shift) keeps the Ctrl edge in the
  //    application, so the application still receives Ctrl+Shift+letter.
  configuredModifier=1;configuredScope=0;
  {WeaselTSF t;t.physicalModifiers=1|4;unsigned edges=0;
   edges+=appPress(t,ctx,VK_CONTROL,down(0x1d));
   check(edges==1,"a Ctrl+Shift chord is never taken over by the IME");}
  // 7) Shift, Win and AltGr chords are never taken over.
  for(unsigned extra:{4u,8u,19u}){
   WeaselTSF t;t.physicalModifiers=extra;
   check(appPress(t,ctx,VK_CONTROL,down(0x1d))==1,"Shift, Win and AltGr chords are never taken by the IME");}
  // 8) the release follows the press even when the composition ends in
  //    between: the application never sees a lone release.
  {WeaselTSF t;t.physicalModifiers=1;unsigned edges=0;
   edges+=appPress(t,ctx,VK_CONTROL,down(0x1d));
   t.authorizedState=false;t.physicalModifiers=0;
   edges+=appPress(t,ctx,VK_CONTROL,static_cast<LPARAM>(down(0x1d)|0x80000000u));
   check(edges==0,"an eaten Ctrl down keeps its release after the composition ended");}
  // 9) left and right are equivalent: each side pairs with its own release.
  configuredModifier=1;configuredScope=0;
  for(WPARAM side:{WPARAM(VK_LCONTROL),WPARAM(VK_RCONTROL)}){
   WeaselTSF t;t.physicalModifiers=1;unsigned edges=0;
   edges+=appPress(t,ctx,side,down(0x1d));
   edges+=appPress(t,ctx,side,static_cast<LPARAM>(down(0x1d)|0x80000000u));
   check(edges==0,"left and right Ctrl are eaten completely while armed");}
  configuredModifier=2;configuredScope=0;
  for(WPARAM side:{WPARAM(VK_LMENU),WPARAM(VK_RMENU)}){
   WeaselTSF t;t.physicalModifiers=2;unsigned edges=0;
   edges+=appPress(t,ctx,side,down(0x38));
   edges+=appPress(t,ctx,side,static_cast<LPARAM>(down(0x38)|0x80000000u));
   check(edges==0,"left and right Alt are eaten completely while armed");}
  // 10) the two sides never release each other.
  configuredModifier=1;configuredScope=0;
  {WeaselTSF t;t.physicalModifiers=1;unsigned edges=0;
   edges+=appPress(t,ctx,VK_LCONTROL,down(0x1d));
   edges+=appPress(t,ctx,VK_RCONTROL,static_cast<LPARAM>(down(0x1d)|0x80000000u));
   check(edges==1,"a left Ctrl down is never released by a right Ctrl up");}
  {WeaselTSF t;t.physicalModifiers=1;unsigned edges=0;
   edges+=appPress(t,ctx,VK_CONTROL,down(0x1d));
   edges+=appPress(t,ctx,VK_CONTROL,static_cast<LPARAM>(down(0x1d)|0x01000000u|0x80000000u));
   check(edges==1,"the extended bit keeps the two Ctrl sides apart");}
  // 11) the locator is switched off: no modifier edge is ever eaten.
  {WeaselTSF t;t.physicalModifiers=1;configuredModifier=0;t.publish();unsigned edges=0;
   edges+=appPress(t,ctx,VK_CONTROL,down(0x1d));
   edges+=appPress(t,ctx,VK_CONTROL,static_cast<LPARAM>(down(0x1d)|0x80000000u));
   configuredModifier=1;
   check(edges==2,"the locator being switched off never eats a modifier edge");}
  // ---------------------------------------------------------------------
  // J: 不命中时整条快捷键成对放行给应用（补注入）。
  //    应用收到「修饰键 down + 键 down + 键 up + 修饰键 up」，绝不收到裸字母。
  // ---------------------------------------------------------------------
  configuredModifier=2;configuredScope=0;configuredMode=1;
  {WeaselTSF t;t.physicalModifiers=2;t._novaKeyCapture.letters[22]=true;
   unsigned edges=0;
   edges+=appPress(t,ctx,VK_LMENU,down(0x38));
   check(edges==0,"the armed Alt down is eaten by the IME");
   edges+=appPress(t,ctx,'Z',down(0x2c));
   check(edges==0,"a missed letter never reaches the application as a bare letter");
   check(t.chords.size()==1,"a missed chord is replayed exactly once");
   const std::vector<nova::tsf::LetterJumpChordEvent>& chord=t.chords[0];
   check(chord.size()==4,"the replayed chord is modifier down, key down, key up, modifier up");
   check(chord[0].vk==VK_LMENU&&!chord[0].extended&&!chord[0].up,"the replayed chord starts with the very same Alt side");
   check(chord[1].vk=='Z'&&!chord[1].up,"the replayed chord contains the letter down");
   check(chord[2].vk=='Z'&&chord[2].up,"the replayed chord contains the letter up");
   check(chord[3].vk==VK_LMENU&&chord[3].up,"the replayed chord ends with the modifier up");
   check(appReplay(t,ctx,chord)==4,"the application receives the complete chord");
   check(t.chords.size()==1,"the replayed events never trigger a second injection");
   edges+=appPress(t,ctx,'Z',static_cast<LPARAM>(down(0x2c)|0x80000000u));
   check(edges==0,"the physical key-up of a replayed key never reaches the application");
   check(t._novaReinject.OwnsAnyEdge(),"the modifier edge stays owned while the key is held");}
  // scope 0 命中：应用收到 0 个事件，不补注入。
  {configuredScope=0;WeaselTSF t;t.physicalModifiers=2;t._novaKeyCapture.letters[22]=true;
   unsigned edges=appPress(t,ctx,VK_LMENU,down(0x38));
   edges+=appPress(t,ctx,'W',down(0x11));
   check(edges==0&&t.chords.empty()&&t.m_client.calls==1,"a scope 0 hit stays inside the IME: the application receives nothing");}
  // scope 1 不命中：吞键但不移动，不补注入，应用收到 0 个事件。
  {configuredScope=1;WeaselTSF t;t.physicalModifiers=2;
   unsigned edges=appPress(t,ctx,VK_LMENU,down(0x38));
   edges+=appPress(t,ctx,'Z',down(0x2c));
   check(edges==0&&t.chords.empty()&&t.m_client.calls==1,"scope 1 consumes the miss without replaying anything");
   configuredScope=0;}
  // 武装 + 非字母键：同样整条快捷键成对放行。
  {configuredScope=0;WeaselTSF t;t.physicalModifiers=2;
   unsigned edges=appPress(t,ctx,VK_LMENU,down(0x38));
   edges+=appPress(t,ctx,VK_DOWN,down(0x50));
   check(edges==0&&t.chords.size()==1,"an armed modifier plus a non-letter key replays the whole chord");
   const std::vector<nova::tsf::LetterJumpChordEvent>& chord=t.chords[0];
   check(chord.size()==4&&chord[0].vk==VK_LMENU&&chord[1].vk==VK_DOWN&&chord[2].vk==VK_DOWN&&chord[3].vk==VK_LMENU,
         "the replayed non-letter chord is modifier down, key down, key up, modifier up");
   check(appReplay(t,ctx,chord)==4,"the application receives the complete non-letter chord");}
  // 左右等价：补注入必须复现同一侧。
  {configuredScope=0;
   struct Side{WPARAM vk;bool extended;unsigned scan;unsigned modifier;};
   const Side sides[]={{VK_LCONTROL,false,0x1d,1},{VK_RCONTROL,true,0x1d,1},{VK_LMENU,false,0x38,2},{VK_RMENU,true,0x38,2}};
   for(const auto& side:sides){
     configuredModifier=side.modifier;
     WeaselTSF t;t.physicalModifiers=side.modifier;
     unsigned edges=appPress(t,ctx,side.vk,static_cast<LPARAM>((side.scan<<16)|(side.extended?0x01000000u:0u)));
     check(edges==0,"the armed modifier edge is eaten on both sides");
     edges=appPress(t,ctx,'Z',down(0x2c));
     check(edges==0&&t.chords.size()==1,"a missed letter on either side replays exactly one chord");
     const std::vector<nova::tsf::LetterJumpChordEvent>& chord=t.chords[0];
     check(chord.size()==4&&chord[0].vk==side.vk&&chord[0].extended==side.extended,
           "the replayed chord reproduces the very same modifier side");
     check(chord[3].vk==side.vk&&chord[3].extended==side.extended,
           "the replayed chord releases the very same modifier side");
     check(appReplay(t,ctx,chord)==4,"the application receives the complete chord on either side");
   }}
  configuredModifier=2;configuredScope=0;
  // 同一个字母的债务陈旧后,新的一次按下必须重新派发,不能被静默吞掉。
  // 复现现场:抬起丢失(实现里只认扫描码匹配的抬起),用户隔一会儿再打同一个字母。
  {
    configuredModifier=1;configuredScope=0;configuredMode=2;
    WeaselTSF reclaim;reclaim.physicalModifiers=1;reclaim._novaKeyCapture.letters[22]=true;
    reclaim._novaLetterJumpOwned[0][22]=true;BOOL reclaimEaten=FALSE;
    reclaim.OnPreservedKey(&ctx,LetterJumpGuid(0,22),&reclaimEaten);
    check(reclaimEaten&&reclaim.m_client.calls==1,"Preserved hit dispatches and keeps the debt");
    check(reclaim._novaLetterJumpDispatch.held('W'-'A'),"eaten down keeps its debt while no release arrives");
    // 抬起丢了、用户已经松手:接下来的普通打字绝不能被残留债务吞掉。
    reclaim.physicalModifiers=0;
    hostDown(reclaim,ctx,'W',down(0x11),false);
    // 松手后的普通打字必须重新进入正常输入路径:要么被引擎当普通输入吃下
    // (calls+1),要么进应用 —— 无论哪种,都不能"既不派发也不上屏"地消失。
    check(reclaim.m_client.calls==2||reclaim.appKeys==1,"plain W after a lost release is not swallowed by the stale debt");
  }
  configuredModifier=1;configuredScope=0;
  WeaselTSF pluginMask;
  pluginMask._novaKeyCapture=nova::ParseKeyCapture(L"v1,4,0,1,0,0");
  configuredScope=1;configuredModifier=2;
  hostDown(pluginMask,ctx,'Z',down(0x2c),false);
  check(pluginMask.appKeys==1&&pluginMask.m_client.calls==0,"registry-like settings never override the published mask/scope/modifier");
  hostDown(pluginMask,ctx,'A',down(0x1e),false);
  check(pluginMask.m_client.calls==1&&pluginMask.m_client.mask==4,"published Ctrl mask reaches the plugin unchanged");
  WeaselTSF noSnapshot;
  noSnapshot._novaKeyCapture={};
  hostDown(noSnapshot,ctx,'A',down(0x1e),false);
  check(noSnapshot.appKeys==1&&noSnapshot.m_client.calls==0,"missing snapshot never claims a fresh chord");
  configuredModifier=1;configuredScope=0;
  WeaselTSF rejected;
  rejected.physicalModifiers=1;
  rejected._novaKeyCapture.letters[22]=true;
  rejected.m_client.accepted=false;
  hostDown(rejected,ctx,'W',down(0x11),false);
  check(rejected.appKeys==1&&rejected.m_client.calls==1,"ordinary navigation rejection does not claim the key");
  for (bool owned : {false,true}) {
    WeaselTSF preserved;
    preserved.physicalModifiers=1;
    preserved._novaKeyCapture.letters[22]=true;
    preserved._novaLetterJumpOwned[0][22]=true;
    preserved.m_client.accepted=false;
    BOOL consumed=FALSE;
    if (owned) preserved.OnTestKeyDown(&ctx,VK_CONTROL,down(0x1d),&consumed);
    preserved.OnPreservedKey(&ctx,LetterJumpGuid(0,22),&consumed);
    check(preserved.m_client.calls==1,"Preserved-first rejection dispatches once");
    if (!owned) {
      check(!consumed&&!preserved._novaLetterJumpDispatch.held(22)&&preserved.chords.empty(),"Preserved-first rejection leaves the shortcut to the application");
    } else {
      check(consumed&&preserved.chords.size()==1&&preserved.chords[0].size()==4,"Preserved-first rejection replays a swallowed modifier and letter");
      hostDown(preserved,ctx,'W',down(0x11),false);
      check(preserved.m_client.calls==1&&preserved.chords.size()==1,"Preserved-first replay is not repeated by Test or Real");
    }
  }
  WeaselTSF replayRejected;
  replayRejected.physicalModifiers=1;
  replayRejected._novaKeyCapture.letters[22]=true;
  replayRejected.m_client.accepted=false;
  BOOL replayEaten=FALSE;
  replayRejected._RouteLetterJumpKey(&ctx,VK_CONTROL,down(0x1d),&replayEaten,false);
  hostDown(replayRejected,ctx,'W',down(0x11),false);
  check(replayRejected.appKeys==0&&replayRejected.chords.size()==1&&replayRejected.chords[0].size()==4,"hook-owned navigation rejection replays the complete chord");
  std::puts("PASS: plugin masks, exact modifiers, Alt latch, callback orders, held repeat, stale debt reclaim, absent snapshot and rejected navigation");
}
'''

def extract(source,name,prefix=r"(?:STDMETHODIMP|bool|void) WeaselTSF::"):
    match=re.search(r"^"+prefix+re.escape(name)+r"\([^{};]*\)(?: const)?\s*\{",source,re.M)
    if not match:raise ValueError("missing production method: "+name)
    depth=1;end=match.end()
    while end<len(source) and depth:
        depth+=(source[end]=="{")-(source[end]=="}");end+=1
    if depth:raise ValueError("unbalanced production method: "+name)
    return source[match.start():end]

def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--self-test",action="store_true")
    ap.add_argument("--baseline-only",action="store_true",help="compile and execute baseline scenarios without mutation executables")
    args=ap.parse_args()
    source=SOURCE.read_text(encoding="utf-8-sig");policy=POLICY.read_text(encoding="utf-8")
    names=("_RouteLetterJumpKey","_NovaReplayLetter","_DispatchLetterJump","_NovaNoteHookOwnedEdge","OnTestKeyDown","OnKeyDown","OnTestKeyUp","OnKeyUp","OnPreservedKey")
    methods="\n\n".join(extract(source,n) for n in names)
    guid=extract(source,"LetterJumpGuid",prefix=r"GUID ")+"\n"+extract(source,"LetterJumpModifierSlot",prefix=r"int ")
    code=HARNESS.replace("// @POLICY@",policy).replace("// @GUID@",guid).replace("// @METHODS@",methods)
    mutants={
        "mutant_leak":lambda c:c.replace("*pfEaten = authorized && allowed;","*pfEaten = authorized && allowed && (wParam == VK_F24);",1),
        "mutant_double":lambda c:c.replace("if (fresh && stillAuthorized &&\n          !_DispatchLetterJump", "if ((fresh || _novaLetterJumpDispatch.held(letter)) && stillAuthorized &&\n          !_DispatchLetterJump",1),
        "mutant_authorize":lambda c:c.replace("const bool authorized = _LetterJumpAuthorized(pContext);","const bool authorized = true;",1).replace("if (!_LetterJumpAuthorized(pContext))\n    return false;","if (false)\n    return false;",1),
        "mutant_repeat":lambda c:c.replace("if (fresh && stillAuthorized &&\n          !_DispatchLetterJump", "if (fresh && stillAuthorized &&\n          !(lParam & 0x40000000) &&\n          !_DispatchLetterJump",1),
        # S1: the armed modifier edge must be eaten, not passed to the application.
        "mutant_alt_eaten":lambda c:c.replace("_novaReinject.NoteOwnedEdge(static_cast<std::size_t>(slot),\n                                  static_cast<unsigned>(wParam),\n                                  modifierExtended);\n      *pfEaten = TRUE;","_novaReinject.NoteOwnedEdge(static_cast<std::size_t>(slot),\n                                  static_cast<unsigned>(wParam),\n                                  modifierExtended);\n      *pfEaten = FALSE;",1),
        # S5: the release of an eaten modifier down must stay eaten as well.
        "mutant_alt_release":lambda c:c.replace("if (bypass) {\n        *pfEaten = TRUE;","if (false) {\n        *pfEaten = TRUE;",1),
        # H2: the Ctrl edge must be taken exactly like the Alt edge.
        "mutant_ctrl_not_eaten":lambda c:c.replace("!altGrChord && (configured & modifierGroup) != 0 &&","!altGrChord && (configured & modifierGroup) != 0 && modifierGroup != nova::tsf::kControl &&",1),
        # H2: the two sides of a modifier must never pair with each other.
        "mutant_cross_side_pair":lambda c:c.replace("const int slot = modifierSlot * 2 + (modifierExtended ? 1 : 0);","const int slot = modifierSlot * 2;",1),
        # J: 补注入必须复现整条快捷键，不能只剩字母（裸字母泄漏）。
        "mutant_reinject_letter_only":lambda c:c.replace("const std::vector<nova::tsf::LetterJumpChordEvent> events =\n        _novaReinject.BuildChord(static_cast<unsigned>(key), modifierExtended);","std::vector<nova::tsf::LetterJumpChordEvent> events;\n    events.push_back(nova::tsf::LetterJumpChordEvent{static_cast<unsigned>(key), modifierExtended, false});\n    events.push_back(nova::tsf::LetterJumpChordEvent{static_cast<unsigned>(key), modifierExtended, true});",1),
        # J: 补注入必须成对，不能把修饰键留在应用里（缺抬起）。
        "mutant_reinject_unpaired":lambda c:c.replace("const std::vector<nova::tsf::LetterJumpChordEvent> events =\n        _novaReinject.BuildChord(static_cast<unsigned>(key), modifierExtended);","std::vector<nova::tsf::LetterJumpChordEvent> events;\n    for(const auto& edge:_novaReinject.OwnedEdges())events.push_back(edge);\n    events.push_back(nova::tsf::LetterJumpChordEvent{static_cast<unsigned>(key), modifierExtended, false});",1),
        # 默认关闭钩子时：输入法吞掉的修饰键必须算进物理修饰键，
        # 否则后面的字母被当成裸键。
        # 只有钩子自己导入的边沿才能被钩子清掉，TSF 自己的边沿必须留着。
        "mutant_hook_edge_clear":lambda c:c.replace("if ((_novaHookOwnedSlots & bit) != 0 && (owned & group) == 0) {","if ((owned & group) == 0) {"),
        # J: 不命中时必须补注入，否则裸字母直接进应用。
        "mutant_reinject_missing":lambda c:c.replace("    if (reinjectChord(wParam)) {\n      *pfEaten = TRUE;\n      logRoute(kUnacceptedReplay, 1);\n      return true;\n    }\n    logRoute(kUnacceptedFallthrough, 0);\n    return true;","    if (false) {\n      *pfEaten = TRUE;\n      logRoute(kUnacceptedReplay, 1);\n      return true;\n    }\n    logRoute(kUnacceptedFallthrough, 0);\n    return true;",1),
    }
    if args.self_test:
        assert all(mutate(code)!=code for mutate in mutants.values()), "a logical mutation anchor no longer applies"
        assert 'static_cast<unsigned>(prevKeyEvent.keycode)' not in source, \
            "diagnostics must not log the previous typed key"
        for token in ("fresh bare Alt down clears the stale ownership", "Alt repeat bit30 keeps the eaten ownership",
                      "extra or missing Ctrl/Alt/Shift/Win/AltGr", "unauthorized chord is not claimed",
                      "wrong-scan key-up cannot release", "mode change after Test preserves Preserved debt",
                      "pending one-key syllable b locates in every mode", "Preserved/Test/Real single dispatch",
                      "configured Ctrl+Alt: invalid plugin capture", "a left Ctrl down is never released by a right Ctrl up",
                      "a missed letter never reaches the application as a bare letter", "the replayed events never trigger a second injection",
                      "published Ctrl mask reaches the plugin unchanged", "missing snapshot never claims a fresh chord"):
            assert token in code, "missing scenario: " + token
        print("PASS: callback source extraction and scenario presence; no compile or execution")
        return
    compiler=shutil.which("cl")
    if not compiler:raise ValueError("cl required; run from VS Developer Command Prompt")
    BUILD.mkdir(parents=True,exist_ok=True);env=os.environ.copy();env.pop("CL",None);env.pop("_CL_",None)
    def compile_run(label,variant,expect_failure):
        cpp=BUILD/(label+".cpp");exe=BUILD/(label+".exe");obj=BUILD/(label+".obj");cpp.write_text(variant,encoding="utf-8")
        subprocess.run([compiler,"/nologo","/std:c++17","/EHsc","/W4","/WX","/utf-8","/UNDEBUG","/I"+str(ROOT/"include"),str(cpp),"/Fo"+str(obj),"/Fe"+str(exe),"User32.lib","advapi32.lib"],cwd=ROOT,env=env,check=True,timeout=120)
        result=subprocess.run([str(exe)],cwd=ROOT,env=env,timeout=30)
        if expect_failure and result.returncode!=2:raise RuntimeError(label+" did not fail a runtime assertion")
        if not expect_failure and result.returncode!=0:raise RuntimeError(label+" failed: see stderr above")
    compile_run("host_route",code,False)
    if args.baseline_only:
        print("PASS: host route baseline compiled and executed; mutations explicitly skipped")
        return
    for label,mutate in mutants.items():compile_run(label,mutate(code),True)
    print("PASS: host route regression (base compiled and executed, "+str(len(mutants))+" mutants rejected)")


if __name__ == "__main__":
    main()
