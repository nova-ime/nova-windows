#pragma once

#include <windows.h>
#include <winternl.h>

namespace nova_win {

// Check whether the current thread holds the OS loader lock (DLL_PROCESS_ATTACH
// / DLL_PROCESS_DETACH / ExitProcess / FreeLibrary). Performing DXGI/D2D
// teardown or blocking IPC while holding the loader lock causes deadlocks or
// crashes.
inline bool IsLoaderLockHeld() {
  using IsLockedFunc = BOOLEAN(NTAPI*)(PRTL_CRITICAL_SECTION);
  static const auto isLocked = reinterpret_cast<IsLockedFunc>(GetProcAddress(
      GetModuleHandleW(L"ntdll.dll"), "RtlIsCriticalSectionLockedByThread"));
  if (!isLocked)
    return true;
    // PEB::LoaderLock offsets matching Windows x86 and 64-bit (x64/ARM64)
    // layouts.
#ifdef _WIN64
  constexpr size_t loaderLockOffset = 0x110;
#else
  constexpr size_t loaderLockOffset = 0xa0;
#endif
  const auto peb =
      reinterpret_cast<const BYTE*>(NtCurrentTeb()->ProcessEnvironmentBlock);
  if (!peb)
    return true;
  const auto lock =
      *reinterpret_cast<PRTL_CRITICAL_SECTION const*>(peb + loaderLockOffset);
  return !lock || isLocked(lock);
}

}  // namespace nova_win
