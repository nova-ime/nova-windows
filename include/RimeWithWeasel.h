#pragma once
#include <WeaselIPC.h>
#include <WeaselUI.h>
#include <map>
#include <string>
#include <mutex>
#include <atomic>

#include <rime_api.h>

struct CaseInsensitiveCompare {
  bool operator()(const std::string& str1, const std::string& str2) const {
    std::string str1Lower, str2Lower;
    std::transform(str1.begin(), str1.end(), std::back_inserter(str1Lower),
                   [](char c) { return std::tolower(c); });
    std::transform(str2.begin(), str2.end(), std::back_inserter(str2Lower),
                   [](char c) { return std::tolower(c); });
    return str1Lower < str2Lower;
  }
};

typedef std::map<std::string, bool> AppOptions;
typedef std::map<std::string, AppOptions, CaseInsensitiveCompare>
    AppOptionsByAppName;

struct SessionStatus {
  SessionStatus() : style(weasel::UIStyle()), __synced(false), session_id(0) {
    RIME_STRUCT(RimeStatus, status);
  }
  weasel::UIStyle style;
  RimeStatus status;
  bool __synced;
  RimeSessionId session_id;
  // Out-of-process candidate UI state (NovaServer renders for non-AppContainer
  // apps).
  bool oop_ui = false;
  bool oop_positioned = false;
  bool oop_visible = false;
  bool oop_has_pending_snapshot = false;
  HWND notify_hwnd = nullptr;
  RECT oop_rc{0, 0, 0, 0};
  std::string oop_pending_commit;
  weasel::ServerUiSnapshot oop_pending_snapshot;
};
typedef std::map<DWORD, SessionStatus> SessionStatusMap;
typedef DWORD WeaselSessionId;

void LoadWeaselUIStyle(RimeConfig* config,
                       weasel::UIStyle& style,
                       bool initialize = true,
                       const std::string& color_scheme = std::string());

class RimeWithWeaselHandler : public weasel::RequestHandler {
 public:
  RimeWithWeaselHandler(weasel::UI* ui);
  virtual ~RimeWithWeaselHandler();
  virtual void Initialize();
  virtual void Finalize();
  virtual DWORD FindSession(WeaselSessionId ipc_id);
  virtual DWORD AddSession(LPWSTR buffer, EatLine eat = 0);
  virtual DWORD RemoveSession(WeaselSessionId ipc_id);
  virtual BOOL ProcessKeyEvent(weasel::KeyEvent keyEvent,
                               WeaselSessionId ipc_id,
                               EatLine eat);
  virtual void CommitComposition(WeaselSessionId ipc_id);
  virtual void ClearComposition(WeaselSessionId ipc_id);
  virtual void SelectCandidateOnCurrentPage(size_t index,
                                            WeaselSessionId ipc_id);
  virtual bool HighlightCandidateOnCurrentPage(size_t index,
                                               WeaselSessionId ipc_id,
                                               EatLine eat);
  virtual bool ChangePage(bool backward, WeaselSessionId ipc_id, EatLine eat);
  virtual bool NovaAction(int kind,
                          int value,
                          WeaselSessionId ipc_id,
                          EatLine eat);
  virtual void FocusIn(DWORD param, WeaselSessionId ipc_id);
  virtual void FocusOut(DWORD param, WeaselSessionId ipc_id);
  virtual void SetSurroundingText(std::wstring const& text,
                                  WeaselSessionId ipc_id);
  virtual void UpdateInputPosition(RECT const& rc, WeaselSessionId ipc_id);
  virtual void StartMaintenance();
  virtual void EndMaintenance();
  virtual void SetOption(WeaselSessionId ipc_id,
                         const std::string& opt,
                         bool val);
  virtual void UpdateColorTheme(BOOL darkMode);

  void OnUpdateUI(std::function<void()> const& cb);
  void OnTrayStateChanged(std::function<void(const weasel::UIStyle&,
                                             const weasel::Status&)> const& cb);

  // Out-of-process server panel callbacks (invoked on NovaServer's UI thread
  // under Server::WithApiLock).
  void HandleServerUICallback(size_t* const sel,
                              size_t* const hov,
                              bool* const next,
                              bool* const scroll_next);
  void HandleServerNovaAction(int kind, int value);

  // 托盘或语言栏菜单改了 Nova 的输入方式、开关（存在注册表里，见
  // NovaOptions.h）。 菜单命令可能在服务的消息线程上，不直接碰 Rime
  // 会话：只做记号，下一次按键时再设给所有会话。
  void NovaOptionsChanged() { m_nova_dirty = true; }

