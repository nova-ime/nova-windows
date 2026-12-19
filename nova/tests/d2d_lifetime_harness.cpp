// d2d_lifetime_harness.cpp
//
// Test-only harness for the D2D object lifetime / release order fix in
// WeaselUI/d2d.cpp.
//
// The harness never loads Nova, never registers an IME and never runs inside
// a user host process: it is a plain console program.
//
// It reproduces the D2D object graph of the Nova candidate window
// (D3D11 WARP device -> DXGI device -> D2D factory -> D2D device -> device
// context -> brush / bitmaps / compatible render target / gaussian blur effect
// -> swap chain -> composition target/visual) and releases it in two orders:
//
//   fixed   children before parents. This is the order used by the patched
//           WeaselUI/d2d.cpp.
//   legacy  the order used before the fix: parents (factory, device) are
//           released before their children, and the cached icon bitmap is
//           never released at all.
//
// The D2D factory is deliberately created with D2D1_DEBUG_LEVEL_INFORMATION so
// that the D2D debug layer (d2d1debug3.dll) is loaded and reports outstanding
// objects with a DebugBreak() (0x80000003) - the very failure that killed the
// host process in the field.
//
// The harness runs every sequence in a child process so that the exit code of
// the child is the verdict:
//
//   exit 0            the sequence completed, the debug layer did not break
//   exit 0x80000003   the D2D debug layer broke in (and killed) the process
//
// Modes:
//   harness                 run the controls and both subject orders
//   probe                   print which optional D2D capabilities are usable
//   run <fixed|legacy>      run one sequence and exit with its own verdict
//   control-min             factory + device only (debug layer sanity check)
//   control-ctx             factory + device + device context
//
// Optional D2D calls (bitmap, compatible render target, composition swap
// chain) are probed first with the debug layer switched off, because the
// debug layer also breaks on *failing* API calls; a machine whose D2D stack
// cannot create those objects must not be reported as a lifetime failure.

#include <windows.h>

#include <d2d1.h>
#include <d2d1_1.h>
#include <d2d1_2.h>
#include <d3d11_2.h>
#include <dcomp.h>
#include <dwrite.h>
#include <dwrite_2.h>
#include <dxgi1_3.h>
#include <wincodec.h>

#include <cstdio>
#include <cstring>

