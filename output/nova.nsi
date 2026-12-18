; Nova 的 Windows 安装器。由 nova/package.sh 在 Windows 测试机上调用 makensis.exe 打包并验收后再回传。
; 和小狼毫原来的 install.nsi 的区别：
; - 只装 x64（Windows 10 及以上），装到 Program Files\Nova\nova-<版本>。
; - 只带 Nova 方案。方案、Lua、GPT-2 模型和预编译好的词库都在 nova-data\，装进 data\。
; - 多一页「选择输入方式」，写进 HKCU\Software\Nova\NovaLayout（见 include/NovaOptions.h）。
;   已经在用别的双拼插件（智能ABC、导入的……）时多一项「保持现在的打法」，默认选它。
; - 登记 .novaplugin 文件关联：双击运行 NovaPlugins.exe "%1"（在独立「Nova 插件中心」中校验导入）。
; - 1.0.5 起和小狼毫完全分开：TSF CLSID、注册表键（Software\Nova）、用户目录（%APPDATA%\Nova）、
;   System32 里的 nova.dll、IPC 管道名都是自己的，装 Nova 不再动小狼毫，两者可以同时装。
; - 不弹小狼毫的方案设置窗口，不检查更新。
!include FileFunc.nsh
!include LogicLib.nsh
!include MUI2.nsh
!include nsDialogs.nsh
!include x64.nsh
!include WinVer.nsh

Unicode true

!ifndef NOVA_VERSION
!define NOVA_VERSION 1.0.5.6
!endif

!define NOVA_ROOT "$INSTDIR\nova-${NOVA_VERSION}"
!define REG_UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\Nova"
; Nova 自己的注册表键（见 include/WeaselConstants.h）。
!define WEASEL_KEY "Software\Nova"
; 1.0.3 及以前的 Nova 和小狼毫共用这个键；升级时只从这里迁移，不删。
!define LEGACY_KEY "Software\Rime\Weasel"
!define RUN_KEY "Software\Microsoft\Windows\CurrentVersion\Run"

Name "Nova 星语 ${NOVA_VERSION}"
OutFile "archives\Nova-${NOVA_VERSION}-installer.exe"
InstallDir "$PROGRAMFILES64\Nova"

; VIProductVersion 必须是四段（x.x.x.x）；package.sh 按 NOVA_VERSION 补齐后传进来
!ifndef NOVA_VI_VERSION
!define NOVA_VI_VERSION "${NOVA_VERSION}.0"
!endif
VIProductVersion "${NOVA_VI_VERSION}"
VIAddVersionKey /LANG=2052 "CompanyName" "nova-ime"
VIAddVersionKey /LANG=2052 "ProductName" "Nova 星语"
VIAddVersionKey /LANG=2052 "FileDescription" "Nova 星语输入法安装程序"
VIAddVersionKey /LANG=2052 "FileVersion" "${NOVA_VERSION}"
VIAddVersionKey /LANG=2052 "LegalCopyright" "© 2026 nova-ime · GPL-3.0 · 源自 RIME 小狼毫（式恕堂）"

!define MUI_ICON ..\resource\weasel.ico
!define MUI_ABORTWARNING
SetCompressor /SOLID lzma
RequestExecutionLevel admin

; 启用签名打包时由 pack.bat 传入 sign.bat 路径，在生成安装包前先给 uninstall.exe 签名。
!ifdef NOVA_SIGN_UNINST
!uninstfinalize 'call "${NOVA_SIGN_UNINST}" "%1"'
!endif

Var Layout
Var RadioZrm
Var RadioFlypy
Var RadioMspy
Var RadioSogou
Var RadioQuanpin
Var RadioKeep
Var OldRoot
Var SetupExit
Var DeployExit
Var FinishText
!if /FileExists "NovaSkinRenderer.dll"
!define NOVA_HAS_STATIC_SKINS
Var SkinCheckbox
Var InstallSkin
!endif

