#pragma once

#define NOVA_THEME_REGISTRY_ONLY
#include <NovaTheme.h>
#undef NOVA_THEME_REGISTRY_ONLY
#include <shlobj.h>
#include <wrl/client.h>

namespace nova_plugins_app::static_skin {
namespace fs = std::filesystem;

enum class State { Installed, Available, Unavailable };

inline bool regular(const fs::path& path, bool directory = false) {
  const DWORD attr = GetFileAttributesW(path.c_str());
  return attr != INVALID_FILE_ATTRIBUTES &&
         !(attr & FILE_ATTRIBUTE_REPARSE_POINT) &&
         bool(attr & FILE_ATTRIBUTE_DIRECTORY) == directory;
}

// 补装仅使用当前安装目录中的离线副本，主题和插件市场均不能指定路径。
inline State inspect(const fs::path& renderer) {
  if (renderer.empty())
    return State::Unavailable;
  const auto root = renderer.parent_path();
  wchar_t exe[MAX_PATH];
  const DWORD length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
  if (!length || length >= MAX_PATH || fs::path(exe).parent_path() != root)
    return State::Unavailable;
  if (regular(renderer))
    return State::Installed;

  PWSTR folder = nullptr;
  const HRESULT hr =
      SHGetKnownFolderPath(FOLDERID_ProgramFilesX64, 0, nullptr, &folder);
  const fs::path program_files = SUCCEEDED(hr) ? folder : L"";
  CoTaskMemFree(folder);
  if (program_files.empty() || root.parent_path() != program_files / L"Nova" ||
      root.filename().native().find(L"nova-") != 0 ||
      !regular(root.parent_path(), true) || !regular(root, true) ||
      !regular(root / L"components", true) ||
      !regular(root / L"components" / L"NovaSkinRenderer.payload"))
    return State::Unavailable;
  if (GetFileAttributesW(renderer.c_str()) != INVALID_FILE_ATTRIBUTES ||
      GetLastError() != ERROR_FILE_NOT_FOUND)
    return State::Unavailable;
  return State::Available;
}

inline bool install(HWND owner) {
  using Microsoft::WRL::ComPtr;
  const auto renderer = nova_theme::renderer_path();
  if (inspect(renderer) != State::Available)
    return false;
  const auto root = renderer.parent_path();
  const auto payload = root / L"components" / L"NovaSkinRenderer.payload";
  // 由 Windows 执行同卷移动，并处理权限提示和用户取消。
  ComPtr<IFileOperation> operation;
  ComPtr<IShellItem> source, destination;
  BOOL aborted = TRUE;
  return SUCCEEDED(CoCreateInstance(CLSID_FileOperation, nullptr,
                                    CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&operation))) &&
         SUCCEEDED(operation->SetOwnerWindow(owner)) &&
         SUCCEEDED(operation->SetOperationFlags(
             FOF_SILENT | FOF_NOERRORUI | FOFX_SHOWELEVATIONPROMPT |
             FOFX_EARLYFAILURE | FOFX_NOCOPYHOOKS)) &&
         SUCCEEDED(SHCreateItemFromParsingName(payload.c_str(), nullptr,
                                               IID_PPV_ARGS(&source))) &&
         SUCCEEDED(SHCreateItemFromParsingName(root.c_str(), nullptr,
                                               IID_PPV_ARGS(&destination))) &&
         SUCCEEDED(operation->MoveItem(source.Get(), destination.Get(),
                                       renderer.filename().c_str(), nullptr)) &&
         SUCCEEDED(operation->PerformOperations()) &&
         SUCCEEDED(operation->GetAnyOperationsAborted(&aborted)) && !aborted &&
         regular(renderer);
}
}  // namespace nova_plugins_app::static_skin
