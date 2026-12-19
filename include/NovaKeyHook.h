#pragma once
// 仅在插件启用按键钩子时捕获。命中后通知所属 TSF 窗口，未命中交给 TSF 补发。
#ifndef NOVA_KEY_HOOK_H
#define NOVA_KEY_HOOK_H

#include <windows.h>

#include <atomic>

namespace nova {
namespace keyhook {

// 修饰键掩码(与 include/NovaLetterJumpTSF.h 的 LetterJumpModifier 一致)
enum : unsigned {
  kNone = 0,
  kCtrl = 1,
  kAlt = 2,
  kShift = 4,
  kWin = 8,
  kAltGr = 16,
};

// 钩子线程向跳转窗口发的消息(带字母下标)。
constexpr UINT kJumpMessage = WM_APP + 0x51;
// 有限 Alt+J/W 决策诊断；由 TSF 窗口记录，不在低层回调写文件。
constexpr UINT kHookDiagnosticMessage = WM_APP + 0x52;
constexpr UINT kTsfRouteDiagnosticMessage = WM_APP + 0x53;
constexpr UINT kHookKeyDiagnosticMessage = WM_APP + 0x54;
constexpr UINT kTsfCapsDiagnosticMessage = WM_APP + 0x55;
constexpr UINT kTsfPreservedDiagnosticMessage = WM_APP + 0x56;
constexpr UINT kTsfReplayDiagnosticMessage = WM_APP + 0x57;
constexpr UINT kTsfJumpDiagnosticMessage = WM_APP + 0x58;
bool PostDiagnostic(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
DWORD HookThreadId();
bool HookThreadDesktopRebound();
HDESK HookThreadInitialDesktop();
// UI-thread snapshots of cumulative, independently sampled callback counters.
void LogDiagnosticCounters(const char* stage, HWND window);
enum HookDiagnosticReason : unsigned {
  kHookDiagInstalled = 1,
  kHookDiagBypassed = 2,
  kHookDiagSnapshotUnavailable = 3,
  kHookDiagUnarmed = 4,
  kHookDiagNoModifier = 5,
  kHookDiagModifierMismatch = 6,
  kHookDiagScopeMiss = 7,
  kHookDiagDecisionPass = 8,
  kHookDiagJumpPostFailed = 9,
  kHookDiagSwallowed = 10,
  kHookDiagAltEdgePass = 11,
  kHookDiagAltRearmPostFailed = 12,
  kHookDiagAltEdgeSwallowed = 13,
  kHookDiagAltRearmPosted = 14,
  kHookDiagRateLimited = 15,
  kHookDiagUninstalled = 16,
};

// 32/64 位共用的非零标记，防止定位快捷键的补注入再次进入钩子。
constexpr ULONG_PTR kChordReplayTag = 0x4e4a5250u;  // NJRP

inline bool ShouldBypass(const KBDLLHOOKSTRUCT& key) {
  if (key.flags & LLKHF_LOWER_IL_INJECTED)
    return true;
  // 远程桌面、远控和键盘重映射都以 INJECTED 送入，且各带自己的 dwExtraInfo。
  // 只拒绝无法信任或会自激的输入：无扫描码、VK_PACKET、本钩子自己的回放标记；
  // 带扫描码的外来标记在武装期间按用户输入处理。
  return (key.flags & LLKHF_INJECTED) &&
         (!key.scanCode || key.vkCode == VK_PACKET ||
          key.dwExtraInfo == kChordReplayTag);
}

// 钩子吞掉了修饰键边沿时通知 TSF 层:这样"字母没命中"时 TSF 层知道要把整条
// 快捷键补注入给应用,而不是让裸字母漏下去。
std::atomic<unsigned>& OwnedEdgeMask();
// 钩子吞掉的那条修饰键边沿的 vk / extended(供 TSF 层补注入用)。
unsigned OwnedEdgeVk();
bool OwnedEdgeExtended();

struct Snapshot {
  // version is a seqlock: readers in the low-level hook never wait for the
  // UI writer, and only accept a complete state/owner pair.
  std::atomic<unsigned> version{0};
  std::atomic<bool> armed{false};
  std::atomic<unsigned> configured{0};
  std::atomic<unsigned> scope{0};
  std::atomic<unsigned> candidateMask{0};
  std::atomic<HWND> window{nullptr};
};

// 启动/停止钩子线程。幂等;Start 必须在 UI 线程调用。
bool Start(HWND owner);
void Stop();

// Publish the armed state and its jump-window owner as one snapshot.
bool UpdateArmed(HWND window,
                 bool armed,
                 unsigned configuredModifier,
                 unsigned scope,
                 unsigned candidateMask,
                 bool enabled);

// 武装状态下用户按下了配置的那个修饰键:装上/换手钩子,并把该修饰键记进钩子
// 自己的按键状态机(装钩子时异步键状态可能还没更新)。
void OnModifierPressed(unsigned modifierGroup);

// 纯判定(单元测试直接编译本实现来验证)。
struct Event {
  unsigned vk = 0;
  bool extended = false;
  bool keyUp = false;
  unsigned physical = 0;
};
struct Decision {
  bool swallow = false;
  bool letter = false;
  bool release = false;
  bool chord = false;
  bool edge = false;  // 本钩子接管的修饰键按下/抬起边沿
  bool rearm = false;  // 新修饰键按下后,让后续字母先到本钩子
  int index = -1;
  unsigned modifier = 0;
};
Decision Decide(const Event& event, const Snapshot& state, unsigned heldMask,
                unsigned ownedEdges = 0);

}  // namespace keyhook
}  // namespace nova

#endif  // NOVA_KEY_HOOK_H