namespace {

constexpr DWORD kBreakpointExitCode = 0x80000003u;

struct Objects {
  ID3D11Device* d3dDevice = nullptr;
  ID3D11DeviceContext* d3dContext = nullptr;
  IDXGIDevice* dxgiDevice = nullptr;
  IDXGIFactory2* dxFactory = nullptr;
  ID2D1Factory2* d2Factory = nullptr;
  ID2D1Device1* d2Device = nullptr;
  IDCompositionDevice* dcompDevice = nullptr;
  IDWriteFactory2* writeFactory = nullptr;
  IWICImagingFactory* wicFactory = nullptr;
  IDXGISwapChain1* swapChain = nullptr;
  IDXGISurface2* surface = nullptr;
  ID2D1Bitmap1* targetBitmap = nullptr;
  ID2D1DeviceContext* dc = nullptr;
  ID2D1SolidColorBrush* brush = nullptr;
  IDCompositionTarget* compTarget = nullptr;
  IDCompositionVisual* compVisual = nullptr;
  ID2D1PathGeometry* pathGeometry = nullptr;
  ID2D1BitmapRenderTarget* compatRenderTarget = nullptr;
  ID2D1Bitmap* compatBitmap = nullptr;
  ID2D1Effect* blurEffect = nullptr;
  ID2D1Bitmap1* iconBitmap = nullptr;
};

struct Capabilities {
  bool deviceContext = false;
  bool bitmap = false;
  bool compatibleRenderTarget = false;
  bool swapChain = false;
};

// Release one object. The order in which this is called is the order the
// objects die in, so the caller controls the dependency order.
void ReleaseOne(Objects& o, char key) {
  switch (key) {
    case 'b':
      if (o.brush) { o.brush->Release(); o.brush = nullptr; }
      break;
    case 'i':
      if (o.iconBitmap) { o.iconBitmap->Release(); o.iconBitmap = nullptr; }
      break;
    case 'g':
      if (o.pathGeometry) { o.pathGeometry->Release(); o.pathGeometry = nullptr; }
      break;
    case 'e':
      if (o.blurEffect) { o.blurEffect->Release(); o.blurEffect = nullptr; }
      break;
    case 'p':
      if (o.compatBitmap) { o.compatBitmap->Release(); o.compatBitmap = nullptr; }
      break;
    case 'r':
      if (o.compatRenderTarget) { o.compatRenderTarget->Release(); o.compatRenderTarget = nullptr; }
      break;
    case 'm':
      if (o.targetBitmap) { o.targetBitmap->Release(); o.targetBitmap = nullptr; }
      break;
    case 's':
      if (o.surface) { o.surface->Release(); o.surface = nullptr; }
      break;
    case 'c':
      if (o.dc) { o.dc->Release(); o.dc = nullptr; }
      break;
    case 'w':
      if (o.swapChain) { o.swapChain->Release(); o.swapChain = nullptr; }
      break;
    case 'v':
      if (o.compVisual) { o.compVisual->Release(); o.compVisual = nullptr; }
      break;
    case 't':
      if (o.compTarget) { o.compTarget->Release(); o.compTarget = nullptr; }
      break;
    case 'D':
      if (o.d2Device) { o.d2Device->Release(); o.d2Device = nullptr; }
      break;
    case 'F':
      if (o.d2Factory) { o.d2Factory->Release(); o.d2Factory = nullptr; }
      break;
    case 'M':
      if (o.dcompDevice) { o.dcompDevice->Release(); o.dcompDevice = nullptr; }
      break;
    case 'W':
      if (o.writeFactory) { o.writeFactory->Release(); o.writeFactory = nullptr; }
      break;
    case 'G':
      if (o.wicFactory) { o.wicFactory->Release(); o.wicFactory = nullptr; }
      break;
    case 'x':
      if (o.dxgiDevice) { o.dxgiDevice->Release(); o.dxgiDevice = nullptr; }
      break;
    case 'f':
      if (o.dxFactory) { o.dxFactory->Release(); o.dxFactory = nullptr; }
      break;
    case '3':
      if (o.d3dDevice) { o.d3dDevice->Release(); o.d3dDevice = nullptr; }
      break;
    default:
      break;
  }
}

// Children first, parents last. This mirrors the patched WeaselUI/d2d.cpp.
const char kFixedOrder[] = "bieprmscgwvtDFMWGxf3";
const char kLegacyOrder[] = "3xfwFDcsmtvWb";

// Release order used before the fix: the D3D/DXGI/D2D parents go first, the
// device context and the brush come after their parents, and the cached icon
// bitmap and the path geometry are never released at all - that is the
// outstanding D2D object the debug layer reports.
void ReleaseInOrder(Objects& o, const char* order) {
  // Mirror WeaselUI/d2d.cpp ReleaseDeviceDependentObjects(): the device
  // context must let go of its render target before the target dies. The
  // production code does exactly this before it releases anything; without
  // it the context keeps a target whose bitmap is already gone.
  if (o.dc)
    o.dc->SetTarget(nullptr);
  for (const char* p = order; *p; ++p) {
    if (*p == ' ') continue;
    ReleaseOne(o, *p);
  }
}

bool CreateD3D(Objects& o) {
  static const D3D_FEATURE_LEVEL kLevels[] = {
      D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
      D3D_FEATURE_LEVEL_10_0, D3D_FEATURE_LEVEL_9_3,  D3D_FEATURE_LEVEL_9_2,
      D3D_FEATURE_LEVEL_9_1};
  if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
                               D3D11_CREATE_DEVICE_BGRA_SUPPORT, kLevels,
                               _countof(kLevels), D3D11_SDK_VERSION,
                               &o.d3dDevice, nullptr, nullptr)))
    return false;
  o.d3dDevice->GetImmediateContext(&o.d3dContext);
  return SUCCEEDED(o.d3dDevice->QueryInterface(
      __uuidof(IDXGIDevice), reinterpret_cast<void**>(&o.dxgiDevice)));
}

