// Native smoke test for the TSF notification used by Windows Ctrl+Space.
// Run only on a disposable Windows test account with its own NovaServer.
// Load the DLL directly. No TIP installation or simulated desktop keys.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ole2.h>
#include <msctf.h>
#include <ctffunc.h>
#include "ctrl_space_test_host.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace {
constexpr CLSID nova_id = {0x8477793c,
                           0xc788,
                           0x4092,
                           {0xaf, 0xbc, 0x36, 0x44, 0xbf, 0x64, 0xcd, 0x59}};

void check(bool ok, const char* step) {
  if (!ok) {
    std::fprintf(stderr, "FAIL: %s\n", step);
    std::exit(1);
  }
}

void checked(HRESULT hr, const char* step) {
  if (FAILED(hr)) {
    std::fprintf(stderr, "HRESULT 0x%08lx\n", static_cast<unsigned long>(hr));
    check(false, step);
  }
}

void pump() {
  const auto until = GetTickCount64() + 70;
  do {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
    Sleep(2);
  } while (GetTickCount64() < until);
}

DWORD read_value(ITfCompartment* compartment) {
  VARIANT value = {};
  checked(compartment->GetValue(&value), "ITfCompartment::GetValue");
  check(value.vt == VT_I4, "TSF compartment must contain a DWORD");
  return static_cast<DWORD>(value.lVal);
}

void set_open(ITfCompartment* compartment, TfClientId caller, bool open) {
  VARIANT value = {};
  value.vt = VT_I4;
  value.lVal = open ? 1 : 0;
  checked(compartment->SetValue(caller, &value), "write OPENCLOSE");
  pump();
}

