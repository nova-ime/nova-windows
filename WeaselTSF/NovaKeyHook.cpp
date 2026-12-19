#include "stdafx.h"

#include <NovaKeyHook.h>
#include <NovaDiagLog.h>
#include <NovaHookRelayMessages.h>
#include <cstdint>
#include <mutex>

namespace nova {
namespace keyhook {
namespace {

constexpr DWORD kMsgInstall = WM_APP + 0x61;
constexpr DWORD kMsgRearm = WM_APP + 0x62;
constexpr DWORD kMsgUninstall = WM_APP + 0x63;
constexpr DWORD kMsgQuit = WM_APP + 0x64;

Snapshot g_state;
// Bound temporary diagnostic messages independently of functional jump posts.
std::atomic<std::uint64_t> g_diagnosticWindow{0};
constexpr unsigned kDiagnosticPostLimit = 64;
constexpr DWORD kDiagnosticWindowMs = 5000;
// Count before filtering or posting: missing log messages must not look like
// missing callbacks. Counters live for this DLL instance and survive rearming.
std::atomic<unsigned> g_hookInstallations{0}, g_hookEntries{0}, g_hookCallbacks{0};
std::atomic<unsigned> g_hookNegativeCodes{0}, g_hookOtherMessages{0};
std::atomic<unsigned> g_hookUnhooks{0}, g_hookWorkerMessages{0};
std::atomic<bool> g_hookLive{false};
std::atomic<unsigned> g_hookInstallAttempts{0}, g_hookInstallFailures{0}, g_hookUnhookFailures{0};
std::atomic<unsigned> g_hookNextKeyCalls{0}, g_hookNextKeyNonzero{0};
std::atomic<unsigned> g_hookPostInstall{0}, g_hookPostRearm{0}, g_hookPostUninstall{0}, g_hookPostQuit{0};
// NovaServer keeps a transparent hook newest in the chain so Windows restores
// low-level delivery to a foreground process that also registered raw input.
HWND g_relay_window = nullptr;
UINT g_relay_msg = 0;
std::atomic<unsigned> g_hookPostFailures{0};
std::atomic<unsigned> g_hookMsgInstall{0}, g_hookMsgRearm{0}, g_hookMsgUninstall{0}, g_hookMsgQuit{0};
std::atomic<HHOOK> g_hookHandleForDiagnostics{nullptr};
std::atomic<HMODULE> g_hookModuleForDiagnostics{nullptr};
std::atomic<HWND> g_hookOwnerWindow{nullptr};
std::atomic<DWORD> g_hookOwnerPid{0}, g_hookOwnerTid{0};
std::atomic<unsigned> g_hookAltEdges{0}, g_hookWEdges{0}, g_hookJEdges{0};
std::atomic<unsigned> g_hookCapsEdges{0}, g_hookEscEdges{0}, g_diagnosticLost{0};

// 钩子线程私有状态。
HHOOK g_hook = nullptr;
std::atomic<DWORD> g_thread_id{0};
std::atomic<HANDLE> g_thread{nullptr};
HANDLE g_ready = nullptr;
std::atomic<DWORD> g_thread_start_error{ERROR_SUCCESS};
std::atomic<bool> g_thread_desktop_rebound{false};
std::atomic<HDESK> g_thread_initial_desktop{nullptr};
HMODULE g_hook_module = nullptr;
std::mutex g_state_mutex;
std::mutex g_thread_mutex;

// 钩子自己维护的修饰键状态:异步键状态(GetAsyncKeyState)在钩子回调**之后**才
// 更新,刚按下的修饰键在那里还看不出来。
std::atomic<unsigned> g_physical{0};
// 被我们吞掉的修饰键边沿(抬起也要吞),以及它的 vk/extended,供 TSF 层补注入用。
std::atomic<unsigned> g_owned_edges{0};
std::atomic<unsigned> g_owned_edge_vk{0};
std::atomic<unsigned> g_owned_edge_extended{0};
// 被吞下(因此必须连抬起一起吞)的字母。
std::atomic<unsigned> g_held_letters{0};

unsigned GroupOfVk(unsigned vk) {
  switch (vk) {
    case VK_CONTROL:
    case VK_LCONTROL:
    case VK_RCONTROL:
      return kCtrl;
    case VK_MENU:
    case VK_LMENU:
    case VK_RMENU:
      return kAlt;
    case VK_SHIFT:
    case VK_LSHIFT:
    case VK_RSHIFT:
      return kShift;
    case VK_LWIN:
    case VK_RWIN:
      return kWin;
    default:
      return kNone;
  }
}

bool IsRightAlt(unsigned vk, bool extended) {
  return vk == VK_RMENU || (vk == VK_MENU && extended);
}

void TrackModifier(unsigned vk, bool extended, bool keyUp) {
  const unsigned group = GroupOfVk(vk);
  if (group == kNone)
    return;
  unsigned physical = g_physical.load(std::memory_order_relaxed);
  if (keyUp) {
    physical &= ~group;
    // AltGr 只在右 Alt 与 Ctrl 同时按住时成立。任一抬起都要重算，否则组字
    // 期间按过一次 AltGr 后还带上这一位，后续组合键会被永久判为不匹配。
    if ((physical & kAltGr) != 0 &&
        ((physical & kCtrl) == 0 ||
         (GetAsyncKeyState(VK_RMENU) & 0x8000) == 0))
      physical &= ~kAltGr;
  } else {
    physical |= group;
    if (group == kAlt && IsRightAlt(vk, extended) && (physical & kCtrl) != 0)
      physical |= kAltGr;
  }
  g_physical.store(physical, std::memory_order_relaxed);
}

std::atomic<bool> g_enabled{false};

// Read one state/owner pair without ever waiting for the UI publisher. A
// transition in progress is fail-open: the key continues down the hook chain.
bool LoadSnapshot(Snapshot& snapshot) {
  for (unsigned attempt = 0; attempt < 4; ++attempt) {
    const unsigned before = g_state.version.load(std::memory_order_acquire);
    if ((before & 1u) != 0)
      continue;
    snapshot.armed.store(g_state.armed.load(std::memory_order_relaxed),
                         std::memory_order_relaxed);
    snapshot.configured.store(
        g_state.configured.load(std::memory_order_relaxed),
        std::memory_order_relaxed);
    snapshot.scope.store(g_state.scope.load(std::memory_order_relaxed),
                          std::memory_order_relaxed);
    snapshot.candidateMask.store(
        g_state.candidateMask.load(std::memory_order_relaxed),
        std::memory_order_relaxed);
    snapshot.window.store(g_state.window.load(std::memory_order_relaxed),
                          std::memory_order_relaxed);
    const unsigned after = g_state.version.load(std::memory_order_acquire);
    if (before == after && (after & 1u) == 0)
      return true;
  }
  return false;
}

bool PriorityEnabled() {
  return g_enabled.load(std::memory_order_relaxed) &&
         g_state.armed.load(std::memory_order_relaxed);
}

unsigned SeedPhysicalFromSystem() {
  unsigned physical = 0;
  if ((GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0)
    physical |= kCtrl;
  if ((GetAsyncKeyState(VK_MENU) & 0x8000) != 0)
    physical |= kAlt;
  if ((GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0)
    physical |= kShift;
  if ((GetAsyncKeyState(VK_LWIN) & 0x8000) != 0 ||
      (GetAsyncKeyState(VK_RWIN) & 0x8000) != 0)
    physical |= kWin;
  return physical;
}

bool PostToHookThread(DWORD message);

void PostHookDiagnostic(const KBDLLHOOKSTRUCT& key, unsigned reason,
                        unsigned physical, unsigned owned,
                        const Snapshot* state = nullptr) {
  const bool altEdge = GroupOfVk(key.vkCode) == kAlt &&
                       (key.flags & LLKHF_UP) == 0;
  const bool altLetter = (key.vkCode == 'W' || key.vkCode == 'J') &&
                         ((key.flags & LLKHF_ALTDOWN) != 0 ||
                          ((physical | owned) & kAlt) != 0) &&
                         (key.flags & LLKHF_UP) == 0;
  if (!altEdge && !altLetter)
    return;
  const HWND window = state != nullptr
                          ? state->window.load(std::memory_order_relaxed)
                          : g_state.window.load(std::memory_order_acquire);
  if (window != nullptr) {
    const WPARAM data = (key.vkCode & 0xffu) | ((key.flags & 0xffu) << 8) |
                        ((physical & 31u) << 16) | ((owned & 31u) << 21) |
                        ((reason & 31u) << 26);
    PostDiagnostic(window, kHookDiagnosticMessage, data, static_cast<LPARAM>(key.time));
  }
}

LRESULT CallNextHook(int code, WPARAM message, LPARAM data) {
  bool track = false;
  if (code >= 0 && data != 0 &&
      (message == WM_KEYDOWN || message == WM_SYSKEYDOWN ||
       message == WM_KEYUP || message == WM_SYSKEYUP)) {
    const auto* key = reinterpret_cast<const KBDLLHOOKSTRUCT*>(data);
    track = key->vkCode == VK_MENU || key->vkCode == VK_LMENU ||
            key->vkCode == VK_RMENU || key->vkCode == 'W' || key->vkCode == 'J';
  }
  const LRESULT result = CallNextHookEx(nullptr, code, message, data);
  if (track) {
    g_hookNextKeyCalls.fetch_add(1, std::memory_order_relaxed);
    g_hookNextKeyNonzero.fetch_add(result != 0 ? 1u : 0u, std::memory_order_relaxed);
  }
  return result;
}

LRESULT CALLBACK HookProc(int code, WPARAM wParam, LPARAM lParam) {
  g_hookEntries.fetch_add(1, std::memory_order_relaxed);
  if (code < 0) {
    g_hookNegativeCodes.fetch_add(1, std::memory_order_relaxed);
    return CallNextHook(code, wParam, lParam);
  }
  const int message = static_cast<int>(wParam);
  if (message != WM_KEYDOWN && message != WM_SYSKEYDOWN &&
      message != WM_KEYUP && message != WM_SYSKEYUP) {
    g_hookOtherMessages.fetch_add(1, std::memory_order_relaxed);
    return CallNextHook(code, wParam, lParam);
  }

  const auto* key = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
  g_hookCallbacks.fetch_add(1, std::memory_order_relaxed);
  switch (key->vkCode) {
    case VK_MENU:
    case VK_LMENU:
    case VK_RMENU: g_hookAltEdges.fetch_add(1, std::memory_order_relaxed); break;
    case 'W': g_hookWEdges.fetch_add(1, std::memory_order_relaxed); break;
    case 'J': g_hookJEdges.fetch_add(1, std::memory_order_relaxed); break;
    case VK_CAPITAL: g_hookCapsEdges.fetch_add(1, std::memory_order_relaxed); break;
    case VK_ESCAPE: g_hookEscEdges.fetch_add(1, std::memory_order_relaxed); break;
  }
  if (key->vkCode == VK_CAPITAL || key->vkCode == VK_ESCAPE ||
      key->vkCode == 'W' || key->vkCode == 'J') {
    const HWND window = g_state.window.load(std::memory_order_acquire);
    if (window != nullptr) {
      const unsigned extraKind = key->dwExtraInfo == 0 ? 0 :
          key->dwExtraInfo == kChordReplayTag ? 1 : 2;
      const WPARAM data = (key->vkCode & 0xffu) | ((key->flags & 0xffu) << 8) |
                          ((key->scanCode & 0xffu) << 16) | (extraKind << 24);
      PostDiagnostic(window, kHookKeyDiagnosticMessage, data,
                     static_cast<LPARAM>(key->time));
    }
  }
  if (ShouldBypass(*key)) {
    PostHookDiagnostic(*key, kHookDiagBypassed,
                       g_physical.load(std::memory_order_relaxed),
                       g_owned_edges.load(std::memory_order_relaxed));
    return CallNextHook(code, wParam, lParam);
  }
  Event event;
  event.vk = key->vkCode;
  event.extended = (key->flags & LLKHF_EXTENDED) != 0;
  event.keyUp = (key->flags & LLKHF_UP) != 0;
  TrackModifier(event.vk, event.extended, event.keyUp);
  event.physical = g_physical.load(std::memory_order_relaxed);

  Snapshot state;
  if (!LoadSnapshot(state)) {
    PostHookDiagnostic(*key, kHookDiagSnapshotUnavailable, event.physical,
                       g_owned_edges.load(std::memory_order_relaxed));
    const unsigned group = GroupOfVk(event.vk);
    if (event.keyUp && group != kNone &&
        (g_owned_edges.fetch_and(~group, std::memory_order_relaxed) & group))
      return 1;
    if (event.keyUp && event.vk >= 'A' && event.vk <= 'Z') {
      const unsigned bit = 1u << (event.vk - 'A');
      if (g_held_letters.fetch_and(~bit, std::memory_order_relaxed) & bit)
        return 1;
    }
    return CallNextHook(code, wParam, lParam);
  }
  const unsigned held = g_held_letters.load(std::memory_order_relaxed);
  const unsigned owned = g_owned_edges.load(std::memory_order_relaxed);
  const Decision decision = Decide(event, state, held, owned);
  const bool diagnosticLetter = event.vk == 'W' || event.vk == 'J';
  const bool diagnosticKey = !event.keyUp && diagnosticLetter &&
                             ((key->flags & LLKHF_ALTDOWN) != 0 ||
                              ((event.physical | owned) & kAlt) != 0);
  const unsigned diagnosticIndex = diagnosticLetter ? event.vk - 'A' : 0;
  const bool inCandidateSet = diagnosticLetter &&
      (state.candidateMask.load(std::memory_order_relaxed) &
       (1u << diagnosticIndex)) != 0;
  if (!decision.swallow) {
    if (diagnosticKey ||
        (GroupOfVk(event.vk) == kAlt && !event.keyUp)) {
      unsigned reason = kHookDiagDecisionPass;
      const unsigned configured =
          state.configured.load(std::memory_order_relaxed);
      const unsigned scope = state.scope.load(std::memory_order_relaxed);
      if (!state.armed.load(std::memory_order_relaxed))
        reason = kHookDiagUnarmed;
      else if (configured == 0)
        reason = kHookDiagNoModifier;
      else if (GroupOfVk(event.vk) == kAlt)
        reason = (configured & kAlt) == 0 || event.physical != configured
                     ? kHookDiagModifierMismatch
                     : kHookDiagAltEdgePass;
      else if (event.physical != configured)
        reason = kHookDiagModifierMismatch;
      else if (scope == 0 && !inCandidateSet)
        reason = kHookDiagScopeMiss;
      PostHookDiagnostic(*key, reason, event.physical, owned, &state);
    }
    return CallNextHook(code, wParam, lParam);
  }
  if (decision.chord) {
    // The TSF context is owned by the UI thread. Do not swallow a letter if
    // its owner window disappeared or could not accept the request.
    const HWND window = state.window.load(std::memory_order_relaxed);
    if (window == nullptr ||
        !PostMessageW(window, kJumpMessage, static_cast<WPARAM>(decision.index),
                      0)) {
      if (diagnosticKey)
        PostHookDiagnostic(*key, kHookDiagJumpPostFailed, event.physical, owned, &state);
      return CallNextHook(code, wParam, lParam);
    }
  }

  if (decision.edge) {
    // 前面的低层钩子可能已看见修饰键按下;重挂后续字母才能先到 Nova。
    if (!decision.release) {
      if (decision.rearm && !PostToHookThread(kMsgRearm)) {
        PostHookDiagnostic(*key, kHookDiagAltRearmPostFailed, event.physical, owned, &state);
        return CallNextHook(code, wParam, lParam);
      }
      g_owned_edges.fetch_or(decision.modifier, std::memory_order_relaxed);
      g_owned_edge_vk.store(event.vk, std::memory_order_relaxed);
      g_owned_edge_extended.store(event.extended ? 1u : 0u,
                                  std::memory_order_relaxed);
      if (GroupOfVk(event.vk) == kAlt)
        PostHookDiagnostic(*key, decision.rearm ? kHookDiagAltRearmPosted
                                                : kHookDiagAltEdgeSwallowed,
                           event.physical,
                           g_owned_edges.load(std::memory_order_relaxed), &state);
    } else {
      g_owned_edges.fetch_and(~decision.modifier, std::memory_order_relaxed);
    }
    return 1;
  }

  if (decision.letter) {
    const unsigned bit = 1u << static_cast<unsigned>(decision.index);
    if (decision.release)
      g_held_letters.fetch_and(~bit, std::memory_order_relaxed);
    else
      g_held_letters.fetch_or(bit, std::memory_order_relaxed);
  }
  if (diagnosticKey)
    PostHookDiagnostic(*key, kHookDiagSwallowed, event.physical, owned, &state);
  return 1;  // 吞掉:应用与其它全局钩子都收不到
}

// ---------------------------------------------------------------------------
// 钩子线程
// ---------------------------------------------------------------------------

void NotifyRelay(WPARAM command) {
  if (g_relay_window == nullptr || !::IsWindow(g_relay_window) || g_relay_msg == 0) {
    g_relay_msg = ::RegisterWindowMessageW(NOVA_HOOK_RELAY_MSG_NAME);
    g_relay_window = ::FindWindowW(NOVA_SERVER_WINDOW_CLASS, nullptr);
  }
  if (g_relay_window != nullptr && g_relay_msg != 0)
    ::PostMessageW(g_relay_window, g_relay_msg, command, 0);
}

void InstallOnHookThread() {
  if (!PriorityEnabled())
    return;
  if (g_hook != nullptr)
    return;
  g_hookInstallAttempts.fetch_add(1, std::memory_order_relaxed);
  HMODULE module = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                          reinterpret_cast<LPCWSTR>(&HookProc), &module)) {
    g_hookInstallFailures.fetch_add(1, std::memory_order_relaxed);
    nova_diag::Write(nova_diag::Format(
        "keyboard hook: GetModuleHandleExW failed, error=%lu", GetLastError()));
    return;
  }
  // Pass the DLL containing HookProc for this global hook and keep it loaded.
  const HWND owner = g_state.window.load(std::memory_order_acquire);
  HHOOK hook = SetWindowsHookExW(WH_KEYBOARD_LL, HookProc, module, 0);
  if (hook == nullptr) {
    g_hookInstallFailures.fetch_add(1, std::memory_order_relaxed);
    nova_diag::Write(nova_diag::Format(
        "keyboard hook: SetWindowsHookExW failed, error=%lu", GetLastError()));
    FreeLibrary(module);
    return;
  }
  g_hook_module = module;
  g_hook = hook;
  g_hookHandleForDiagnostics.store(hook, std::memory_order_release);
  g_hookModuleForDiagnostics.store(module, std::memory_order_release);
  g_hookLive.store(true, std::memory_order_release);
  g_hookInstallations.fetch_add(1, std::memory_order_relaxed);
  NotifyRelay(NOVA_HOOK_RELAY_UPDATE);
  if (owner != nullptr) {
    DWORD ownerPid = 0;
    const DWORD ownerTid = GetWindowThreadProcessId(owner, &ownerPid);
    g_hookOwnerPid.store(ownerPid, std::memory_order_relaxed);
    g_hookOwnerTid.store(ownerTid, std::memory_order_relaxed);
    g_hookOwnerWindow.store(owner, std::memory_order_release);
    PostDiagnostic(owner, kHookDiagnosticMessage, 0,
                   static_cast<LPARAM>(kHookDiagInstalled));
  }
}

bool RemoveHookOnHookThread() {
  if (g_hook != nullptr) {
    if (!UnhookWindowsHookEx(g_hook)) {
      g_hookUnhookFailures.fetch_add(1, std::memory_order_relaxed);
      nova_diag::Write(nova_diag::Format(
          "keyboard hook: UnhookWindowsHookEx failed, error=%lu", GetLastError()));
      return false;
    }
    const HWND owner = g_hookOwnerWindow.load(std::memory_order_acquire);
    const DWORD expectedPid = g_hookOwnerPid.load(std::memory_order_relaxed);
    const DWORD expectedTid = g_hookOwnerTid.load(std::memory_order_relaxed);
    g_hook = nullptr;
    g_hookHandleForDiagnostics.store(nullptr, std::memory_order_release);
    g_hookModuleForDiagnostics.store(nullptr, std::memory_order_release);
    g_hookLive.store(false, std::memory_order_release);
    const unsigned unhookNumber =
        g_hookUnhooks.fetch_add(1, std::memory_order_relaxed) + 1;
    if (owner != nullptr && IsWindow(owner)) {
      DWORD ownerPid = 0;
      const DWORD ownerTid = GetWindowThreadProcessId(owner, &ownerPid);
      if (ownerPid == expectedPid && ownerTid == expectedTid)
        PostDiagnostic(owner, kHookDiagnosticMessage,
                       (static_cast<WPARAM>(kHookDiagUninstalled) << 26) |
                           (unhookNumber & 0x03ffffffu),
                       static_cast<LPARAM>(GetTickCount()));
    }
    g_hookOwnerWindow.store(nullptr, std::memory_order_release);
    g_hookOwnerPid.store(0, std::memory_order_relaxed);
    g_hookOwnerTid.store(0, std::memory_order_relaxed);
  }
  if (g_hook_module != nullptr) {
    FreeLibrary(g_hook_module);
    g_hook_module = nullptr;
  }
  return true;
}

// 先卸再装:低层钩子按安装顺序的逆序调用,重装一次才能抢回链首;对同一个
// hook proc 重复 SetWindowsHookEx 不会改变链位置。
void RearmOnHookThread() {
  if (!PriorityEnabled())
    return;
  if (!RemoveHookOnHookThread())
    return;
  // 已吞字母的抬起仍需配对，重挂时不能清空。
  InstallOnHookThread();
}

void UninstallOnHookThread() {
  if (!RemoveHookOnHookThread())
    return;
  NotifyRelay(NOVA_HOOK_RELAY_DISABLE);
  g_held_letters.store(0, std::memory_order_relaxed);
  g_physical.store(SeedPhysicalFromSystem(), std::memory_order_relaxed);
  g_owned_edges.store(0, std::memory_order_relaxed);
}

DWORD WINAPI HookThreadProc(LPVOID parameter) {
  const DWORD threadId = GetCurrentThreadId();
  const HDESK ownerDesktop = reinterpret_cast<HDESK>(parameter);
  const HDESK currentDesktop = GetThreadDesktop(threadId);
  g_thread_initial_desktop.store(currentDesktop, std::memory_order_release);
  const bool desktopRebound = currentDesktop != ownerDesktop;
  DWORD startError = ERROR_SUCCESS;
  if (ownerDesktop == nullptr) {
    startError = ERROR_INVALID_HANDLE;
  } else if (currentDesktop == nullptr) {
    startError = GetLastError();
    if (startError == ERROR_SUCCESS)
      startError = ERROR_INVALID_HANDLE;
  } else if (currentDesktop != ownerDesktop && !SetThreadDesktop(ownerDesktop)) {
    startError = GetLastError();
    if (startError == ERROR_SUCCESS)
      startError = ERROR_INVALID_PARAMETER;
  }
  if (startError != ERROR_SUCCESS) {
    g_thread_start_error.store(startError, std::memory_order_release);
    if (g_ready != nullptr)
      SetEvent(g_ready);
    return startError;
  }
  g_thread_desktop_rebound.store(desktopRebound, std::memory_order_release);
  // 建立消息队列后才能 PostThreadMessage。
  MSG msg;
  PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
  g_thread_id.store(threadId, std::memory_order_release);
  if (g_ready != nullptr)
    SetEvent(g_ready);
  for (;;) {
    const BOOL result = GetMessageW(&msg, nullptr, 0, 0);
    if (result <= 0) {
      UninstallOnHookThread();
      return result == 0 ? 0 : GetLastError();
    }
    g_hookWorkerMessages.fetch_add(1, std::memory_order_relaxed);
    switch (msg.message) {
      case kMsgInstall:
        g_hookMsgInstall.fetch_add(1, std::memory_order_relaxed);
        InstallOnHookThread();
        break;
      case kMsgRearm:
        g_hookMsgRearm.fetch_add(1, std::memory_order_relaxed);
        RearmOnHookThread();
        break;
      case kMsgUninstall:
        g_hookMsgUninstall.fetch_add(1, std::memory_order_relaxed);
        UninstallOnHookThread();
        break;
      case kMsgQuit:
        g_hookMsgQuit.fetch_add(1, std::memory_order_relaxed);
        UninstallOnHookThread();
        return 0;
      default:
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
        break;
    }
  }
}

bool PostToHookThread(DWORD message) {
  const DWORD threadId = g_thread_id.load(std::memory_order_acquire);
  const bool posted = threadId != 0 &&
                     PostThreadMessage(threadId, message, 0, 0) != FALSE;
  if (!posted) {
    g_hookPostFailures.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  switch (message) {
    case kMsgInstall: g_hookPostInstall.fetch_add(1, std::memory_order_relaxed); break;
    case kMsgRearm: g_hookPostRearm.fetch_add(1, std::memory_order_relaxed); break;
    case kMsgUninstall: g_hookPostUninstall.fetch_add(1, std::memory_order_relaxed); break;
    case kMsgQuit: g_hookPostQuit.fetch_add(1, std::memory_order_relaxed); break;
    default: break;
  }
  return true;
}

}  // namespace

DWORD HookThreadId() {
  return g_thread_id.load(std::memory_order_acquire);
}

bool HookThreadDesktopRebound() {
  return g_thread_desktop_rebound.load(std::memory_order_acquire);
}

HDESK HookThreadInitialDesktop() {
  return g_thread_initial_desktop.load(std::memory_order_acquire);
}

bool PostDiagnostic(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
  const auto dropped = [] {
    g_diagnosticLost.fetch_add(1, std::memory_order_relaxed);
    return false;
  };
  if (window == nullptr)
    return dropped();
  std::uint64_t previous = g_diagnosticWindow.load(std::memory_order_relaxed);
  for (unsigned attempt = 0; attempt < 4; ++attempt) {
    const DWORD now = GetTickCount();
    DWORD start = static_cast<DWORD>(previous >> 32);
    unsigned count = static_cast<unsigned>(previous);
    if (static_cast<DWORD>(now - start) >= kDiagnosticWindowMs) {
      start = now;
      count = 0;
    }
    if (count > kDiagnosticPostLimit)
      return dropped();
    const std::uint64_t next = (static_cast<std::uint64_t>(start) << 32) |
                               static_cast<std::uint64_t>(count + 1);
    if (!g_diagnosticWindow.compare_exchange_weak(previous, next,
                                                   std::memory_order_relaxed))
      continue;
    if (count == kDiagnosticPostLimit) {
      PostMessageW(window, kHookDiagnosticMessage, 0, kHookDiagRateLimited);
      return dropped();
    }
    if (!PostMessageW(window, message, wParam, lParam))
      return dropped();
    return true;
  }
  return dropped();
}

void LogDiagnosticCounters(const char* stage, HWND window) {
  // No calls from HookProc: file I/O stays on the publishing/owner thread.
  const DWORD savedError = GetLastError();
  const HANDLE worker = g_thread.load(std::memory_order_acquire);
  DWORD workerExit = 0;
  const BOOL workerExitKnown = worker != nullptr && GetExitCodeThread(worker, &workerExit);
  SetLastError(savedError);
  nova_diag::Write(nova_diag::Format(
      "keyboard hook.counters stage=%s owner=0x%p thread=%lu hook=0x%p module=0x%p install_attempts=%u install_failures=%u installs=%u hook_live=%u unhooks=%u unhook_failures=%u post_install=%u post_rearm=%u post_uninstall=%u post_quit=%u post_failures=%u msg_install=%u msg_rearm=%u msg_uninstall=%u msg_quit=%u worker_messages=%u worker_exit_known=%u worker_exit=%lu entries=%u negative_codes=%u other_messages=%u callbacks=%u alt_edges=%u w_edges=%u j_edges=%u caps_edges=%u esc_edges=%u next_key_calls=%u next_key_nonzero=%u diag_lost=%u sample_tick=%lu",
      stage, reinterpret_cast<void*>(window),
      static_cast<unsigned long>(g_thread_id.load(std::memory_order_acquire)),
      reinterpret_cast<void*>(g_hookHandleForDiagnostics.load(std::memory_order_acquire)),
      reinterpret_cast<void*>(g_hookModuleForDiagnostics.load(std::memory_order_acquire)),
      g_hookInstallAttempts.load(std::memory_order_relaxed),
      g_hookInstallFailures.load(std::memory_order_relaxed),
      g_hookInstallations.load(std::memory_order_relaxed),
      static_cast<unsigned>(g_hookLive.load(std::memory_order_acquire)),
      g_hookUnhooks.load(std::memory_order_relaxed),
      g_hookUnhookFailures.load(std::memory_order_relaxed),
      g_hookPostInstall.load(std::memory_order_relaxed),
      g_hookPostRearm.load(std::memory_order_relaxed),
      g_hookPostUninstall.load(std::memory_order_relaxed),
      g_hookPostQuit.load(std::memory_order_relaxed),
      g_hookPostFailures.load(std::memory_order_relaxed),
      g_hookMsgInstall.load(std::memory_order_relaxed),
      g_hookMsgRearm.load(std::memory_order_relaxed),
      g_hookMsgUninstall.load(std::memory_order_relaxed),
      g_hookMsgQuit.load(std::memory_order_relaxed),
      g_hookWorkerMessages.load(std::memory_order_relaxed),
      static_cast<unsigned>(workerExitKnown != FALSE), static_cast<unsigned long>(workerExit),
      g_hookEntries.load(std::memory_order_relaxed),
      g_hookNegativeCodes.load(std::memory_order_relaxed),
      g_hookOtherMessages.load(std::memory_order_relaxed),
      g_hookCallbacks.load(std::memory_order_relaxed),
      g_hookAltEdges.load(std::memory_order_relaxed),
      g_hookWEdges.load(std::memory_order_relaxed),
      g_hookJEdges.load(std::memory_order_relaxed),
      g_hookCapsEdges.load(std::memory_order_relaxed),
      g_hookEscEdges.load(std::memory_order_relaxed),
      g_hookNextKeyCalls.load(std::memory_order_relaxed),
      g_hookNextKeyNonzero.load(std::memory_order_relaxed),
      g_diagnosticLost.load(std::memory_order_relaxed),
      static_cast<unsigned long>(GetTickCount())));
}

// ---------------------------------------------------------------------------
// 纯判定
// ---------------------------------------------------------------------------

Decision Decide(const Event& event, const Snapshot& state, unsigned heldMask,
                unsigned ownedEdges) {
  Decision decision;
  if (!state.armed.load(std::memory_order_relaxed))
    return decision;

  const unsigned configured = state.configured.load(std::memory_order_relaxed);
  if (configured == 0)
    return decision;

  const unsigned group = GroupOfVk(event.vk);
  if (group != 0) {
    // 吞掉配置修饰键的按下与抬起;首次按下后重挂,让后续字母先到 Nova。
    // 别的修饰键(Shift/Win/AltGr 等)一律放行。
    if ((configured & group) == 0)
      return decision;
    if (event.keyUp) {
      if ((ownedEdges & group) == 0)
        return decision;  // 不是我们吞的那一次抬起 → 放行
      decision.swallow = true;
      decision.edge = true;
      decision.release = true;
      decision.modifier = group;
      return decision;
    }
    if (event.physical != configured)
      return decision;  // Extra Shift/Win/AltGr belongs to the application.
    decision.swallow = true;
    decision.edge = true;
    decision.release = false;
    decision.rearm = (ownedEdges & group) == 0;
    decision.modifier = group;
    return decision;
  }

  if (event.vk >= 'A' && event.vk <= 'Z') {
    const unsigned index = event.vk - 'A';
    const unsigned bit = 1u << index;
    if (event.keyUp) {
      // 只有按下被吞过,抬起才一起吞,避免应用收到孤立的抬起。
      if ((heldMask & bit) == 0)
        return decision;
      decision.swallow = true;
      decision.letter = true;
      decision.release = true;
      decision.index = static_cast<int>(index);
      return decision;
    }
    if (event.physical != configured)
      return decision;  // 修饰键必须精确等于配置值
    const unsigned scope = state.scope.load(std::memory_order_relaxed);
    const bool inCandidateSet =
        (state.candidateMask.load(std::memory_order_relaxed) & bit) != 0;
    if (scope == 0 && !inCandidateSet)
      return decision;  // scope=0 只接管候选集合内的字母
    decision.swallow = true;
    decision.letter = true;
    decision.index = static_cast<int>(index);
    decision.modifier = configured;
    // The plugin receives every captured chord, including scope-all misses.
    decision.chord = true;
    return decision;
  }

  return decision;
}

// ---------------------------------------------------------------------------
// 生命周期
// ---------------------------------------------------------------------------

std::atomic<unsigned>& OwnedEdgeMask() {
  return g_owned_edges;
}

unsigned OwnedEdgeVk() {
  return g_owned_edge_vk.load(std::memory_order_relaxed);
}

bool OwnedEdgeExtended() {
  return g_owned_edge_extended.load(std::memory_order_relaxed) != 0;
}

void CloseStoppedThread() {
  const HANDLE thread = g_thread.load(std::memory_order_acquire);
  CloseHandle(thread);
  g_thread.store(nullptr, std::memory_order_release);
  if (g_ready != nullptr) {
    CloseHandle(g_ready);
    g_ready = nullptr;
  }
  g_thread_id.store(0, std::memory_order_release);
  g_thread_desktop_rebound.store(false, std::memory_order_release);
  g_thread_initial_desktop.store(nullptr, std::memory_order_release);
}

bool Start(HWND owner) {
  const DWORD ownerTid = owner ? GetWindowThreadProcessId(owner, nullptr) : 0;
  const HDESK ownerDesktop = ownerTid ? GetThreadDesktop(ownerTid) : nullptr;
  if (ownerDesktop == nullptr) {
    DWORD error = ownerTid == 0 ? ERROR_INVALID_WINDOW_HANDLE : GetLastError();
    if (error == ERROR_SUCCESS)
      error = ERROR_INVALID_HANDLE;
    nova_diag::LogIfChanged("keyboard hook.thread_desktop",
                            nova_diag::Format("owner_desktop_unavailable owner=0x%p owner_tid=%lu error=%lu",
                                              reinterpret_cast<void*>(owner),
                                              static_cast<unsigned long>(ownerTid),
                                              static_cast<unsigned long>(error)));
    return false;
  }
  std::lock_guard<std::mutex> lock(g_thread_mutex);
  const HANDLE current = g_thread.load(std::memory_order_acquire);
  if (current != nullptr) {
    const DWORD status = WaitForSingleObject(current, 0);
    if (status == WAIT_TIMEOUT) {
      const DWORD currentTid = g_thread_id.load(std::memory_order_acquire);
      const HDESK currentDesktop = currentTid ? GetThreadDesktop(currentTid) : nullptr;
      if (currentDesktop != nullptr && currentDesktop == ownerDesktop && g_ready != nullptr &&
          WaitForSingleObject(g_ready, 0) == WAIT_OBJECT_0)
        return true;
      // A live worker is never moved; it must exit before another desktop can own a hook.
      nova_diag::LogIfChanged("keyboard hook.thread_desktop",
                              nova_diag::Format("existing_worker_mismatch owner=0x%p owner_tid=%lu hook_tid=%lu current=0x%p requested=0x%p",
                                                reinterpret_cast<void*>(owner),
                                                static_cast<unsigned long>(ownerTid),
                                                static_cast<unsigned long>(currentTid),
                                                reinterpret_cast<void*>(currentDesktop),
                                                reinterpret_cast<void*>(ownerDesktop)));
      return false;
    }
    if (status != WAIT_OBJECT_0)
      return false;
    CloseStoppedThread();
  }
  g_ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (g_ready == nullptr)
    return false;
  g_thread_start_error.store(ERROR_SUCCESS, std::memory_order_relaxed);
  g_thread.store(CreateThread(nullptr, 0, HookThreadProc, ownerDesktop, 0, nullptr),
                 std::memory_order_release);
  if (g_thread.load(std::memory_order_acquire) == nullptr) {
    CloseHandle(g_ready);
    g_ready = nullptr;
    return false;
  }
  if (WaitForSingleObject(g_ready, 5000) == WAIT_OBJECT_0) {
    const DWORD error = g_thread_start_error.load(std::memory_order_acquire);
    if (error == ERROR_SUCCESS && g_thread_id.load(std::memory_order_acquire) != 0)
      return true;
    const HANDLE thread = g_thread.load(std::memory_order_acquire);
    if (thread != nullptr && WaitForSingleObject(thread, 5000) == WAIT_OBJECT_0)
      CloseStoppedThread();
    nova_diag::LogIfChanged("keyboard hook.thread_desktop",
                            nova_diag::Format("worker_bind_failed owner=0x%p owner_tid=%lu error=%lu",
                                              reinterpret_cast<void*>(owner),
                                              static_cast<unsigned long>(ownerTid),
                                              static_cast<unsigned long>(error)));
    return false;
  }
  const HANDLE thread = g_thread.load(std::memory_order_acquire);
  if (g_thread_id.load(std::memory_order_acquire) != 0)
    PostToHookThread(kMsgQuit);
  if (thread != nullptr && WaitForSingleObject(thread, 5000) == WAIT_OBJECT_0)
    CloseStoppedThread();
  return false;
}

void Stop() {
  std::lock_guard<std::mutex> lock(g_thread_mutex);
  const HANDLE current = g_thread.load(std::memory_order_acquire);
  if (current == nullptr)
    return;
  PostToHookThread(kMsgQuit);
  if (WaitForSingleObject(current, 5000) != WAIT_OBJECT_0) {
    return;
  }
  CloseStoppedThread();
}

bool UpdateArmed(HWND window,
                 bool armed,
                 unsigned configuredModifier,
                 unsigned scope,
                 unsigned candidateMask,
                 bool enabled) {
  std::lock_guard<std::mutex> lock(g_state_mutex);
  const HWND owner = g_state.window.load(std::memory_order_acquire);
  const bool ownerArmed = g_state.armed.load(std::memory_order_acquire);
  armed = armed && enabled && window != nullptr;
  // An active owner cannot be replaced by another TSF instance. A release from
  // a non-owner is ignored for the same reason.
  if (owner != nullptr && owner != window && (ownerArmed || !armed)) {
    nova_diag::LogIfChanged(
        "keyboard hook.owner",
        nova_diag::Format(
            "conflict owner=0x%p owner_armed=%d request=0x%p request_armed=%d enabled=%d",
            reinterpret_cast<void*>(owner), ownerArmed,
            reinterpret_cast<void*>(window), armed, enabled));
    return false;
  }
  const bool previousEnabled = g_enabled.load(std::memory_order_relaxed);
  const HWND previousWindow = owner;
  const unsigned previousConfigured =
      g_state.configured.load(std::memory_order_relaxed);
  const unsigned previousScope = g_state.scope.load(std::memory_order_relaxed);
  const unsigned previousCandidateMask =
      g_state.candidateMask.load(std::memory_order_relaxed);
  // The owner window is released together with the armed state: a destroyed
  // window must never stay the jump target.
  const HWND nextWindow = armed ? window : nullptr;
  const auto publish = [&](bool nextEnabled, bool nextArmed, HWND publishedWindow,
                           unsigned nextConfigured, unsigned nextScope,
                           unsigned nextCandidateMask) {
    g_state.version.fetch_add(1, std::memory_order_acq_rel);
    g_enabled.store(nextEnabled, std::memory_order_relaxed);
    g_state.window.store(publishedWindow, std::memory_order_relaxed);
    g_state.configured.store(nextConfigured, std::memory_order_relaxed);
    g_state.scope.store(nextScope, std::memory_order_relaxed);
    g_state.candidateMask.store(nextCandidateMask, std::memory_order_relaxed);
    g_state.armed.store(nextArmed, std::memory_order_relaxed);
    g_state.version.fetch_add(1, std::memory_order_release);
  };
  if (armed && !Start(window)) {
    nova_diag::LogIfChanged(
        "keyboard hook.update",
        nova_diag::Format(
            "thread_start_failed owner=0x%p modifier=%u scope=%u",
            reinterpret_cast<void*>(window), configuredModifier, scope));
    return false;
  }
  publish(enabled, armed, nextWindow, configuredModifier, scope, candidateMask);
  if (armed != ownerArmed)
    LogDiagnosticCounters(armed ? "arm" : "disarm", window);
  if (armed) {
    if (!PostToHookThread(kMsgInstall)) {
      publish(previousEnabled, ownerArmed, previousWindow, previousConfigured,
              previousScope, previousCandidateMask);
      nova_diag::LogIfChanged(
          "keyboard hook.update",
          nova_diag::Format(
              "install_post_failed owner=0x%p modifier=%u scope=%u",
              reinterpret_cast<void*>(window), configuredModifier, scope));
      return false;
    }
    nova_diag::LogIfChanged(
        "keyboard hook.state",
        nova_diag::Format(
            "published armed=1 enabled=%d modifier=%u scope=%u owner=0x%p",
            enabled, configuredModifier, scope,
            reinterpret_cast<void*>(window)));
    return true;
  }
  const bool uninstallPosted =
      g_thread.load(std::memory_order_acquire) == nullptr ||
      PostToHookThread(kMsgUninstall);
  nova_diag::LogIfChanged(
      "keyboard hook.state",
      nova_diag::Format(
          "published armed=0 enabled=%d modifier=%u scope=%u owner=0x%p uninstall_posted=%d",
          enabled, configuredModifier, scope,
          reinterpret_cast<void*>(window), uninstallPosted));
  return uninstallPosted;
}

void OnModifierPressed(unsigned modifierGroup) {
  const HWND owner = g_state.window.load(std::memory_order_acquire);
  if (!PriorityEnabled() || !Start(owner))
    return;
  // 刚按下的修饰键在异步键状态里还看不出来(钩子回调先于状态更新),这里补上。
  if (modifierGroup != kNone)
    g_physical.fetch_or(modifierGroup, std::memory_order_relaxed);
  else
    g_physical.store(SeedPhysicalFromSystem(), std::memory_order_relaxed);
  PostToHookThread(kMsgRearm);
}

}  // namespace keyhook
}  // namespace nova