bool CreateDxFactory(Objects& o) {
  return SUCCEEDED(CreateDXGIFactory2(
      0, __uuidof(o.dxFactory), reinterpret_cast<void**>(&o.dxFactory)));
}

bool CreateD2DFactory(Objects& o, D2D1_DEBUG_LEVEL level) {
  D2D1_FACTORY_OPTIONS options = {level};
  return SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, options,
                                     &o.d2Factory));
}

bool CreateD2DDevice(Objects& o) {
  if (!o.d2Factory || !o.dxgiDevice) return false;
  return SUCCEEDED(o.d2Factory->CreateDevice(o.dxgiDevice, &o.d2Device));
}

bool CreateDeviceContext(Objects& o) {
  if (!o.d2Device) return false;
  return SUCCEEDED(o.d2Device->CreateDeviceContext(
      D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &o.dc));
}

// Probe which optional D2D calls this machine supports. The probe runs with
// the debug layer switched off, because the debug layer also breaks on
// failing API calls and that would be reported as a lifetime failure.
Capabilities ProbeCapabilities() {
  Capabilities caps;
  Objects probe;
  if (!CreateD3D(probe)) return caps;
  CreateDxFactory(probe);
  if (!CreateD2DFactory(probe, D2D1_DEBUG_LEVEL_NONE)) {
    ReleaseInOrder(probe, kFixedOrder);
    return caps;
  }
  if (!CreateD2DDevice(probe)) {
    ReleaseInOrder(probe, kFixedOrder);
    return caps;
  }
  caps.deviceContext = CreateDeviceContext(probe);
  if (caps.deviceContext) {
    ID2D1SolidColorBrush* brush = nullptr;
    if (SUCCEEDED(probe.dc->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 1),
                                                  &brush)))
      brush->Release();
    D2D1_BITMAP_PROPERTIES props = {};
    props.pixelFormat.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    ID2D1Bitmap* bitmap = nullptr;
    caps.bitmap =
        SUCCEEDED(probe.dc->CreateBitmap(D2D1_SIZE_U{16, 16}, props, &bitmap));
    if (bitmap) bitmap->Release();
    ID2D1BitmapRenderTarget* compat = nullptr;
    caps.compatibleRenderTarget =
        SUCCEEDED(probe.dc->CreateCompatibleRenderTarget(&compat));
    if (compat) compat->Release();
  }
  // A composition swap chain needs a live composition surface, which a
  // headless session does not provide; probe it as well.
  DXGI_SWAP_CHAIN_DESC1 desc = {};
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  desc.BufferCount = 2;
  desc.SampleDesc.Count = 1;
  desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
  desc.Width = 64;
  desc.Height = 64;
  if (probe.dxFactory && probe.dxgiDevice) {
    IDXGISwapChain1* sc = nullptr;
    if (SUCCEEDED(probe.dxFactory->CreateSwapChainForComposition(
            probe.dxgiDevice, &desc, nullptr, &sc))) {
      caps.swapChain = true;
      sc->Release();
    }
  }
  ReleaseInOrder(probe, kFixedOrder);
  return caps;
}

