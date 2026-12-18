#include "WeaselPanel.h"
#include "FullScreenLayout.h"
#include "HorizontalLayout.h"
#include "VHorizontalLayout.h"
#include "VerticalLayout.h"
#include <NovaDiagLog.h>
#include <NovaDpiCompat.h>
#include <NovaTheme.h>
#include <NovaThemeChange.h>
#include <WeaselIPC.h>
#include <algorithm>
#include <cmath>
#include <exception>
#include <filesystem>
#include <memory>
#include <resource.h>
#include <windowsx.h>
#include <wrl/client.h>

namespace fs = std::filesystem;

using namespace weasel;

#define DPI_SCALE(t) (int)(t * m_pD2D->m_dpiScaleLayout)
#define COLORTRANSPARENT(color) ((color & 0xff000000) == 0)
#define COLORNOTTRANSPARENT(color) ((color & 0xff000000) != 0)
#define TRANS_COLOR 0x00000000
#define HALF_ALPHA_COLOR(color) \
  ((((color & 0xff000000) >> 25) & 0xff) << 24) | (color & 0x00ffffff)

namespace {
constexpr UINT WM_WEASEL_REFRESH = WM_APP + 1;
constexpr UINT WM_WEASEL_MARSHAL = WM_APP + 2;

class ThreadDpiAwarenessScope {
 public:
  static DPI_AWARENESS_CONTEXT Current() {
    using GetContext = DPI_AWARENESS_CONTEXT(WINAPI*)();
    static const auto get = reinterpret_cast<GetContext>(GetProcAddress(
        GetModuleHandleW(L"user32.dll"), "GetThreadDpiAwarenessContext"));
    return get ? get() : nullptr;
  }

  static bool UsesPhysicalPixels(DPI_AWARENESS_CONTEXT context) {
    using GetAwareness = DPI_AWARENESS(WINAPI*)(DPI_AWARENESS_CONTEXT);
    static const auto get = reinterpret_cast<GetAwareness>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"),
                       "GetAwarenessFromDpiAwarenessContext"));
    return context && get && get(context) == DPI_AWARENESS_PER_MONITOR_AWARE;
  }

  explicit ThreadDpiAwarenessScope(
      DPI_AWARENESS_CONTEXT context =
          DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) {
    if (!context)
      return;
    using SetThreadDpiAwarenessContextFunc =
        DPI_AWARENESS_CONTEXT(WINAPI*)(DPI_AWARENESS_CONTEXT);
    static const auto pSetThreadDpiAwarenessContext =
        reinterpret_cast<SetThreadDpiAwarenessContextFunc>(GetProcAddress(
            GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext"));
    if (pSetThreadDpiAwarenessContext) {
      old_context_ = pSetThreadDpiAwarenessContext(context);
      if (old_context_)
        setter_ = pSetThreadDpiAwarenessContext;
    }
  }

  ~ThreadDpiAwarenessScope() {
    if (setter_) {
      setter_(old_context_);
    }
  }

 private:
  DPI_AWARENESS_CONTEXT old_context_ = nullptr;
  DPI_AWARENESS_CONTEXT(WINAPI* setter_)(DPI_AWARENESS_CONTEXT) = nullptr;
};

wstring FormatCandidateLabel(const wstring& label, const wchar_t* format) {
  if (!format || !*format)
    return label;
  wstring fmt(format);
  const size_t pos = fmt.find(L"%s");
  if (pos != wstring::npos) {
    fmt.replace(pos, 2, label);
    return fmt;
  }
  return label;
}
}  // namespace

void LoadIconIfNeed(wstring& oicofile,
                    const wstring& icofile,
                    HICON& hIcon,
                    UINT id) {
  if (oicofile == icofile)
    return;
  if (!oicofile.empty() && hIcon)
    DestroyIcon(hIcon);
  oicofile = icofile;
  const int STATUS_ICON_SIZE = GetSystemMetrics(SM_CXICON);
  HINSTANCE hInstance = GetModuleHandle(NULL);
  if (!icofile.empty() && fs::exists(fs::path(icofile)))
    hIcon =
        (HICON)LoadImage(hInstance, icofile.c_str(), IMAGE_ICON,
                         STATUS_ICON_SIZE, STATUS_ICON_SIZE, LR_LOADFROMFILE);
  else
    hIcon = (HICON)LoadImage(hInstance, MAKEINTRESOURCE(id), IMAGE_ICON,
                             STATUS_ICON_SIZE, STATUS_ICON_SIZE, LR_SHARED);
}

WeaselPanel::WeaselPanel(UI& ui)
    : m_hWnd(nullptr),
      m_ctx(ui.ctx()),
      m_layout(nullptr),
      m_pD2D(nullptr),
      m_status(ui.status()),
      m_in_server(ui.InServer()),
      m_style(ui.style()),
      m_uiCallback(ui.uiCallback()),
      m_novaCallback(ui.novaCallback()),
      m_ostyle(ui.ostyle()),
      m_candidateCount(0),
      m_lastCandidateCount(0),
      hide_candidates(false) {
  // Prepare shared graphics resources early to reduce first paint latency.
  m_pD2D = std::make_shared<D2D>(m_style);
  auto hInstance = GetModuleHandle(nullptr);
  m_iconAlpha = (HICON)LoadImage(hInstance, MAKEINTRESOURCE(IDI_EN), IMAGE_ICON,
                                 STATUS_ICON_SIZE, STATUS_ICON_SIZE, LR_SHARED);
  m_iconEnabled =
      (HICON)LoadImage(hInstance, MAKEINTRESOURCE(IDI_ZH), IMAGE_ICON,
                       STATUS_ICON_SIZE, STATUS_ICON_SIZE, LR_SHARED);
  m_iconFull =
      (HICON)LoadImage(hInstance, MAKEINTRESOURCE(IDI_FULL_SHAPE), IMAGE_ICON,
                       STATUS_ICON_SIZE, STATUS_ICON_SIZE, LR_SHARED);
  m_iconHalf =
      (HICON)LoadImage(hInstance, MAKEINTRESOURCE(IDI_HALF_SHAPE), IMAGE_ICON,
                       STATUS_ICON_SIZE, STATUS_ICON_SIZE, LR_SHARED);
  m_iconDisabled =
      (HICON)LoadImage(hInstance, MAKEINTRESOURCE(IDI_RELOAD), IMAGE_ICON,
                       STATUS_ICON_SIZE, STATUS_ICON_SIZE, LR_SHARED);
}

BOOL WeaselPanel::IsWindow() const {
  return ::IsWindow(m_hWnd);
}

HWND WeaselPanel::hwnd() const {
  return m_hWnd;
}

void WeaselPanel::_EndSkinGap() {
  if (m_skinDeadline) {
    ::KillTimer(m_hWnd, SKIN_GAP_TIMER);
    m_skinDeadline = 0;
  }
}

void WeaselPanel::_UpdateSkinGap() {
  // Start once per gap, independently of engine idle notifications. A
  // queued WM_TIMER may belong to an earlier gap, so check its deadline.
  if (!m_nova.WaitingForContent()) {
    _EndSkinGap();
  } else if (!m_skinDeadline) {
    constexpr UINT grace = 750;
    m_skinDeadline = GetTickCount64() + grace;
    if (!::SetTimer(m_hWnd, SKIN_GAP_TIMER, grace, nullptr)) {
      m_skinDeadline = 0;
      m_nova.Reset();
    }
  } else if (GetTickCount64() >= m_skinDeadline) {
    _EndSkinGap();
    m_nova.Reset();
  }
}

void WeaselPanel::_ClearTimers() {
  _EndSkinGap();
  if (!m_hWnd)
    return;
  if (m_clickTimer) {
    ::KillTimer(m_hWnd, AUTOREV_TIMER);
    m_clickTimer = 0;
  }
  if (m_autoHideTimer) {
    ::KillTimer(m_hWnd, AUTOHIDE_TIMER);
    m_autoHideTimer = 0;
  }
  if (m_idleTimer) {
    ::KillTimer(m_hWnd, IDLE_TIMER);
    m_idleTimer = 0;
  }
}

void WeaselPanel::_UpdateIdleTimer() {
  if (!m_hWnd)
    return;
  if (m_idleTimer) {
    ::KillTimer(m_hWnd, IDLE_TIMER);
    m_idleTimer = 0;
  }
  if (!m_preview_mode && m_status.composing && m_ctx.nova.idle_ms > 0) {
    const UINT ms =
        (std::min<UINT>)(10000U,
                         (std::max<UINT>)(50U, static_cast<UINT>(
                                                   m_ctx.nova.idle_ms)));
    m_idleTimer = ::SetTimer(m_hWnd, IDLE_TIMER, ms, NULL);
  }
}

bool WeaselPanel::_NeedsUiMarshal() const {
  return m_in_server && m_hWnd &&
         ::GetWindowThreadProcessId(m_hWnd, nullptr) != ::GetCurrentThreadId();
}

void WeaselPanel::PostServerSnapshot(ServerUiSnapshot snapshot) {
  if (!m_hWnd || IsLoaderLockHeld())
    return;
  if (_NeedsUiMarshal()) {
    {
      std::lock_guard<std::mutex> lock(m_marshalMutex);
      m_pendingSnapshot = std::move(snapshot);
      m_hasPendingSnapshot = true;
      if (m_pendingSnapshot.has_rect)
        m_hasPendingMove = false;
      m_hasPendingShow = false;
      m_hasPendingTimeout = false;
    }
    ::PostMessage(m_hWnd, WM_WEASEL_MARSHAL, 0, 0);
    return;
  }
  _ApplyServerSnapshot(snapshot);
}

