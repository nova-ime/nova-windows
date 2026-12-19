"""Source/PowerShell-AST contracts only: never launch Nova or touch live user data."""
from pathlib import Path
import shutil
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[2]
SMOKE = ROOT / "nova/tests/settings_ui_smoke.ps1"
SOURCE = SMOKE.read_text(encoding="utf-8-sig")
MAIN = (ROOT / "NovaPlugins/main.cpp").read_text(encoding="utf-8-sig")
APP = (ROOT / "NovaPlugins/NovaPluginsAppWindow.cpp").read_text(encoding="utf-8-sig")
STORE = (ROOT / "WeaselDeployer/NovaPluginStore.cpp").read_text(encoding="utf-8-sig")


def function(name):
    start = SOURCE.index("function " + name)
    end = SOURCE.index("\n}\n", start) + 3
    return SOURCE[start:end]


class SettingsSmokeContracts(unittest.TestCase):
    def test_hosted_gate_and_required_package_precede_side_effects(self):
        self.assertIn("[Parameter(Mandatory = $true)][string]$PluginPackage,", SOURCE)
        gate = SOURCE.index("$env:GITHUB_ACTIONS -cne 'true' -or $env:RUNNER_ENVIRONMENT -cne 'github-hosted'")
        self.assertLess(gate, SOURCE.index("Resolve-Path"))
        self.assertLess(gate, SOURCE.index("Add-Type"))
        self.assertNotRegex(SOURCE, r"(?i)-Verb\s+RunAs|Start-Process[^\n]*NovaKeyHookHost|Skip.*Gate|Allow.*Local")

    def test_fresh_targets_are_refused_without_backup_or_deletion(self):
        fresh = function("Assert-FreshImport")
        for target in ("$PluginDir", "$SettingsFile", "$BundledDir"):
            self.assertIn("!(Test-Path -LiteralPath " + target + ")", fresh)
        run = SOURCE[SOURCE.index("\ntry {\n    Assert-FreshImport"):]
        self.assertLess(run.index("Assert-FreshImport"), run.index("Open-Window"))
        self.assertIn("'plugins/keymap-letter-cursor'", SOURCE)
        self.assertIn("'plugin_settings/keymap-letter-cursor.tsv'", SOURCE)
        self.assertIn("'data/plugins/keymap-letter-cursor'", SOURCE)
        self.assertNotRegex(SOURCE, r"(?i)Remove-Item|Move-Item|Copy-Item|Expand-Archive|WriteAllBytes|originalSettings")

    def test_zip_is_exact_data_only_payload_not_an_executable(self):
        package = function("Get-PackageFiles")
        self.assertIn("@('README.md', 'hook.lua', 'manifest.yaml')", package)
        self.assertIn("$archive.Entries.Count -eq $expectedNames.Count", package)
        self.assertIn("$expectedNames -ccontains $name -and !$files.Contains($name)", package)
        self.assertIn("$entry.Length -gt 0 -and $entry.Length -le 2MB", package)
        self.assertIn("[Text.UTF8Encoding]::new($false, $true).GetString($bytes)", package)
        self.assertIn("$text.IndexOf([char]0) -lt 0", package)
        self.assertIn("!$text.StartsWith('MZ'", package)
        self.assertIn(r"^id:[ \t]*keymap-letter-cursor", package)
        self.assertIn(r"^type:[ \t]*hook", package)
        self.assertIn("$sha.ComputeHash($bytes)", package)
        self.assertIn("$sha.Dispose(); $archive.Dispose()", package)

    def test_import_uses_installed_cli_then_waits_before_settings(self):
        self.assertIn('L"--import"', MAIN)
        self.assertIn("nova_plugins_app::RunApp(import_path)", MAIN)
        self.assertIn("start_local_import(initial_import_path)", APP)
        self.assertIn("nova_store::import_plugin(fs::path(path))", APP)
        self.assertIn("finish_local_import(reinterpret_cast<nova_store::ImportOutcome*>(lp))", APP)
        self.assertIn("np::install_folder(\n      root, user_dir()", STORE)
        self.assertIn("('--import \"' + $PluginPackage + '\"')", SOURCE)
        run = SOURCE[SOURCE.index("\ntry {\n    Assert-FreshImport"):]
        steps = ["Get-PackageFiles $PluginPackage", "Open-Window $Plugins $result.import.arguments", "Wait-LocalImport $window $manifestPath", "Assert-ImportedPayload $pluginPath $packageFiles", "Open-Window $Deployer", "Open-PluginSettings"]
        self.assertEqual([run.index(step) for step in steps], sorted(run.index(step) for step in steps))
        self.assertIn("Get-Process -Name NovaPlugins, WeaselDeployer", run)
        self.assertIn("refusing singleton import forwarding", run)

    def test_bounded_completion_observes_owned_window_status_manifest_and_idle(self):
        wait = function("Wait-LocalImport")
        self.assertIn("[DateTime]::UtcNow.AddSeconds(60)", wait)
        self.assertIn("while ([DateTime]::UtcNow -lt $deadline)", wait)
        self.assertIn("$script:process.HasExited", wait)
        self.assertIn("[uint32]$script:process.Id, 'NovaPluginsCenterWindow'", wait)
        self.assertIn("$ownedWindow -eq $Window", wait)
        self.assertIn("GetDlgItem($Window, 3031)", wait)
        self.assertIn("Test-Path -LiteralPath $Manifest -PathType Leaf", wait)
        self.assertIn("IsWindowEnabled([NovaSettingsSmoke]::GetDlgItem($Window, 3007))", wait)
        self.assertIn("if ($result.import.manifest_found -and $result.import.toolbar_idle -and $result.import.selected_plugin_details) {", wait)
        # The concurrent market callback can overwrite both success and consent text.
        self.assertIn("start_fetch_registry();", APP)
        self.assertIn("set_status(msg, false);", APP)
        self.assertNotIn("$finishedStatus", wait)
        self.assertNotIn("status_text -ceq", wait)
        self.assertIn("switch_mode(ViewMode::kInstalled, r->plugin.id)", APP)
        self.assertIn("throw \"Local import did not finish within 60 seconds", wait)

    def test_every_imported_file_is_regular_and_matches_zip_sha256(self):
        payload = function("Assert-ImportedPayload")
        for check in ("$items.Count -eq $Expected.Count", "ReparsePoint", "!$item.PSIsContainer", "@($Expected.Keys) -ccontains $item.Name", "-Algorithm SHA256", "$item.Length -eq $Expected[$item.Name].length", "$digest -ceq $Expected[$item.Name].sha256"):
            self.assertIn(check, payload)
        self.assertIn("package_sha256 = $Expected[$item.Name].sha256; installed_sha256 = $digest", payload)

    def test_receipt_and_settings_contract(self):
        for field in ("plugin_package_sha256", "package_files", "imported_files", "letter_cursor_plugin_bundled", "fresh_user_plugin", "fresh_settings", "payload_sha256_matches", "elapsed_ms", "status_text"):
            self.assertIn(field, SOURCE)
        for assertion in ("Wrong manifest default:",
                          "did not persist after reopen."):
            self.assertIn(assertion, SOURCE)
        self.assertIn("key = 'priority'; entries = @('从左到右', '低确定性优先'); values = @('left', 'uncertain'); default = 0", SOURCE)
        self.assertIn("key = 'hook'; entries = @('禁用', '开启'); values = @('off', 'on'); default = 0", SOURCE)
        self.assertNotIn("3205", SOURCE)
        self.assertNotIn("Skip", SOURCE)
        self.assertIn("$result | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $Receipt", SOURCE)

    def test_only_owned_process_is_closed_or_stopped(self):
        self.assertEqual(SOURCE.count("Start-Process"), 1)
        self.assertIn("$script:process = Start-Process -FilePath $Exe -ArgumentList $Arguments -PassThru", SOURCE)
        self.assertEqual(SOURCE.count(".Kill()"), 1)
        self.assertIn("$script:process.Kill(); [void]$script:process.WaitForExit(10000)", SOURCE)
        self.assertIn("$script:process.WaitForExit(60000)", SOURCE)
        self.assertNotIn("Stop-Process", SOURCE)
        self.assertNotIn("GetProcessById", SOURCE)

    def test_powershell_ast_without_running_script(self):
        pwsh = shutil.which("pwsh")
        if not pwsh:
            self.skipTest("pwsh unavailable; source contracts still run")
        literal = str(SMOKE).replace("'", "''")
        command = r"""$ErrorActionPreference = 'Stop'
$tokens = $null; $errors = $null
$ast = [System.Management.Automation.Language.Parser]::ParseFile('__SMOKE__', [ref]$tokens, [ref]$errors)
if ($errors.Count) { throw ($errors.Message -join '; ') }
$package = @($ast.ParamBlock.Parameters | Where-Object { $_.Name.VariablePath.UserPath -eq 'PluginPackage' })
if ($package.Count -ne 1 -or $package[0].Extent.Text -notmatch 'Mandatory = \$true') { throw 'PluginPackage must be mandatory' }
$functions = @($ast.FindAll({ param($node) $node -is [System.Management.Automation.Language.FunctionDefinitionAst] }, $true))
foreach ($name in @('Get-PackageFiles', 'Assert-FreshImport', 'Assert-ImportedPayload', 'Wait-LocalImport')) {
    if (@($functions | Where-Object { $_.Name -eq $name }).Count -ne 1) { throw "Missing function: $name" }
}
Write-Output 'PASS: PowerShell AST only; no smoke execution'
""".replace("__SMOKE__", literal)
        subprocess.run([pwsh, "-NoProfile", "-NonInteractive", "-Command", command], check=True, timeout=30)


if __name__ == "__main__":
    unittest.main()
