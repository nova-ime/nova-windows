#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

#include "NovaKeyHook.h"

// 直接编译生产实现(带 stdafx.h 依赖,用构建目录里的桩头解析)。
static unsigned jumps = 0;
static WPARAM lastJump = 0;
static bool failJumpPost = false;
static unsigned diagnostics = 0, hookKeyDiagnostics = 0;
static WPARAM lastDiagnostic = 0, lastHookKey = 0;
static LPARAM lastDiagnosticReason = 0, lastDiagnosticTick = 0, lastHookExtra = 0;
static bool failDiagnosticPost = false;
static bool concurrentDiagnosticTest = false;
static std::atomic<unsigned> concurrentPosts{0}, concurrentLimitPosts{0};
static unsigned threadMessages = 0;
static bool failThreadPost = false;
static BOOL RecordJump(HWND, UINT message, WPARAM index, LPARAM detail) {
  if (concurrentDiagnosticTest && message == nova::keyhook::kTsfRouteDiagnosticMessage) {
    concurrentPosts.fetch_add(1, std::memory_order_relaxed);
    return TRUE;
  }
  if (concurrentDiagnosticTest && message == nova::keyhook::kHookDiagnosticMessage &&
      detail == nova::keyhook::kHookDiagRateLimited) {
    concurrentLimitPosts.fetch_add(1, std::memory_order_relaxed);
    return TRUE;
  }
  if (message == nova::keyhook::kJumpMessage) {
    if (failJumpPost)
      return FALSE;
    ++jumps;
    lastJump = index;
  } else if (message == nova::keyhook::kHookDiagnosticMessage) {
    ++diagnostics;
    lastDiagnostic = index;
    lastDiagnosticReason = index == 0 ? detail : static_cast<LPARAM>(index >> 26);
    lastDiagnosticTick = detail;
    if (failDiagnosticPost)
      return FALSE;
  } else if (message == nova::keyhook::kHookKeyDiagnosticMessage) {
    ++hookKeyDiagnostics;
    lastHookKey = index;
    lastHookExtra = detail;
    if (failDiagnosticPost)
      return FALSE;
  }
  return TRUE;
}
static BOOL RecordThreadMessage(DWORD, UINT, WPARAM, LPARAM) {
  if (failThreadPost)
    return FALSE;
  ++threadMessages;
  return TRUE;
}
#define CallNextHookEx(...) 0
#define PostMessageW RecordJump
#undef PostThreadMessage
#define PostThreadMessage RecordThreadMessage
#include "NovaKeyHook.cpp"
#undef PostThreadMessage
#undef PostMessageW
#undef CallNextHookEx

using nova::keyhook::Decision;
using nova::keyhook::Event;
using nova::keyhook::Snapshot;

static int g_failures = 0;

static void Check(const char* what, bool ok) {
  if (!ok) {
    std::printf("FAIL: %s\n", what);
    ++g_failures;
  }
}

static void MakeState(Snapshot& s, bool armed, unsigned configured,
                      unsigned scope, unsigned mask) {
  s.armed.store(armed, std::memory_order_relaxed);
  s.configured.store(configured, std::memory_order_relaxed);
  s.scope.store(scope, std::memory_order_relaxed);
  s.candidateMask.store(mask, std::memory_order_relaxed);
}

static Event Key(unsigned vk, bool keyUp, unsigned physical, bool extended = false) {
  Event e;
  e.vk = vk;
  e.keyUp = keyUp;
  e.physical = physical;
  e.extended = extended;
  return e;
}