// Build the object graph of the Nova candidate window. When withContext is
// false the device context and everything derived from it is left out; the
// remaining objects (factory, device, composition device, write factory, WIC
// factory, DXGI device/factory, D3D device) are enough to show whether the
// D2D debug layer reacts to the release order of parent and child objects.
bool CreateNovaGraph(Objects& o, const Capabilities& caps, D2D1_DEBUG_LEVEL level,
                     bool withContext) {
  if (!CreateD3D(o)) return false;
  CreateDxFactory(o);
  if (!CreateD2DFactory(o, level)) return false;
  if (!CreateD2DDevice(o)) return false;
  DCompositionCreateDevice(o.dxgiDevice, __uuidof(o.dcompDevice),
                           reinterpret_cast<void**>(&o.dcompDevice));
  DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory2),
                      reinterpret_cast<IUnknown**>(&o.writeFactory));
  CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                   IID_PPV_ARGS(&o.wicFactory));
  // path geometry (WeaselUI/d2d.cpp CreateRoundedRectanglePath): it only
  // needs the factory, so it is part of both graph variants.
  if (SUCCEEDED(o.d2Factory->CreatePathGeometry(&o.pathGeometry))) {
    ID2D1GeometrySink* sink = nullptr;
    if (SUCCEEDED(o.pathGeometry->Open(&sink))) {
      sink->BeginFigure(D2D1::Point2F(0.0f, 0.0f), D2D1_FIGURE_BEGIN_FILLED);
      sink->AddLine(D2D1::Point2F(10.0f, 10.0f));
      sink->EndFigure(D2D1_FIGURE_END_CLOSED);
      sink->Close();
      sink->Release();
    }
  }
  if (!withContext) return true;
  if (!CreateDeviceContext(o)) return false;

  if (caps.swapChain) {
    DXGI_SWAP_CHAIN_DESC1 desc = {};
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SampleDesc.Count = 1;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    desc.Width = 64;
    desc.Height = 64;
    if (SUCCEEDED(o.dxFactory->CreateSwapChainForComposition(
            o.dxgiDevice, &desc, nullptr, &o.swapChain))) {
      if (SUCCEEDED(o.swapChain->GetBuffer(
              0, __uuidof(o.surface), reinterpret_cast<void**>(&o.surface)))) {
        D2D1_BITMAP_PROPERTIES1 props = {};
        props.pixelFormat.format = DXGI_FORMAT_B8G8R8A8_UNORM;
        props.pixelFormat.alphaMode = D2D1_ALPHA_MODE_PREMULTIPLIED;
        props.bitmapOptions =
            D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW;
        if (SUCCEEDED(o.dc->CreateBitmapFromDxgiSurface(o.surface, props,
                                                         &o.targetBitmap))) {
          o.dc->SetTarget(o.targetBitmap);
        }
      }
    }
  }
  if (!o.targetBitmap && caps.bitmap) {
    D2D1_BITMAP_PROPERTIES props = {};
    props.pixelFormat.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    ID2D1Bitmap* bitmap = nullptr;
    if (SUCCEEDED(o.dc->CreateBitmap(D2D1_SIZE_U{64, 64}, props, &bitmap))) {
      bitmap->QueryInterface(__uuidof(ID2D1Bitmap1),
                             reinterpret_cast<void**>(&o.targetBitmap));
      bitmap->Release();
      o.dc->SetTarget(o.targetBitmap);
    }
  }
  if (SUCCEEDED(o.dc->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 1),
                                             &o.brush))) {
    // nothing else to do
  }
  // cached icon bitmap (WeaselUI/d2d.cpp GetCachedBmpFromIcon)
  if (caps.bitmap) {
    D2D1_BITMAP_PROPERTIES props = {};
    props.pixelFormat.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    ID2D1Bitmap* bitmap = nullptr;
    if (SUCCEEDED(o.dc->CreateBitmap(D2D1_SIZE_U{16, 16}, props, &bitmap))) {
      bitmap->QueryInterface(__uuidof(ID2D1Bitmap1),
                             reinterpret_cast<void**>(&o.iconBitmap));
      bitmap->Release();
    }
  }
  // The compatible render target and the gaussian blur effect need a
  // device context and are therefore only part of the full graph.
  if (withContext && caps.compatibleRenderTarget &&
      SUCCEEDED(o.dc->CreateCompatibleRenderTarget(&o.compatRenderTarget))) {
    o.compatRenderTarget->BeginDraw();
    o.compatRenderTarget->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
    if (o.brush) o.compatRenderTarget->FillGeometry(o.pathGeometry, o.brush);
    o.compatRenderTarget->EndDraw();
    o.compatRenderTarget->GetBitmap(&o.compatBitmap);
  }
  if (withContext &&
      SUCCEEDED(o.dc->CreateEffect(CLSID_D2D1GaussianBlur, &o.blurEffect))) {
    if (o.compatBitmap) o.blurEffect->SetInput(0, o.compatBitmap);
    o.blurEffect->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, 2.0f);
    o.dc->DrawImage(o.blurEffect);
  }
  return true;
}