!define MUI_WELCOMEPAGE_TITLE "安装 Nova 星语 ${NOVA_VERSION}"
!define MUI_WELCOMEPAGE_TEXT "Nova 星语是整句输入法，用一个小型语言模型从整句上下文里挑字。$\r$\n$\r$\n安装需要约 300 MB 空间。Nova 星语和小狼毫互不影响，可以同时装。从旧版 Nova 升级时，学到的词和设置会自动带过来。"
!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_LICENSE "LICENSE.txt"
Page custom LayoutPage LayoutLeave
!insertmacro MUI_PAGE_INSTFILES
!define MUI_FINISHPAGE_TITLE "Nova 星语装好了"
!define MUI_FINISHPAGE_TEXT "$FinishText"
!define MUI_FINISHPAGE_SHOWREADME "$INSTDIR\data\help.html"
!define MUI_FINISHPAGE_SHOWREADME_TEXT "打开使用说明"
!define MUI_FINISHPAGE_RUN
!define MUI_FINISHPAGE_RUN_NOTCHECKED
!define MUI_FINISHPAGE_RUN_TEXT "立即注销并重新登录（请先保存工作）"
!define MUI_FINISHPAGE_RUN_FUNCTION "LogoffNow"
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "SimpChinese"

;--------------------------------

Function LogoffNow
  Exec '"$SYSDIR\shutdown.exe" /l'
FunctionEnd

Function .onInit
  !ifdef NOVA_HAS_STATIC_SKINS
    ; 新装默认不选。升级和静默安装沿用实际安装状态，含插件中心后补的组件。
    StrCpy $InstallSkin ${BST_UNCHECKED}
    ReadRegStr $0 HKLM "${WEASEL_KEY}" "WeaselRoot"
    ${If} $0 == ""
      SetRegView 64
      ReadRegStr $0 HKLM "${WEASEL_KEY}" "WeaselRoot"
      SetRegView 32
    ${EndIf}
    ${If} $0 != ""
    ${AndIf} ${FileExists} "$0\NovaSkinRenderer.dll"
      StrCpy $InstallSkin ${BST_CHECKED}
    ${EndIf}
  !endif
  ${IfNot} ${AtLeastWin10}
  ${OrIfNot} ${IsNativeAMD64}
    MessageBox MB_OK|MB_ICONSTOP "Nova 星语需要 64 位（x64）的 Windows 10 或更新的系统。"
    Abort
  ${EndIf}
  ; 上次选的输入方式；没有就是自然码。静默安装（/S）直接沿用。
  ReadRegStr $Layout HKCU "${WEASEL_KEY}" "NovaLayout"
  ${If} $Layout == ""
    ReadRegStr $Layout HKCU "${LEGACY_KEY}" "NovaLayout"  ; 1.0.3 及以前
  ${EndIf}
  ${If} $Layout == ""
    StrCpy $Layout "zrm"
  ${EndIf}
FunctionEnd