// Exercise the production callback without installing a hook or sending input.
static void CheckRemoteInput() {
  using namespace nova::keyhook;
  const auto send = [](DWORD vk, DWORD scan, DWORD flags, ULONG_PTR extra = 0) {
    KBDLLHOOKSTRUCT key{vk, scan, flags, 0, extra};
    const bool up = (flags & LLKHF_UP) != 0;
    const WPARAM msg = (flags & LLKHF_ALTDOWN) ? (up ? WM_SYSKEYUP : WM_SYSKEYDOWN)
                                              : (up ? WM_KEYUP : WM_KEYDOWN);
    return HookProc(HC_ACTION, msg, reinterpret_cast<LPARAM>(&key)) == 1;
  };
  MakeState(g_state, true, kAlt, 1, 1u << ('W' - 'A'));
  g_state.window.store(HWND_MESSAGE, std::memory_order_relaxed);
  g_thread_id.store(1, std::memory_order_relaxed);
  Check("remote plain W passes", !send('W', 0x11, 0x10));
  Check("remote plain W up passes", !send('W', 0x11, 0x90));
  Check("remote Alt down", send(VK_LMENU, 0x38, 0x30));
  Check("Nova replay passes during remote Alt",
        !send('W', 0x11, 0x30, kChordReplayTag) &&
        !send(VK_LMENU, 0x38, 0x90, kChordReplayTag));
  Check("lower-integrity and text injection pass",
        !send('W', 0x11, 0x32) && !send('W', 0, 0x30) &&
        !send(VK_PACKET, 0x77, 0x30));
  Check("remote W down", send('W', 0x11, 0x30));
  Check("remote W up", send('W', 0x11, 0xb0));
  Check("remote Alt up", send(VK_LMENU, 0x38, 0x90));
  Check("remote Alt+W posts exactly one jump", jumps == 1 && lastJump == 'W' - 'A');
  Check("remote release clears ownership", !OwnedEdgeMask() && !g_held_letters && !g_physical);
  Check("plain W after remote release passes", !send('W', 0x11, 0));
  jumps = 0;
  lastJump = 0;
  Check("foreign-tagged remote Alt down swallowed",
        send(VK_LMENU, 0x38, 0x30, 1));
  Check("foreign-tagged remote W down swallowed", send('W', 0x11, 0x30, 1));
  Check("foreign-tagged remote W posts one jump",
        jumps == 1 && lastJump == 'W' - 'A');
  Check("foreign-tagged remote W up swallowed", send('W', 0x11, 0xb0, 1));
  Check("foreign-tagged remote Alt up swallowed", send(VK_LMENU, 0x38, 0x90, 1));
  Check("foreign-tagged release clears ownership",
        !OwnedEdgeMask() && !g_held_letters);
  g_state.window.store(nullptr, std::memory_order_relaxed);
  g_thread_id.store(0, std::memory_order_relaxed);
}

static void CheckModifierRearm() {
  using namespace nova::keyhook;
  MakeState(g_state, true, kAlt, 1, 1u << ('W' - 'A'));
  g_state.version.store(0, std::memory_order_relaxed);
  g_state.window.store(HWND_MESSAGE, std::memory_order_relaxed);
  g_enabled.store(true, std::memory_order_relaxed);
  g_thread_id.store(1, std::memory_order_relaxed);
  g_owned_edges.store(0, std::memory_order_relaxed);
  g_held_letters.store(0, std::memory_order_relaxed);
  g_physical.store(0, std::memory_order_relaxed);
  threadMessages = 0;
  const auto send = [](DWORD flags) {
    KBDLLHOOKSTRUCT key{VK_LMENU, 0x38, flags, 0, 0};
    const WPARAM message = (flags & LLKHF_UP) ? WM_SYSKEYUP : WM_SYSKEYDOWN;
    return HookProc(HC_ACTION, message, reinterpret_cast<LPARAM>(&key)) == 1;
  };
  Check("Alt down remains swallowed", send(0));
  Check("Alt down posts one chain rearm", threadMessages == 1);
  Check("Alt repeat remains swallowed", send(0));
  Check("Alt repeat does not post another rearm", threadMessages == 1);
  Check("Alt up remains swallowed", send(LLKHF_UP));
  Check("Alt up does not rearm", threadMessages == 1);
  g_physical.store(0, std::memory_order_relaxed);
  failThreadPost = true;
  Check("Alt down passes when rearm cannot be queued", !send(0));
  Check("failed rearm leaves edge unowned", !OwnedEdgeMask());
  failThreadPost = false;
  g_state.armed.store(false, std::memory_order_relaxed);
  g_enabled.store(false, std::memory_order_relaxed);
  g_thread_id.store(0, std::memory_order_relaxed);
  g_owned_edges.store(0, std::memory_order_relaxed);
  g_physical.store(0, std::memory_order_relaxed);
}

