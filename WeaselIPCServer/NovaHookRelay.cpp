#include "stdafx.h"
#include "NovaHookRelay.h"

namespace weasel {
namespace {

constexpr UINT kRelayUpdate = WM_APP + 0x70;
constexpr UINT kRelayDisable = WM_APP + 0x71;
constexpr UINT kRelayQuit = WM_APP + 0x72;

// There is exactly one relay per process, so its state lives at file scope.
HHOOK g_relay_hook = nullptr;
HANDLE g_relay_ready = nullptr;
HANDLE g_relay_thread = nullptr;
DWORD g_relay_thread_id = 0;

// The callback must stay cheap: Windows unhooks a low-level hook whose thread
// cannot return it quickly. It only forwards the chain.
LRESULT CALLBACK RelayProc(int code, WPARAM wParam, LPARAM lParam) {
  return ::CallNextHookEx(nullptr, code, wParam, lParam);
}

void RemoveRelayHook() {
  if (g_relay_hook != nullptr) {
    ::UnhookWindowsHookEx(g_relay_hook);
    g_relay_hook = nullptr;
  }
}

bool InstallRelayHook() {
  HMODULE module = nullptr;
  if (!::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
          reinterpret_cast<LPCWSTR>(&RelayProc), &module))
    return false;
  g_relay_hook = ::SetWindowsHookExW(WH_KEYBOARD_LL, RelayProc, module, 0);
  return g_relay_hook != nullptr;
}

DWORD WINAPI RelayThread(LPVOID) {
  MSG message;
  ::PeekMessageW(&message, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
  ::SetEvent(g_relay_ready);
  for (;;) {
    const BOOL result = ::GetMessageW(&message, nullptr, 0, 0);
    if (result <= 0 || message.message == kRelayQuit)
      break;
    if (message.message == kRelayUpdate) {
      RemoveRelayHook();
      InstallRelayHook();
    } else if (message.message == kRelayDisable) {
      RemoveRelayHook();
    }
  }
  RemoveRelayHook();
  return 0;
}

void PostRelay(UINT message) {
  if (g_relay_thread_id != 0)
    ::PostThreadMessageW(g_relay_thread_id, message, 0, 0);
}

}  // namespace

void StartHookRelay() {
  if (g_relay_thread != nullptr)
    return;
  g_relay_ready = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (g_relay_ready == nullptr)
    return;
  g_relay_thread =
      ::CreateThread(nullptr, 0, RelayThread, nullptr, 0, &g_relay_thread_id);
  if (g_relay_thread == nullptr) {
    ::CloseHandle(g_relay_ready);
    g_relay_ready = nullptr;
    return;
  }
  ::WaitForSingleObject(g_relay_ready, 5000);
  ::CloseHandle(g_relay_ready);
  g_relay_ready = nullptr;
}

void StopHookRelay() {
  if (g_relay_thread == nullptr)
    return;
  PostRelay(kRelayQuit);
  ::WaitForSingleObject(g_relay_thread, 5000);
  ::CloseHandle(g_relay_thread);
  g_relay_thread = nullptr;
  g_relay_thread_id = 0;
}

void UpdateHookRelay() { PostRelay(kRelayUpdate); }
void DisableHookRelay() { PostRelay(kRelayDisable); }

}  // namespace weasel