void WeaselPanel::_ApplyServerSnapshot(const ServerUiSnapshot& snap) {
  if (!m_hWnd || IsLoaderLockHeld())
    return;
  if (!snap.show) {
    if (snap.reset_pos) {
      m_nova_anchored = false;
      m_sticky = false;
    }
    // Preserve an active notification toast (deploy / option tip) when an idle
    // session posts a non-notification hide.
    if (m_autoHideTimer == 0) {
      m_status.composing = false;
      ShowWindow(SW_HIDE);
    }
    return;
  }

  if (snap.has_style)
    m_style = snap.style;
  m_ctx = snap.ctx;
  m_status = snap.status;
  if (m_style.candidate_abbreviate_length > 0) {
    for (auto& c : m_ctx.cinfo.candies) {
      if (c.str.length() > (size_t)m_style.candidate_abbreviate_length) {
        c.str =
            c.str.substr(0, (size_t)m_style.candidate_abbreviate_length - 1) +
            L"..." + c.str.substr(c.str.length() - 1);
      }
    }
  }
  if (snap.reset_pos) {
    m_nova_anchored = false;
    m_sticky = false;
  }
  if (snap.has_rect) {
    const bool moved = abs(snap.rc.left - m_inputPos.left) > 4 ||
                       abs(snap.rc.top - m_inputPos.top) > 4;
    if (!::IsWindowVisible(m_hWnd) || moved)
      m_nova_anchored = false;
    m_inputPos = snap.rc;
    m_inputPos.bottom += 6;
  }
  if (snap.is_notification) {
    Refresh();
    if (snap.timeout_ms > 0)
      ShowWithTimeout(snap.timeout_ms);
    else
      ShowWindow(SW_SHOWNA);
  } else {
    if (m_autoHideTimer) {
      ::KillTimer(m_hWnd, AUTOHIDE_TIMER);
      m_autoHideTimer = 0;
    }
    Refresh();
    ShowWindow(SW_SHOWNA);
    if (m_in_server && !m_preview_mode) {
      ::SetWindowPos(m_hWnd, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
  }
}

void WeaselPanel::_DrainMarshal() {
  bool do_snap = false;
  ServerUiSnapshot snap;
  bool do_move = false;
  RECT move_rc{};
  bool do_show = false;
  int show_cmd = SW_HIDE;
  bool do_timeout = false;
  size_t timeout_ms = 0;
  {
    std::lock_guard<std::mutex> lock(m_marshalMutex);
    if (m_hasPendingSnapshot) {
      snap = std::move(m_pendingSnapshot);
      m_hasPendingSnapshot = false;
      do_snap = true;
    }
    do_move = m_hasPendingMove;
    move_rc = m_pendingMoveRc;
    m_hasPendingMove = false;
    do_show = m_hasPendingShow;
    show_cmd = m_pendingShowCmd;
    m_hasPendingShow = false;
    do_timeout = m_hasPendingTimeout;
    timeout_ms = m_pendingTimeoutMs;
    m_hasPendingTimeout = false;
  }
  if (do_snap)
    _ApplyServerSnapshot(snap);
  if (do_move)
    MoveTo(move_rc);
  if (do_timeout)
    ShowWithTimeout(timeout_ms);
  else if (do_show)
    ShowWindow(show_cmd);
}

void WeaselPanel::ShowWithTimeout(size_t millisec) {
  if (!m_hWnd || IsLoaderLockHeld())
    return;
  if (_NeedsUiMarshal()) {
    {
      std::lock_guard<std::mutex> lock(m_marshalMutex);
      m_pendingTimeoutMs = millisec;
      m_hasPendingTimeout = true;
    }
    ::PostMessage(m_hWnd, WM_WEASEL_MARSHAL, 0, 0);
    return;
  }
  ShowWindow(SW_SHOWNA);
  // cancel existing auto-hide timer if any
  if (m_autoHideTimer) {
    ::KillTimer(m_hWnd, m_autoHideTimer);
    m_autoHideTimer = 0;
  }
  m_autoHideTimer =
      ::SetTimer(m_hWnd, AUTOHIDE_TIMER, static_cast<UINT>(millisec), NULL);
}

bool WeaselPanel::IsCountingDown() const {
  return m_autoHideTimer != 0;
}

void WeaselPanel::ShowWindow(int nCmdShow) {
  if (!m_hWnd || IsLoaderLockHeld())
    return;
  if (_NeedsUiMarshal()) {
    {
      std::lock_guard<std::mutex> lock(m_marshalMutex);
      m_pendingShowCmd = nCmdShow;
      m_hasPendingShow = true;
      if (nCmdShow == SW_HIDE)
        m_hasPendingTimeout = false;
    }
    ::PostMessage(m_hWnd, WM_WEASEL_MARSHAL, 0, 0);
    return;
  }
  if (nCmdShow == SW_HIDE) {
    m_nova_pressed = -1;
    if (!m_status.composing && m_nova_active) {
      // A server panel hides between words. Discard the previous input
      // immediately and allow the next word the same bounded reuse window.
      m_nova.ResetLayout();
      _UpdateSkinGap();
    }
    if (m_idleTimer && m_hWnd) {
      ::KillTimer(m_hWnd, IDLE_TIMER);
      m_idleTimer = 0;
    }
  }
  if (!m_gdi_fallback && m_pD2D && nCmdShow != SW_HIDE) {
    if (!m_pD2D->IsReady()) {
      m_pD2D->AttachWindow(m_hWnd);
      if (m_pD2D->IsReady()) {
        if (!m_style.font_face.empty())
          m_pD2D->InitDirectWriteResources();
      } else {
        _EnterGdiFallback();
      }
    }
  }
  ::ShowWindow(m_hWnd, nCmdShow);
  if (nCmdShow != SW_HIDE) {
    // A completed job may have been ignored while this panel was hidden.
    if (m_nova_active && m_nova.SkinReady())
      ::PostMessageW(m_hWnd, NovaRenderer::kSkinReady, 0, 0);
    // 诊断：正常情况每个进程只记一行；窗口没显示出来或交换链没建成时会再记。
    nova_diag::LogIfChanged(
        "panel.Show",
        nova_diag::Format("visible=%d swapChain=%d gdiFallback=%d",
                          ::IsWindowVisible(m_hWnd) ? 1 : 0,
                          (m_pD2D && m_pD2D->swapChain) ? 1 : 0,
                          m_gdi_fallback ? 1 : 0),
        nova_diag::Format("hwnd=0x%p", m_hWnd));
  }
}

void WeaselPanel::DestroyWindow() {
  // clear timers before releasing window resources
  _ClearTimers();

  if (m_pD2D) {
    if (IsLoaderLockHeld()) {
      D2D::DeferRelease(std::move(m_pD2D));
    } else {
      m_pD2D->ReleaseWindowResources();
    }
  }
  ::DestroyWindow(m_hWnd);
  m_hWnd = nullptr;
}

void WeaselPanel::ReleaseAllResources() {
  // ensure timers are killed before releasing window/device resources
  _ClearTimers();

  if (m_pD2D) {
    if (IsLoaderLockHeld()) {
      D2D::DeferRelease(std::move(m_pD2D));
      return;
    }
    m_pD2D->ReleaseWindowResources();
    // explicitly reset shared devices
    DeviceResources::Get().Reset();
    m_pD2D.reset();
  }
  D2D::ReleaseDeferred();
}

void WeaselPanel::MoveTo(RECT rc) {
  if (!m_hWnd) {
    m_inputPos = rc;
    m_inputPos.bottom += 6;
    m_nova_anchored = false;
    return;
  }
  if (IsLoaderLockHeld())
    return;
  if (_NeedsUiMarshal()) {
    {
      std::lock_guard<std::mutex> lock(m_marshalMutex);
      m_pendingMoveRc = rc;
      m_hasPendingMove = true;
    }
    ::PostMessage(m_hWnd, WM_WEASEL_MARSHAL, 0, 0);
    return;
  }
  // Never trigger layout/D2D churn on the hidden server panel (#1852, #1906).
  if (m_in_server && !::IsWindowVisible(m_hWnd)) {
    m_inputPos = rc;
    m_inputPos.bottom += 6;
    m_nova_anchored = false;
    return;
  }
  if (m_gdi_fallback) {
    m_inputPos = rc;
    m_inputPos.bottom += 6;
    _RefreshGdiFallback();
    return;
  }
  if (m_nova_active) {
    // The Nova panel stays where it was anchored for the whole composition.
    // A hidden panel means the last composition is over (the client may hide
    // it on commit without sending an empty context), so take the new caret.
    // The TSF side reports the start of the composition, which only moves when
    // a new composition starts elsewhere or the text reflows: follow it then.
    const bool moved =
        abs(rc.left - m_inputPos.left) > 4 || abs(rc.top - m_inputPos.top) > 4;
    if (!::IsWindowVisible(m_hWnd) || moved)
      m_nova_anchored = false;
    if (!m_nova_anchored) {
      m_inputPos = rc;
      m_inputPos.bottom += 6;
      Refresh();
    }
    return;
  }
  if (!m_layout) {
    m_inputPos = rc;
    m_inputPos.bottom += 6;
    m_nova_anchored = false;
    return;
  }
  m_redraw_by_monitor_change = false;
  bool should_reset_sticky =
      (m_ctx.empty() || (abs(rc.left - m_inputPos.left) > 50) ||
       (abs(rc.top - m_inputPos.top) > 50));
  if (should_reset_sticky && m_sticky) {
    m_sticky = false;
    m_inputPos = rc;
    m_inputPos.bottom += 6;
    _Reposition(true);
    RedrawWindow();
    return;
  }
  if (m_style.ascii_tip_follow_cursor && m_ctx.empty() &&
      (!m_status.composing) && m_layout->ShouldDisplayStatusIcon()) {
    POINT p;
    ::GetCursorPos(&p);
    RECT irc{p.x - STATUS_ICON_SIZE, p.y - STATUS_ICON_SIZE, p.x, p.y};
    m_inputPos = irc;
    _Reposition(true);
    RedrawWindow();
  } else if (!(rc.left == m_inputPos.left && rc.bottom != m_inputPos.bottom &&
               abs(rc.bottom - m_inputPos.bottom) < 6) ||
             m_layout->ShouldDisplayStatusIcon()) {
    m_inputPos = rc;
    m_inputPos.bottom += 6;
    bool m_istorepos_buf = m_istorepos;
    _Reposition(true);
    if (m_redraw_by_monitor_change) {
      Refresh();
      return;
    }
    if (m_istorepos != m_istorepos_buf || !m_ctx.aux.empty() ||
        m_layout->ShouldDisplayStatusIcon()) {
      RedrawWindow();
    }
  }
}

bool WeaselPanel::_ResizeWindow() {
  return m_layout ? _ResizeWindowTo(m_layout->GetContentSize()) : false;
}

bool WeaselPanel::_ResizeWindowTo(const CSize& size) {
  if (!m_hWnd || !m_pD2D || IsLoaderLockHeld())
    return false;
  // Reject invalid signed dimensions before OnResize converts them to UINT
  // (d806ebe).
  if (size.cx <= 0 || size.cy <= 0) {
    DEBUG << "Skipping invalid candidate window size: " << size.cx << "x"
          << size.cy;
    return false;
  }
  const unsigned generation = m_layoutGeneration;
  const HWND hwnd = m_hWnd;
  RECT client_rect{};
  GetClientRect(hwnd, &client_rect);
  const int client_width = client_rect.right - client_rect.left;
  const int client_height = client_rect.bottom - client_rect.top;
  if (m_lastWindowWidth == size.cx && m_lastWindowHeight == size.cy &&
      client_width == size.cx && client_height == size.cy &&
      m_pD2D->IsReady()) {
    return true;
  }
  if (!SetWindowPos(hwnd, 0, 0, 0, size.cx, size.cy,
                    SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOZORDER | SWP_NOREDRAW))
    return false;
  if (!m_hWnd || m_hWnd != hwnd || !m_pD2D)
    return false;
  if (generation != m_layoutGeneration) {
    if (!m_refreshPending)
      m_refreshPending = !!PostMessage(hwnd, WM_WEASEL_REFRESH, 0, 0);
    return false;
  }
  if (!m_pD2D->OnResize(static_cast<UINT>(size.cx), static_cast<UINT>(size.cy)))
    return false;
  m_lastWindowWidth = size.cx;
  m_lastWindowHeight = size.cy;
  return true;
}

void WeaselPanel::_CreateLayout() {
  the<Layout> layout;
  if (m_style.layout_type == UIStyle::LAYOUT_VERTICAL_TEXT ||
      m_style.layout_type == UIStyle::LAYOUT_VERTICAL_TEXT_FULLSCREEN) {
    layout =
        std::make_unique<VHorizontalLayout>(m_style, m_ctx, m_status, m_pD2D);
  } else {
    if (m_style.layout_type == UIStyle::LAYOUT_VERTICAL ||
        m_style.layout_type == UIStyle::LAYOUT_VERTICAL_FULLSCREEN) {
      layout =
          std::make_unique<VerticalLayout>(m_style, m_ctx, m_status, m_pD2D);
    } else if (m_style.layout_type == UIStyle::LAYOUT_HORIZONTAL ||
               m_style.layout_type == UIStyle::LAYOUT_HORIZONTAL_FULLSCREEN) {
      layout =
          std::make_unique<HorizontalLayout>(m_style, m_ctx, m_status, m_pD2D);
    }
  }
  if (IS_FULLSCREENLAYOUT(m_style)) {
    layout = std::make_unique<FullScreenLayout>(
        m_style, m_ctx, m_status, m_inputPos, std::move(layout), m_pD2D);
  }
  m_layout = std::move(layout);
  ++m_layoutGeneration;
}

void WeaselPanel::_UpdateHideCandidates() {
  bool should_show_icon =
      (m_status.ascii_mode || !m_status.composing || !m_ctx.aux.empty());
  m_candidateCount = MIN((int)m_ctx.cinfo.candies.size(), MAX_CANDIDATES_COUNT);
  // When candidate list vanishes, release sticky top/bottom placement state.
  if (m_lastCandidateCount > 0 && m_candidateCount == 0) {
    m_sticky = false;
  }
  m_lastCandidateCount = m_candidateCount;
  // check if to hide candidates window
  // show tips status, two kind of situation: 1) only aux strings, don't care
  // icon status; 2)only icon(ascii mode switching)
  bool show_tips =
      m_in_server &&
      ((!m_ctx.aux.empty() && m_ctx.cinfo.empty() && m_ctx.preedit.empty()) ||
       (m_ctx.empty() && should_show_icon));
  // show schema menu status: schema_id == L".default"
  bool show_schema_menu = m_status.schema_id == L".default";
  bool margin_negative =
      (DPI_SCALE(m_style.margin_x) < 0 || DPI_SCALE(m_style.margin_y) < 0);
  // when to hide_cadidates?
  // 1. margin_negative, and not in show tips mode( ascii switching /
  // half-full switching / simp-trad switching / error tips), and not in
  // schema menu
  // 2. inline preedit without candidates
  bool inline_no_candidates =
      (m_style.inline_preedit && m_candidateCount == 0) && !show_tips;
  hide_candidates = inline_no_candidates ||
                    (margin_negative && !show_tips && !show_schema_menu);
}

void WeaselPanel::Refresh() {
  _Refresh(false);
}

void WeaselPanel::_Refresh(bool skin_ready) {
  if (!m_hWnd || IsLoaderLockHeld())
    return;
  if (_NeedsUiMarshal()) {
    ::PostMessage(m_hWnd, WM_WEASEL_REFRESH, 0, 0);
    return;
  }
  if (m_in_refresh)
    return;
  struct RefreshScope {
    bool& flag;
    RefreshScope(bool& f) : flag(f) { flag = true; }
    ~RefreshScope() { flag = false; }
  } refresh_scope(m_in_refresh);
  if (m_gdi_fallback) {
    _UpdateHideCandidates();
    _RefreshGdiFallback();
    _UpdateIdleTimer();
    return;
  }
  if (!m_pD2D)
    m_pD2D = std::make_shared<D2D>(m_style);
  m_pD2D->AttachWindow(m_hWnd);
  if (!m_style.font_face.empty() &&
      (m_ostyle != m_style || !m_pD2D->pTextFormat))
    m_pD2D->InitDirectWriteResources();
  m_ostyle = m_style;
  _UpdateHideCandidates();
  auto hr = m_pD2D->direct3dDevice
                ? m_pD2D->direct3dDevice->GetDeviceRemovedReason()
                : DXGI_ERROR_DEVICE_REMOVED;
  if (hr != S_OK) {
    DEBUG << "Device removed detected: " << HRESULTToString(hr);
    m_nova.DisableSkin();
    DeviceResources::Get().Reset();
    if (m_pD2D->swapChain)  // only reinit window resources if attached
      m_pD2D->InitDirect2D();
  }
  if (!m_pD2D->IsReady()) {
    _EnterGdiFallback();
    _RefreshGdiFallback();
    _UpdateIdleTimer();
    return;
  }
  // Expire even if a busy message queue delayed WM_TIMER.
  if (m_skinDeadline)
    _UpdateSkinGap();
  if (_NovaWanted()) {
    _RefreshNova(skin_ready);
    _UpdateSkinGap();
    // Loading artwork is not user activity. Keep the current idle deadline.
    if (!skin_ready)
      _UpdateIdleTimer();
    return;
  }
  m_nova_active = false;
  _ClearNovaInputMask();
  m_nova_anchored = false;
  m_nova_hover = m_nova_pressed = -1;
  if (!m_preview_mode && m_ctx.nova.on && m_status.composing &&
      m_ctx.aux.empty())
    m_nova.ClearContent(_NovaStyle());
  else
    m_nova.Reset();
  _UpdateSkinGap();
  _CreateLayout();
  m_layout->DoLayout();
  bool resized = false;
  if (hide_candidates && m_style.inline_preedit && !m_preview_mode) {
    // Nothing is drawn (inline preedit, no candidates yet, e.g. after the
    // first letter). Keep the window at 1x1 so an old frame of the panel
    // cannot show through as a small dark blob.
    resized = _ResizeWindowTo(CSize(1, 1));
  } else {
    resized = _ResizeWindow();
  }
  if (!resized)
    return;
  if (m_preview_mode) {
    if (!m_preview_positioned && !m_preview_detached)
      RepositionPreview();
  } else {
    _Reposition();
  }
  _UpdateIdleTimer();
  RedrawWindow();
}

bool WeaselPanel::_NovaWanted() const {
  return !m_preview_mode && m_ctx.nova.on && m_status.composing &&
         m_ctx.aux.empty() && (!m_ctx.preedit.empty() || !m_ctx.cinfo.empty());
}

NovaRenderer::Style WeaselPanel::_NovaStyle() const {
  NovaRenderer::Style st;
  st.face = m_style.font_face;
  const int point = m_style.font_point > 0 ? m_style.font_point : 15;
  st.font_size = point * 96.0 / 72.0;
  st.linear = m_style.layout_type == UIStyle::LAYOUT_HORIZONTAL ||
              m_style.layout_type == UIStyle::LAYOUT_HORIZONTAL_FULLSCREEN;
  st.show_share = false;
  st.inline_preedit = m_style.inline_preedit;
  st.theme = nova_theme::current(&st.theme_path);
  st.skin_window = m_hWnd;
  return st;
}

// HTTRANSPARENT alone cannot route clicks to another thread. Keep the DComp
// visual, but give Windows a layered hit surface with zero alpha outside the
// original panel. The minimum nonzero alpha makes all native pixels hittable.
bool WeaselPanel::_SetNovaInputMask(const CSize& size, const RECT& content) {
  if (size.cx <= 0 || size.cy <= 0 || size.cx > 4194304 / size.cy ||
      content.left < 0 || content.top < 0 || content.right > size.cx ||
      content.bottom > size.cy || IsRectEmpty(&content))
    return false;
  if (m_nova_mask_size.cx == size.cx && m_nova_mask_size.cy == size.cy &&
      EqualRect(&m_nova_mask_content, &content))
    return true;

  HDC dc = CreateCompatibleDC(nullptr);
  if (!dc)
    return false;
  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = size.cx;
  info.bmiHeader.biHeight = -size.cy;
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  void* bits = nullptr;
  HBITMAP mask = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
  HGDIOBJ old = mask ? SelectObject(dc, mask) : nullptr;
  bool ok = false;
  if (old) {
    auto pixels = static_cast<DWORD*>(bits);
    std::fill_n(pixels, size.cx * size.cy, 0u);
    for (int y = content.top; y < content.bottom; ++y)
      std::fill_n(pixels + y * size.cx + content.left,
                  content.right - content.left, 0x01000000u);
    const auto ex = GetWindowLongPtr(m_hWnd, GWL_EXSTYLE);
    if ((ex & WS_EX_LAYERED) ||
        SetWindowLongPtr(m_hWnd, GWL_EXSTYLE, ex | WS_EX_LAYERED)) {
      POINT origin{};
      SIZE extent = size;
      BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
      ok = !!UpdateLayeredWindow(m_hWnd, nullptr, nullptr, &extent, dc, &origin,
                                 0, &blend, ULW_ALPHA);
      m_nova_mask_size = size;
      m_nova_mask_content = content;
    }
    SelectObject(dc, old);
  }
  DeleteDC(dc);
  if (mask)
    DeleteObject(mask);
  return ok;
}

void WeaselPanel::_ClearNovaInputMask() {
  if (!m_nova_mask_size.cx)
    return;
  const auto ex = GetWindowLongPtr(m_hWnd, GWL_EXSTYLE);
  SetWindowLongPtr(m_hWnd, GWL_EXSTYLE, ex & ~WS_EX_LAYERED);
  m_nova_mask_size = {};
}

void WeaselPanel::_RefreshNova(bool skin_ready) {
  // A TSF host can supply virtualized caret coordinates, whereas a posted
  // message runs in the popup's per-monitor context. Keep the anchor's units
  // for the entire composition, including redraws and recovery messages.
  const auto caller = ThreadDpiAwarenessScope::Current();
  if (!m_nova_anchored && !skin_ready)
    m_nova_anchor_dpi = caller;
  ThreadDpiAwarenessScope dpi(caller == m_nova_anchor_dpi ? nullptr
                                                          : m_nova_anchor_dpi);
  RECT work{0, 0, 1920, 1080};
  if (HMONITOR mon = MonitorFromRect(&m_inputPos, MONITOR_DEFAULTTONEAREST)) {
    // 多显示器混合 DPI（如主屏 100% + 副屏 200%）：先按目标屏幕有效 DPI
    // 更新缩放比， 再计算布局与窗口尺寸，避免跨屏首帧拿旧屏幕 DPI
    // 算错大小与位置（rime/weasel#28、#1966）。
    m_pD2D->UpdateDpiForMonitor(mon);
    MONITORINFO info;
    info.cbSize = sizeof(MONITORINFO);
    if (GetMonitorInfo(mon, &info))
      work = info.rcWork;
  }
  const double scale = m_pD2D->m_dpiScaleLayout;
  const NovaRenderer::Style style = _NovaStyle();
  if (!m_nova_anchored) {
    // Same placement rules as the Mac panel: the tree's left edge sits at the
    // start of the text; it goes above the caret when the caret is in the
    // lower third of the screen or the full tree does not fit below.
    const int margin = (int)std::ceil(8 * scale);
    const int min_width = (int)std::ceil(480 * scale);
    int start =
        m_inputPos.left - (int)std::ceil(NovaRenderer::Edge(style) * scale);
    m_nova_left =
        (std::max<int>)(work.left + margin,
                        (std::min<int>)(start,
                                        work.right - min_width - margin));
    m_nova_max_width = (work.right - margin - m_nova_left) / scale;
    const int below = m_inputPos.bottom - 4;
    const bool lower_part =
        (work.bottom - m_inputPos.bottom) < (work.bottom - work.top) / 3;
    const bool fits_below =
        below + (int)std::ceil(NovaRenderer::FullHeight(style) * scale) <=
        work.bottom;
    m_nova_upward = lower_part || !fits_below;
    // Some apps report an empty caret rect first: do not lock the position.
    const bool have_pos = !(m_inputPos.left == 0 && m_inputPos.top == 0 &&
                            m_inputPos.right == 0 && m_inputPos.bottom <= 6);
    m_nova_anchored = have_pos;
  }
  m_nova_active = true;
  if (!skin_ready)
    m_nova_hover = -1;
  m_nova_pressed = -1;
  IDWriteFactory* dwrite = m_pD2D->m_pWriteFactory.Get();
  const bool shown =
      m_nova.Build(dwrite, m_ctx, style, m_nova_max_width, m_nova_upward);
  // Anchor the original content first. Only decorative margins can be
  // clipped at the work area, even when the tree opens above the caret.
  CSize size(1, 1);
  if (shown) {
    size.cx =
        (std::max<int>)(1, (int)std::ceil(m_nova.content_width() * scale));
    size.cy =
        (std::max<int>)(1, (int)std::ceil(m_nova.content_height() * scale));
  }
  int x = m_nova_left;
  int y = m_nova_upward ? m_inputPos.top - 2 - size.cy : m_inputPos.bottom - 4;
  if (y + size.cy > work.bottom)
    y = work.bottom - size.cy;
  if (y < work.top)
    y = work.top;
  bool expanded = false;
  if (m_nova.has_skin() &&
      ThreadDpiAwarenessScope::UsesPhysicalPixels(m_nova_anchor_dpi)) {
    m_nova.FitMargins((x - work.left) / scale, (y - work.top) / scale,
                      (work.right - x - size.cx) / scale,
                      (work.bottom - y - size.cy) / scale, scale);
    const int dx = int(std::round(m_nova.content_left() * scale));
    const int dy = int(std::round(m_nova.content_top() * scale));
    const CSize outer(int(std::ceil(m_nova.width() * scale)),
                      int(std::ceil(m_nova.height() * scale)));
    if (outer != size &&
        _SetNovaInputMask(outer, {dx, dy, dx + size.cx, dy + size.cy})) {
      expanded = true;
      x -= dx;
      y -= dy;
      size = outer;
    }
  }
  if (!expanded) {
    // Virtualized coordinates or a failed hit surface must never leave an
    // enlarged input rectangle over the editor.
    _ClearNovaInputMask();
    if (m_nova.has_skin())
      m_nova.FitMargins(0, 0, 0, 0);
  }
  if (!_ResizeWindowTo(size))
    return;
  SetWindowPos(m_hWnd, HWND_TOPMOST, x, y, 0, 0,
               SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOREDRAW);
  RedrawWindow();
}

void WeaselPanel::_NovaPerform(int hit_index) {
  NovaUIHit hit;
  if (!m_novaCallback || !m_nova.GetHit(hit_index, &hit))
    return;
  switch (hit.action) {
    case NOVA_ACTION_SELECT:
      m_novaCallback(NOVA_ACT_SELECT, hit.value);
      break;
    case NOVA_ACTION_PIN:
      m_novaCallback(NOVA_ACT_PIN, hit.value);
      break;
    case NOVA_ACTION_FOCUS: {
      // click on a word block: cursor goes to the end of that block
      int end = m_nova.BlockEnd(hit.value);
      if (end >= 0)
        m_novaCallback(NOVA_ACT_CURSOR, end);
      break;
    }
    case NOVA_ACTION_LETTER:
      // 全拼：按拼音字母放光标，可以落在音节中间
      m_novaCallback(NOVA_ACT_LETTER, hit.value);
      break;
    default:
      m_novaCallback(NOVA_ACT_CURSOR, hit.value);
      break;
  }
}

void WeaselPanel::RepositionPreview() {
  if (!m_hWnd || !m_preview_mode || m_preview_detached || !m_parent ||
      !m_layout)
    return;
  RECT parent_rect{};
  if (!GetWindowRect(m_parent, &parent_rect))
    return;
  const int width = m_layout->GetContentSize().cx;
  const int height = m_layout->GetContentSize().cy;
  const int x =
      parent_rect.left + (parent_rect.right - parent_rect.left - width) / 2;
  const int y = parent_rect.top - height;
  SetWindowPos(m_hWnd, HWND_TOP, x, y, 0, 0,
               SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
  m_preview_positioned = true;
}

BOOL WeaselPanel::Create(HWND parent, bool preview_mode) {
  if (IsLoaderLockHeld())
    return FALSE;
  D2D::ReleaseDeferred();
  if (m_hWnd)
    return !!m_hWnd;
  m_parent = parent;
  m_preview_mode = preview_mode;
  m_preview_positioned = false;
  m_preview_detached = false;
  m_hoverIndex = -1;
  POINT cursor_pos = {0, 0};
  if (::GetCursorPos(&cursor_pos)) {
    m_lastCursorPos = CPoint(cursor_pos.x, cursor_pos.y);
  } else {
    m_lastCursorPos = CPoint(-1, -1);
  }
  HINSTANCE hInstance = GetModuleHandle(nullptr);
  WNDCLASS wc = {};
  wc.lpfnWndProc = WeaselPanel::WindowProc;
  wc.hInstance = hInstance;
  wc.hCursor = LoadCursor(NULL, IDC_ARROW);
  wc.lpszClassName = L"WeaselPanel";
  ATOM atom = RegisterClass(&wc);
  if (!atom && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
    nova_diag::LogIfChanged(
        "panel.RegisterClass",
        nova_diag::Format("failed err=%lu", GetLastError()));
    return FALSE;
  }
  m_parent_hwnd = parent;
  m_gdi_fallback = FAILED(DeviceResources::Get().EnsureInitialized());
  if (m_gdi_fallback) {
    nova_diag::LogIfChanged(
        "panel.GdiFallback", "enabled",
        "D2D/DComp unavailable at Create; using GDI fallback candidate bar");
  }
  ThreadDpiAwarenessScope dpi_scope;
  const DWORD ex_style = WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE |
                         (m_preview_mode ? 0 : WS_EX_TOPMOST) |
                         (m_gdi_fallback ? 0 : WS_EX_NOREDIRECTIONBITMAP);
  m_hWnd = CreateWindowEx(
      ex_style, L"WeaselPanel", L"WeaselPanel", WS_POPUP | WS_CLIPSIBLINGS,
      CW_USEDEFAULT, CW_USEDEFAULT, 10, 10, parent, nullptr, hInstance, this);
  // 诊断：每个进程第一次建窗记一行，之后只有成败变化才记。
  nova_diag::LogIfChanged(
      "panel.Create",
      m_hWnd
          ? std::string("ok")
          : nova_diag::Format("CreateWindowEx failed err=%lu", GetLastError()),
      nova_diag::Format("hwnd=0x%p parent=0x%p preview=%d gdi=%d", m_hWnd,
                        parent, preview_mode ? 1 : 0, m_gdi_fallback ? 1 : 0));
  if (m_hWnd && !m_gdi_fallback) {
    if (!m_pD2D) {
      DEBUG << "m_style.font_face: " << m_style.font_face;
      m_pD2D = std::make_shared<D2D>(m_style);
    }
    m_pD2D->AttachWindow(m_hWnd);
    if (!m_pD2D->IsReady()) {
      _EnterGdiFallback();
    } else if (!m_style.font_face.empty()) {
      m_pD2D->InitDirectWriteResources();
    }
    m_ostyle = m_style;
  }
  return !!m_hWnd;
}

void WeaselPanel::_UpdateOffsetY(CRect& arc, CRect& prc) {
  if (m_istorepos) {
    std::vector<CRect> rects(m_candidateCount);
    std::vector<int> btmys(m_candidateCount);
    for (int i = 0; i < m_candidateCount && i < MAX_CANDIDATES_COUNT; ++i) {
      rects[i] = m_layout->GetCandidateRect(i);
      btmys[i] = rects[i].bottom;
    }
    m_offsety_preedit = m_candidateCount && !m_layout->IsInlinePreedit() &&
                                !m_ctx.preedit.str.empty()
                            ? rects.back().bottom - prc.bottom
                            : 0;
    m_offsety_aux = m_candidateCount && !m_ctx.aux.str.empty()
                        ? rects.back().bottom - arc.bottom
                        : 0;
    int base_gap =
        !m_ctx.aux.str.empty()
            ? arc.Height() + DPI_SCALE(m_style.spacing)
            : (!m_layout->IsInlinePreedit() && !m_ctx.preedit.str.empty()
                   ? prc.Height() + DPI_SCALE(m_style.spacing)
                   : 0);
    for (int i = 0; i < m_candidateCount && i < MAX_CANDIDATES_COUNT; ++i) {
      m_offsetys[i] = i == 0 ? btmys.back() - base_gap - rects[i].bottom
                             : rects[i - 1].top + m_offsetys[i - 1] -
                                   DPI_SCALE(m_style.candidate_spacing) -
                                   rects[i].bottom;
    }
  }
}

bool WeaselPanel::_EnterGdiFallback() {
  _ClearNovaInputMask();
  m_gdi_fallback = true;
  _EndSkinGap();
  m_nova.Reset();
  m_nova_active = false;
  m_nova_anchored = false;
  nova_diag::LogIfChanged(
      "panel.GdiFallback", "enabled",
      "D2D/DComp unavailable; using GDI fallback candidate bar");
  if (!m_hWnd)
    return false;
  const LONG_PTR ex = ::GetWindowLongPtr(m_hWnd, GWL_EXSTYLE);
  if ((ex & WS_EX_NOREDIRECTIONBITMAP) == 0)
    return true;
  // Windows does not allow clearing WS_EX_NOREDIRECTIONBITMAP in place;
  // recreate the popup without it so GDI BeginPaint/BitBlt becomes visible.
  const bool was_visible = ::IsWindowVisible(m_hWnd) != FALSE;
  if (m_pD2D)
    m_pD2D->ReleaseWindowResources();
  ::DestroyWindow(m_hWnd);
  m_hWnd = nullptr;
  ThreadDpiAwarenessScope dpi_scope;
  const DWORD new_ex = WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE |
                       (m_preview_mode ? 0 : WS_EX_TOPMOST);
  m_hWnd = CreateWindowEx(new_ex, L"WeaselPanel", L"WeaselPanel",
                          WS_POPUP | WS_CLIPSIBLINGS, CW_USEDEFAULT,
                          CW_USEDEFAULT, 10, 10, m_parent_hwnd, nullptr,
                          GetModuleHandle(nullptr), this);
  if (m_hWnd && was_visible)
    ::ShowWindow(m_hWnd, SW_SHOWNA);
  return !!m_hWnd;
}

namespace {
UINT GetGdiFallbackDpi(const RECT& input_pos, HWND hwnd) {
  HMONITOR mon = MonitorFromRect(&input_pos, MONITOR_DEFAULTTONEAREST);
  if (!mon && hwnd)
    mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
  UINT dx = 96, dy = 96;
  if (mon &&
      SUCCEEDED(
          nova_win::GetDpiForMonitorCompat(mon, MDT_EFFECTIVE_DPI, &dx, &dy)) &&
      dy > 0) {
    return dy;
  }
  return 96;
}

HFONT CreateGdiFallbackFont(UINT dpi, int font_point) {
  const int pt = font_point > 0 ? font_point : 13;
  LOGFONTW lf = {};
  lf.lfHeight = -MulDiv(pt, static_cast<int>(dpi), 72);
  lf.lfWeight = FW_NORMAL;
  lf.lfQuality = CLEARTYPE_QUALITY;
  wcscpy_s(lf.lfFaceName, L"Microsoft YaHei UI");
  return ::CreateFontIndirectW(&lf);
}

std::wstring BuildGdiPreeditLine(const Context& ctx, const UIStyle& style) {
  std::wstring line;
  if (!style.inline_preedit && !ctx.preedit.str.empty())
    line = ctx.preedit.str;
  if (!ctx.aux.str.empty()) {
    if (!line.empty())
      line += L"  ";
    line += ctx.aux.str;
  }
  return line;
}

std::wstring FormatGdiCandidate(const CandidateInfo& cinfo, size_t idx) {
  std::wstring label;
  if (idx < cinfo.labels.size() && !cinfo.labels[idx].str.empty()) {
    label = cinfo.labels[idx].str;
  } else {
    label = std::to_wstring(idx + 1) + L".";
  }
  std::wstring out = label + L" " + cinfo.candies[idx].str;
  if (idx < cinfo.comments.size() && !cinfo.comments[idx].str.empty()) {
    out += L" " + cinfo.comments[idx].str;
  }
  return out;
}
}  // namespace

void WeaselPanel::_RefreshGdiFallback() {
  if (!m_hWnd || IsLoaderLockHeld())
    return;
  const std::wstring preedit = BuildGdiPreeditLine(m_ctx, m_style);
  const size_t cand_count = hide_candidates
                                ? 0
                                : (std::min<size_t>)(m_ctx.cinfo.candies.size(),
                                                     MAX_CANDIDATES_COUNT);
  if (preedit.empty() && cand_count == 0) {
    m_gdi_cand_rects.clear();
    ::SetWindowPos(m_hWnd, nullptr, 0, 0, 1, 1,
                   SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOZORDER | SWP_NOREDRAW);
    m_lastWindowWidth = 1;
    m_lastWindowHeight = 1;
    return;
  }

  const UINT dpi = GetGdiFallbackDpi(m_inputPos, m_hWnd);
  auto px = [dpi](int d) { return MulDiv(d, static_cast<int>(dpi), 96); };
  HFONT font = CreateGdiFallbackFont(dpi, m_style.font_point);
  HDC hdc = ::GetDC(m_hWnd);
  HGDIOBJ old_font = font ? ::SelectObject(hdc, font) : nullptr;

  TEXTMETRICW tm = {};
  ::GetTextMetricsW(hdc, &tm);
  const int line_h = (std::max<int>)(tm.tmHeight + px(4), px(22));
  const int pad_x = px(10);
  const int pad_y = px(7);
  const int row_gap = px(4);
  const int item_pad_x = px(6);
  const int item_gap = px(6);

  int content_w = 0;
  int content_h = pad_y * 2;
  if (!preedit.empty()) {
    SIZE sz = {};
    ::GetTextExtentPoint32W(hdc, preedit.c_str(),
                            static_cast<int>(preedit.size()), &sz);
    content_w = (std::max<int>)(content_w, sz.cx);
    content_h += line_h;
  }
  if (cand_count > 0) {
    if (!preedit.empty())
      content_h += row_gap;
    int cand_w = 0;
    for (size_t i = 0; i < cand_count; ++i) {
      const std::wstring item = FormatGdiCandidate(m_ctx.cinfo, i);
      SIZE sz = {};
      ::GetTextExtentPoint32W(hdc, item.c_str(), static_cast<int>(item.size()),
                              &sz);
      if (i > 0)
        cand_w += item_gap;
      cand_w += sz.cx + item_pad_x * 2;
    }
    content_w = (std::max<int>)(content_w, cand_w);
    content_h += line_h;
  }

  if (old_font)
    ::SelectObject(hdc, old_font);
  ::ReleaseDC(m_hWnd, hdc);
  if (font)
    ::DeleteObject(font);

  RECT work = {0, 0, 1920, 1080};
  if (HMONITOR mon = MonitorFromRect(&m_inputPos, MONITOR_DEFAULTTONEAREST)) {
    MONITORINFO mi = {sizeof(mi)};
    if (GetMonitorInfoW(mon, &mi))
      work = mi.rcWork;
  }
  const int max_w = (std::max<int>)(px(240), (work.right - work.left) - px(16));
  const int win_w =
      (std::min<int>)(max_w, (std::max<int>)(px(64), content_w + pad_x * 2));
  const int win_h = (std::max<int>)(px(28), content_h);

  int x = m_inputPos.left;
  int y = m_inputPos.bottom + px(4);
  if (y + win_h > work.bottom)
    y = m_inputPos.top - win_h - px(4);
  x = (std::max<int>)(work.left + px(4),
                      (std::min<int>)(x, work.right - win_w - px(4)));
  y = (std::max<int>)(work.top + px(4),
                      (std::min<int>)(y, work.bottom - win_h - px(4)));

  ::SetWindowPos(m_hWnd, m_preview_mode ? nullptr : HWND_TOPMOST, x, y, win_w,
                 win_h, SWP_NOACTIVATE | (m_preview_mode ? SWP_NOZORDER : 0));
  m_lastWindowWidth = win_w;
  m_lastWindowHeight = win_h;
  ::InvalidateRect(m_hWnd, nullptr, FALSE);
}

void WeaselPanel::_PaintGdiFallback() {
  PAINTSTRUCT ps = {};
  HDC hdc = ::BeginPaint(m_hWnd, &ps);
  if (!hdc)
    return;
  RECT rc = {};
  ::GetClientRect(m_hWnd, &rc);
  const int w = rc.right - rc.left;
  const int h = rc.bottom - rc.top;
  if (w <= 0 || h <= 0) {
    ::EndPaint(m_hWnd, &ps);
    return;
  }

  HDC mem = ::CreateCompatibleDC(hdc);
  HBITMAP bmp = ::CreateCompatibleBitmap(hdc, w, h);
  HGDIOBJ old_bmp = ::SelectObject(mem, bmp);

  const UINT dpi = GetGdiFallbackDpi(m_inputPos, m_hWnd);
  auto px = [dpi](int d) { return MulDiv(d, static_cast<int>(dpi), 96); };
  HFONT font = CreateGdiFallbackFont(dpi, m_style.font_point);
  HGDIOBJ old_font = font ? ::SelectObject(mem, font) : nullptr;

  HBRUSH bg_brush = ::CreateSolidBrush(RGB(0xFF, 0xFF, 0xFF));
  HBRUSH border_brush = ::CreateSolidBrush(RGB(0xCB, 0xD5, 0xE1));
  HBRUSH hl_brush = ::CreateSolidBrush(RGB(0x25, 0x63, 0xEB));
  ::FillRect(mem, &rc, bg_brush);
  ::FrameRect(mem, &rc, border_brush);
  ::SetBkMode(mem, TRANSPARENT);

  TEXTMETRICW tm = {};
  ::GetTextMetricsW(mem, &tm);
  const int line_h = (std::max<int>)(tm.tmHeight + px(4), px(22));
  const int pad_x = px(10);
  const int pad_y = px(7);
  const int row_gap = px(4);
  const int item_pad_x = px(6);
  const int item_gap = px(6);

  int y = pad_y;
  const std::wstring preedit = BuildGdiPreeditLine(m_ctx, m_style);
  if (!preedit.empty()) {
    RECT pr = {pad_x, y, w - pad_x, y + line_h};
    ::SetTextColor(mem, RGB(0x0F, 0x17, 0x2A));
    ::DrawTextW(
        mem, preedit.c_str(), static_cast<int>(preedit.size()), &pr,
        DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    y += line_h + row_gap;
  }

  m_gdi_cand_rects.clear();
  const size_t cand_count = hide_candidates
                                ? 0
                                : (std::min<size_t>)(m_ctx.cinfo.candies.size(),
                                                     MAX_CANDIDATES_COUNT);
  int x = pad_x;
  for (size_t i = 0; i < cand_count && x < w - pad_x; ++i) {
    const std::wstring item = FormatGdiCandidate(m_ctx.cinfo, i);
    SIZE sz = {};
    ::GetTextExtentPoint32W(mem, item.c_str(), static_cast<int>(item.size()),
                            &sz);
    const int item_w = sz.cx + item_pad_x * 2;
    RECT ir = {x, y, (std::min<int>)(x + item_w, w - pad_x), y + line_h};
    m_gdi_cand_rects.push_back(ir);
    const bool is_hl = static_cast<int>(i) == m_ctx.cinfo.highlighted;
    if (is_hl) {
      ::FillRect(mem, &ir, hl_brush);
      ::SetTextColor(mem, RGB(0xFF, 0xFF, 0xFF));
    } else {
      ::SetTextColor(mem, RGB(0x0F, 0x17, 0x2A));
    }
    RECT tr = {ir.left + item_pad_x, ir.top, ir.right - item_pad_x, ir.bottom};
    ::DrawTextW(
        mem, item.c_str(), static_cast<int>(item.size()), &tr,
        DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    x = ir.right + item_gap;
  }

  ::BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);

  ::DeleteObject(bg_brush);
  ::DeleteObject(border_brush);
  ::DeleteObject(hl_brush);
  if (old_font)
    ::SelectObject(mem, old_font);
  if (font)
    ::DeleteObject(font);
  ::SelectObject(mem, old_bmp);
  ::DeleteObject(bmp);
  ::DeleteDC(mem);
  ::EndPaint(m_hWnd, &ps);
}

void WeaselPanel::DoPaint() {
  if (IsLoaderLockHeld() || !m_pD2D || (!m_layout && !m_nova_active))
    return;
  if (!m_pD2D->IsReady()) {
    m_pD2D->InitDirect2D();
    if (!m_pD2D->IsReady())
      return;
  }
  auto disable_skin = [this] {
    if (!m_nova.has_skin())
      return;
    // Release the component's target bitmaps before device recovery and
    // remove decorative margins during the next refresh.
    m_nova.DisableSkin();
    if (!m_refreshPending)
      m_refreshPending = !!PostMessage(m_hWnd, WM_WEASEL_REFRESH, 0, 0);
  };
  auto hr = m_pD2D->direct3dDevice
                ? m_pD2D->direct3dDevice->GetDeviceRemovedReason()
                : DXGI_ERROR_DEVICE_REMOVED;
  if (FAILED(hr)) {
    DEBUG << HRESULTToString(hr);
    disable_skin();
    DeviceResources::Get().Reset();
    m_pD2D->InitDirect2D();
    if (!m_pD2D->IsReady())
      return;
  }
  bool skin_ok = true;
  m_pD2D->dc->BeginDraw();
  m_pD2D->dc->Clear(D2D1::ColorF({0.0f, 0.0f, 0.0f, 0.0f}));
  if (m_nova_active) {
    skin_ok =
        m_nova.Paint(m_pD2D->dc.Get(), m_pD2D->m_dpiScaleLayout, m_nova_hover);
  } else if (!hide_candidates) {
    const bool should_draw_background =
        ((!m_ctx.empty() && !m_style.inline_preedit) ||
         (m_style.inline_preedit && (m_candidateCount || !m_ctx.aux.empty())));
    if (should_draw_background) {
      CRect& rc = m_layout->GetContentRect();
      IsToRoundStruct roundInfo;
      _HighlightRect(rc, DPI_SCALE(m_style.round_corner_ex),
                     DPI_SCALE(m_style.border), m_style.back_color,
                     m_style.shadow_color, m_style.border_color, roundInfo);
    }
    CRect& prc = m_layout->GetPreeditRect();
    CRect& arc = m_layout->GetAuxiliaryRect();
    // if vertical auto reverse triggered
    _UpdateOffsetY(arc, prc);
    if (!m_layout->IsInlinePreedit() && !m_ctx.preedit.empty()) {
      _DrawPreedit(m_ctx.preedit, true);
    }
    if (!m_ctx.aux.empty()) {
      _DrawPreedit(m_ctx.aux, false);
    }
    if (m_candidateCount) {
      _DrawCandidates();
    }
    if (m_layout->ShouldDisplayStatusIcon()) {
      ComPtr<ID2D1Bitmap1> pBitmap;
#define LOADICON(x, icon, id) LoadIconIfNeed(m_##x, m_style.##x, icon, id)
      LOADICON(current_ascii_icon, m_iconAlpha, IDI_EN);
      LOADICON(current_zhung_icon, m_iconEnabled, IDI_ZH);
      LOADICON(current_full_icon, m_iconFull, IDI_FULL_SHAPE);
      LOADICON(current_half_icon, m_iconHalf, IDI_HALF_SHAPE);
#undef LOADICON

      HICON& ico =
          m_status.disabled ? m_iconDisabled
          : m_status.ascii_mode
              ? m_iconAlpha
              : (m_status.type == SCHEMA
                     ? m_iconEnabled
                     : (m_status.full_shape ? m_iconFull : m_iconHalf));
      HRESULT hrIcon = m_pD2D->GetCachedBmpFromIcon(ico, pBitmap);
      // Draw the bitmap
      if (SUCCEEDED(hrIcon) && pBitmap) {
        auto iconRect = m_layout->GetStatusIconRect();
        if (m_istorepos)
          iconRect.OffsetRect(0, m_offsety_preedit);
        D2D1_RECT_F iconRectf = D2D1::RectF(iconRect.left, iconRect.top,
                                            iconRect.right, iconRect.bottom);
        m_pD2D->dc->DrawBitmap(pBitmap.Get(), iconRectf);
      }
    }
  }

  auto hrEnd = m_pD2D->dc->EndDraw();
  if (!skin_ok || FAILED(hrEnd))
    disable_skin();
  if (FAILED(hrEnd)) {
    DEBUG << "EndDraw failed: " << HRESULTToString(hrEnd);
    DeviceResources::Get().Reset();
    m_pD2D->InitDirect2D();
    if (m_pD2D->IsReady() && m_paintRecoveryCount < 1) {
      ++m_paintRecoveryCount;
      RedrawWindow();
    }
    return;
  }
  // Use Present(0, 0) instead of VSync Present(1, 0): DComp flip-sequential
  // already synchronizes with DWM without stalling host/game UI threads (#1688,
  // #1500).
  HRESULT hrPresent = m_pD2D->swapChain->Present(0, 0);
  if (FAILED(hrPresent)) {
    DEBUG << "Present failed: " << HRESULTToString(hrPresent);
    disable_skin();
    DeviceResources::Get().Reset();
    m_pD2D->InitDirect2D();
    if (m_pD2D->IsReady() && m_paintRecoveryCount < 1) {
      ++m_paintRecoveryCount;
      RedrawWindow();
    }
    return;
  }
  m_paintRecoveryCount = 0;
}

bool WeaselPanel::_DrawPreedit(const Text& text, bool isPreedit) {
  bool drawn = false;
  wstring const& t = text.str;
  PtTextFormat& pTextFormat = m_pD2D->pPreeditFormat;

  if (!t.empty()) {
    const TextRange& range = m_layout->GetPreeditRange();
    const size_t len = t.length();
    const size_t rstart = (std::min<size_t>)(range.start, len);
    const size_t rend = (std::min<size_t>)(range.end, len);
    if (rstart < rend) {
      auto before_str = t.substr(0, rstart);
      auto hilited_str = t.substr(rstart, rend - rstart);
      auto after_str = t.substr(rend);

      // Use precomputed rectangles - make copies when we need to modify them
      CRect rc_before = isPreedit ? m_layout->GetPreeditBeforeRect()
                                  : m_layout->GetAuxBeforeRect();
      CRect rc_hi = isPreedit ? m_layout->GetPreeditHiliteRect()
                              : m_layout->GetAuxHiliteRect();
      CRect rc_after = isPreedit ? m_layout->GetPreeditAfterRect()
                                 : m_layout->GetAuxAfterRect();

      // Apply m_istorepos offset if needed
      if (m_istorepos) {
        int offsetY = isPreedit ? m_offsety_preedit : m_offsety_aux;
        rc_before.OffsetRect(0, offsetY);
        rc_hi.OffsetRect(0, offsetY);
        rc_after.OffsetRect(0, offsetY);
      }

      // Use DPI_SCALE macro for consistency with other code
      auto padx = DPI_SCALE(m_style.hilite_padding_x);
      auto pady = DPI_SCALE(m_style.hilite_padding_y);

      if (range.start > 0 && !rc_before.IsRectNull()) {
        _TextOut(rc_before, before_str, before_str.length(), m_style.text_color,
                 pTextFormat);
      }
      if (!rc_hi.IsRectNull()) {
        // zzz[yyy]
        CRect rc_hib = rc_hi;
        rc_hib.InflateRect(padx, pady);
        const IsToRoundStruct& roundInfo = m_layout->GetTextRoundInfo();
        _HighlightRect(rc_hib, DPI_SCALE(m_style.round_corner),
                       DPI_SCALE(m_style.border), m_style.hilited_back_color,
                       m_style.hilited_shadow_color, 0, roundInfo);
        _TextOut(rc_hi, hilited_str, hilited_str.length(),
                 m_style.hilited_text_color, pTextFormat);
      }
      if (range.end < static_cast<int>(t.length()) && !rc_after.IsRectNull()) {
        // zzz[yyy]xxx
        _TextOut(rc_after, after_str, after_str.length(), m_style.text_color,
                 pTextFormat);
      }
    } else {
      // No highlighted text, use the base rectangle from layout
      CRect rcText =
          isPreedit ? m_layout->GetPreeditRect() : m_layout->GetAuxiliaryRect();

      // Apply m_istorepos offset if needed
      if (m_istorepos) {
        int offsetY = isPreedit ? m_offsety_preedit : m_offsety_aux;
        rcText.OffsetRect(0, offsetY);
      }

      _TextOut(rcText, t.c_str(), t.length(), m_style.text_color, pTextFormat);
    }
    if (m_candidateCount && !m_style.inline_preedit &&
        COLORNOTTRANSPARENT(m_style.prevpage_color) &&
        COLORNOTTRANSPARENT(m_style.nextpage_color)) {
      const std::wstring pre = L"<";
      const std::wstring next = L">";
      CRect prc = m_layout->GetPrepageRect();
      if (m_istorepos)
        prc.OffsetRect(0, m_offsety_preedit);
      // clickable color / disabled color
      int color =
          m_ctx.cinfo.currentPage ? m_style.prevpage_color : m_style.text_color;
      _TextOut(prc, pre.c_str(), pre.length(), color, pTextFormat);

      CRect nrc = m_layout->GetNextpageRect();
      if (m_istorepos)
        nrc.OffsetRect(0, m_offsety_preedit);
      // clickable color / disabled color
      color = m_ctx.cinfo.is_last_page ? m_style.text_color
                                       : m_style.nextpage_color;
      _TextOut(nrc, next.c_str(), next.length(), color, pTextFormat);
    }
    drawn = true;
  }
  return drawn;
}

CRect WeaselPanel::_GetInflatedCandRect(int i) {
  CRect rc;
  if (!m_layout || i < 0 || i >= m_candidateCount ||
      i >= MAX_CANDIDATES_COUNT) {
    rc.SetRectEmpty();
    return rc;
  }
  rc = m_layout->GetCandidateRect(i);
  if (m_istorepos)
    rc.OffsetRect(0, m_offsetys[i]);
  const auto padx = DPI_SCALE(m_style.hilite_padding_x);
  const auto pady = DPI_SCALE(m_style.hilite_padding_y);
  rc.InflateRect(padx, pady);
  return rc;
}

bool WeaselPanel::_DrawCandidates() {
  bool drawn = false;
  if (m_candidateCount <= 0)
    return false;
  const int highlighted = (m_ctx.cinfo.highlighted >= 0 &&
                           m_ctx.cinfo.highlighted < m_candidateCount)
                              ? m_ctx.cinfo.highlighted
                              : -1;
  const vector<Text>& candidates(m_ctx.cinfo.candies);
  const vector<Text>& comments(m_ctx.cinfo.comments);
  const vector<Text>& labels(m_ctx.cinfo.labels);
  PtTextFormat& txtFormat = m_pD2D->pTextFormat;
  PtTextFormat& labeltxtFormat = m_pD2D->pLabelFormat;
  PtTextFormat& commenttxtFormat = m_pD2D->pCommentFormat;
  auto padx = DPI_SCALE(m_style.hilite_padding_x);
  auto pady = DPI_SCALE(m_style.hilite_padding_y);
  const auto hilitefunc = [&](int i, uint32_t back_color, uint32_t shadow_color,
                              uint32_t border_color, uint32_t border = 0) {
    auto rect = _GetInflatedCandRect(i);
    const IsToRoundStruct& roundInfo = m_layout->GetRoundInfo(i);
    _HighlightRect(rect, DPI_SCALE(m_style.round_corner), DPI_SCALE(border),
                   back_color, shadow_color, border_color, roundInfo);
  };
  for (auto i = 0; i < m_candidateCount; i++) {
    if (i == m_hoverIndex)
      continue;
    bool hilited = (i == highlighted);
    int shadow_color = hilited ? m_style.hilited_candidate_shadow_color
                               : m_style.candidate_shadow_color;
    if (COLORNOTTRANSPARENT(shadow_color))
      hilitefunc(i, 0, shadow_color, 0);
    drawn = true;
  }
  if (m_hoverIndex >= 0 && m_hoverIndex < m_candidateCount) {
    hilitefunc(m_hoverIndex,
               HALF_ALPHA_COLOR(m_style.hilited_candidate_back_color),
               HALF_ALPHA_COLOR(m_style.hilited_candidate_shadow_color),
               HALF_ALPHA_COLOR(m_style.hilited_candidate_border_color));
  }
  // draw highlighted background and text
  const auto drawText = [&](int i, const vector<Text>& texts, int color,
                            PtTextFormat& textFormat, CRect rc) {
    if (i < 0 || i >= (int)texts.size())
      return;
    const auto& text = texts[i].str;
    if (COLORTRANSPARENT(color) || rc.IsRectNull() || text.empty() ||
        !textFormat.Get())
      return;
    if (m_istorepos)
      rc.OffsetRect(0, m_offsetys[i]);
    _TextOut(rc, text, text.length(), color, textFormat);
  };
  for (auto i = 0; i < m_candidateCount; i++) {
    bool hilited = (i == highlighted);
    int label_text_color =
        hilited ? m_style.hilited_label_text_color : m_style.label_text_color;
    int candidate_text_color = hilited ? m_style.hilited_candidate_text_color
                                       : m_style.candidate_text_color;
    int comment_text_color = hilited ? m_style.hilited_comment_text_color
                                     : m_style.comment_text_color;
    int back_color = hilited ? m_style.hilited_candidate_back_color
                             : m_style.candidate_back_color;
    int border_color = hilited ? m_style.hilited_candidate_border_color
                               : m_style.candidate_border_color;
    hilitefunc(i, back_color, 0, border_color, m_style.border);
    if (i >= 0 && i < (int)labels.size()) {
      auto rc = m_layout->GetCandidateLabelRect(i);
      auto label = FormatCandidateLabel(labels[i].str,
                                        m_style.label_text_format.c_str());
      if (!COLORTRANSPARENT(label_text_color) && !rc.IsRectNull() &&
          !label.empty() && labeltxtFormat.Get()) {
        if (m_istorepos)
          rc.OffsetRect(0, m_offsetys[i]);
        _TextOut(rc, label, label.length(), label_text_color, labeltxtFormat);
      }
    }
    drawText(i, candidates, candidate_text_color, txtFormat,
             m_layout->GetCandidateTextRect(i));
    drawText(i, comments, comment_text_color, commenttxtFormat,
             m_layout->GetCandidateCommentRect(i));
    drawn = true;
  }
  // draw highlight mark
  if (COLORNOTTRANSPARENT(m_style.hilited_mark_color) && highlighted >= 0) {
    CRect rc = _GetInflatedCandRect(highlighted);
    if (!m_style.mark_text.empty()) {
      int vgap =
          m_layout->mark_height ? (rc.Height() - m_layout->mark_height) / 2 : 0;
      int hgap =
          m_layout->mark_width ? (rc.Width() - m_layout->mark_width) / 2 : 0;
      CRect hlRc;
      if (m_style.layout_type == UIStyle::LAYOUT_VERTICAL_TEXT ||
          m_style.layout_type == UIStyle::LAYOUT_VERTICAL_TEXT_FULLSCREEN)
        hlRc = CRect(rc.left + hgap, rc.top + pady,
                     rc.left + hgap + m_layout->mark_width,
                     rc.top + pady + m_layout->mark_height);
      else
        hlRc = CRect(rc.left + padx, rc.top + vgap,
                     rc.left + padx + m_layout->mark_width, rc.bottom - vgap);
      _TextOut(hlRc, m_style.mark_text.c_str(), m_style.mark_text.length(),
               m_style.hilited_mark_color, txtFormat);
    } else {
      int height = MIN(rc.Height() - pady * 2,
                       rc.Height() - DPI_SCALE(m_style.round_corner) * 2);
      int width = MIN(rc.Width() - padx * 2,
                      rc.Width() - DPI_SCALE(m_style.round_corner) * 2);
      width = MIN(width, static_cast<int>(rc.Width() * 0.618));
      height = MIN(height, static_cast<int>(rc.Height() * 0.618));
      if (m_bar_scale != 1.0f) {
        width = static_cast<int>(width * m_bar_scale);
        height = static_cast<int>(height * m_bar_scale);
      }

      CRect mkrc;
      int mark_radius;
      if (m_style.layout_type == UIStyle::LAYOUT_VERTICAL_TEXT ||
          m_style.layout_type == UIStyle::LAYOUT_VERTICAL_TEXT_FULLSCREEN) {
        int x = rc.left + (rc.Width() - width) / 2;
        mkrc = CRect(x, rc.top, x + width, rc.top + m_layout->mark_height);
        mark_radius = mkrc.Height() / 2;
      } else {
        int y = rc.top + (rc.Height() - height) / 2;
        mkrc = CRect(rc.left, y, rc.left + m_layout->mark_width, y + height);
        mark_radius = mkrc.Width() / 2;
      }
      IsToRoundStruct roundInfo;
      _HighlightRect(mkrc, mark_radius, 0, m_style.hilited_mark_color, 0, 0,
                     roundInfo);
    }
  }
  return drawn;
}

void WeaselPanel::_TextOut(CRect& rc,
                           const wstring& text,
                           size_t cch,
                           uint32_t color,
                           PtTextFormat& pTextFormat) {
  if (!pTextFormat.Get() || !m_pD2D || !m_pD2D->m_pWriteFactory)
    return;
  m_pD2D->SetBrushColor(color);

  ComPtr<IDWriteTextLayout> pTextLayout;
  HRESULT hr = m_pD2D->m_pWriteFactory->CreateTextLayout(
      text.c_str(), cch, pTextFormat.Get(), rc.Width(), rc.Height(),
      reinterpret_cast<IDWriteTextLayout**>(pTextLayout.GetAddressOf()));
  if (FAILED(hr) || !pTextLayout)
    return;
  if (m_style.layout_type == UIStyle::LAYOUT_VERTICAL_TEXT ||
      m_style.layout_type == UIStyle::LAYOUT_VERTICAL_TEXT_FULLSCREEN) {
    DWRITE_FLOW_DIRECTION flow = m_style.vertical_text_left_to_right
                                     ? DWRITE_FLOW_DIRECTION_LEFT_TO_RIGHT
                                     : DWRITE_FLOW_DIRECTION_RIGHT_TO_LEFT;
    pTextLayout->SetReadingDirection(DWRITE_READING_DIRECTION_TOP_TO_BOTTOM);
    pTextLayout->SetFlowDirection(flow);
  } else {
    pTextLayout->SetReadingDirection(DWRITE_READING_DIRECTION_LEFT_TO_RIGHT);
    pTextLayout->SetFlowDirection(DWRITE_FLOW_DIRECTION_TOP_TO_BOTTOM);
  }
  float offsetx = (float)rc.left;
  float offsety = (float)rc.top;

  DWRITE_OVERHANG_METRICS omt;
  pTextLayout->GetOverhangMetrics(&omt);
  if (m_style.layout_type != UIStyle::LAYOUT_VERTICAL_TEXT &&
      m_style.layout_type != UIStyle::LAYOUT_VERTICAL_TEXT_FULLSCREEN &&
      omt.left > 0)
    offsetx += omt.left;
  if ((m_style.layout_type == UIStyle::LAYOUT_VERTICAL_TEXT ||
       m_style.layout_type == UIStyle::LAYOUT_VERTICAL_TEXT_FULLSCREEN) &&
      omt.top > 0)
    offsety += omt.top;

  m_pD2D->DrawTextLayout(pTextLayout, offsetx, offsety, color);
  // draw rectangle for debug
  // m_pD2D->dc->DrawRectangle(
  //     D2D1::RectF((float)rc.left, (float)rc.top, (float)rc.right,
  //                 (float)rc.bottom),
  //     m_pD2D->m_pBrush.Get(), 1.0f); // 1.0f is the border width
}

void WeaselPanel::_HighlightRect(const RECT& rect,
                                 float radius,
                                 uint32_t border,
                                 uint32_t back_color,
                                 uint32_t shadow_color,
                                 uint32_t border_color,
                                 const IsToRoundStruct& roundInfo) {
  if (roundInfo.Hemispherical)
    radius = DPI_SCALE(m_style.round_corner_ex) - DPI_SCALE(border) / 2.0f;
  // draw shadow
  if (COLORNOTTRANSPARENT(shadow_color) && DPI_SCALE(m_style.shadow_radius))
    m_pD2D->FillGeometry(rect, shadow_color, radius, roundInfo, true);
  // draw back color
  if (COLORNOTTRANSPARENT(back_color))
    m_pD2D->FillGeometry(rect, back_color, radius, roundInfo);
  // draw border
  if (COLORNOTTRANSPARENT(border_color) && border) {
    float hb = -(float)border / 2;
    ComPtr<ID2D1PathGeometry> pGeometry;
    HR(m_pD2D->CreateRoundedRectanglePath(rect, radius + hb, roundInfo,
                                          pGeometry));
    m_pD2D->SetBrushColor(border_color);
    m_pD2D->dc->DrawGeometry(pGeometry.Get(), m_pD2D->m_pBrush.Get(), border);
  }
}

void WeaselPanel::_Reposition(bool adj) {
  if (!m_layout || !m_hWnd || !m_pD2D || IsLoaderLockHeld())
    return;
  RECT rcWorkArea;
  memset(&rcWorkArea, 0, sizeof(rcWorkArea));
  HMONITOR hMonitor = MonitorFromRect(&m_inputPos, MONITOR_DEFAULTTONEAREST);
  if (hMonitor) {
    MONITORINFO info;
    info.cbSize = sizeof(MONITORINFO);
    if (GetMonitorInfo(hMonitor, &info)) {
      rcWorkArea = info.rcWork;
    }
    if (hMonitor != m_hMonitor) {
      m_hMonitor = hMonitor;
      m_redraw_by_monitor_change = true;
    }
  }
  CRect rcWindow;
  GetWindowRect(m_hWnd, &rcWindow);
  int width = rcWindow.Width();
  int height = rcWindow.Height();
  rcWorkArea.right -= width;
  rcWorkArea.bottom -= height;
  int x = m_inputPos.left;
  int y = m_inputPos.bottom;
  if (DPI_SCALE(m_style.shadow_radius)) {
    x -= (DPI_SCALE(m_style.shadow_offset_x) >= 0 ||
          COLORTRANSPARENT(m_style.shadow_color))
             ? m_layout->offsetX
             : (m_layout->offsetX / 2);
    if (adj)
      y -= (DPI_SCALE(m_style.shadow_offset_y) > 0 ||
            COLORTRANSPARENT(m_style.shadow_color))
               ? m_layout->offsetY
               : (m_layout->offsetY / 2);
  }
  if (m_style.layout_type == UIStyle::LAYOUT_VERTICAL_TEXT &&
      !m_style.vertical_text_left_to_right) {
    x += m_layout->offsetX - width;
    if (DPI_SCALE(m_style.shadow_offset_x) < 0)
      x += m_layout->offsetX;
  }
  if (adj)
    m_istorepos = false;
  if (x > rcWorkArea.right)
    x = rcWorkArea.right;
  if (x < rcWorkArea.left)
    x = rcWorkArea.left;
  if (y > rcWorkArea.bottom || m_sticky) {
    if (!m_sticky)
      m_sticky = true;
    y = m_inputPos.top - height - 6;
    if (DPI_SCALE(m_style.shadow_radius) &&
        DPI_SCALE(m_style.shadow_offset_y) > 0)
      y -= DPI_SCALE(m_style.shadow_offset_y);
    m_istorepos = (m_style.vertical_auto_reverse &&
                   m_style.layout_type == UIStyle::LAYOUT_VERTICAL);
    if (DPI_SCALE(m_style.shadow_radius) > 0)
      y += (DPI_SCALE(m_style.shadow_offset_y) < 0 ||
            COLORTRANSPARENT(m_style.shadow_color))
               ? m_layout->offsetY
               : (m_layout->offsetY / 2);
  }
  if (y < rcWorkArea.top)
    y = rcWorkArea.top;
  m_inputPos.bottom = y;
  SetWindowPos(m_hWnd, HWND_TOPMOST, x, y, 0, 0,
               SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOREDRAW);
}

static HBITMAP CopyDCToBitmap(HDC hDC, LPRECT lpRect) {
  if (!hDC || !lpRect || IsRectEmpty(lpRect))
    return NULL;
  int nWidth = lpRect->right - lpRect->left;
  int nHeight = lpRect->bottom - lpRect->top;
  HDC hMemDC = CreateCompatibleDC(hDC);
  if (!hMemDC)
    return NULL;
  HBITMAP hBitmap = CreateCompatibleBitmap(hDC, nWidth, nHeight);
  if (!hBitmap) {
    DeleteDC(hMemDC);
    return NULL;
  }
  HBITMAP hOldBitmap = (HBITMAP)SelectObject(hMemDC, hBitmap);
  StretchBlt(hMemDC, 0, 0, nWidth, nHeight, hDC, lpRect->left, lpRect->top,
             nWidth, nHeight, SRCCOPY);
  SelectObject(hMemDC, hOldBitmap);
  DeleteDC(hMemDC);
  return hBitmap;
}

void WeaselPanel::_CaptureRect(CRect& rect) {
  HDC ScreenDC = ::GetDC(NULL);
  RECT rc_screen = rect;
  ::MapWindowPoints(m_hWnd, HWND_DESKTOP, reinterpret_cast<LPPOINT>(&rc_screen),
                    2);
  // capture input window
  if (::OpenClipboard(m_hWnd)) {
    HBITMAP bmp = CopyDCToBitmap(ScreenDC, &rc_screen);
    EmptyClipboard();
    HANDLE result = SetClipboardData(CF_BITMAP, bmp);
    CloseClipboard();
    if (!result && bmp) {
      DeleteObject(bmp);
    }
  }
  ::ReleaseDC(NULL, ScreenDC);
}

void WeaselPanel::OnDestroy() {
  m_nova_mask_size = {};
  // ensure timers are cleared and then reset state
  _ClearTimers();
  if (GetCapture() == m_hWnd)
    ReleaseCapture();

  m_hoverIndex = -1;
  m_nova_active = false;
  m_nova_anchored = false;
  m_nova_hover = m_nova_pressed = -1;
  m_nova.Reset();
  m_layout.reset();
  ++m_layoutGeneration;
  // The next HWND starts with a small placeholder size.
  m_refreshPending = false;
  m_paintRecoveryCount = 0;
  m_lastWindowWidth = -1;
  m_lastWindowHeight = -1;
  m_sticky = false;
  m_dragging = false;
}

HRESULT WeaselPanel::OnScroll(UINT uMsg, WPARAM wParam, LPARAM lParam) {
  if (m_preview_mode)
    return 0;
  int delta = GET_WHEEL_DELTA_WPARAM(wParam);
  if (m_nova_active) {
    // one page per wheel notch (120), like PageUp / PageDown
    if ((m_nova_scroll > 0) != (delta > 0))
      m_nova_scroll = 0;
    m_nova_scroll += delta;
    if (std::abs(m_nova_scroll) >= WHEEL_DELTA && m_novaCallback) {
      m_novaCallback(NOVA_ACT_PAGE, m_nova_scroll > 0 ? 1 : 0);
      m_nova_scroll = 0;
    }
    return 0;
  }
  if (m_uiCallback && delta != 0) {
    bool scroll_down = delta < 0;
    m_uiCallback(NULL, NULL, NULL, &scroll_down);
  }
  return 0;
}

LRESULT WeaselPanel::OnMouseMove(UINT uMsg, WPARAM wParam, LPARAM lParam) {
  if (m_preview_mode) {
    if (m_dragging) {
      POINT point{};
      GetCursorPos(&point);
      const int dx = point.x - m_drag_start.x;
      const int dy = point.y - m_drag_start.y;
      SetWindowPos(m_hWnd, nullptr, m_drag_window.left + dx,
                   m_drag_window.top + dy, 0, 0,
                   SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER);
    }
    return 0;
  }
  if (m_gdi_fallback)
    return 0;
  if (m_nova_active) {
    if (!m_nova_tracking) {
      TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, m_hWnd, 0};
      m_nova_tracking = !!TrackMouseEvent(&tme);
    }
    const double scale = m_pD2D->m_dpiScaleLayout;
    int idx = m_nova.HitTest(GET_X_LPARAM(lParam) / scale,
                             GET_Y_LPARAM(lParam) / scale);
    if (idx != m_nova_hover) {
      m_nova_hover = idx;
      RedrawWindow();
    }
    return 0;
  }
  if (m_style.hover_type == UIStyle::NONE)
    return 0;
  CPoint point(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
  bool hovered = false;
  bool hover_index_change = false;
  CPoint ptScreen = point;
  ClientToScreen(m_hWnd, &ptScreen);
  if (ptScreen == m_lastCursorPos)
    return 0;
  m_lastCursorPos = ptScreen;
  for (int i = 0; i < m_candidateCount; i++) {
    CRect rect = _GetInflatedCandRect(i);
    if (rect.PtInRect(point)) {
      hovered = true;
      if (i != m_ctx.cinfo.highlighted) {
        if (m_style.hover_type == UIStyle::HoverType::HILITE) {
          if (m_uiCallback) {
            size_t hover_index = i;
            m_uiCallback(nullptr, &hover_index, nullptr, nullptr);
          }
        } else if (m_hoverIndex != i) {
          m_hoverIndex = i;
          hover_index_change = true;
        }
      } else if (m_style.hover_type == UIStyle::HoverType::SEMI_HILITE &&
                 m_hoverIndex != -1) {
        m_hoverIndex = -1;
        hover_index_change = true;
      }
    }
  }
  if (!hovered && m_hoverIndex >= 0) {
    m_hoverIndex = -1;
    hover_index_change = true;
  }
  if (hover_index_change)
    RedrawWindow();
  return 0;
}

LRESULT WeaselPanel::OnMouseActive(UINT uMsg, WPARAM wParam, LPARAM lParam) {
  return MA_NOACTIVATE;
}

LRESULT WeaselPanel::OnLeftClickUp(UINT uMsg, WPARAM wParam, LPARAM lParam) {
  if (m_preview_mode) {
    if (m_dragging) {
      m_dragging = false;
      ReleaseCapture();
      // A click without a drag reattaches the preview to its parent dialog.
      POINT point{};
      GetCursorPos(&point);
      const int dx = point.x - m_drag_start.x;
      const int dy = point.y - m_drag_start.y;
      const int cx = GetSystemMetrics(SM_CXDRAG);
      const int cy = GetSystemMetrics(SM_CYDRAG);
      if (dx > -cx && dx < cx && dy > -cy && dy < cy) {
        m_preview_detached = false;
        RepositionPreview();
      }
    }
    return 0;
  }
  if (m_gdi_fallback) {
    if (m_uiCallback) {
      POINT pt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
      for (size_t i = 0; i < m_gdi_cand_rects.size(); ++i) {
        if (::PtInRect(&m_gdi_cand_rects[i], pt)) {
          size_t idx = i;
          m_uiCallback(&idx, nullptr, nullptr, nullptr);
          break;
        }
      }
    }
    return 0;
  }
  if (m_nova_active) {
    const double scale = m_pD2D->m_dpiScaleLayout;
    int idx = m_nova.HitTest(GET_X_LPARAM(lParam) / scale,
                             GET_Y_LPARAM(lParam) / scale);
    int pressed = m_nova_pressed;
    m_nova_pressed = -1;
    // Keep both ends of the click on the same layout. The selection callback
    // can destroy this window, so schedule any deferred refresh before it.
    if (pressed >= 0 && m_theme_refresh_pending) {
      m_theme_refresh_pending = false;
      ::PostMessageW(m_hWnd, nova_theme::kThemeChanged, 0, 0);
    } else if (pressed >= 0 && m_nova.SkinReady())
      ::PostMessageW(m_hWnd, NovaRenderer::kSkinReady, 0, 0);
    if (idx >= 0 && idx == pressed)
      _NovaPerform(idx);
    return 0;
  }
  if (hide_candidates || m_candidateCount <= 0)
    return 0;
  const int highlighted = (m_ctx.cinfo.highlighted >= 0 &&
                           m_ctx.cinfo.highlighted < m_candidateCount)
                              ? m_ctx.cinfo.highlighted
                              : -1;
  if (highlighted < 0)
    return 0;
  CPoint point(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));

  ::KillTimer(m_hWnd, AUTOREV_TIMER);
  m_bar_scale = 1.0;
  m_clickTimer = 0;

  auto rect = _GetInflatedCandRect(highlighted);
  if (rect.PtInRect(point)) {
    size_t i = (size_t)highlighted;
    if (m_uiCallback) {
      m_uiCallback(&i, nullptr, nullptr, nullptr);
      if (!m_status.composing)
        ShowWindow(SW_HIDE);
    }
  } else {
    RedrawWindow();
  }
  return 0;
}

LRESULT WeaselPanel::OnLeftClickDown(UINT uMsg, WPARAM wParam, LPARAM lParam) {
  if (m_preview_mode) {
    GetCursorPos(&m_drag_start);
    GetWindowRect(m_hWnd, &m_drag_window);
    m_dragging = true;
    m_preview_detached = true;
    SetCapture(m_hWnd);
    return 0;
  }
  if (m_gdi_fallback)
    return 0;
  if (m_nova_active) {
    const double scale = m_pD2D->m_dpiScaleLayout;
    m_nova_pressed = m_nova.HitTest(GET_X_LPARAM(lParam) / scale,
                                    GET_Y_LPARAM(lParam) / scale);
    return 0;
  }
  if (hide_candidates || m_candidateCount <= 0)
    return 0;
  const int highlighted = (m_ctx.cinfo.highlighted >= 0 &&
                           m_ctx.cinfo.highlighted < m_candidateCount)
                              ? m_ctx.cinfo.highlighted
                              : -1;
  CPoint point(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
  auto padx = DPI_SCALE(m_style.hilite_padding_x);
  auto pady = DPI_SCALE(m_style.hilite_padding_y);
  // capture
  if (m_style.click_to_capture) {
    CRect rcw;
    GetClientRect(m_hWnd, &rcw);
    auto recth = highlighted >= 0 ? _GetInflatedCandRect(highlighted) : CRect();
    if (recth.PtInRect(point))
      _CaptureRect(recth);
    else {
      CRect crc(rcw);
      // if shadow_color transparent, decrease the capture rectangle size
      if (COLORTRANSPARENT(m_style.shadow_color) &&
          DPI_SCALE(m_style.shadow_radius) != 0) {
        int shadow_gap =
            (m_style.shadow_offset_x == 0 && m_style.shadow_offset_y == 0)
                ? 2 * DPI_SCALE(m_style.shadow_radius)
                : DPI_SCALE(m_style.shadow_radius) +
                      DPI_SCALE(m_style.shadow_radius) / 2;
        int ofx = padx + abs(DPI_SCALE(m_style.shadow_offset_x)) + shadow_gap >
                          abs(DPI_SCALE(m_style.margin_x))
                      ? padx + abs(DPI_SCALE(m_style.shadow_offset_x)) +
                            shadow_gap - abs(DPI_SCALE(m_style.margin_x))
                      : 0;
        int ofy = pady + abs(DPI_SCALE(m_style.shadow_offset_y)) + shadow_gap >
                          abs(DPI_SCALE(m_style.margin_y))
                      ? pady + abs(DPI_SCALE(m_style.shadow_offset_y)) +
                            shadow_gap - abs(DPI_SCALE(m_style.margin_y))
                      : 0;
        crc.DeflateRect(m_layout->offsetX - ofx, m_layout->offsetY - ofy);
      }
      _CaptureRect(crc);
    }
  }
  // page buttons, and click to select
  {
    if (!m_style.inline_preedit && m_candidateCount != 0 &&
        COLORNOTTRANSPARENT(m_style.prevpage_color) &&
        COLORNOTTRANSPARENT(m_style.nextpage_color)) {
      // click prepage
      if (m_ctx.cinfo.currentPage != 0) {
        CRect prc = m_layout->GetPrepageRect();
        if (m_istorepos)
          prc.OffsetRect(0, m_offsety_preedit);
        if (prc.PtInRect(point)) {
          bool nextPage = false;
          if (m_uiCallback)
            m_uiCallback(NULL, NULL, &nextPage, NULL);
          return 0;
        }
      }
      // click nextpage
      if (!m_ctx.cinfo.is_last_page) {
        CRect prc = m_layout->GetNextpageRect();
        if (m_istorepos)
          prc.OffsetRect(0, m_offsety_preedit);
        if (prc.PtInRect(point)) {
          bool nextPage = true;
          if (m_uiCallback)
            m_uiCallback(NULL, NULL, &nextPage, NULL);
          return 0;
        }
      }
    }
    // select by click relative actions
    for (size_t i = 0; i < m_candidateCount && i < MAX_CANDIDATES_COUNT; ++i) {
      auto rect = _GetInflatedCandRect(i);
      if (rect.PtInRect(point)) {
        m_bar_scale = 0.8f;
        //  modify highlighted
        if (i != m_ctx.cinfo.highlighted) {
          if (m_uiCallback)
            m_uiCallback(NULL, &i, NULL, NULL);
        } else {
          RedrawWindow();
        }
        m_clickTimer = ::SetTimer(m_hWnd, AUTOREV_TIMER, 1000, NULL);
        return 0;
      }
    }
  }
  return 0;
}

LRESULT CALLBACK WeaselPanel::WindowProc(HWND hwnd,
                                         UINT uMsg,
                                         WPARAM wParam,
                                         LPARAM lParam) {
  try {
    if (uMsg == WM_NCCREATE) {
      auto self = static_cast<WeaselPanel*>(
          reinterpret_cast<LPCREATESTRUCT>(lParam)->lpCreateParams);
      SetWindowLongPtr(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto self =
        reinterpret_cast<WeaselPanel*>(GetWindowLongPtr(hwnd, GWLP_USERDATA));
    if (self)
      return self->MsgHandler(hwnd, uMsg, wParam, lParam);
    return DefWindowProc(hwnd, uMsg, wParam, lParam);
  } catch (const std::exception& e) {
    nova_diag::LogIfChanged("panel.WndProc", "std_exception", e.what());
    return 0;
  } catch (...) {
    nova_diag::LogIfChanged("panel.WndProc", "unknown_exception");
    return 0;
  }
}

LRESULT WeaselPanel::MsgHandler(HWND hwnd,
                                UINT uMsg,
                                WPARAM wParam,
                                LPARAM lParam) {
  switch (uMsg) {
    case WM_NCHITTEST:
      if (m_nova_active && m_nova.has_skin() && m_pD2D) {
        POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        const double scale = m_pD2D->m_dpiScaleLayout;
        if (scale > 0 && ScreenToClient(hwnd, &pt)) {
          const double x = pt.x / scale - m_nova.content_left();
          const double y = pt.y / scale - m_nova.content_top();
          if (x < 0 || y < 0 || x >= m_nova.content_width() ||
              y >= m_nova.content_height())
            return HTTRANSPARENT;
        }
      }
      break;
    case nova_theme::kThemeChanged:
      if (m_skinDeadline) {
        _EndSkinGap();
        m_nova.Reset();
      }
      nova_theme::refresh_requested = true;
      m_theme_refresh_pending = m_nova_pressed >= 0;
      if (!m_theme_refresh_pending && m_nova_active &&
          ::IsWindowVisible(hwnd) && _NovaWanted())
        _Refresh(true);
      return 0;
    case NovaRenderer::kSkinReady:
      // An old notification can only wake the current view. Never show a
      // hidden panel or disturb a hit between button down and button up.
      if (m_nova_active && m_nova_pressed < 0 && m_nova.SkinReady() &&
          ::IsWindowVisible(hwnd) && _NovaWanted())
        _Refresh(true);
      return 0;
    case WM_WEASEL_REFRESH:
      m_refreshPending = false;
      Refresh();
      return 0;
    case WM_WEASEL_MARSHAL:
      _DrainMarshal();
      return 0;
    case WM_PAINT:
      if (m_gdi_fallback) {
        _PaintGdiFallback();
        return 0;
      }
      DoPaint();
      break;
    case WM_DESTROY:
      OnDestroy();
      return 0;
    case WM_NCDESTROY:
      SetWindowLongPtr(hwnd, GWLP_USERDATA, 0);
      return DefWindowProc(hwnd, uMsg, wParam, lParam);
    case WM_MOUSEMOVE:
      OnMouseMove(uMsg, wParam, lParam);
      break;
    case WM_MOUSELEAVE:
      m_nova_tracking = false;
      if (m_nova_active && m_nova_hover != -1) {
        m_nova_hover = -1;
        RedrawWindow();
      }
      break;
    case WM_MOUSEACTIVATE:
      return OnMouseActive(uMsg, wParam, lParam);
    case WM_MOUSEWHEEL:
      return OnScroll(uMsg, wParam, lParam);
    case WM_LBUTTONUP:
      return OnLeftClickUp(uMsg, wParam, lParam);
    case WM_LBUTTONDOWN:
      return OnLeftClickDown(uMsg, wParam, lParam);
    case WM_DPICHANGED:
      if (m_in_refresh || IsLoaderLockHeld())
        return 0;
      if (lParam) {
        const auto* rc = reinterpret_cast<const RECT*>(lParam);
        ::SetWindowPos(hwnd, nullptr, rc->left, rc->top, rc->right - rc->left,
                       rc->bottom - rc->top,
                       SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW);
      }
      if (m_pD2D) {
        m_pD2D->InitDpiInfo();
        if (!m_style.font_face.empty())
          m_pD2D->InitDirectWriteResources();
      }
      Refresh();
      return 0;
    case WM_TIMER:
      if (wParam == AUTOREV_TIMER) {
        ::KillTimer(m_hWnd, AUTOREV_TIMER);
        m_clickTimer = 0;
        m_bar_scale = 1.0f;
        InvalidateRect(m_hWnd, nullptr, TRUE);
        return 0;
      } else if (wParam == AUTOHIDE_TIMER) {
        ::KillTimer(m_hWnd, AUTOHIDE_TIMER);
        m_autoHideTimer = 0;
        // hide the panel on auto-hide
        ShowWindow(SW_HIDE);
        return 0;
      } else if (wParam == SKIN_GAP_TIMER) {
        if (m_skinDeadline)
          _UpdateSkinGap();
        return 0;
      } else if (wParam == IDLE_TIMER) {
        ::KillTimer(m_hWnd, IDLE_TIMER);
        m_idleTimer = 0;
        if (m_novaCallback && m_status.composing)
          m_novaCallback(NOVA_ACT_IDLE, 0);
        return 0;
      }
  }
  return DefWindowProc(hwnd, uMsg, wParam, lParam);
}
