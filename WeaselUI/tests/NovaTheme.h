#pragma once
// Test-only replacement for the machine installation lookup. This directory
// is on the compiler search path only for host and panel tests.
#include <windows.h>
#include <nova_ui.h>

#include <atomic>
#include <filesystem>
#include <memory>

namespace nova_theme {
inline std::atomic<bool> refresh_requested{false};
inline std::filesystem::path component;
inline std::shared_ptr<NovaUITheme> panel_theme;
inline std::filesystem::path panel_skin;
inline auto current(std::filesystem::path* path) {
  *path = panel_skin;
  return panel_theme;
}
inline std::atomic<unsigned> lookups{0}, submissions{0};

// Give each real thread pool callback its own lookup gate. Waiting for the
// callback to return lets tests check for unwanted posts without sleeping.
inline constexpr DWORD kTimeout = 5000;
struct Request {
  explicit Request(const std::filesystem::path& file) : path(file) {}
  const std::filesystem::path path;
  HANDLE entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  HANDLE proceed = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  HANDLE finished = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  std::atomic<bool> timed_out{false};
  ~Request() {
    CloseHandle(entered);
    CloseHandle(proceed);
    CloseHandle(finished);
  }
};
inline thread_local std::shared_ptr<Request> next;
inline thread_local Request* active = nullptr;

struct Work {
  std::shared_ptr<Request> request;
  PTP_SIMPLE_CALLBACK callback;
  PVOID context;
};

inline void CALLBACK Run(PTP_CALLBACK_INSTANCE instance, PVOID context) {
  std::unique_ptr<Work> work(static_cast<Work*>(context));
  active = work->request.get();
  work->callback(instance, work->context);
  active = nullptr;
  SetEvent(work->request->finished);
}

inline BOOL WINAPI Submit(PTP_SIMPLE_CALLBACK callback,
                          PVOID context,
                          PTP_CALLBACK_ENVIRON env) {
  ++submissions;
  if (!next)
    return FALSE;
  auto* work = new Work{std::move(next), callback, context};
  if (TrySubmitThreadpoolCallback(Run, work, env))
    return TRUE;
  delete work;
  return FALSE;
}

inline std::filesystem::path renderer_path() {
  ++lookups;
  if (!active)
    return component;
  SetEvent(active->entered);
  if (WaitForSingleObject(active->proceed, kTimeout) != WAIT_OBJECT_0) {
    active->timed_out = true;
    return {};
  }
  return active->path;
}
}  // namespace nova_theme

#define TrySubmitThreadpoolCallback nova_theme::Submit
