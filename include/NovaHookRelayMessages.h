#pragma once

// Window class of the NovaServer IPC window (defined in WeaselIPC.h as
// WEASEL_IPC_WINDOW); kept here so the TSF hook can find it without pulling
// the heavier IPC header into its standalone test build.
#define NOVA_SERVER_WINDOW_CLASS L"NovaIPCWindow_1.0"

// Posted by the TSF key hook to NovaServer.exe after every successful install
// or rearm, so the server-side transparent relay re-enters the low-level
// keyboard chain after it. wParam selects the action.
#define NOVA_HOOK_RELAY_MSG_NAME L"NovaServerHookRelay"
#define NOVA_HOOK_RELAY_UPDATE 1u
#define NOVA_HOOK_RELAY_DISABLE 2u