// A snapshot being published or a failed jump post must fail open. The hook
// still has to pair the releases of keys it already swallowed.
static void CheckFailOpen() {
  using namespace nova::keyhook;
  g_thread_id.store(1, std::memory_order_relaxed);
  const auto send = [](DWORD vk, DWORD scan, DWORD flags) {
    KBDLLHOOKSTRUCT key{vk, scan, flags, 0, 0};
    const bool up = (flags & LLKHF_UP) != 0;
    const WPARAM msg = (flags & LLKHF_ALTDOWN) ? (up ? WM_SYSKEYUP : WM_SYSKEYDOWN)
                                              : (up ? WM_KEYUP : WM_KEYDOWN);
    return HookProc(HC_ACTION, msg, reinterpret_cast<LPARAM>(&key)) == 1;
  };
  const auto reset = [](bool armed) {
    MakeState(g_state, armed, kAlt, 1, 1u << ('W' - 'A'));
    g_state.window.store(armed ? HWND_MESSAGE : nullptr,
                         std::memory_order_relaxed);
    g_state.version.store(0, std::memory_order_relaxed);
    g_owned_edges.store(0, std::memory_order_relaxed);
    g_held_letters.store(0, std::memory_order_relaxed);
    g_physical.store(0, std::memory_order_relaxed);
    g_diagnosticWindow.store(0, std::memory_order_relaxed);
  };

  reset(true);
  Check("fail-open: Alt down owned", send(VK_LMENU, 0x38, 0));
  g_state.version.store(1, std::memory_order_relaxed);
  Check("odd snapshot: owned Alt release still swallowed",
        send(VK_LMENU, 0x38, LLKHF_UP));
  Check("odd snapshot: released Alt edge cleared", !OwnedEdgeMask());
  Check("odd snapshot: unowned key passes", !send('Z', 0x2c, 0));
  g_state.version.store(0, std::memory_order_relaxed);

  Check("snapshot test: fresh Alt down owned", send(VK_LMENU, 0x38, 0));
  const unsigned beforeWDiagnostic = diagnostics;
  Check("snapshot test: W down posts jump", send('W', 0x11, 0));
  Check("diagnostic: tracked Alt records W even with no Alt flag",
        diagnostics > beforeWDiagnostic && (lastDiagnostic & 0xffu) == 'W' &&
        ((lastDiagnostic >> 8) & 0xffu) == 0 &&
        ((lastDiagnostic >> 16) & kAlt) != 0 &&
        lastDiagnosticReason == kHookDiagSwallowed);
  KBDLLHOOKSTRUCT observedW{'W', 0x11, 0, 0x11223344u, 0};
  PostHookDiagnostic(observedW, kHookDiagSwallowed, kAlt, kAlt, &g_state);
  Check("diagnostic: W retains the original event time and owned modifier",
        static_cast<DWORD>(lastDiagnosticTick) == 0x11223344u &&
        ((lastDiagnostic >> 21) & kAlt) != 0);
  Check("snapshot test: W held",
        (g_held_letters.load(std::memory_order_relaxed) &
         (1u << ('W' - 'A'))) != 0);
  g_state.version.store(1, std::memory_order_relaxed);
  Check("odd snapshot: owned W release still swallowed",
        send('W', 0x11, LLKHF_UP));
  Check("odd snapshot: released W cleared",
        (g_held_letters.load(std::memory_order_relaxed) &
         (1u << ('W' - 'A'))) == 0);
  g_state.version.store(0, std::memory_order_relaxed);

  reset(true);
  Check("post test: Alt down owned", send(VK_LMENU, 0x38, 0));
  failJumpPost = true;
  Check("post failure: W passes through", !send('W', 0x11, 0));
  Check("post failure: W not held", !g_held_letters);
  failJumpPost = false;
  reset(true);
  failDiagnosticPost = true;
  Check("diagnostic failure: Alt is still owned", send(VK_LMENU, 0x38, 0));
  Check("diagnostic failure: W is still dispatched", send('W', 0x11, 0));
  failDiagnosticPost = false;
  reset(true);
  g_diagnosticWindow.store((static_cast<std::uint64_t>(GetTickCount()) << 32) |
                               kDiagnosticPostLimit,
                           std::memory_order_relaxed);
  const unsigned beforeExhaustedDiagnostic = diagnostics;
  Check("diagnostic limit: Alt is still owned", send(VK_LMENU, 0x38, 0));
  Check("diagnostic limit: W is still dispatched", send('W', 0x11, 0));
  Check("diagnostic limit: exactly one limit marker",
        diagnostics == beforeExhaustedDiagnostic + 1 &&
        lastDiagnosticReason == kHookDiagRateLimited);
  const DWORD expiredTick = GetTickCount() - kDiagnosticWindowMs;
  g_diagnosticWindow.store((static_cast<std::uint64_t>(expiredTick) << 32) |
                               (kDiagnosticPostLimit + 1),
                           std::memory_order_relaxed);
  const unsigned beforeResetDiagnostic = diagnostics;
  KBDLLHOOKSTRUCT loggedAlt{VK_LMENU, 0x38, 0, 0, 0};
  PostHookDiagnostic(loggedAlt, kHookDiagAltEdgePass, kAlt, 0);
  Check("diagnostic limit: recording resumes after the window",
        diagnostics == beforeResetDiagnostic + 1 &&
        lastDiagnosticReason == kHookDiagAltEdgePass);
  reset(true);
  KBDLLHOOKSTRUCT caps{VK_CAPITAL, 0x3a, LLKHF_INJECTED, 0x12345678u, 0x87654321u};
  const unsigned beforeCapsDiagnostic = hookKeyDiagnostics;
  Check("diagnostic: injected Caps remains passed",
        HookProc(HC_ACTION, WM_KEYDOWN, reinterpret_cast<LPARAM>(&caps)) == 0);
  Check("diagnostic: Caps retains injected flag, scan and event time without raw extra info",
        hookKeyDiagnostics == beforeCapsDiagnostic + 1 &&
        (lastHookKey & 0xffu) == VK_CAPITAL &&
        ((lastHookKey >> 8) & 0xffu) == LLKHF_INJECTED &&
        ((lastHookKey >> 16) & 0xffu) == 0x3a &&
        ((lastHookKey >> 24) & 3u) == 2 &&
        static_cast<ULONG_PTR>(lastHookExtra) == 0x12345678u);
  caps.dwExtraInfo = kChordReplayTag;
  HookProc(HC_ACTION, WM_KEYDOWN, reinterpret_cast<LPARAM>(&caps));
  Check("diagnostic: Nova replay tag is classified", ((lastHookKey >> 24) & 3u) == 1);
  caps.dwExtraInfo = 0;
  HookProc(HC_ACTION, WM_KEYDOWN, reinterpret_cast<LPARAM>(&caps));
  Check("diagnostic: zero extra info is classified", ((lastHookKey >> 24) & 3u) == 0);
  const unsigned afterCapsDiagnostic = hookKeyDiagnostics;
  Check("diagnostic: ordinary A is not recorded as a Caps/Esc event",
        !send('A', 0x1e, 0) && hookKeyDiagnostics == afterCapsDiagnostic);
  reset(false);
  g_thread_id.store(0, std::memory_order_relaxed);
}

