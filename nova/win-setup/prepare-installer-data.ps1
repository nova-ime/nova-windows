[CmdletBinding()]
param(
    [string]$BaseInstaller = '',
    [string]$SevenZip = "$env:ProgramFiles/7-Zip/7z.exe"
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$repo = (Resolve-Path "$PSScriptRoot/../..").Path
if (!$env:NOVA_ROOT) { throw 'Set NOVA_ROOT to the directory containing nova-windows and nova-macos' }
$root = (Resolve-Path $env:NOVA_ROOT).Path
if ($repo -ne (Join-Path $root 'nova-windows')) { throw 'Run preparation from the NOVA_ROOT/nova-windows build checkout' }
foreach ($path in @($root, $repo, (Join-Path $repo 'output'), (Join-Path $root 'dl'), (Join-Path $root 'logs'))) {
    while ($path) {
        if ((Test-Path -LiteralPath $path) -and ((Get-Item -LiteralPath $path -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "Build paths must not contain links: $path"
        }
        $path = Split-Path -Path $path -Parent
    }
}
$shared = Join-Path $root 'nova-macos'
$patch = Join-Path $repo 'nova/patches/shared-navigation.patch'
foreach ($path in @($patch)) {
    if (!(Test-Path -LiteralPath $path -PathType Leaf)) { throw "Missing navigation runtime input: $path" }
}
$logs = Join-Path $root 'logs'
New-Item -ItemType Directory -Force $logs | Out-Null
Start-Transcript -Path "$logs/prepare-data.log" -Force
try {
    $url = 'https://github.com/nova-ime/nova-windows/releases/download/v1.0.6/Nova-1.0.6-installer.exe'
    $expectedHash = '6b20a709560855a384a13e47126c9c9556d51b39d0ac5a00ecd8b788cd718573'
    if (!$BaseInstaller) {
        $BaseInstaller = Join-Path $env:NOVA_ROOT 'dl/Nova-1.0.6-installer.exe'
        New-Item -ItemType Directory -Force (Split-Path $BaseInstaller) | Out-Null
        if (!(Test-Path -LiteralPath $BaseInstaller)) {
            & curl.exe --fail --location --retry 3 --output $BaseInstaller $url
            if ($LASTEXITCODE -ne 0) { throw 'Official data carrier download failed' }
        }
    }
    if ((Get-FileHash -LiteralPath $BaseInstaller -Algorithm SHA256).Hash.ToLowerInvariant() -ne $expectedHash) {
        throw 'Official installer SHA256 mismatch; refusing extraction'
    }
    if (!(Test-Path -LiteralPath $SevenZip -PathType Leaf)) { throw "7-Zip not found: $SevenZip" }
    & $SevenZip l -slt $BaseInstaller | Set-Content -Encoding utf8 "$logs/base-installer-inventory.txt"
    if ($LASTEXITCODE -ne 0) { throw 'Could not inventory official installer' }
    # NSIS stores data as a top-level tree. Extract only that tree, never its executables.
    $staging = Join-Path $env:NOVA_ROOT 'static-release-data'
    $data = Join-Path $repo 'output/nova-data'
    if ((Test-Path -LiteralPath $staging) -or (Test-Path -LiteralPath $data)) {
        throw 'Data staging/output already exists; use a fresh build directory'
    }
    & $SevenZip x -y -bd "-o$staging" $BaseInstaller 'data/*'
    if ($LASTEXITCODE -ne 0) { throw 'Static data extraction failed' }
    if (!(Test-Path -LiteralPath "$staging/data" -PathType Container)) { throw 'Official installer has no data tree' }
    Move-Item -LiteralPath "$staging/data" -Destination $data
    # Fix the Win32 AUX device basename; this step never changes the model or dictionaries.
    & python -I "$PSScriptRoot/normalize_data.py" $data
    if ($LASTEXITCODE -ne 0) { throw 'Static data normalization failed' }
    $runtimeSource = & python -B -I "$PSScriptRoot/stage_navigation_runtime.py" --shared $shared --data $data --patch $patch
    if ($LASTEXITCODE -ne 0) { throw 'Navigation runtime patch/staging failed' }
    $runtimeSource = $runtimeSource | ConvertFrom-Json
    Copy-Item -LiteralPath "$repo/nova/help.html" -Destination "$data/help.html" -Force
    $weaselConfigSource = Join-Path $repo 'output/data/weasel.yaml'
    $weaselConfig = Join-Path $data 'weasel.yaml'
    $weaselConfigHash = (Get-FileHash -LiteralPath $weaselConfigSource -Algorithm SHA256).Hash.ToLowerInvariant()
    Copy-Item -LiteralPath $weaselConfigSource -Destination $weaselConfig -Force
    if ((Get-FileHash -LiteralPath $weaselConfig -Algorithm SHA256).Hash.ToLowerInvariant() -ne $weaselConfigHash) {
        throw 'Staged weasel.yaml differs from the synchronized Windows configuration'
    }
    $required = @(
        'nova.schema.yaml', 'weasel.yaml', 'lua/nova_quanpin.lua', 'lua/nova_hooks.lua', 'lua/nova_navigation.lua',
        'build/nova_wx.table.bin', 'build/nova.prism.bin',
        'nova_aux/nova_wx.base.txt', 'nova_lm/gpt2.gguf', 'nova_lm/charmap.tsv',
        'plugins/zrm/keys.tsv', 'plugins/flypy/keys.tsv',
        'plugins/mspy/keys.tsv', 'plugins/sogou/keys.tsv',
        'plugins/aux-zrm/codes.tsv', 'plugins/aux-flypy/codes.tsv', 'plugins/aux-moqi/codes.tsv'
    )
    foreach ($relative in $required) {
        $file = Get-Item -LiteralPath (Join-Path $data $relative)
        if ($file.PSIsContainer -or $file.Length -eq 0) { throw "Missing/empty static data: $relative" }
    }
    if (!(Select-String -LiteralPath "$data/lua/nova_quanpin.lua" -Pattern 'nova_layout' -Quiet)) {
        throw 'Data Lua does not support the Nova plugin layout protocol'
    }
    foreach ($item in Get-ChildItem -LiteralPath $data -Recurse -Force) {
        if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Data contains a link: $($item.FullName)" }
        if ($item.Name -match '^(?i:CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])(?:[.]|$)') { throw "Reserved Win32 data path: $($item.FullName)" }
        if (!$item.PSIsContainer -and $item.Extension -match '^(?i:[.]exe|[.]dll|[.]bat|[.]cmd|[.]ps1)$') {
            throw "Unexpected executable in static data: $($item.FullName)"
        }
    }
    [ordered]@{
        release = 'nova-ime/nova-windows v1.0.6'
        url = $url
        sha256 = $expectedHash
        extraction = '7z: data/* only; installer never executed'
        runtime = $runtimeSource
        preparation_script_sha256 = (Get-FileHash -LiteralPath $PSCommandPath -Algorithm SHA256).Hash.ToLowerInvariant()
        normalization_script_sha256 = (Get-FileHash -LiteralPath "$PSScriptRoot/normalize_data.py" -Algorithm SHA256).Hash.ToLowerInvariant()
        help_sha256 = (Get-FileHash -LiteralPath "$data/help.html" -Algorithm SHA256).Hash.ToLowerInvariant()
        weasel_config_sha256 = $weaselConfigHash
        modifications = @('Win32 AUX filename normalization', 'runtime Lua from pinned shared checkout plus navigation patch', 'letter-cursor plugin excluded; install its independent package separately', 'help.html and weasel.yaml from current build checkout')
    } | ConvertTo-Json -Depth 12 | Set-Content -Encoding utf8 "$logs/data-source.json"
    Write-Host 'Static Nova data prepared from verified v1.0.6 carrier; runtime overrides and hashes recorded in data-source.json.'
} finally {
    Stop-Transcript
}