Function LayoutPage
  !insertmacro MUI_HEADER_TEXT "选择输入方式" "以后随时可以在托盘图标的右键菜单 →「输入方式」里改。"
  nsDialogs::Create 1018
  Pop $0
  ${If} $0 == error
    Abort
  ${EndIf}
  ${NSD_CreateLabel} 0 0 100% 20u "你平时怎么打拼音？双拼和全拼学到的词互通，换了也不会丢。"
  Pop $0
  ${NSD_CreateRadioButton} 10u 24u 100% 14u "自然码双拼（Nova 的原生方案）"
  Pop $RadioZrm
  ${NSD_CreateRadioButton} 10u 40u 100% 14u "小鹤双拼"
  Pop $RadioFlypy
  ${NSD_CreateRadioButton} 10u 56u 100% 14u "微软双拼（ing 是 ;）"
  Pop $RadioMspy
  ${NSD_CreateRadioButton} 10u 72u 100% 14u "搜狗双拼（ing 是 ;）"
  Pop $RadioSogou
  ${NSD_CreateRadioButton} 10u 88u 100% 14u "全拼（可以只打声母：wm → 我们）"
  Pop $RadioQuanpin
  StrCpy $RadioKeep ""
  ${Select} $Layout
    ${Case5} "zrm" "flypy" "mspy" "sogou" "quanpin"
    ${CaseElse}
      ; 设置里选了插件方案（智能ABC、导入的……）：默认保持不变。
      ${NSD_CreateRadioButton} 10u 104u 100% 14u "保持现在的打法（$Layout）"
      Pop $RadioKeep
  ${EndSelect}
  ${Select} $Layout
    ${Case} "flypy"
      ${NSD_Check} $RadioFlypy
    ${Case} "mspy"
      ${NSD_Check} $RadioMspy
    ${Case} "sogou"
      ${NSD_Check} $RadioSogou
    ${Case} "quanpin"
      ${NSD_Check} $RadioQuanpin
    ${Case} "zrm"
      ${NSD_Check} $RadioZrm
    ${CaseElse}
      ${If} $RadioKeep != ""
        ${NSD_Check} $RadioKeep
      ${Else}
        ${NSD_Check} $RadioZrm
      ${EndIf}
  ${EndSelect}
  !ifdef NOVA_HAS_STATIC_SKINS
    ${NSD_CreateCheckbox} 10u 126u 100% 14u "安装静态皮肤组件（可选，稍后可在插件中心离线补装）"
    Pop $SkinCheckbox
    ${NSD_SetState} $SkinCheckbox $InstallSkin
  !endif
  nsDialogs::Show
FunctionEnd

Function LayoutLeave
  !ifdef NOVA_HAS_STATIC_SKINS
    ${NSD_GetState} $SkinCheckbox $InstallSkin
  !endif
  ${If} $RadioKeep != ""
    ${NSD_GetState} $RadioKeep $0
    ${If} $0 == ${BST_CHECKED}
      Return
    ${EndIf}
  ${EndIf}
  StrCpy $Layout "zrm"
  ${NSD_GetState} $RadioFlypy $0
  ${If} $0 == ${BST_CHECKED}
    StrCpy $Layout "flypy"
  ${EndIf}
  ${NSD_GetState} $RadioMspy $0
  ${If} $0 == ${BST_CHECKED}
    StrCpy $Layout "mspy"
  ${EndIf}
  ${NSD_GetState} $RadioSogou $0
  ${If} $0 == ${BST_CHECKED}
    StrCpy $Layout "sogou"
  ${EndIf}
  ${NSD_GetState} $RadioQuanpin $0
  ${If} $0 == ${BST_CHECKED}
    StrCpy $Layout "quanpin"
  ${EndIf}
FunctionEnd

; 旧版 Nova（1.0.3 及以前）借用了小狼毫的身份：CLSID、Software\Rime\Weasel、%APPDATA%\Rime、
; System32\weasel.dll。只有 WeaselRoot 里确实是 Nova（有 nova.schema.yaml）时才动它，
; 真小狼毫的安装、注册表、用户目录一律不碰。
Function RemoveLegacyNova
  ReadRegStr $OldRoot HKLM "${LEGACY_KEY}" "WeaselRoot"
  ${If} $OldRoot == ""
  ${OrIfNot} ${FileExists} "$OldRoot\data\nova.schema.yaml"
    Return
  ${EndIf}
  DetailPrint "移除旧版 Nova：$OldRoot"
  ExecWait '"$OldRoot\WeaselServer.exe" /quit'
  Sleep 800
  ; 旧版自己的 WeaselSetup 注销旧 CLSID、删 System32\weasel.dll 和 HKLM\Software\Rime\Weasel。
  ${If} ${FileExists} "$OldRoot\WeaselSetup.exe"
    ExecWait '"$OldRoot\WeaselSetup.exe" /u'
  ${EndIf}
  StrCpy $0 "$INSTDIR\nova-${NOVA_VERSION}"
  ${If} $OldRoot != $0
    RMDir /r /REBOOTOK "$OldRoot"
  ${EndIf}
  SetRegView 64
  ReadRegStr $1 HKLM "${RUN_KEY}" "WeaselServer"
  StrCpy $2 $OldRoot
  ${If} $1 == "$2\WeaselServer.exe"
    DeleteRegValue HKLM "${RUN_KEY}" "WeaselServer"
  ${EndIf}
  SetRegView 32