 private:
  void _Setup();
  bool _IsDeployerRunning();
  void _UpdateUI(WeaselSessionId ipc_id);
  void _LoadSchemaSpecificSettings(WeaselSessionId ipc_id,
                                   const std::string& schema_id);
  void _LoadAppInlinePreeditSet(WeaselSessionId ipc_id,
                                bool ignore_app_name = false);
  bool _ShowMessage(weasel::Context& ctx,
                    weasel::Status& status,
                    const weasel::UIStyle& style);
  void _HideServerUI(bool reset_pos = true);
  void _NotifyOopClient(const SessionStatus& session_status);
  void _FinishServerUIAction(WeaselSessionId ipc_id);
  void _NotifyTray(const weasel::UIStyle& style, const weasel::Status& status);
  bool _Respond(WeaselSessionId ipc_id, EatLine eat);
  void _ReadClientInfo(WeaselSessionId ipc_id, LPWSTR buffer);
  void _GetCandidateInfo(weasel::CandidateInfo& cinfo, RimeContext& ctx);
  void _GetStatus(weasel::Status& stat,
                  WeaselSessionId ipc_id,
                  weasel::Context& ctx);
  void _GetContext(weasel::Context& ctx, RimeSessionId session_id);
  void _UpdateShowNotifications(RimeConfig* config, bool initialize = false);

  void _UpdateInlinePreeditStatus(WeaselSessionId ipc_id);

  RimeSessionId to_session_id(WeaselSessionId ipc_id) {
    return m_session_status_map[ipc_id].session_id;
  }
  SessionStatus& get_session_status(WeaselSessionId ipc_id) {
    return m_session_status_map[ipc_id];
  }
  SessionStatus& new_session_status(WeaselSessionId ipc_id) {
    return m_session_status_map[ipc_id] = SessionStatus();
  }

  void _SetActiveSession(WeaselSessionId ipc_id) {
    m_active_session = ipc_id;
    if (ipc_id)
      m_last_session = ipc_id;
  }

  AppOptionsByAppName m_app_options;
  weasel::UI* m_ui;  // reference
  DWORD m_active_session;
  DWORD m_last_session;
  bool m_disabled;
  std::string m_last_schema_id;
  std::string m_last_app_name;
  weasel::UIStyle m_base_style;
  std::map<std::string, bool> m_show_notifications;
  std::map<std::string, bool> m_show_notifications_base;
  std::function<void()> _UpdateUICallback;
  std::function<void(const weasel::UIStyle&, const weasel::Status&)>
      _TrayStateCallback;
  UINT m_sync_ui_msg = 0;

  static void OnNotify(void* context_object,
                       uintptr_t session_id,
                       const char* message_type,
                       const char* message_value);
  static std::string m_message_type;
  static std::string m_message_value;
  static std::string m_message_label;
  static std::string m_option_name;
  static std::mutex m_notifier_mutex;
  SessionStatusMap m_session_status_map;
  bool m_current_dark_mode;
  bool m_global_ascii_mode;
  std::atomic<bool> m_nova_dirty{false};
  void _ApplyNovaOptions(RimeSessionId session_id);
  // 现在的打法（双拼插件 id、zrm 或 quanpin）和插件的文件夹（给 lua 的
  // nova_layout_dir，以 \ 结尾）。 按注册表的打法和 NovaPluginsGen
  // 缓存，变了才重新找（只读一个插件文件夹）。
  void _NovaResolveLayout();
  std::wstring m_nova_layout_key;
  std::string m_nova_layout = "zrm";
  std::string m_nova_layout_type;
  std::string m_nova_layout_dir;
  std::string m_nova_user_lua_dir;
  std::string m_nova_dicts;
  std::string m_nova_hooks;
  std::string m_nova_phrases_dirs;
  std::string m_nova_keymap_dirs;
  std::string m_nova_algebra_dirs;
  std::string m_nova_punct_dirs;
  std::string m_nova_lm_model;
  std::string m_nova_lm_tau;
  std::string m_nova_lm_repick_tau;
  std::string m_nova_lm_reranker;
  std::string m_nova_lm_reranker_weight;
  // 设置里的「内嵌候选」（nova-macos#26）：设过就盖住
  // style/inline_preedit。返回 style 变没变。
  bool _NovaInlineOverride(weasel::UIStyle& style);
  // 「内嵌候选」改了以后，所有会话重新算一遍 inline_preedit。
  void _NovaRefreshInline();
  // 全拼输入中左 Shift 切英文：先上屏用户实际打的字母（git 不是 yit），和 macOS
  // 的 SquirrelInputController 一致。按下时刻为 0 表示这次左 Shift 没被 Nova
  // 接管。
  bool _NovaQuanpinComposing(RimeSessionId session_id);
  bool _NovaLeftShift(const weasel::KeyEvent& keyEvent,
                      RimeSessionId session_id);
  ULONGLONG m_nova_lshift_time = 0;
  bool m_nova_lshift_used = false;
  std::string m_nova_lshift_schema;
  bool m_nova_lshift_allowed = true;
  // 要额外上屏的文字，下一次 _Respond 时排在 rime 的上屏文字前面发给客户端。
  std::string m_nova_pending_commit;
  int m_show_notifications_time;
  DWORD m_pid;
};
