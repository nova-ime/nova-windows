[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$Installer,
    [Parameter(Mandatory = $true)]
    [string]$BuildSources,
    [ValidateNotNullOrEmpty()][string]$Version = $env:NOVA_VERSION
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

# This changes machine-wide IME registration: never run on a workstation/self-hosted runner.
if ($env:GITHUB_ACTIONS -cne 'true' -or $env:RUNNER_ENVIRONMENT -cne 'github-hosted') {
    throw 'Installer smoke test is allowed only on a disposable GitHub-hosted Actions runner.'
}
if ([Environment]::OSVersion.Platform -ne [PlatformID]::Win32NT) { throw 'Windows is required.' }
if (!$env:RUNNER_TEMP -or !$env:NOVA_ROOT) { throw 'RUNNER_TEMP and NOVA_ROOT are required.' }
$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$principal = [Security.Principal.WindowsPrincipal]::new($identity)
if (!$principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'The GitHub-hosted runner must already be elevated; no interactive UAC is permitted.'
}
$repo = (Resolve-Path "$PSScriptRoot/../..").Path
$root = (Resolve-Path $env:NOVA_ROOT).Path
$Installer = (Resolve-Path -LiteralPath $Installer).Path
$BuildSources = (Resolve-Path -LiteralPath $BuildSources).Path
$installBase = Join-Path (Resolve-Path $env:RUNNER_TEMP).Path 'Nova Installer Acceptance'
$installedRoot = $null
$stagedData = Join-Path $repo 'output/nova-data'
$logs = Join-Path $root 'logs'
New-Item -ItemType Directory -Force $logs | Out-Null
$receiptPath = Join-Path $logs 'install-smoke.json'
$receipt = [ordered]@{
    status = 'running'
    started_at_utc = [DateTime]::UtcNow.ToString('o')
    github_hosted = $env:RUNNER_ENVIRONMENT
    installer = $Installer
    build_sources = $BuildSources
    installed_root = $installedRoot
    installer_arguments = $null
    installer_exit_code = $null
    registry_weasel_root = $null
    data_files_verified = 0
    native_binaries_verified = 0
    server_stop = 'not attempted'
    error = $null
    scope = 'Fresh silent installation, installed file SHA256 and HKLM32 registration. Actual application input UI is not tested. No logoff, restart or uninstall.'
}

function Get-Digest([string]$Path) {
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}
function Get-ManifestPath([string]$Base, [string]$Relative) {
    if ([string]::IsNullOrWhiteSpace($Relative) -or $Relative -match '(^[\\/]|[:]|(^|[\\/])[.]{1,2}([\\/]|$))') {
        throw "Invalid relative manifest path: $Relative"
    }
    $basePath = [IO.Path]::GetFullPath($Base).TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar
    $path = [IO.Path]::GetFullPath((Join-Path $basePath $Relative))
    if (!$path.StartsWith($basePath, [StringComparison]::OrdinalIgnoreCase)) { throw "Path escapes root: $Relative" }
    return $path
}
function Assert-Hash([string]$Path, [string]$Expected) {
    if ($Expected -notmatch '^[0-9a-fA-F]{64}$') { throw "Invalid SHA256 for $Path" }
    if (!(Test-Path -LiteralPath $Path -PathType Leaf)) { throw "Missing file: $Path" }
    if ((Get-Digest $Path) -ne $Expected) { throw "SHA256 mismatch: $Path" }
}
function Invoke-BoundedProcess([string]$Path, [string]$Arguments, [int]$TimeoutMs) {
    $startInfo = [Diagnostics.ProcessStartInfo]::new()
    $startInfo.FileName = $Path
    $startInfo.Arguments = $Arguments
    $startInfo.UseShellExecute = $false
    # Preserve NSIS's raw final /D remainder, including spaces, without shell re-quoting.
    if ($startInfo.Arguments -cne $Arguments) { throw 'Process arguments changed unexpectedly.' }
    $process = [Diagnostics.Process]::Start($startInfo)
    try {
        # Wait for this process only; setup starts a resident NovaServer child.
        if (!$process.WaitForExit($TimeoutMs)) {
            $process.Kill()
            throw "Process timed out after ${TimeoutMs} ms: $Path"
        }
        return $process.ExitCode
    } finally { $process.Dispose() }
}

$installationAttempted = $false
try {
    if (Test-Path -LiteralPath $installBase) { throw "Refusing an existing acceptance path: $installBase" }
    $registry = [Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine, [Microsoft.Win32.RegistryView]::Registry32)
    try {
        $existing = $registry.OpenSubKey('Software\Nova')
        if ($null -ne $existing) {
            $existing.Dispose()
            throw 'Fresh-install smoke requires no existing HKLM32 Software\Nova key.'
        }
    } finally { $registry.Dispose() }
    if (@(Get-Process -Name NovaServer -ErrorAction SilentlyContinue).Count -ne 0) { throw 'NovaServer is already running; runner is not fresh.' }
    $sources = Get-Content -LiteralPath $BuildSources -Raw | ConvertFrom-Json
    if ($sources.version -cne $Version) { throw 'Build manifest version differs from the selected smoke version.' }
    if ($sources.letter_cursor_plugin_bundled -cne $false) { throw 'Host provenance must declare the letter-cursor plugin unbundled.' }
    $installedRoot = Join-Path $installBase ('nova-' + $sources.version)
    $receipt.installed_root = $installedRoot
    Assert-Hash $Installer $sources.installer.sha256
    $receipt['installer_sha256'] = Get-Digest $Installer
    $receipt['build_sources_sha256'] = Get-Digest $BuildSources
    $dataRows = @($sources.data_files)
    $nativeRows = @($sources.native_binaries)
    if (@($dataRows | Where-Object { $_.path -match '^plugins[\\/]keymap-letter-cursor([\\/]|$)' }).Count) { throw 'Host manifest must not bundle the independently installed letter-cursor plugin.' }
    if ($dataRows.Count -eq 0) { throw 'Build sources has no data_files.' }
    $cpuBackends = @(Get-ChildItem -LiteralPath "$repo/output" -Filter 'ggml-cpu-*.dll' -File -Name | Sort-Object)
    if (!$cpuBackends.Count) { throw 'Missing ggml CPU backends' }
    $expectedBinaries = @('weasel.dll', 'weaselx64.dll', 'NovaServer.exe', 'WeaselDeployer.exe', 'NovaPlugins.exe', 'WeaselSetup.exe', 'rime.dll', 'rime_deployer.exe', 'ggml.dll', 'ggml-base.dll') + $cpuBackends
    if (@(Compare-Object $expectedBinaries @($nativeRows | ForEach-Object { $_.path })).Count -ne 0) {
        throw "Build sources native_binaries does not match the $($expectedBinaries.Count) required binaries."
    }
    $seen = @{}
    foreach ($row in $dataRows) {
        $relative = $row.path.Replace('\', '/')
        if ($seen.ContainsKey($relative)) { throw "Duplicate data_files path: $relative" }
        $seen[$relative] = $true
        Assert-Hash (Get-ManifestPath $stagedData $relative) $row.sha256
    }
    if (@(Get-ChildItem -LiteralPath $stagedData -Recurse -File).Count -ne $dataRows.Count) {
        throw 'Staged data file count does not match build sources.'
    }
    New-Item -ItemType Directory -Path $installBase | Out-Null
    # NSIS requires /D last; its entire unquoted remainder is the directory, even with spaces.
    $arguments = '/S /D=' + $installBase
    if ($arguments -cne ('/S /D=' + $installBase) -or $arguments.Contains('"')) { throw 'Invalid NSIS /D command line.' }
    $receipt.installer_arguments = $arguments
    $installationAttempted = $true
    $receipt.installer_exit_code = Invoke-BoundedProcess $Installer $arguments 180000
    if ($receipt.installer_exit_code -ne 0) { throw "Installer failed: $($receipt.installer_exit_code)" }
    if (!(Test-Path -LiteralPath $installedRoot -PathType Container)) { throw "Expected versioned installation directory is missing: $installedRoot" }
    if (Test-Path -LiteralPath (Join-Path $installedRoot 'NovaKeyHookHost.exe')) { throw 'The retired hook helper is present after installation.' }
    $aux = Join-Path $installedRoot 'data/plugins/aux-flypy/codes.tsv'
    if (!(Test-Path -LiteralPath $aux -PathType Leaf)) { throw 'Installed aux-flypy/codes.tsv is missing.' }
    $installedData = Join-Path $installedRoot 'data'
    if (Test-Path -LiteralPath (Join-Path $installedData 'plugins/keymap-letter-cursor')) { throw 'Fresh host installation unexpectedly bundled the letter-cursor plugin.' }
    $receipt['letter_cursor_plugin_bundled'] = $false
    foreach ($row in $dataRows) {
        Assert-Hash (Get-ManifestPath $installedData $row.path) $row.sha256
        $receipt.data_files_verified++
    }
    if (@(Get-ChildItem -LiteralPath $installedData -Recurse -File).Count -ne $dataRows.Count) {
        throw 'Installed data file count does not match staging/build sources.'
    }
    foreach ($row in $nativeRows) {
        Assert-Hash (Get-ManifestPath $installedRoot $row.path) $row.sha256
        $receipt.native_binaries_verified++
    }
    # WeaselSetup is x86 and install() writes Software\Nova\WeaselRoot in the 32-bit view.
    $registry = [Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine, [Microsoft.Win32.RegistryView]::Registry32)
    try {
        $key = $registry.OpenSubKey('Software\Nova')
        if ($null -eq $key) { throw 'Installer did not register HKLM32 Software\Nova.' }
        try { $registered = [string]$key.GetValue('WeaselRoot') } finally { $key.Dispose() }
    } finally { $registry.Dispose() }
    if ([string]::IsNullOrWhiteSpace($registered)) { throw 'Installer did not register HKLM32 Software\Nova\WeaselRoot.' }
    $receipt.registry_weasel_root = $registered
    if ([IO.Path]::GetFullPath($registered).TrimEnd('\') -ine $installedRoot.TrimEnd('\')) {
        throw "WeaselRoot points to an unexpected directory: $registered"
    }
    $receipt.status = 'passed'
} catch {
    $receipt.status = 'failed'
    $receipt.error = $_.Exception.Message
    throw
} finally {
    try {
        if ($installationAttempted) {
            $server = Join-Path $installedRoot 'NovaServer.exe'
            if (!(Test-Path -LiteralPath $server -PathType Leaf)) { throw 'Cannot stop NovaServer: installed executable is missing.' }
            $stopCode = Invoke-BoundedProcess $server '/q' 30000
            $receipt['server_stop_exit_code'] = $stopCode
            if ($stopCode -ne 0) { throw "NovaServer /q failed: $stopCode" }
            foreach ($running in @(Get-Process -Name NovaServer -ErrorAction SilentlyContinue)) {
                if ($running.Path -ieq $server -and !$running.WaitForExit(30000)) { throw 'Installed NovaServer did not stop after /q.' }
            }
            $receipt.server_stop = 'NovaServer /q completed; no installed server process remains'
        }
    } catch {
        $receipt.status = 'failed'
        $receipt.server_stop = $_.Exception.Message
        if (!$receipt.error) { $receipt.error = $_.Exception.Message }
    } finally {
        $receipt['finished_at_utc'] = [DateTime]::UtcNow.ToString('o')
        $receipt | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $receiptPath -Encoding utf8
        Write-Host "Installer smoke receipt: $receiptPath"
    }
}
if ($receipt.status -ne 'passed') { throw "Installer smoke failed: $($receipt.error)" }
Write-Host 'Installer smoke passed. Actual application input UI remains untested.'