FunctionEnd

; 第一次装新版时，把旧版 Nova 的设置和学到的词搬过来。旧的原样留着。
; 用户目录只搬 Nova 自己的东西（*.userdb、nova*、build\nova*），
; 不搬 default.custom.yaml 之类：那里可能是别的方案的配置（见 nova-windows#3）。
Function MigrateLegacy
  ReadRegStr $0 HKCU "${WEASEL_KEY}" "NovaLayout"
  ReadRegStr $1 HKCU "${LEGACY_KEY}" "NovaLayout"
  ${If} $0 != ""
  ${OrIf} $1 == ""
    Return
  ${EndIf}
  DetailPrint "迁移旧版 Nova 的设置"
  StrCpy $2 0
  loop:
    EnumRegValue $3 HKCU "${LEGACY_KEY}" $2
    StrCmp $3 "" done
    IntOp $2 $2 + 1
    StrCmp $3 "RimeUserDir" loop
    ClearErrors
    ReadRegStr $4 HKCU "${LEGACY_KEY}" $3
    ${IfNot} ${Errors}
      WriteRegStr HKCU "${WEASEL_KEY}" $3 $4
      Goto loop
    ${EndIf}
    ClearErrors
    ReadRegDWORD $4 HKCU "${LEGACY_KEY}" $3
    ${IfNot} ${Errors}
      WriteRegDWORD HKCU "${WEASEL_KEY}" $3 $4
    ${EndIf}
    Goto loop
  done:

  ${If} ${FileExists} "$APPDATA\Nova\*.*"
  ${OrIfNot} ${FileExists} "$APPDATA\Rime\*.*"
    Return
  ${EndIf}
  DetailPrint "迁移用户词库：$APPDATA\Rime → $APPDATA\Nova"
  CreateDirectory "$APPDATA\Nova\build"
  CopyFiles /SILENT "$APPDATA\Rime\*.userdb" "$APPDATA\Nova"
  CopyFiles /SILENT "$APPDATA\Rime\nova*" "$APPDATA\Nova"
  CopyFiles /SILENT "$APPDATA\Rime\build\nova*" "$APPDATA\Nova\build"
FunctionEnd

; 结束所有正在运行的 Nova 进程（含插件中心 NovaPlugins.exe、设置/部署器、服务端），
; 避免覆盖安装或卸载时触发文件占用导致“无法写入”。
Function StopNovaProcesses
  nsExec::Exec '"$SYSDIR\taskkill.exe" /F /T /IM NovaPlugins.exe'
  Pop $0
  nsExec::Exec '"$SYSDIR\taskkill.exe" /F /T /IM WeaselDeployer.exe'
  Pop $0
  nsExec::Exec '"$SYSDIR\taskkill.exe" /F /T /IM NovaServer.exe'
  Pop $0
  nsExec::Exec '"$SYSDIR\taskkill.exe" /F /T /IM WeaselServer.exe'
  Pop $0
  nsExec::Exec '"$SYSDIR\taskkill.exe" /F /T /IM rime_deployer.exe'
  Pop $0
  Sleep 300
FunctionEnd

; 卸载区不能直接 Call 安装区函数，提供 un. 前缀版本。
Function un.StopNovaProcesses
  nsExec::Exec '"$SYSDIR\taskkill.exe" /F /T /IM NovaPlugins.exe'
  Pop $0
  nsExec::Exec '"$SYSDIR\taskkill.exe" /F /T /IM WeaselDeployer.exe'
  Pop $0
  nsExec::Exec '"$SYSDIR\taskkill.exe" /F /T /IM NovaServer.exe'
  Pop $0
  nsExec::Exec '"$SYSDIR\taskkill.exe" /F /T /IM WeaselServer.exe'
  Pop $0
  nsExec::Exec '"$SYSDIR\taskkill.exe" /F /T /IM rime_deployer.exe'
  Pop $0
  Sleep 300
