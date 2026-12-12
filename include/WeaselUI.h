#pragma once
#include <WeaselIPCData.h>
#include <functional>
#include <memory>
#include <string>
#include <windows.h>
#include <wrl.h>

namespace weasel {
using namespace Microsoft::WRL;

template <typename T>
using an = std::shared_ptr<T>;
template <typename T>
using the = std::unique_ptr<T>;
typedef std::function<
    void(size_t* const, size_t* const, bool* const, bool* const)>
    UICallbackFunc;

// Nova panel action (kind = NovaActionKind in WeaselIPC.h, value as there).
typedef std::function<void(int, int)> NovaActionFunc;

enum ClientCapabilities {
  INLINE_PREEDIT_CAPABLE = 1,
};

// 标记宿主进程正在退出（DLL_PROCESS_DETACH 且 pvReserved != nullptr），
// 避免在 Windows Loader Lock 下释放 D3D11/D2D/DComp/WIC COM
// 对象引发死锁或崩溃。
void MarkProcessTerminating();

// Immutable UI frame posted from NovaServer's IPC worker threads onto
// NovaServer's main UI thread so D2D/DComp/HWND are never touched off-thread.
struct ServerUiSnapshot {
  Context ctx;
  Status status;
  UIStyle style;
  bool has_style = false;
  bool has_rect = false;
  RECT rc{0, 0, 0, 0};
  bool show = false;
  bool reset_pos = false;
  bool is_notification = false;
  size_t timeout_ms = 0;
};

class UIImpl;
class UI {
 public:
  UI();
  virtual ~UI();
  // 创建输入法界面
  bool Create(HWND parent, bool preview_mode = false);
  // 销毁界面
  void Destroy(bool full = false);
  // 界面显隐
  void Show();
  void Hide();
  void ShowWithTimeout(size_t millisec);
  BOOL IsCountingDown() const;
  BOOL IsShown() const;
  // 重绘界面
  void Refresh();
  // Reattach an undragged preview window to its parent dialog.
  void RepositionPreview();
  // 置输入焦点位置（光标跟随时移动候选窗）但不重绘
  void UpdateInputPosition(RECT const& rc);
  bool HasInputPosition() const { return has_input_pos_; }
  void ResetInputPosition() { has_input_pos_ = false; }
  // 更新界面显示内容
  void Update(Context const& ctx, Status const& status);
  // Actor entry point for NovaServer's out-of-process UI renderer: copies the
  // snapshot safely and coalesces onto the UI thread without touching D2D
  // off-thread.
  void PostServerSnapshot(ServerUiSnapshot snapshot);
  Context& ctx() { return ctx_; }
  Status& status() { return status_; }
  UIStyle& style() { return style_; }
  UIStyle& ostyle() { return ostyle_; }
  bool GetIsReposition();
  UICallbackFunc& uiCallback() { return _uiCallback; }
  // compatibility shim for existing call sites
  void SetUICallBack(const UICallbackFunc& func) { _uiCallback = func; }
  void SetCallback(const UICallbackFunc& func) { _uiCallback = func; }
  NovaActionFunc& novaCallback() { return _novaCallback; }
  bool& InServer() { return in_server_; }
  HWND hwnd();

 private:
  the<UIImpl> pimpl_;
  Context ctx_;
  Status status_;
  UIStyle style_;
  UIStyle ostyle_;
  bool in_server_;
  UICallbackFunc _uiCallback;
  NovaActionFunc _novaCallback;
  RECT input_pos_{0, 0, 0, 0};
  bool has_input_pos_ = false;
};
}  // namespace weasel