void set_server_mode(const std::wstring& server, bool ascii) {
  std::wstring command =
      L"\"" + server + (ascii ? L"\" /ascii" : L"\" /nascii");
  STARTUPINFOW si = {};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi = {};
  check(CreateProcessW(server.c_str(), command.data(), nullptr, nullptr, FALSE,
                       0, nullptr, nullptr, &si, &pi) != 0,
        "launch /ascii or /nascii");
  DWORD code = 1;
  check(WaitForSingleObject(pi.hProcess, 10000) == WAIT_OBJECT_0 &&
            GetExitCodeProcess(pi.hProcess, &code) && code == 0,
        "set mode outside the TSF client");
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
  setvbuf(stdout, nullptr, _IONBF, 0);
  check(argc == 2 && std::getenv("NOVA_TEST_ISOLATED") != nullptr,
        "requires isolated account and path to extracted Nova");
  const std::wstring root = argv[1];
  const auto dll =
      root + (sizeof(void*) == 8 ? L"\\weaselx64.dll" : L"\\weasel.dll");
  const auto server = root + L"\\NovaServer.exe";
  checked(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED), "initialize COM");
  ITfThreadMgr* manager = nullptr;
  checked(
      CoCreateInstance(CLSID_TF_ThreadMgr, nullptr, CLSCTX_INPROC_SERVER,
                       IID_ITfThreadMgr, reinterpret_cast<void**>(&manager)),
      "create system thread manager");
  TfClientId host = 0;
  checked(manager->Activate(&host), "activate thread manager");
  ITfClientId* ids = nullptr;
  checked(
      manager->QueryInterface(IID_ITfClientId, reinterpret_cast<void**>(&ids)),
      "ITfClientId");
  TfClientId service = 0;
  checked(ids->GetClientId(nova_id, &service), "allocate TIP client id");
  ids->Release();
  ITfCompartmentMgr* compartments = nullptr;
  checked(manager->QueryInterface(IID_ITfCompartmentMgr,
                                  reinterpret_cast<void**>(&compartments)),
          "ITfCompartmentMgr");
  ITfCompartment *keyboard = nullptr, *conversion = nullptr;
  checked(compartments->GetCompartment(GUID_COMPARTMENT_KEYBOARD_OPENCLOSE,
                                       &keyboard),
          "keyboard compartment");
  checked(compartments->GetCompartment(
              GUID_COMPARTMENT_KEYBOARD_INPUTMODE_CONVERSION, &conversion),
          "conversion compartment");
  auto module =
      LoadLibraryExW(dll.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
  check(module != nullptr, "load Nova TSF DLL");
  auto factory_fn =
      reinterpret_cast<HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, void**)>(
          GetProcAddress(module, "DllGetClassObject"));
  check(factory_fn != nullptr, "find class factory");
  IClassFactory* factory = nullptr;
  checked(factory_fn(nova_id, IID_IClassFactory,
                     reinterpret_cast<void**>(&factory)),
          "get class factory");
  ITfTextInputProcessor* tip = nullptr;
  checked(factory->CreateInstance(nullptr, IID_ITfTextInputProcessor,
                                  reinterpret_cast<void**>(&tip)),
          "create Nova TIP");
  factory->Release();
  TestHost test_host(manager);
  checked(tip->Activate(&test_host, service), "activate Nova TIP");
  ITfThreadFocusSink* focus = nullptr;
  checked(tip->QueryInterface(IID_ITfThreadFocusSink,
                              reinterpret_cast<void**>(&focus)),
          "thread focus sink");
  const auto ascii = [&] {
    return !(read_value(conversion) & TF_CONVERSIONMODE_NATIVE);
  };
  const auto refresh = [&] {
    checked(focus->OnSetThreadFocus(), "refresh status from real server");
    pump();
  };
  refresh();
  const bool initial = ascii();
  std::printf("TSF %zu-bit, initial ASCII=%d\n", sizeof(void*) * 8, initial);
  check(read_value(keyboard) != 0, "keyboard initially open");
  const bool baseline = std::getenv("NOVA_EXPECT_STALE") != nullptr;
  int switched = 0;
  for (int i = 0; i < 8; ++i) {
    const bool before = ascii();
    const bool requested = !read_value(keyboard);
    set_open(keyboard, host, requested);
    const bool immediate = ascii();
    if (!baseline)
      check(read_value(keyboard) != 0, "rearm before any focus refresh");
    refresh();
    std::printf(
        "Press %d: requested open=%d, resulting open=%lu, ASCII %d -> %d -> "
        "%d\n",
        i + 1, requested, read_value(keyboard), before, immediate, ascii());
    if (!baseline) {
      check(read_value(keyboard) != 0, "rearm after a single close");
      check(immediate != before, "exactly one mode change");
      check(ascii() == immediate, "server agrees after refresh");
    }
    switched += ascii() != before;
  }
  std::printf("TSF transitions: %d/8\n", switched);
  check(switched == 8 || (baseline && switched == 4),
        "unexpected switch count");
  check(ascii() == initial, "even number of switches returns to initial mode");
  set_open(keyboard, host, true);
  check(ascii() == initial, "redundant OPEN ignored");
  if (!baseline) {
    // Avoid a focus/activation refresh between these requests: an active
    // document should be able to alternate on every shortcut by itself.
    for (int i = 0; i < 8; ++i) {
      const bool before = ascii();
      set_open(keyboard, host, false);
      check(read_value(keyboard) && ascii() != before,
            "toggle without refocusing");
    }
    refresh();
    check(ascii() == initial, "uninterrupted toggles agree with server");
    std::puts("PASS eight further toggles with no focus refresh");
  }
  for (bool external : {true, false}) {
    // Prove the external command can change the same live session first.
    set_server_mode(server, !external);
    refresh();
    check(ascii() == !external, "establish initial server mode");
    set_server_mode(server, external);
    refresh();
    check(ascii() == external, "external change reached this session");
    set_server_mode(server, !external);
    refresh();
    set_server_mode(server, external);  // leave the TSF cache one change behind
    set_open(keyboard, host, false);
    if (!baseline)
      check(read_value(keyboard) && ascii() == !external,
            "immediate stale-cache result");
    refresh();
    std::printf("External ASCII=%d, after one close ASCII=%d\n", external,
                ascii());
    check((baseline || read_value(keyboard)) &&
              ascii() == (baseline ? external : !external),
          "unexpected result with stale TSF cache");
    if (baseline) {
      set_open(keyboard, host, true);
      set_open(keyboard, host, false);
      refresh();
      check(ascii() == !external, "baseline did not switch on second request");
      set_open(keyboard, host, true);
    }
  }
  focus->Release();
  checked(tip->Deactivate(), "deactivate Nova");
  tip->Release();
  conversion->Release();
  keyboard->Release();
  compartments->Release();
  manager->Deactivate();
  manager->Release();
  CoUninitialize();
  std::puts(
      baseline
          ? "REPRODUCED: stale TSF cache required two closes"
          : "PASS native TSF, duplicate opens and both stale-cache directions");
  return 0;
}
