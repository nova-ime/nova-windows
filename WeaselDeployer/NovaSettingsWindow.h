#pragma once
// 星语的设置窗口：WeaselDeployer.exe /nova，托盘菜单「设置…」打开它。
// 六页：输入方式（打法、辅助码）、选项、外观、使用说明、高级、关于。
// 插件管理已独立为 NovaPluginsWindow（WeaselDeployer.exe /plugins）。
//
// 输入方式和开关写进注册表（NovaOptions.h），再让 WeaselServer 下一次按键时设给所有会话。
// 换辅助码在后台线程里跑 nova_aux::Builder，窗口每 100 毫秒读一次进度；换好后进度区收起。

// 只有一个窗口，同时只开一个；已经开着时再打开就把它提到前面。
int ShowNovaSettings();
bool ActivateNovaSettings();