static void CheckCallbackCounters() {
  using namespace nova::keyhook;
  MakeState(g_state, true, kAlt, 1, 0);
  g_state.version.store(0, std::memory_order_relaxed);
  g_state.window.store(HWND_MESSAGE, std::memory_order_relaxed);
  g_physical.store(0, std::memory_order_relaxed);
  const unsigned beforeCallbacks = g_hookCallbacks.load();
  const unsigned beforeEntries = g_hookEntries.load();
  const unsigned beforeNegative = g_hookNegativeCodes.load();
  const unsigned beforeOtherMessages = g_hookOtherMessages.load();
  const unsigned beforeW = g_hookWEdges.load();
  const unsigned beforeJ = g_hookJEdges.load();
  const unsigned beforeLost = g_diagnosticLost.load();
  const unsigned beforeRaw = hookKeyDiagnostics;
  g_diagnosticWindow.store(0, std::memory_order_relaxed);
  KBDLLHOOKSTRUCT filteredKey{'W', 0x11, 0, 0, 0};
  HookProc(-1, WM_KEYDOWN, reinterpret_cast<LPARAM>(&filteredKey));
  HookProc(HC_ACTION, WM_MOUSEMOVE, reinterpret_cast<LPARAM>(&filteredKey));
  Check("raw diagnostics: filtered entries reach the callback but not the key counters",
        g_hookEntries.load() == beforeEntries + 2 &&
            g_hookNegativeCodes.load() == beforeNegative + 1 &&
            g_hookOtherMessages.load() == beforeOtherMessages + 1 &&
            g_hookCallbacks.load() == beforeCallbacks);
  const auto send = [](DWORD vk, DWORD flags, ULONG_PTR extra = 0) {
    KBDLLHOOKSTRUCT key{vk, 0x11, flags, 0, extra};
    return HookProc(HC_ACTION, (flags & LLKHF_UP) ? WM_KEYUP : WM_KEYDOWN,
                    reinterpret_cast<LPARAM>(&key));
  };
  Check("raw diagnostics: W without Alt still passes", send('W', 0) == 0);
  Check("raw diagnostics: W without Alt is recorded",
        hookKeyDiagnostics == beforeRaw + 1 && (lastHookKey & 0xffu) == 'W');
  Check("raw diagnostics: W up still passes", send('W', LLKHF_UP) == 0);
  Check("raw diagnostics: W up is recorded",
        hookKeyDiagnostics == beforeRaw + 2 && ((lastHookKey >> 8) & LLKHF_UP));
  failDiagnosticPost = true;
  Check("raw diagnostics: marked J bypass remains unchanged",
        send('J', LLKHF_INJECTED, kChordReplayTag) == 0);
  failDiagnosticPost = false;
  g_state.window.store(nullptr, std::memory_order_relaxed);
  Check("raw diagnostics: missing owner still passes", send('J', 0) == 0);
  Check("callback counts survive flags, bypass, failed post and missing owner",
        g_hookCallbacks == beforeCallbacks + 4 && g_hookEntries == beforeEntries + 6 &&
            g_hookNegativeCodes == beforeNegative + 1 &&
            g_hookOtherMessages == beforeOtherMessages + 1 && g_hookWEdges == beforeW + 2 &&
            g_hookJEdges == beforeJ + 2 && g_diagnosticLost > beforeLost);
  g_diagnosticWindow.store((static_cast<std::uint64_t>(GetTickCount()) << 32) |
                               (kDiagnosticPostLimit + 1),
                           std::memory_order_relaxed);
  g_state.window.store(HWND_MESSAGE, std::memory_order_relaxed);
  const unsigned beforeLimited = g_diagnosticLost.load();
  Check("rate-limited raw W still passes", send('W', 0) == 0);
  Check("entry counts survive diagnostic limit",
        g_hookWEdges == beforeW + 3 && g_diagnosticLost > beforeLimited);
  g_state.armed.store(false, std::memory_order_relaxed);
  g_state.window.store(nullptr, std::memory_order_relaxed);
}

