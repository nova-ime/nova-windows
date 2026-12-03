#pragma once
// Nova 插件中心独立桌面窗口（NovaPlugins.exe）：
// - 「已安装」与「插件市场」双视图、分类筛选、实时搜索、源设置与本地 .novaplugin 导入/拖放
// - 单实例互斥（NovaPluginsCenterExclusiveMutex），二次启动带路径时通过 WM_COPYDATA 转交导入

#include <string>

namespace nova_plugins_app {

int RunApp(const std::wstring& initial_import_path = L"");

}  // namespace nova_plugins_app