void ReleaseAll(Objects& o) {
  ReleaseInOrder(o, kFixedOrder);
}

int RunSubject(const char* order, bool withContext) {
  const Capabilities caps = ProbeCapabilities();
  std::printf("CAP device-context=%d bitmap=%d compatible-render-target=%d "
              "swapchain=%d\n",
              caps.deviceContext ? 1 : 0, caps.bitmap ? 1 : 0,
              caps.compatibleRenderTarget ? 1 : 0, caps.swapChain ? 1 : 0);
  std::fflush(stdout);

  Objects o;
  if (!CreateNovaGraph(o, caps, D2D1_DEBUG_LEVEL_INFORMATION, withContext)) {
    std::printf("CREATE-FAILED\n");
    std::fflush(stdout);
    ReleaseAll(o);
    return 4;
  }
  std::printf("CREATED\n");
  std::fflush(stdout);
  // The ordered release is the whole story: the fixed order releases every
  // D2D object, the pre-fix order deliberately leaves the cached bitmaps and
  // the path geometry outstanding - that is what the D2D debug layer reports
  // with a DebugBreak() when the process exits.
  ReleaseInOrder(o, order);
  std::printf("SEQUENCE-COMPLETED\n");
  std::fflush(stdout);
  return 0;
}

int RunControlMinimal() {
  Objects o;
  if (!CreateD3D(o)) return 4;
  CreateDxFactory(o);
  if (!CreateD2DFactory(o, D2D1_DEBUG_LEVEL_INFORMATION)) return 4;
  if (!CreateD2DDevice(o)) return 4;
  ReleaseInOrder(o, "DF3");
  std::printf("SEQUENCE-COMPLETED\n");
  std::fflush(stdout);
  return 0;
}

int RunControlContext() {
  Objects o;
  if (!CreateD3D(o)) return 4;
  CreateDxFactory(o);
  if (!CreateD2DFactory(o, D2D1_DEBUG_LEVEL_INFORMATION)) return 4;
  if (!CreateD2DDevice(o)) return 4;
  if (!CreateDeviceContext(o)) return 4;
  ReleaseInOrder(o, "cDF3");
  std::printf("SEQUENCE-COMPLETED\n");
  std::fflush(stdout);
  return 0;
}

int RunProbe() {
  const Capabilities caps = ProbeCapabilities();
  std::printf("CAP device-context=%d bitmap=%d compatible-render-target=%d "
              "swapchain=%d\n",
              caps.deviceContext ? 1 : 0, caps.bitmap ? 1 : 0,
              caps.compatibleRenderTarget ? 1 : 0, caps.swapChain ? 1 : 0);
  return 0;
}

