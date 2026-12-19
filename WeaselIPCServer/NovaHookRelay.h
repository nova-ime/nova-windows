#pragma once
#include <windows.h>

namespace weasel {
// Keeps a transparent WH_KEYBOARD_LL entry newest in the chain while the TSF
// hook is armed: Windows stops delivering low-level keyboard hooks to a
// foreground process that also registered raw keyboard input, and a newer hook
// owned by a process without that registration restores the chain. The relay
// callback only forwards - it must never block, log or read the key.
void StartHookRelay();
void StopHookRelay();
void UpdateHookRelay();   // re-enter the chain, making the relay newest again
void DisableHookRelay();  // drop the relay hook, keep the thread
}  // namespace weasel
