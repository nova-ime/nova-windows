// dllmain.cpp : Defines the entry point for the DLL application.
#include "stdafx.h"
#include "Globals.h"
#include <WeaselUI.h>

BOOL WINAPI DllMain(HINSTANCE hInstance, DWORD dwReason, LPVOID pvReserved) {
  switch (dwReason) {
    case DLL_PROCESS_ATTACH:
      g_hInst = hInstance;
      // 严禁在进程内 TSF DLL 中调用 SetUnhandledExceptionFilter：
      // WeaselTSF.dll
      // 会被加载进所有宿主应用与游戏进程，覆盖全局异常过滤器既会破坏
      // 浏览器/编辑器的 Crashpad，也容易触发反作弊软件告警。
      if (!InitializeCriticalSectionAndSpinCount(&g_cs, 0))
        return FALSE;
      break;
    case DLL_PROCESS_DETACH:
      if (pvReserved != nullptr) {
        // 进程正在退出（ExitProcess）：标记跳过 D3D/D2D/DComp COM 释放，且不在
        // Loader Lock 内删除临界区，避免退出死锁（rime/weasel#1972）。
        weasel::MarkProcessTerminating();
      } else {
        DeleteCriticalSection(&g_cs);
      }
      break;
  }
  return TRUE;
}