FunctionEnd

; 原子替换二进制文件：若原文件仍被资源管理器（TSF DLL / DefaultIcon 图标缓存）或杀毒软件短暂占用，
; Windows 允许重命名已映射的 exe/dll；将其改名为 *.old 并登记重启删除，再把新版写入原路径。
!macro RetireFile fname
  ${If} ${FileExists} "$INSTDIR\${fname}"
    Delete "$INSTDIR\${fname}"
    ${If} ${FileExists} "$INSTDIR\${fname}"
      System::Call 'kernel32::GetTickCount() i .r0'
      Rename "$INSTDIR\${fname}" "$INSTDIR\${fname}.$0.old"
      Delete /REBOOTOK "$INSTDIR\${fname}.$0.old"
    ${EndIf}
  ${EndIf}
!macroend

!macro SafeFile fname
  !insertmacro RetireFile "${fname}"
  File "${fname}"
!macroend

; 停掉正在跑的 Nova，删掉上一个版本的程序目录。
Function RemoveOld
  ReadRegStr $OldRoot HKLM "${WEASEL_KEY}" "WeaselRoot"
  ${If} $OldRoot != ""
  ${AndIf} ${FileExists} "$OldRoot\weasel.dll"
    DetailPrint "移除旧版本：$OldRoot"
    ; 服务进程以前叫 WeaselServer.exe，后来改名 NovaServer.exe（和小狼毫同名会让小狼毫不拉起自己的服务）。
    ${If} ${FileExists} "$OldRoot\NovaServer.exe"
      ExecWait '"$OldRoot\NovaServer.exe" /quit'
    ${EndIf}
    ${If} ${FileExists} "$OldRoot\WeaselServer.exe"
      ExecWait '"$OldRoot\WeaselServer.exe" /quit'
    ${EndIf}
    Sleep 500
    Call StopNovaProcesses
    ; 同版本原地覆盖时旧名字的文件不会被冲掉，得删；/quit 是异步的，要等进程退出后再删。
    Delete /REBOOTOK "$OldRoot\WeaselServer.exe"
    ; 同一版本重装就原地覆盖：正在被程序加载的 weasel*.dll 删不掉。
    StrCpy $0 "$INSTDIR\nova-${NOVA_VERSION}"
    ${If} $OldRoot != $0
      RMDir /r /REBOOTOK "$OldRoot"
    ${EndIf}
  ${Else}
    ; 即使注册表里没有旧记录，也先停掉可能残留的 Nova 进程。
    Call StopNovaProcesses
  ${EndIf}
FunctionEnd