// Run a child process of this program and report its exit code.
DWORD RunChild(const char* const* argv, int count) {
  char command[1024] = {0};
  char exe[MAX_PATH] = {0};
  GetModuleFileNameA(nullptr, exe, MAX_PATH);
  std::snprintf(command, sizeof(command), "\"%s\"", exe);
  for (int i = 0; i < count; ++i) {
    const size_t used = std::strlen(command);
    std::snprintf(command + used, sizeof(command) - used, " %s", argv[i]);
  }
  STARTUPINFOA si = {sizeof(si)};
  PROCESS_INFORMATION pi = {0};
  if (!CreateProcessA(nullptr, command, nullptr, nullptr, FALSE,
                      CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
    std::printf("CREATEPROCESS-FAILED err=%lu\n", GetLastError());
    std::fflush(stdout);
    return 0xFFFFFFFFu;
  }
  WaitForSingleObject(pi.hProcess, 120000);
  DWORD code = 0xFFFFFFFFu;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return code;
}

void PrintResult(const char* label, DWORD code) {
  std::printf("[%s] exit=0x%08lX%s\n", label,
              static_cast<unsigned long>(code),
              code == kBreakpointExitCode ? " (EXCEPTION_BREAKPOINT)" : "");
  std::fflush(stdout);
}

int RunHarness() {
  const char* controlMin[] = {"control-min"};
  const char* controlCtx[] = {"control-ctx"};
  const char* fixed[] = {"run", "fixed"};
  const char* legacy[] = {"run", "legacy"};
  const char* fixedNoCtx[] = {"run", "fixed", "nocxt"};
  const char* legacyNoCtx[] = {"run", "legacy", "nocxt"};

  const DWORD minCode = RunChild(controlMin, 1);
  PrintResult("control factory+device", minCode);
  const DWORD ctxCode = RunChild(controlCtx, 1);
  PrintResult("control factory+device+context", ctxCode);
  const DWORD fixedCode = RunChild(fixed, 2);
  PrintResult("subject fixed order", fixedCode);
  const DWORD legacyCode = RunChild(legacy, 2);
  PrintResult("subject legacy order", legacyCode);
  const DWORD fixedNoCtxCode = RunChild(fixedNoCtx, 3);
  PrintResult("subject fixed order (no device context)", fixedNoCtxCode);
  const DWORD legacyNoCtxCode = RunChild(legacyNoCtx, 3);
  PrintResult("subject legacy order (no device context)", legacyNoCtxCode);

  if (minCode != 0) {
    std::printf(
        "RESULT: ENVIRONMENT-LIMITED - the D2D debug layer aborts even for a "
        "factory+device sequence on this machine\n");
    return 3;
  }

  // The pair without a device context is the environment independent part of
  // the verdict: it proves that the harness detects D2D objects that are
  // still outstanding when the process exits.
  if (fixedNoCtxCode != 0) {
    std::printf("RESULT: FAIL - the fixed release order still leaves D2D "
                "objects outstanding\n");
    return 1;
  }
  if (legacyNoCtxCode != kBreakpointExitCode) {
    std::printf(
        "RESULT: FAIL - the pre-fix release order did not trip the D2D debug "
        "layer, the harness cannot detect the regression\n");
    return 2;
  }

  if (ctxCode != 0) {
    std::printf(
        "RESULT: ENVIRONMENT-LIMITED (device context) - the D2D debug layer "
        "aborts on any device context on this machine, so the full candidate "
        "window graph cannot be judged here; the pair without a device "
        "context passed\n");
    return 3;
  }
  if (fixedCode != 0) {
    std::printf("RESULT: FAIL - the fixed release order still trips the D2D "
                "debug layer\n");
    return 1;
  }
  if (legacyCode != kBreakpointExitCode) {
    std::printf(
        "RESULT: FAIL - the pre-fix release order was not stopped by the D2D "
        "debug layer\n");
    return 2;
  }
  std::printf(
      "RESULT: PASS - fixed order exits cleanly, the pre-fix order is killed "
      "by the D2D debug layer (0x80000003)\n");
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) return RunHarness();
  const char* mode = argv[1];
  if (std::strcmp(mode, "harness") == 0) return RunHarness();
  if (std::strcmp(mode, "probe") == 0) return RunProbe();
  if (std::strcmp(mode, "control-min") == 0) return RunControlMinimal();
  if (std::strcmp(mode, "control-ctx") == 0) return RunControlContext();
  if (std::strcmp(mode, "run") == 0 && argc >= 3) {
    const bool withContext = !(argc >= 4 && std::strcmp(argv[3], "nocxt") == 0);
    if (std::strcmp(argv[2], "fixed") == 0) return RunSubject(kFixedOrder, withContext);
    if (std::strcmp(argv[2], "legacy") == 0) return RunSubject(kLegacyOrder, withContext);
  }
  std::printf("usage: d2d_lifetime_harness [harness|probe|control-min|"
              "control-ctx|run fixed|run legacy]\n");
  return 64;
}