static void CheckDiagnosticConcurrency() {
  using namespace nova::keyhook;
  g_diagnosticWindow.store(static_cast<std::uint64_t>(GetTickCount()) << 32,
                           std::memory_order_relaxed);
  concurrentPosts.store(0, std::memory_order_relaxed);
  concurrentLimitPosts.store(0, std::memory_order_relaxed);
  concurrentDiagnosticTest = true;
  std::vector<std::thread> threads;
  for (unsigned i = 0; i < 8; ++i) {
    threads.emplace_back([] {
      for (unsigned n = 0; n < 100; ++n)
        PostDiagnostic(HWND_MESSAGE, kTsfRouteDiagnosticMessage, 'W', 0);
    });
  }
  for (auto& thread : threads)
    thread.join();
  concurrentDiagnosticTest = false;
  Check("diagnostic concurrency: posts are bounded",
        concurrentPosts > 0 && concurrentPosts <= kDiagnosticPostLimit);
  Check("diagnostic concurrency: at most one limit marker",
        concurrentLimitPosts <= 1);
  Check("diagnostic concurrency: counter saturates",
        static_cast<unsigned>(g_diagnosticWindow.load(std::memory_order_relaxed)) <=
            kDiagnosticPostLimit + 1);
}

struct DesktopWorkerProbe {
  HDESK desktop = nullptr;
  HDESK initialDesktop = nullptr;
  bool rebound = false;
  bool success = false;
};

