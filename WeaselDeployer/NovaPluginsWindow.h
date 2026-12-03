#pragma once
// 星语的独立插件管理器窗口：WeaselDeployer.exe /plugins 或 /importplugin "<文件>"。
// 托盘菜单「插件…」、设置窗口的「管理插件…」以及双击 .novaplugin 文件都打开它。
// 单实例：已经开着时再启动会把现有窗口提到前面，双击新的 .novaplugin 则通过 WM_COPYDATA 转交导入。
#include <string>

namespace nova_plugins_window {

int Show(const std::wstring& import_path = L"");
bool Activate();
bool ForwardImport(const std::wstring& path);

}  // namespace nova_plugins_window
