[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$Deployer,
    [Parameter(Mandatory = $true)][string]$PluginPackage,
    [Parameter(Mandatory = $true)][string]$Receipt
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

# This test deliberately changes HKCU settings and starts a real UI: disposable runners only.
if ($env:GITHUB_ACTIONS -cne 'true' -or $env:RUNNER_ENVIRONMENT -cne 'github-hosted') {
    throw 'Settings UI smoke test is allowed only on a disposable GitHub-hosted Actions runner.'
}
if ([Environment]::OSVersion.Platform -ne [PlatformID]::Win32NT) { throw 'Windows is required.' }
$Deployer = (Resolve-Path -LiteralPath $Deployer).Path
$PluginPackage = (Resolve-Path -LiteralPath $PluginPackage).Path
$Receipt = [IO.Path]::GetFullPath($Receipt)
if ([IO.Path]::GetFileName($Deployer) -cne 'WeaselDeployer.exe') { throw 'Expected WeaselDeployer.exe.' }
$Plugins = (Resolve-Path -LiteralPath (Join-Path ([IO.Path]::GetDirectoryName($Deployer)) 'NovaPlugins.exe')).Path

Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
public static class NovaSettingsSmoke {
    public delegate bool EnumProc(IntPtr hwnd, IntPtr data);
    [StructLayout(LayoutKind.Sequential)] public struct Rect { public int Left, Top, Right, Bottom; }
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc callback, IntPtr data);
    [DllImport("user32.dll")] static extern bool EnumChildWindows(IntPtr parent, EnumProc callback, IntPtr data);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetClassName(IntPtr hwnd, StringBuilder text, int count);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr hwnd);
    [DllImport("user32.dll")] public static extern bool IsWindowEnabled(IntPtr hwnd);
    [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr hwnd, out Rect rect);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr hwnd, out Rect rect);
    [DllImport("user32.dll")] public static extern int MapWindowPoints(IntPtr from, IntPtr to, ref Rect rect, uint count);
    [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr hwnd, int id);
    [DllImport("user32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
    static extern IntPtr SendMessageTimeout(IntPtr hwnd, uint msg, IntPtr wp, IntPtr lp, uint flags, uint timeout, out IntPtr result);
    [DllImport("user32.dll", CharSet=CharSet.Unicode, SetLastError=true, EntryPoint="SendMessageTimeoutW")]
    static extern IntPtr SendTextTimeout(IntPtr hwnd, uint msg, IntPtr wp, StringBuilder lp, uint flags, uint timeout, out IntPtr result);
    public static long Send(IntPtr hwnd, uint msg, long wp, long lp) {
        IntPtr result;
        if (SendMessageTimeout(hwnd, msg, new IntPtr(wp), new IntPtr(lp), 2, 5000, out result) == IntPtr.Zero)
            throw new InvalidOperationException("SendMessageTimeout failed: " + msg);
        return result.ToInt64();
    }
    public static IntPtr Window(uint expectedPid, string expectedClass) {
        IntPtr found = IntPtr.Zero;
        EnumWindows((h, d) => { uint pid; GetWindowThreadProcessId(h, out pid);
            if (pid == expectedPid && Class(h) == expectedClass) found = h;
            return true; }, IntPtr.Zero);
        return found;
    }
    public static IntPtr[] Children(IntPtr parent) {
        var items = new List<IntPtr>();
        EnumChildWindows(parent, (h, d) => { items.Add(h); return true; }, IntPtr.Zero);
        return items.ToArray();
    }
    public static string Class(IntPtr hwnd) { var text = new StringBuilder(256); GetClassName(hwnd, text, text.Capacity); return text.ToString(); }
    public static string Text(IntPtr hwnd) {
        var text = new StringBuilder(4096); IntPtr result;
        if (SendTextTimeout(hwnd, 0xD, new IntPtr(text.Capacity), text, 2, 5000, out result) == IntPtr.Zero)
            throw new InvalidOperationException("Cannot read window/control text");
        return text.ToString();
    }
    public static void SetText(IntPtr hwnd, string value) {
        var text = new StringBuilder(value); IntPtr result;
        if (SendTextTimeout(hwnd, 0xC, IntPtr.Zero, text, 2, 5000, out result) == IntPtr.Zero || result == IntPtr.Zero)
            throw new InvalidOperationException("Cannot set search text");
    }
    public static string[] Entries(IntPtr combo) {
        int count = checked((int)Send(combo, 0x146, 0, 0));
        if (count < 0 || count > 20) throw new InvalidOperationException("Invalid combo count");
        var entries = new List<string>();
        for (int i = 0; i < count; ++i) {
            int length = checked((int)Send(combo, 0x149, i, 0));
            if (length < 0 || length > 4096) throw new InvalidOperationException("Invalid combo text length");
            var text = new StringBuilder(length + 1); IntPtr result;
            if (SendTextTimeout(combo, 0x148, new IntPtr(i), text, 2, 5000, out result) == IntPtr.Zero || result.ToInt64() < 0)
                throw new InvalidOperationException("Cannot read combo text");
            entries.Add(text.ToString());
        }
        return entries.ToArray();
    }
}
'@
function Assert-True([bool]$Condition, [string]$Message) {
    if (!$Condition) { throw $Message }
    $script:checks++
}
function Assert-InClient([IntPtr]$Window, [IntPtr]$Control) {
    $client = [NovaSettingsSmoke+Rect]::new()
    $rect = [NovaSettingsSmoke+Rect]::new()
    Assert-True ([NovaSettingsSmoke]::IsWindowVisible($Control)) "Control is hidden: $([NovaSettingsSmoke]::Text($Control))"
    Assert-True ([NovaSettingsSmoke]::GetClientRect($Window, [ref]$client)) 'Cannot read client bounds.'
    Assert-True ([NovaSettingsSmoke]::GetWindowRect($Control, [ref]$rect)) 'Cannot read control bounds.'
    [void][NovaSettingsSmoke]::MapWindowPoints([IntPtr]::Zero, $Window, [ref]$rect, 2)
    Assert-True ($rect.Left -ge 0 -and $rect.Top -ge 0 -and $rect.Right -le $client.Right -and $rect.Bottom -le $client.Bottom -and $rect.Right -gt $rect.Left -and $rect.Bottom -gt $rect.Top) "Control outside client: $([NovaSettingsSmoke]::Text($Control))"
}
function Open-Window([string]$Exe, [string]$Arguments, [string]$Class, [string]$Title) {
    Assert-True ($null -eq $script:process) 'A test-owned process is still open.'
    $script:process = Start-Process -FilePath $Exe -ArgumentList $Arguments -PassThru
    $deadline = [DateTime]::UtcNow.AddSeconds(20)
    do {
        $window = [NovaSettingsSmoke]::Window([uint32]$script:process.Id, $Class)
        if ($window -ne [IntPtr]::Zero -and [NovaSettingsSmoke]::IsWindowVisible($window)) { break }
        if ($script:process.HasExited) { throw "Process exited before creating $Class : $($script:process.ExitCode)" }
        Start-Sleep -Milliseconds 100
    } while ([DateTime]::UtcNow -lt $deadline)
    Assert-True ($window -ne [IntPtr]::Zero -and [NovaSettingsSmoke]::IsWindowVisible($window)) "$Class did not appear."
    Assert-True ([NovaSettingsSmoke]::Text($window) -ceq $Title) "Wrong $Class title."
    return $window
}
function Close-Window([IntPtr]$Window) {
    [void][NovaSettingsSmoke]::Send($Window, 0x10, 0, 0)
    # NovaPlugins joins its automatic background market fetch when the window closes.
    Assert-True ($script:process.WaitForExit(60000)) 'Settings process did not close within 60 seconds.'
    Assert-True ($script:process.ExitCode -eq 0) 'Settings process returned a failure code.'
    $script:process.Dispose()
    $script:process = $null
}
function Get-PackageFiles([string]$Path) {
    Assert-True ([IO.Path]::GetExtension($Path) -ieq '.novaplugin') 'Expected an independent .novaplugin ZIP package.'
    $expectedNames = @('README.md', 'hook.lua', 'manifest.yaml')
    $files = [ordered]@{}
    $archive = [IO.Compression.ZipFile]::OpenRead($Path)
    $sha = [Security.Cryptography.SHA256]::Create()
    try {
        Assert-True ($archive.Entries.Count -eq $expectedNames.Count) 'Letter-cursor package must contain exactly README.md, hook.lua and manifest.yaml; no executable or extra entries.'
        foreach ($entry in $archive.Entries) {
            $name = $entry.FullName
            Assert-True ($expectedNames -ccontains $name -and !$files.Contains($name)) "Unexpected, duplicate or unsafe package entry: $name"
            Assert-True ($entry.Length -gt 0 -and $entry.Length -le 2MB) "Invalid text payload length: $name"
            $stream = $entry.Open()
            $buffer = [IO.MemoryStream]::new()
            try { $stream.CopyTo($buffer); $bytes = $buffer.ToArray() }
            finally { $stream.Dispose(); $buffer.Dispose() }
            Assert-True ($bytes.Length -eq $entry.Length) "ZIP length mismatch: $name"
            $text = [Text.UTF8Encoding]::new($false, $true).GetString($bytes)
            Assert-True ($text.IndexOf([char]0) -lt 0 -and !$text.StartsWith('MZ', [StringComparison]::Ordinal)) "Package entry is not plain UTF-8 data: $name"
            if ($name -ceq 'manifest.yaml') {
                Assert-True ($text -cmatch '(?m)^id:[ \t]*keymap-letter-cursor[ \t]*\r?$') 'Package manifest has the wrong plugin ID.'
                Assert-True ($text -cmatch '(?m)^type:[ \t]*hook[ \t]*\r?$') 'Package manifest is not a hook plugin.'
            }
            $files[$name] = [ordered]@{ length = $bytes.Length; sha256 = [BitConverter]::ToString($sha.ComputeHash($bytes)).Replace('-', '').ToLowerInvariant() }
        }
    } finally { $sha.Dispose(); $archive.Dispose() }
    return $files
}
function Assert-FreshImport([string]$PluginDir, [string]$SettingsFile, [string]$BundledDir) {
    Assert-True (!(Test-Path -LiteralPath $PluginDir)) "Refusing to overwrite an existing user plugin: $PluginDir"
    Assert-True (!(Test-Path -LiteralPath $SettingsFile)) "Fresh settings smoke requires an absent TSV: $SettingsFile"
    Assert-True (!(Test-Path -LiteralPath $BundledDir)) "Host must not contain the old bundled letter-cursor plugin directory: $BundledDir"
}
function Assert-ImportedPayload([string]$Directory, $Expected) {
    Assert-True (Test-Path -LiteralPath $Directory -PathType Container) 'Local import did not create the user plugin directory.'
    Assert-True (((Get-Item -LiteralPath $Directory -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) -eq 0) 'Imported plugin directory must not be a link.'
    $items = @(Get-ChildItem -LiteralPath $Directory -Force)
    Assert-True ($items.Count -eq $Expected.Count) 'Imported payload file set differs from the package.'
    $verified = [ordered]@{}
    foreach ($item in $items) {
        Assert-True (!$item.PSIsContainer -and ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -eq 0) "Imported payload must contain only regular data files: $($item.Name)"
        Assert-True (@($Expected.Keys) -ccontains $item.Name) "Unexpected imported payload (executables are forbidden): $($item.Name)"
        $digest = (Get-FileHash -LiteralPath $item.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
        Assert-True ($item.Length -eq $Expected[$item.Name].length -and $digest -ceq $Expected[$item.Name].sha256) "Imported payload differs from ZIP bytes: $($item.Name)"
        $verified[$item.Name] = [ordered]@{ length = $item.Length; package_sha256 = $Expected[$item.Name].sha256; installed_sha256 = $digest }
    }
    return $verified
}
function Wait-LocalImport([IntPtr]$Window, [string]$Manifest) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $deadline = [DateTime]::UtcNow.AddSeconds(60)
    do {
        if ($script:process.HasExited) { throw "Import process exited before completion: $($script:process.ExitCode)" }
        $ownedWindow = [NovaSettingsSmoke]::Window([uint32]$script:process.Id, 'NovaPluginsCenterWindow')
        Assert-True ($ownedWindow -eq $Window -and [NovaSettingsSmoke]::IsWindowVisible($Window)) 'The test-owned import window disappeared.'
        $result.import.status_text = [NovaSettingsSmoke]::Text([NovaSettingsSmoke]::GetDlgItem($Window, 3031))
        $result.import.manifest_found = Test-Path -LiteralPath $Manifest -PathType Leaf
        $result.import.toolbar_idle = [NovaSettingsSmoke]::IsWindowEnabled([NovaSettingsSmoke]::GetDlgItem($Window, 3007))
        $details = @([NovaSettingsSmoke]::Children($Window) | Where-Object {
            [NovaSettingsSmoke]::IsWindowVisible($_) -and [NovaSettingsSmoke]::Class($_) -eq 'Static' -and [NovaSettingsSmoke]::Text($_) -match 'ID：keymap-letter-cursor(?:\s|$)'
        })
        $result.import.selected_plugin_details = ($details.Count -eq 1)
        if ($result.import.status_text.StartsWith('没有导入 ', [StringComparison]::Ordinal)) { throw $result.import.status_text }
        # Market callbacks can replace the status text; completion uses import-owned state, then exact payload hashes.
        if ($result.import.manifest_found -and $result.import.toolbar_idle -and $result.import.selected_plugin_details) {
            $result.import.elapsed_ms = $timer.ElapsedMilliseconds
            $result.import.status = 'completed'
            return
        }
        Start-Sleep -Milliseconds 100
    } while ([DateTime]::UtcNow -lt $deadline)
    throw "Local import did not finish within 60 seconds; status: $($result.import.status_text)"
}
function Open-PluginSettings {
    $window = Open-Window $Plugins '/plugins' 'NovaPluginsCenterWindow' 'Nova 插件中心'
    [void][NovaSettingsSmoke]::Send([NovaSettingsSmoke]::GetDlgItem($window, 3001), 0xF5, 0, 0) # BM_CLICK: installed page
    $category = [NovaSettingsSmoke]::GetDlgItem($window, 3003)
    $hookCategory = [Array]::IndexOf([NovaSettingsSmoke]::Entries($category), '功能钩子')
    Assert-True ($hookCategory -ge 0) 'Hook category is missing.'
    [void][NovaSettingsSmoke]::Send($category, 0x14E, $hookCategory, 0)
    [void][NovaSettingsSmoke]::Send($window, 0x111, (0x10000 -bor 3003), $category.ToInt64()) # CBN_SELCHANGE
    $search = [NovaSettingsSmoke]::GetDlgItem($window, 3004)
    [NovaSettingsSmoke]::SetText($search, 'keymap-letter-cursor')
    Assert-True ([NovaSettingsSmoke]::Text($search) -ceq 'keymap-letter-cursor') 'Plugin ID search failed.'
    $list = [NovaSettingsSmoke]::GetDlgItem($window, 3010)
    # A nonempty category removes owner-drawn group headers; the ID filter must leave exactly one plugin.
    Assert-True ([NovaSettingsSmoke]::Send($list, 0x18B, 0, 0) -eq 1) 'Expected exactly one installed letter-cursor hook plugin.'
    Assert-True ([NovaSettingsSmoke]::Send($list, 0x186, 0, 0) -eq 0) 'Cannot select the filtered plugin.'
    [void][NovaSettingsSmoke]::Send($window, 0x111, (0x10000 -bor 3010), $list.ToInt64()) # LBN_SELCHANGE
    $visible = @([NovaSettingsSmoke]::Children($window) | Where-Object { [NovaSettingsSmoke]::IsWindowVisible($_) })
    Assert-True (@($visible | Where-Object { [NovaSettingsSmoke]::Class($_) -eq 'Static' -and [NovaSettingsSmoke]::Text($_) -match 'ID：keymap-letter-cursor(?:\s|$)' }).Count -eq 1) 'Plugin details do not identify keymap-letter-cursor.'
    foreach ($text in @('插件设置', '修饰键', '定位方式', '处理范围', '定位优先级')) {
        Assert-True (@($visible | Where-Object { [NovaSettingsSmoke]::Text($_) -ceq $text }).Count -eq 1) "Missing plugin setting label: $text"
    }
    foreach ($setting in $settings) {
        $control = [NovaSettingsSmoke]::GetDlgItem($window, $setting.id)
        Assert-True ([NovaSettingsSmoke]::Class($control) -eq 'ComboBox') "Missing dropdown: $($setting.key)"
        Assert-InClient $window $control
        $entries = @([NovaSettingsSmoke]::Entries($control))
        Assert-True (($entries -join '|') -ceq ($setting.entries -join '|')) "Wrong $($setting.key) entries: $($entries -join '|')"
        Assert-True (@($entries | Where-Object { $_ -match 'Ctrl\s*\+?\s*Alt|默认' }).Count -eq 0) 'Plugin dropdown contains obsolete CtrlAlt/default text.'
        $result[$setting.key + '_entries'] = $entries
    }
    return $window
}
function Assert-Saved([string]$Key, [string]$Value) {
    Assert-True (Test-Path -LiteralPath $settingsPath -PathType Leaf) 'The real settings handler did not create the plugin TSV.'
    $rows = @([IO.File]::ReadAllLines($settingsPath, [Text.Encoding]::UTF8) | Where-Object { $_.StartsWith($Key + "`t", [StringComparison]::Ordinal) })
    Assert-True ($rows.Count -eq 1 -and $rows[0] -ceq ($Key + "`t" + $Value)) "Plugin TSV did not persist $Key=$Value"
}
$script:checks = 0
$script:process = $null
$settings = @(
    @{ id = 3200; key = 'modifier'; entries = @('Ctrl', 'Alt', '关闭'); values = @('ctrl', 'alt', 'off'); default = 0 },
    @{ id = 3201; key = 'mode'; entries = @('任意字母后', '片段前', '片段后'); values = @('any', 'before', 'after'); default = 1 },
    @{ id = 3202; key = 'scope'; entries = @('仅命中字母', '全部字母'); values = @('matched', 'all'); default = 0 },
    @{ id = 3203; key = 'priority'; entries = @('从左到右', '低确定性优先'); values = @('left', 'uncertain'); default = 0 },
    @{ id = 3204; key = 'hook'; entries = @('禁用', '开启'); values = @('off', 'on'); default = 0 }
)
# Match WeaselUserDataPath(): REG_SZ RimeUserDir, otherwise %AppData%\Nova. Read only; no legacy locator DWORD fixtures.
$userRoot = Join-Path ([Environment]::GetFolderPath('ApplicationData')) 'Nova'
$key = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey('Software\Nova')
if ($null -ne $key) {
    try {
        if ($key.GetValueNames() -contains 'RimeUserDir' -and $key.GetValueKind('RimeUserDir') -eq [Microsoft.Win32.RegistryValueKind]::String) {
            $configured = [string]$key.GetValue('RimeUserDir')
            if ($configured.Length -gt 0) { $userRoot = $configured }
        }
    } finally { $key.Dispose() }
}
$settingsPath = [IO.Path]::GetFullPath((Join-Path $userRoot 'plugin_settings/keymap-letter-cursor.tsv'))
$pluginPath = [IO.Path]::GetFullPath((Join-Path $userRoot 'plugins/keymap-letter-cursor'))
$manifestPath = Join-Path $pluginPath 'manifest.yaml'
$bundledPluginPath = Join-Path ([IO.Path]::GetDirectoryName($Deployer)) 'data/plugins/keymap-letter-cursor'
$result = [ordered]@{
    status = 'running'; deployer = $Deployer; sha256 = (Get-FileHash -LiteralPath $Deployer).Hash
    plugins = $Plugins; plugins_sha256 = (Get-FileHash -LiteralPath $Plugins).Hash
    plugin_id = 'keymap-letter-cursor'; plugin_path = $pluginPath; settings_path = $settingsPath; checks = 0; error = $null
    plugin_package = $PluginPackage; plugin_package_sha256 = $null; package_files = $null; imported_files = $null
    bundled_plugin_path = $bundledPluginPath; letter_cursor_plugin_bundled = $null; fresh_user_plugin = $false; fresh_settings = $false
    import = [ordered]@{ status = 'not-started'; arguments = ('--import "' + $PluginPackage + '"'); pid = $null; timeout_seconds = 60; elapsed_ms = $null; status_text = $null; manifest_found = $false; toolbar_idle = $false; selected_plugin_details = $false; payload_sha256_matches = $false }
    scope = 'Installed unbundled host imports the independent data-only .novaplugin through the real --import window; bounded completion and exact ZIP-to-user-payload SHA256. Real core/settings controls, manifest defaults, TSV persistence and reopen. Rejects existing target plugin/TSV; leaves this run''s fresh data on the disposable runner. Does not validate capture, candidate navigation or visual pixels.'
}
try {
    Assert-FreshImport $pluginPath $settingsPath $bundledPluginPath
    $result.fresh_user_plugin = $true
    $result.fresh_settings = $true
    $result.letter_cursor_plugin_bundled = $false
    $result.plugin_package_sha256 = (Get-FileHash -LiteralPath $PluginPackage -Algorithm SHA256).Hash.ToLowerInvariant()
    $packageFiles = Get-PackageFiles $PluginPackage
    $result.package_files = $packageFiles
    Assert-True (@(Get-Process -Name NovaPlugins, WeaselDeployer -ErrorAction SilentlyContinue).Count -eq 0) 'Runner already has a settings/plugin process; refusing singleton import forwarding.'
    $result.import.status = 'running'
    $window = Open-Window $Plugins $result.import.arguments 'NovaPluginsCenterWindow' 'Nova 插件中心'
    $result.import.pid = $script:process.Id
    Wait-LocalImport $window $manifestPath
    $result.imported_files = Assert-ImportedPayload $pluginPath $packageFiles
    $result.import.payload_sha256_matches = $true
    Assert-True (!(Test-Path -LiteralPath $settingsPath)) 'Import must preserve absent settings for manifest-default checks.'
    Assert-True (!(Test-Path -LiteralPath $bundledPluginPath)) 'Local import must not recreate the old bundled plugin directory.'
    Close-Window $window

    $window = Open-Window $Deployer '/nova' 'NovaSettingsWindow' 'Nova 星语 设置'
    $manage = [NovaSettingsSmoke]::GetDlgItem($window, 161)
    Assert-True ([NovaSettingsSmoke]::Text($manage) -ceq '打开插件中心…') 'Missing input-page plugin center entry.'
    Assert-InClient $window $manage
    Assert-True (![NovaSettingsSmoke]::IsWindowVisible([NovaSettingsSmoke]::GetDlgItem($window, 120))) 'Options must initially be hidden.'
    [void][NovaSettingsSmoke]::Send([NovaSettingsSmoke]::GetDlgItem($window, 102), 0xF5, 0, 0) # Core pages are owner-drawn buttons, not a tab control.
    foreach ($id in @(120, 121, 122, 162, 170, 171, 172, 173)) {
        $control = [NovaSettingsSmoke]::GetDlgItem($window, $id)
        Assert-True ([NovaSettingsSmoke]::Class($control) -eq 'Button') "Missing core option button: $id"
        Assert-InClient $window $control
    }
    $visibleText = @([NovaSettingsSmoke]::Children($window) | Where-Object { [NovaSettingsSmoke]::IsWindowVisible($_) } | ForEach-Object { [NovaSettingsSmoke]::Text($_) })
    foreach ($obsolete in @('字母定位', '修饰键：', '定位方式：', '接管范围：')) {
        Assert-True ($visibleText -cnotcontains $obsolete) "Obsolete builtin locator label remains: $obsolete"
    }
    Close-Window $window

    Assert-True (!(Test-Path -LiteralPath $settingsPath)) 'Fresh settings were created before manifest defaults could be checked.'
    $window = Open-PluginSettings
    foreach ($setting in $settings) {
        Assert-True ([NovaSettingsSmoke]::Send([NovaSettingsSmoke]::GetDlgItem($window, $setting.id), 0x147, 0, 0) -eq $setting.default) "Wrong manifest default: $($setting.key)"
    }
    foreach ($setting in $settings) {
        $combo = [NovaSettingsSmoke]::GetDlgItem($window, $setting.id)
        for ($i = 0; $i -lt $setting.values.Count; $i++) {
            Assert-True ([NovaSettingsSmoke]::Send($combo, 0x14E, $i, 0) -eq $i) "Cannot select $($setting.key) index $i"
            [void][NovaSettingsSmoke]::Send($window, 0x111, (0x10000 -bor $setting.id), $combo.ToInt64()) # CBN_SELCHANGE
            Assert-Saved $setting.key $setting.values[$i]
        }
    }
    Close-Window $window
    $window = Open-PluginSettings
    foreach ($setting in $settings) {
        Assert-True ([NovaSettingsSmoke]::Send([NovaSettingsSmoke]::GetDlgItem($window, $setting.id), 0x147, 0, 0) -eq ($setting.values.Count - 1)) "$($setting.key) did not persist after reopen."
        Assert-Saved $setting.key $setting.values[-1]
    }
    Close-Window $window
    $result.status = 'passed'
} catch {
    $result.status = 'failed'
    if ($result.import.status -eq 'running') { $result.import.status = 'failed' }
    $result.error = $_.Exception.Message
    throw
} finally {
    if ($null -ne $script:process) {
        # Only this test's exact child may be stopped, and only behind the hosted-runner gate.
        if (!$script:process.HasExited) { $script:process.Kill(); [void]$script:process.WaitForExit(10000) }
        $script:process.Dispose()
    }
    $result.checks = $script:checks
    New-Item -ItemType Directory -Force ([IO.Path]::GetDirectoryName($Receipt)) | Out-Null
    $result | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $Receipt -Encoding utf8
    Write-Host "Settings UI smoke: $($result.status), $script:checks checks; receipt: $Receipt"
}