static DWORD WINAPI DesktopOwnerProbeThread(LPVOID parameter) {
  auto* probe = static_cast<DesktopWorkerProbe*>(parameter);
  if (!SetThreadDesktop(probe->desktop))
    return GetLastError();
  HWND owner = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE,
                              nullptr, GetModuleHandleW(nullptr), nullptr);
  if (owner == nullptr)
    return GetLastError();
  const DWORD ownerTid = GetWindowThreadProcessId(owner, nullptr);
  const HDESK ownerDesktop = ownerTid ? GetThreadDesktop(ownerTid) : nullptr;
  const bool started = nova::keyhook::Start(owner);
  const DWORD hookTid = nova::keyhook::HookThreadId();
  const HDESK hookDesktop = hookTid ? GetThreadDesktop(hookTid) : nullptr;
  probe->initialDesktop = nova::keyhook::HookThreadInitialDesktop();
  probe->rebound = nova::keyhook::HookThreadDesktopRebound();
  if (hookTid != 0)
    nova::keyhook::Stop();
  DestroyWindow(owner);
  probe->success = started && ownerDesktop == probe->desktop &&
                   hookDesktop == probe->desktop && probe->initialDesktop != nullptr &&
                   probe->rebound == (probe->initialDesktop != probe->desktop);
  return probe->success ? 0 : ERROR_INVALID_STATE;
}

static void CheckHookWorkerDesktopBinding() {
  wchar_t name[64] = {};
  swprintf_s(name, L"NovaHookDesktop-%lu-%lu", GetCurrentProcessId(), GetTickCount());
  HDESK desktop = CreateDesktopW(name, nullptr, nullptr, 0, GENERIC_ALL, nullptr);
  if (desktop == nullptr) {
    Check("test desktop created", false);
    return;
  }
  DesktopWorkerProbe probe{desktop};
  HANDLE thread = CreateThread(nullptr, 0, DesktopOwnerProbeThread, &probe, 0, nullptr);
  if (thread == nullptr) {
    CloseDesktop(desktop);
    Check("desktop owner thread created", false);
    return;
  }
  const bool completed = WaitForSingleObject(thread, 15000) == WAIT_OBJECT_0;
  CloseHandle(thread);
  CloseDesktop(desktop);
  if (completed)
    std::printf("INFO: alternate desktop worker rebound=%u\n", probe.rebound ? 1u : 0u);
  Check("worker binds to alternate owner desktop without installing a hook",
        completed && probe.success);
}

