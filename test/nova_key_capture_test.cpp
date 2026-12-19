#include <NovaKeyCapture.h>
#include <WeaselIPCData.h>
#include <cassert>
#include <iostream>
#include <string>

int main() {
  using nova::ParseKeyCapture;
  const auto ctrl = ParseKeyCapture(L"v1,4,0,33554433,0,0");
  assert(ctrl.valid && ctrl.modifier == 4 && ctrl.tsfModifier() == 1);
  assert(ctrl.scope == 0 && !ctrl.hook);
  assert(ctrl.captures(0) && ctrl.captures(25) && !ctrl.captures(1));
  assert(ctrl.letters.to_ulong() == 33554433 && ctrl.letterCount() == 2);
  const auto alt = ParseKeyCapture(L"v1,8,1,67108863,1,1");
  assert(alt.valid && alt.tsfModifier() == 2 && alt.hook);
  const auto normalAlt = ParseKeyCapture(L"v1,8,1,67108863,1,0");
  assert(normalAlt.valid && normalAlt.modifier == alt.modifier &&
         normalAlt.scope == alt.scope && normalAlt.letters == alt.letters &&
         normalAlt.hook == alt.hook);
  const auto legacyHookOff = ParseKeyCapture(L"v1,8,1,0,0,1");
  assert(legacyHookOff.valid && !legacyHookOff.hook);
  assert(alt.letters.all());
  const auto empty = ParseKeyCapture(L"v1,8,1,0,0,0");
  assert(empty.valid && empty.letters.none() && empty.scope == 1);
  assert(empty.captures(0) && empty.captures(25) && empty.letterCount() == 0);
  const wchar_t* invalid[] = {
      L"",
      L"v2,4,0,1,0,0",
      L"v1,12,0,1,0,0",
      L"v1,0,0,1,0,0",
      L"v1,3,0,1,0,0",
      L"v1,4,2,1,0,0",
      L"v1,4,0,67108864,0,0",
      L"v1,4,0,4294967296,0,0",
      L"v1,4,0,999999999999999999999,0,0",
      L"v1,4,0,-1,0,0",
      L"v1,4,0,+1,0,0",
      L"v1,4,0, 1,0,0",
      L"v1,4,0,1,2,0",
      L"v1,4,0,1,0,2",
      L"v1,4,0,1,0",
      L"v1,4,0,1,0,0,",
      L"v1,4,,1,0,0",
      L"v1,4,0,1,0,0\n",
  };
  for (const auto text : invalid) {
    const auto capture = ParseKeyCapture(text);
    assert(!capture.valid && capture.modifier == 0 && capture.letters.none());
    assert(!capture.hook && !capture.captures(0));
  }
  std::wstring nul = L"v1,4,0,1,0,0";
  nul.push_back(0);
  assert(!ParseKeyCapture(nul).valid);
  weasel::NovaData a, b;
  a.key_capture = L"v1,4,0,1,0,0";
  assert(a == b);  // capture-only changes do not repaint the panel
  a.clear();
  assert(a == b && a.key_capture.empty());
  std::cout << "capture parser: Ctrl/Alt, mask boundaries, invalid/absent "
               "fail-open, IPC clear passed\n";
}
