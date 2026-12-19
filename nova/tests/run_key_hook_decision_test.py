"""Compile and run the Nova highest-priority key hook decision test.

The test (nova/tests/key_hook_decision_test.cpp) compiles the **production**
implementation (WeaselTSF/NovaKeyHook.cpp) against a stub stdafx.h and exercises
the pure decision function: armed/unarmed, exact modifier match, AltGr,
scope 0/1, modifier edges, release pairing and left/right Ctrl/Alt symmetry.

No system hook is installed and no IME is registered. The test calls the pure
decision function and starts the hook worker without posting an install message.

Run from a VS Developer Prompt for x64 or x86:
    python nova/tests/run_key_hook_decision_test.py
    python nova/tests/run_key_hook_decision_test.py --self-test
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / "WeaselTSF/NovaKeyHook.cpp"
HEADER = ROOT / "include/NovaKeyHook.h"
SINK = ROOT / "WeaselTSF/KeyEventSink.cpp"
TEST = ROOT / "nova/tests/key_hook_decision_test.cpp"
BUILD = ROOT / "build/keyhook-test"


def contract_check():
    """Check the source contracts of the highest-priority mode."""
    header = HEADER.read_text(encoding="utf-8-sig")
    source = SOURCE.read_text(encoding="utf-8-sig")
    sink = SINK.read_text(encoding="utf-8-sig")
    problems = []
    # Only a valid plugin snapshot may enable the optional hook.
    if ("g_enabled{false}" not in source or
            "armed = armed && enabled" not in source or
            "std::atomic<HWND> window" not in header):
        problems.append("the hook must default off and require the plugin snapshot opt-in")
    if "NovaLetterJumpPriority" in source or "RegOpenKey" in source:
        problems.append("runtime hook policy must use the plugin snapshot, not legacy registry settings")
    # the hook must be a low level hook (the only tier that can outrank other
    # global hooks) and must chain to the next hook
    if "WH_KEYBOARD_LL" not in source:
        problems.append("the hook must use WH_KEYBOARD_LL")
    if "SetWindowsHookExW(WH_KEYBOARD_LL, HookProc, module, 0)" not in source:
        problems.append("the global hook must pass the DLL containing HookProc")
    if "CallNextHookEx" not in source:
        problems.append("the hook must chain with CallNextHookEx")
    if ("g_hookNextKeyCalls" not in source or "g_hookNextKeyNonzero" not in source or
            "CallNextHook(code, wParam, lParam)" not in source):
        problems.append("tracked Alt/W/J paths must report downstream CallNextHookEx results")
    trace_fields = ("g_hookInstallAttempts", "g_hookInstallFailures", "g_hookUnhookFailures",
                    "g_hookPostInstall", "g_hookPostRearm", "g_hookPostUninstall",
                    "g_hookPostQuit", "g_hookPostFailures", "g_hookMsgInstall",
                    "g_hookMsgRearm", "g_hookMsgUninstall", "g_hookMsgQuit",
                    "g_hookHandleForDiagnostics", "g_hookModuleForDiagnostics")
    if any(field not in source for field in trace_fields):
        problems.append("the lifecycle snapshot must cover post/receive and registration handles")
    if ("kHookDiagUninstalled" not in sink or
            "event_live=0 event_unhooks=%u" not in sink):
        problems.append("successful unhook logs must preserve event-time state")
    # The raw entry counter has to sit before every filter, otherwise a missing
    # callback and a filtered callback look the same in the log.
    hook_proc = source[source.index("LRESULT CALLBACK HookProc("):source.index("Decision Decide(")]
    entries = hook_proc.find("g_hookEntries.fetch_add")
    negative = hook_proc.find("g_hookNegativeCodes.fetch_add")
    other_messages = hook_proc.find("g_hookOtherMessages.fetch_add")
    callbacks = hook_proc.find("g_hookCallbacks.fetch_add")
    if not (0 <= entries < negative < other_messages < callbacks):
        problems.append("raw hook counters must be recorded before the message filters")
    # Rearming is serialized on the dedicated message thread.
    rearm = source[source.index("void RearmOnHookThread()"):source.index("void UninstallOnHookThread()")]
    if rearm.index("RemoveHookOnHookThread()") > rearm.index("InstallOnHookThread();"):
        problems.append("rearm must remove the previous hook before reinstalling it")
    if "g_held_letters.store(0" in rearm:
        problems.append("rearm must preserve swallowed-letter key-up pairing")
    if "decision.rearm && !PostToHookThread(kMsgRearm)" not in source:
        problems.append("a swallowed modifier down must request one priority rearm")
    hook_start = source.index("DWORD WINAPI HookThreadProc(")
    hook_end = source.index("bool PostToHookThread(", hook_start)
    hook_thread = source[hook_start:hook_end]
    set_desktop = hook_thread.find("SetThreadDesktop(")
    create_queue = hook_thread.find("PeekMessageW(")
    if not (0 <= set_desktop < create_queue):
        problems.append("the hook worker must join the owner desktop before creating its message queue")
    if "CreateThread(nullptr, 0, HookThreadProc, ownerDesktop" not in source:
        problems.append("the owner desktop must be passed to a newly created hook worker")
    update = source[source.index("bool UpdateArmed("):source.index("void OnModifierPressed(")]
    start = update.find("if (armed && !Start(window))")
    publish = update.find("publish(enabled, armed")
    if start < 0 or publish < 0 or start > publish:
        problems.append("hook startup must succeed before the owner snapshot is published")
    if ("if (!PostToHookThread(kMsgInstall))" not in update or
            "publish(previousEnabled, ownerArmed, previousWindow" not in update):
        problems.append("a failed install request must restore the previous owner snapshot")
    if "if (!UnhookWindowsHookEx" not in source:
        problems.append("hook removal must succeed before releasing the module reference")
    # fail open: every non-swallowed path has to chain to the next hook
    if "return 1;" not in source:
        problems.append("the hook must be able to swallow a key")
    # the state has to be published atomically for the hook thread
    if "std::atomic" not in header:
        problems.append("the shared snapshot must be atomic")
    return problems


def build_and_run(arch):
    compiler = shutil.which("cl")
    if not compiler:
        raise ValueError("cl required; run from a VS Developer Command Prompt")
    BUILD.mkdir(parents=True, exist_ok=True)
    # the production file only needs windows.h; the real stdafx.h pulls in ATL.
    # Keep the same Windows SDK declarations as the production precompiled header.
    (BUILD / "stdafx.h").write_text(
        "#pragma once\n"
        "#ifndef _WIN32_WINNT\n"
        "#define _WIN32_WINNT 0x0A00\n"
        "#endif\n"
        "#include <Windows.h>\n",
        encoding="ascii")
    shutil.copyfile(SOURCE, BUILD / "NovaKeyHook.cpp")
    exe = BUILD / ("key_hook_decision_%s.exe" % arch)
    obj = BUILD / ("key_hook_decision_%s.obj" % arch)
    env = os.environ.copy()
    env.pop("CL", None)
    env.pop("_CL_", None)
    command = [compiler, "/nologo", "/std:c++17", "/EHsc", "/W4", "/WX", "/utf-8",
               "/UNDEBUG", "/I" + str(ROOT / "include"), "/I" + str(BUILD),
               str(TEST), "/Fo" + str(obj), "/Fe" + str(exe),
               "user32.lib", "advapi32.lib"]
    print("compile(%s): " % arch + " ".join(command), flush=True)
    subprocess.run(command, cwd=ROOT, env=env, check=True, timeout=300)
    print("run(%s): %s" % (arch, exe), flush=True)
    result = subprocess.run([str(exe)], cwd=ROOT, env=env, timeout=60)
    return result.returncode


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--self-test", action="store_true",
                        help="only run the source contract checks")
    parser.add_argument("--arch", default="",
                        help="label of the architecture being tested (x64/x86)")
    args = parser.parse_args()

    problems = contract_check()
    if problems:
        for problem in problems:
            print("CONTRACT-FAIL: " + problem)
        raise SystemExit("highest priority mode contract violated")
    print("PASS: source contract check (plugin opt-in, WH_KEYBOARD_LL, "
          "owner-desktop worker, chained rearm and atomic snapshot)")

    if args.self_test:
        return

    arch = args.arch or os.environ.get("NOVA_TEST_ARCH", "x64")
    if build_and_run(arch) != 0:
        raise SystemExit(1)


if __name__ == "__main__":
    main()