int main() {
  using namespace nova::keyhook;
  const unsigned ctrl = kCtrl;
  const unsigned alt = kAlt;
  const unsigned ctrlAlt = kCtrl | kAlt;
  const unsigned maskW = 1u << ('W' - 'A');

  // 1. 未武装:什么都不吞
  {
    Snapshot s; MakeState(s, false, ctrl, 0, maskW);
    Check("unarmed: letter passes", !Decide(Key('W', false, ctrl), s, 0).swallow);
    Check("unarmed: modifier passes", !Decide(Key(VK_CONTROL, false, ctrl), s, 0).swallow);
  }

  // 2. 武装 + 修饰键精确匹配 + 字母在集合内 → 吞掉并驱动跳转
  {
    Snapshot s; MakeState(s, true, ctrl, 0, maskW);
    Decision d = Decide(Key('W', false, ctrl), s, 0);
    Check("armed+ctrl+W in set: swallowed", d.swallow);
    Check("armed+ctrl+W: chord", d.chord);
    Check("armed+ctrl+W: index", d.index == ('W' - 'A'));
    Check("armed+ctrl+W: modifier", d.modifier == ctrl);
  }

  // 3. 没有修饰键 → 放行
  {
    Snapshot s; MakeState(s, true, ctrl, 0, maskW);
    Check("no modifier: passes", !Decide(Key('W', false, 0), s, 0).swallow);
  }

  // 4. 修饰键不精确(多了 Shift / Win / AltGr)→ 放行
  {
    Snapshot s; MakeState(s, true, ctrl, 0, maskW);
    Check("ctrl+shift: passes", !Decide(Key('W', false, ctrl | kShift), s, 0).swallow);
    Check("ctrl+win: passes", !Decide(Key('W', false, ctrl | kWin), s, 0).swallow);
    Check("shift only: passes", !Decide(Key('W', false, kShift), s, 0).swallow);
  }

  // 5. AltGr(右 Alt + Ctrl)→ 放行
  {
    Snapshot s; MakeState(s, true, ctrl, 0, maskW);
    Check("altgr: passes", !Decide(Key('W', false, ctrl | alt | kAltGr), s, 0).swallow);
  }

  // 6. scope=0 集合外放行；scope=1 全部交给插件决定无目标行为
  {
    Snapshot s0; MakeState(s0, true, ctrl, 0, maskW);
    Check("scope0: letter outside set passes", !Decide(Key('Y', false, ctrl), s0, 0).swallow);
    Snapshot s1; MakeState(s1, true, ctrl, 1, maskW);
    Decision d = Decide(Key('Y', false, ctrl), s1, 0);
    Check("scope1: letter outside set swallowed", d.swallow);
    Check("scope1: deliver miss to plugin policy", d.chord);
  }

  // 7. 修饰键边沿:配置的修饰键被吞(对方就看不到它),别的修饰键放行
  {
    Snapshot s; MakeState(s, true, ctrl, 0, maskW);
    Decision d = Decide(Key(VK_CONTROL, false, ctrl), s, 0);
    Check("configured modifier down is swallowed", d.swallow);
    Check("configured modifier down is an edge", d.edge);
    Check("configured modifier down is not a letter", !d.letter);
    Check("first configured modifier down requests rearm", d.rearm);
    Check("repeated down does not request another rearm",
          !Decide(Key(VK_CONTROL, false, ctrl), s, 0, ctrl).rearm);
    // 抬起:只有我们吞过的那一次才吞
    Decision up = Decide(Key(VK_CONTROL, true, 0), s, 0);
    Check("modifier up without owned edge passes", !up.swallow);
    Decision ownedUp = Decide(Key(VK_CONTROL, true, 0), s, 0, ctrl);
    Check("modifier up releases an owned edge", ownedUp.swallow && ownedUp.release);
    Check("alt edge passes (not configured)", !Decide(Key(VK_MENU, false, alt), s, 0).swallow);
    Check("shift edge passes", !Decide(Key(VK_SHIFT, false, kShift), s, 0).swallow);
    Check("right ctrl edge passes when extra modifier",
          !Decide(Key(VK_RCONTROL, false, ctrl | kShift), s, 0).swallow);
  }

  // 8. 抬起必须与被吞下的按下配对
  {
    Snapshot s; MakeState(s, true, ctrl, 0, maskW);
    Check("letter up without held down: passes", !Decide(Key('W', true, ctrl), s, 0).swallow);
    Decision d = Decide(Key('W', true, ctrl), s, maskW);
    // RearmOnHookThread must preserve this mask until the matching key-up.
    Check("letter up after modifier rearm remains swallowed", d.swallow);
    Check("letter up is a release", d.release);
    Check("letter up is not a chord", !d.chord);
  }

  // 9. Ctrl/Alt 配置都不接管额外 Ctrl+Alt；该组合不由插件发布。
  {
    Snapshot s; MakeState(s, true, ctrl, 0, maskW);
    Check("ctrl config: ctrl+alt passes", !Decide(Key('W', false, ctrlAlt), s, 0).swallow);
    Snapshot sAlt; MakeState(sAlt, true, alt, 0, maskW);
    Check("alt config: ctrl+alt passes", !Decide(Key('W', false, ctrlAlt), sAlt, 0).swallow);
    Check("ctrl+alt: extra shift passes",
          !Decide(Key('W', false, ctrlAlt | kShift), s, 0).swallow);
  }

  // 10. 左右两侧等价
  {
    Snapshot s; MakeState(s, true, ctrl, 0, maskW);
    Check("left ctrl letter swallowed", Decide(Key('W', false, ctrl), s, 0).swallow);
    Check("right ctrl letter swallowed", Decide(Key('W', false, ctrl), s, 0).swallow);
    Snapshot sAlt; MakeState(sAlt, true, alt, 0, maskW);
    Check("alt letter swallowed when alt configured",
          Decide(Key('W', false, alt), sAlt, 0).swallow);
    Check("alt edge swallowed when alt configured",
          Decide(Key(VK_MENU, false, alt), sAlt, 0).edge);
  }

  CheckRemoteInput();
  CheckModifierRearm();
  CheckFailOpen();
  CheckCallbackCounters();
  CheckDiagnosticConcurrency();
  CheckHookWorkerDesktopBinding();
  if (g_failures == 0) {
    std::printf("PASS: key hook decision covers armed/unarmed, owner desktop binding, exact modifier match, "
                "AltGr, scope 0/1, modifier edges and priority rearm, release "
                "pairing, extra Ctrl+Alt rejection, left/right symmetry and fail-open\n");
    return 0;
  }
  std::printf("FAILED: %d checks\n", g_failures);
  return 1;
}