Section "Nova"
  SectionIn RO
  Call MigrateLegacy
  Call RemoveLegacyNova
  Call RemoveOld

  WriteRegStr HKLM "${WEASEL_KEY}" "InstallDir" "$INSTDIR"
  WriteRegStr HKCU "${WEASEL_KEY}" "NovaLayout" "$Layout"
  WriteRegStr HKCU "${WEASEL_KEY}\Updates" "CheckForUpdates" "0"

  StrCpy $INSTDIR "${NOVA_ROOT}"
  SetOverwrite on
  SetOutPath $INSTDIR
  Delete "$INSTDIR\*.old"
  ; 同版重装先移走旧文件，避免降级或取消勾选后继续加载旧组件。
  !insertmacro RetireFile "NovaSkinRenderer.dll"
  !insertmacro RetireFile "components\NovaSkinRenderer.payload"
  ${If} ${FileExists} "$INSTDIR\NovaSkinRenderer.dll"
  ${OrIf} ${FileExists} "$INSTDIR\components\NovaSkinRenderer.payload"
    MessageBox MB_OK|MB_ICONSTOP "旧版静态皮肤组件仍被占用，请注销后重新安装。" /SD IDOK
    Abort
  ${EndIf}
  !ifdef NOVA_HAS_STATIC_SKINS
    ${If} $InstallSkin == ${BST_CHECKED}
      File "NovaSkinRenderer.dll"
    ${Else}
      SetOutPath "$INSTDIR\components"
      File /oname=NovaSkinRenderer.payload "NovaSkinRenderer.dll"
      SetOutPath "$INSTDIR"
    ${EndIf}
  !endif
  File "LICENSE.txt"
  File "start_service.bat"
  File "stop_service.bat"
  !insertmacro SafeFile "weasel.dll"
  !insertmacro SafeFile "weaselx64.dll"
  !insertmacro SafeFile "WeaselDeployer.exe"
  !insertmacro SafeFile "NovaPlugins.exe"
  !insertmacro SafeFile "NovaServer.exe"
  !insertmacro SafeFile "WeaselSetup.exe"
  File "WeaselLanguageProfile.ps1"
  !insertmacro SafeFile "rime.dll"
  !insertmacro SafeFile "rime_deployer.exe"  ; 设置窗口换辅助码时用它在本机编译词库
  !insertmacro SafeFile "ggml.dll"
  !insertmacro SafeFile "ggml-base.dll"
  Delete "$INSTDIR\ggml-cpu-*.dll"
  File /nonfatal "ggml-cpu-*.dll"
  Delete "$INSTDIR\WinSparkle.dll"  ; 1.0.2 起不再自动更新

  SetOutPath $INSTDIR\data
  File /r "nova-data\*.*"

  SetOutPath $INSTDIR
  ; /s：注册成简体中文输入法，不弹选项窗口。记录退出码以便在完成页提示异常。
  StrCpy $SetupExit "0"
  ExecWait '"$INSTDIR\WeaselSetup.exe" /s' $SetupExit
  ${If} $SetupExit == 2
    DetailPrint "提示：未能自动把 Nova 星语加入系统输入法列表（常见于精简版 Windows），稍后可在系统设置中手动添加。"
  ${ElseIf} $SetupExit != 0
    DetailPrint "警告：注册输入法返回错误码 $SetupExit，请查看 %TEMP%\Nova\nova_setup.log。"
  ${EndIf}

  WriteRegStr HKLM "${REG_UNINST_KEY}" "DisplayName" "Nova 星语输入法"
  WriteRegStr HKLM "${REG_UNINST_KEY}" "DisplayIcon" '"$INSTDIR\NovaServer.exe"'
  WriteRegStr HKLM "${REG_UNINST_KEY}" "DisplayVersion" "${NOVA_VERSION}"
  WriteRegStr HKLM "${REG_UNINST_KEY}" "UninstallString" '"$INSTDIR\uninstall.exe"'
  WriteRegStr HKLM "${REG_UNINST_KEY}" "Publisher" "nova-ime"
  WriteRegStr HKLM "${REG_UNINST_KEY}" "URLInfoAbout" "https://github.com/nova-ime/nova-windows"
  WriteRegDWORD HKLM "${REG_UNINST_KEY}" "NoModify" 1
  WriteRegDWORD HKLM "${REG_UNINST_KEY}" "NoRepair" 1
  WriteUninstaller "$INSTDIR\uninstall.exe"

  ; .novaplugin 文件关联：双击在独立插件中心导入插件（NovaPlugins.exe）。
  SetRegView 64
  WriteRegStr HKLM "Software\Classes\.novaplugin" "" "Nova.Plugin"
  WriteRegStr HKLM "Software\Classes\Nova.Plugin" "" "Nova 星语插件"
  WriteRegStr HKLM "Software\Classes\Nova.Plugin\DefaultIcon" "" '"$INSTDIR\NovaPlugins.exe",0'
  WriteRegStr HKLM "Software\Classes\Nova.Plugin\shell\open\command" "" '"$INSTDIR\NovaPlugins.exe" "%1"'
  SetRegView 32
  System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, p 0, p 0)'

  DetailPrint "准备方案（第一次约半分钟；用别的辅助码时约一分钟）……"
  StrCpy $DeployExit "0"
  ExecWait '"$INSTDIR\WeaselDeployer.exe" /deploy' $DeployExit
  ${If} $DeployExit != 0
    DetailPrint "警告：方案初始化返回错误码 $DeployExit，请查看 %TEMP%\Nova 日志。"
  ${EndIf}

  StrCpy $FinishText "在任务栏输入法列表里选「Nova 星语」就能用。$\r$\n$\r$\n覆盖升级后建议注销重登，让已打开的程序加载新版。"
  ${If} $SetupExit == 2
    StrCpy $FinishText "Nova 星语文件已安装，但未能自动加入系统输入法列表（常见于精简版系统）。$\r$\n$\r$\n请打开「Windows 设置 → 时间和语言 → 语言和区域 → 中文 → 选项 → 添加键盘」，手动勾选「Nova 星语」。"
  ${ElseIf} $SetupExit != 0
    StrCpy $FinishText "警告：输入法注册未完全成功（错误码 $SetupExit），可能无法切换或打字。$\r$\n$\r$\n请以管理员身份重试，或导出 %TEMP%\Nova\nova_setup.log 反馈排查。"
  ${ElseIf} $DeployExit != 0
    StrCpy $FinishText "警告：方案初始化未完成（错误码 $DeployExit），可能导致无候选词。$\r$\n$\r$\n请检查显卡/系统组件或导出 %TEMP%\Nova 日志反馈排查。"
  ${EndIf}

  SetRegView 64
  WriteRegStr HKLM "${RUN_KEY}" "NovaServer" "$INSTDIR\NovaServer.exe"
  SetRegView 32
  Exec "$INSTDIR\NovaServer.exe"

  SetShellVarContext all
  CreateDirectory "$SMPROGRAMS\Nova 星语"
  CreateShortCut "$SMPROGRAMS\Nova 星语\设置.lnk" "$INSTDIR\WeaselDeployer.exe" "/nova" "$INSTDIR\WeaselDeployer.exe" 0
  CreateShortCut "$SMPROGRAMS\Nova 星语\插件中心.lnk" "$INSTDIR\NovaPlugins.exe" "" "$INSTDIR\NovaPlugins.exe" 0
  CreateShortCut "$SMPROGRAMS\Nova 星语\使用说明.lnk" "$INSTDIR\data\help.html"
  CreateShortCut "$SMPROGRAMS\Nova 星语\设置文件夹.lnk" "$INSTDIR\NovaServer.exe" "/userdir" "$SYSDIR\shell32.dll" 126
  CreateShortCut "$SMPROGRAMS\Nova 星语\重新加载设置.lnk" "$INSTDIR\WeaselDeployer.exe" "/deploy" "$SYSDIR\shell32.dll" 144
  CreateShortCut "$SMPROGRAMS\Nova 星语\卸载 Nova 星语.lnk" "$INSTDIR\uninstall.exe" "" "$INSTDIR\uninstall.exe" 0
SectionEnd

;--------------------------------

Section "Uninstall"
  ExecWait '"$INSTDIR\NovaServer.exe" /quit'
  Sleep 400
  Call un.StopNovaProcesses
  ExecWait '"$INSTDIR\WeaselSetup.exe" /u'

  DeleteRegKey HKLM "${WEASEL_KEY}"
  DeleteRegKey HKLM "${REG_UNINST_KEY}"
  SetRegView 64
  DeleteRegValue HKLM "${RUN_KEY}" "NovaServer"
  DeleteRegKey HKLM "Software\Classes\.novaplugin"
  DeleteRegKey HKLM "Software\Classes\Nova.Plugin"
  SetRegView 32
  System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, p 0, p 0)'

  SetOutPath $TEMP
  RMDir /r /REBOOTOK "$INSTDIR"
  ${GetParent} "$INSTDIR" $0
  RMDir "$0"
  SetShellVarContext all
  RMDir /r "$SMPROGRAMS\Nova 星语"
  SetRebootFlag true
SectionEnd
