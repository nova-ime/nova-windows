[CmdletBinding()]
param(
    [string]$Version = $env:NOVA_VERSION,
    [string]$ViVersion = $env:NOVA_VI_VERSION,
    [string]$MakeNsis = "${env:ProgramFiles(x86)}/NSIS/makensis.exe",
    [string]$SevenZip = "$env:ProgramFiles/7-Zip/7z.exe"
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
if ($Version -notmatch '^1[.]0[.]6[.](0|[1-9][0-9]{0,4})-letter-cursor$') {
    throw 'Expected an unpublished 1.0.6.x-letter-cursor acceptance version.'
}
if ($ViVersion -ne $Version.Replace('-letter-cursor', '') -or [int]$Matches[1] -gt 65535) {
    throw 'Windows version must match the numeric four-part acceptance version (revision <= 65535).'
}
if (!$env:NOVA_ROOT) { throw 'NOVA_ROOT is required' }
$repo = (Resolve-Path "$PSScriptRoot/../..").Path
$root = (Resolve-Path $env:NOVA_ROOT).Path
$output = Join-Path $repo 'output'
$logs = Join-Path $root 'logs'
New-Item -ItemType Directory -Force $logs | Out-Null
Start-Transcript -Path "$logs/package.log" -Force
function Get-Commit([string]$Directory) {
    $commit = & git -C $Directory rev-parse HEAD
    if ($LASTEXITCODE -ne 0) { throw "Cannot read source commit: $Directory" }
    return "$commit".Trim()
}
function Get-Digest([string]$Path) {
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}
try {
    $sharedCommit = Get-Commit "$root/nova-macos"
    if ($sharedCommit -ne '1fd649233ccd855f848877092db58dd09ff3b230') { throw 'Unpinned shared sources' }
    $sourceCommit = Get-Commit $repo
    if ($env:GITHUB_SHA -and $sourceCommit -ne $env:GITHUB_SHA) { throw 'Build source does not match selected workflow revision' }
    if (!(Test-Path -LiteralPath "$output/navigation-runtime-source.json" -PathType Leaf)) { throw 'Prepare the verified navigation runtime first' }
    $runtimeSource = & python -B -I "$PSScriptRoot/stage_navigation_runtime.py" --shared "$root/nova-macos" --data "$output/nova-data" --patch "$repo/nova/patches/shared-navigation.patch"
    if ($LASTEXITCODE -ne 0) { throw 'Navigation runtime no longer matches its build inputs' }
    $runtimeSource = $runtimeSource | ConvertFrom-Json
    $dataSource = Get-Content -LiteralPath "$logs/data-source.json" -Raw | ConvertFrom-Json
    if (($dataSource.runtime | ConvertTo-Json -Depth 12 -Compress) -cne ($runtimeSource | ConvertTo-Json -Depth 12 -Compress)) {
        throw 'Static data provenance differs from the verified navigation runtime'
    }
    $weaselConfig = Join-Path $output 'nova-data/weasel.yaml'
    if ($dataSource.weasel_config_sha256 -cne (Get-Digest $weaselConfig)) {
        throw 'Staged weasel.yaml differs from its recorded build source'
    }
    Copy-Item -LiteralPath "$root/src/librime/dist/bin/rime_deployer.exe" -Destination "$output/rime_deployer.exe" -Force
    Copy-Item -LiteralPath "$repo/LICENSE.txt" -Destination "$output/LICENSE.txt" -Force
    Copy-Item -LiteralPath "$repo/WeaselSetup/WeaselLanguageProfile.ps1" -Destination "$output/WeaselLanguageProfile.ps1" -Force

    $cpuBackends = @(Get-ChildItem -LiteralPath $output -Filter 'ggml-cpu-*.dll' -File -Name | Sort-Object)
    if (!$cpuBackends.Count) { throw 'Missing ggml CPU backends' }
    $binaries = @('weasel.dll', 'weaselx64.dll', 'NovaServer.exe', 'WeaselDeployer.exe', 'NovaPlugins.exe', 'WeaselSetup.exe', 'rime.dll', 'rime_deployer.exe', 'ggml.dll', 'ggml-base.dll') + $cpuBackends
    foreach ($name in $binaries + @('start_service.bat', 'stop_service.bat', 'WeaselLanguageProfile.ps1', 'LICENSE.txt')) {
        $file = Get-Item -LiteralPath (Join-Path $output $name)
        if ($file.PSIsContainer -or $file.Length -eq 0) { throw "Missing package input: $name" }
    }
    if (!(Test-Path -LiteralPath "$output/nova-data/build/nova_wx.table.bin" -PathType Leaf)) { throw 'Prepare static Nova data first' }
    if (!(Test-Path -LiteralPath $MakeNsis -PathType Leaf)) { throw "NSIS compiler not found: $MakeNsis" }
    $archives = Join-Path $output 'archives'
    New-Item -ItemType Directory -Force $archives | Out-Null
    Push-Location $output
    try {
        & $MakeNsis /V3 -INPUTCHARSET UTF8 "/DNOVA_VERSION=$Version" "/DNOVA_VI_VERSION=$ViVersion" nova.nsi
        if ($LASTEXITCODE -ne 0) { throw 'Nova NSIS compilation failed' }
    } finally { Pop-Location }
    $installer = Join-Path $archives "Nova-$Version-installer.exe"
    $info = (Get-Item -LiteralPath $installer).VersionInfo
    # Derive the expected four-part version from $ViVersion instead of hardcoding
    # it, so a version bump only has to change one place.
    $versionParts = @($ViVersion -split '\.')
    if ($versionParts.Count -ne 4) { throw "Expected a four-part version, got $ViVersion" }
    $expectedParts = @(0, 0, 0, 0)
    for ($part = 0; $part -lt 4; $part++) {
        $parsed = 0
        if (![int]::TryParse($versionParts[$part], [ref]$parsed)) {
            throw "Expected a numeric four-part version, got $ViVersion"
        }
        $expectedParts[$part] = $parsed
    }
    if ($info.FileMajorPart -ne $expectedParts[0] -or
        $info.FileMinorPart -ne $expectedParts[1] -or
        $info.FileBuildPart -ne $expectedParts[2] -or
        $info.FilePrivatePart -ne $expectedParts[3]) {
        throw "Installer does not carry the expected four-part Windows version ($ViVersion)"
    }
    # Verify raw NSIS names before extraction: 7-Zip would silently rename AUX.tsv.
    $inventory = & $SevenZip l -slt $installer
    if ($LASTEXITCODE -ne 0) { throw 'Cannot inventory built installer' }
    $inventory | Set-Content -Encoding utf8 "$logs/installer-inventory.txt"
    if ($inventory -match '^Path = (?:.*[\\/])?NovaKeyHookHost[.]exe$') {
        throw 'Built installer contains the retired hook helper'
    }
    $dataEntries = @($inventory | Where-Object { $_ -match '^Path = data[\\/]' })
    if ($dataEntries.Count -eq 0) { throw 'Built installer contains no static data' }
    foreach ($entry in $dataEntries) {
        foreach ($part in $entry.Substring(7) -split '[\\/]') {
            if ($part -match '^(?i:CON|PRN|AUX|NUL|COM[1-9¹²³]|LPT[1-9¹²³])(?:[.]|$)') {
                throw "Installer still contains a reserved Win32 filename: $entry"
            }
        }
    }
    $verification = Join-Path $root 'installer-verification'
    if (Test-Path -LiteralPath $verification) { throw 'Installer verification directory already exists; use a fresh build' }
    & $SevenZip x -y -bd "-o$verification" $installer 'data/*'
    if ($LASTEXITCODE -ne 0) { throw 'Built installer data extraction failed' }
    & python -I "$PSScriptRoot/normalize_data.py" "$verification/data" --check
    if ($LASTEXITCODE -ne 0) { throw 'Built installer data validation failed' }
    $packedFiles = @(Get-ChildItem -LiteralPath "$verification/data" -Recurse -File)
    $stagedFiles = @(Get-ChildItem -LiteralPath "$output/nova-data" -Recurse -File)
    if ($packedFiles.Count -ne $stagedFiles.Count) { throw 'Installer data file count differs from staging' }
    foreach ($file in $stagedFiles) {
        $relative = [IO.Path]::GetRelativePath("$output/nova-data", $file.FullName)
        $packed = Join-Path "$verification/data" $relative
        if ((Get-Digest $file.FullName) -ne (Get-Digest $packed)) { throw "Installer data bytes differ: $relative" }
    }
    $dependencies = [ordered]@{}
    foreach ($name in @('ggml', 'librime', 'librime-lua', 'librime-lua/thirdparty', 'librime-octagram')) {
        $dependencies[$name] = Get-Commit "$root/src/$name"
    }
    if (Test-Path -LiteralPath "$output/nova-data/plugins/keymap-letter-cursor") { throw 'Host installer must not bundle the independently distributed letter-cursor plugin' }
    $dataFiles = @(Get-ChildItem -LiteralPath "$output/nova-data" -File -Recurse | Sort-Object FullName | ForEach-Object {
        [ordered]@{
            path = [IO.Path]::GetRelativePath("$output/nova-data", $_.FullName).Replace('\', '/')
            bytes = $_.Length
            sha256 = Get-Digest $_.FullName
        }
    })
    $binaryFiles = @($binaries | ForEach-Object {
        [ordered]@{ path = $_; sha256 = Get-Digest (Join-Path $output $_) }
    })
    $versions = [ordered]@{}
    foreach ($line in Get-Content -LiteralPath "$PSScriptRoot/versions.bat") {
        if ($line -match '^set "([^=]+)=(.*)"$') { $versions[$Matches[1]] = $Matches[2] }
    }
    $sources = [ordered]@{
        product = 'Nova mainline letter-locator acceptance build'
        version = $Version
        windows_vi_version = $ViVersion
        repository = $env:GITHUB_REPOSITORY
        source_commit = $sourceCommit
        source_ref = $env:GITHUB_REF
        workflow_run = "https://github.com/$env:GITHUB_REPOSITORY/actions/runs/$env:GITHUB_RUN_ID"
        shared_sources = [ordered]@{ repository = 'nova-ime/nova-macos'; commit = $sharedCommit }
        dependency_commits = $dependencies
        dependency_contract = $versions
        dependency_contract_sha256 = Get-Digest "$PSScriptRoot/versions.bat"
        static_data_source = $dataSource
        packaging_script_sha256 = Get-Digest $PSCommandPath
        nsis_script_sha256 = Get-Digest "$output/nova.nsi"
        nsis_compiler = (Get-Item -LiteralPath $MakeNsis).VersionInfo.FileVersion
        letter_cursor_plugin_bundled = $false
        plugin_distribution = 'independent .novaplugin; not an installer input'
        native_binaries = $binaryFiles
        data_files = $dataFiles
        installer = [ordered]@{ filename = (Split-Path $installer -Leaf); sha256 = Get-Digest $installer }
        validation = @('letter navigation C++ regression', 'installer data Python regression', 'real Rime full-pinyin and double-pinyin letter-jump integration regression', 'four-part installer PE version checked', 'raw NSIS data paths contain no reserved Win32 device names', 'all packed data files match staged SHA256 values')
        built_at_utc = [DateTime]::UtcNow.ToString('o')
    }
    $manifest = Join-Path $archives 'BUILD-SOURCES.json'
    $sources | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath $manifest -Encoding utf8
    @($installer, $manifest) | ForEach-Object {
        "$(Get-Digest $_)  $(Split-Path $_ -Leaf)"
    } | Set-Content -LiteralPath "$archives/SHA256SUMS" -Encoding ascii
    Write-Host "Fork installer ready: $installer"
} finally {
    Stop-Transcript
}
