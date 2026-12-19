"""Regression tests for issue #25: AUX.tsv is a reserved Win32 device name."""
import hashlib
import importlib.util
from pathlib import Path
import tempfile
import unittest
import sys

sys.dont_write_bytecode = True

SOURCE = Path(__file__).resolve().parents[1] / "win-setup" / "normalize_data.py"
spec = importlib.util.spec_from_file_location("normalize_data", SOURCE)
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)
focus_spec = importlib.util.spec_from_file_location("patch_letter_focus", SOURCE.parent / "patch_letter_focus.py")
focus_patch = importlib.util.module_from_spec(focus_spec)
focus_spec.loader.exec_module(focus_patch)


class InstallerDataTests(unittest.TestCase):
    def test_numeric_plugin_build_version(self):
        import os
        import subprocess
        build = (SOURCE.parent / "build.bat").read_text(encoding="utf-8")
        block = build.split('set "R=%NOVA_ROOT%"', 1)[0]
        self.assertLess(block.index("if defined NOVA_VI_VERSION"), block.index("if defined NOVA_VERSION"))
        if os.name != "nt":
            return
        with tempfile.TemporaryDirectory() as tmp:
            script = Path(tmp) / "version.bat"
            script.write_bytes(("@echo off" + chr(10) + "setlocal" + chr(10) + block +
                                "echo %NOVA_APP_VERSION%" + chr(10)).replace(chr(10), chr(13) + chr(10)).encode("ascii"))
            for app, numeric, package, expected in (
                (None, "1.0.6.2", "1.0.6.2-letter-cursor", "1.0.6.2"),
                ("1.0.6", "1.0.6.2", "1.0.6.2-letter-cursor", "1.0.6"),
                (None, None, "1.0.6", "1.0.6"),
                (None, None, None, "1.0.6.2"),
            ):
                env = {k: v for k, v in os.environ.items() if k.upper() not in
                       ("NOVA_APP_VERSION", "NOVA_VI_VERSION", "NOVA_VERSION")}
                for key, value in (("NOVA_APP_VERSION", app), ("NOVA_VI_VERSION", numeric), ("NOVA_VERSION", package)):
                    if value is not None:
                        env[key] = value
                result = subprocess.run(["cmd.exe", "/d", "/c", str(script)], env=env,
                                        capture_output=True, text=True, check=True)
                self.assertEqual(expected, result.stdout.strip())

    def test_nsi_keeps_utf8_bom_and_makensis_reads_utf8(self):
        # NSIS 只有在脚本带 BOM 或显式 -INPUTCHARSET 时才按 UTF-8 解码；否则
        # 按系统 ANSI 码页解析，安装界面的中文会变成乱码。
        root = SOURCE.parents[2]
        data = (root / "output" / "nova.nsi").read_bytes()
        self.assertTrue(
            data.startswith(b"\xef\xbb\xbf"),
            "output/nova.nsi lost its UTF-8 BOM; NSIS would decode it as ANSI",
        )
        for script in ("pack.bat", "package-installer.ps1"):
            text = (SOURCE.parent / script).read_text(encoding="utf-8")
            self.assertIn("-INPUTCHARSET UTF8", text, script)
    def test_elevated_helper_is_not_built_or_shipped(self):
        repo = SOURCE.parents[2]
        for path in ('nova/win-setup/build.bat', '.github/workflows/nova-installer.yml',
                     '.github/workflows/release.yml'):
            source = (repo / path).read_text(encoding='utf-8')
            self.assertNotIn('hookhost', source.lower(), path)

        pack = (SOURCE.parent / 'pack.bat').read_text(encoding='utf-8')
        package = (SOURCE.parent / 'package-installer.ps1').read_text(encoding='utf-8')
        smoke = (repo / 'nova/tests/installer_smoke.ps1').read_text(encoding='utf-8')
        self.assertNotIn('NovaKeyHookHost', '\n'.join(line for line in pack.splitlines() if 'for %%f in' in line))
        self.assertNotIn('NovaKeyHookHost', next(line for line in package.splitlines() if '$binaries = @(' in line))
        self.assertNotIn('NovaKeyHookHost', next(line for line in smoke.splitlines() if '$expectedBinaries = @(' in line))
        self.assertIn('Built installer contains the retired hook helper', package)
        self.assertIn('The retired hook helper is present after installation', smoke)
        self.assertIn("$signature.Status -ne 'Valid'", (repo / '.github/workflows/release.yml').read_text(encoding='utf-8'))

    def test_elevated_helper_cleanup_is_scoped_to_the_installation(self):
        nsi = (SOURCE.parents[2] / 'output/nova.nsi').read_text(encoding='utf-8-sig')
        self.assertNotRegex(nsi, r'(?im)^\s*(?:File\b|!insertmacro SafeFile\b|.*taskkill).*NovaKeyHookHost')
        self.assertIn('RequestExecutionLevel admin', nsi)
        cleanup = nsi.split('!macro RemoveLegacyHookHost root\n', 1)[1].split('!macroend', 1)[0]
        self.assertIn('GetFullPathName $0 "${root}\\NovaKeyHookHost.exe"', cleanup)
        self.assertIn('[string]::Equals($$_.Path, $$env:NOVA_LEGACY_HOOK_HOST, [StringComparison]::OrdinalIgnoreCase)', cleanup)
        self.assertIn('Stop-Process -InputObject $$_', cleanup)
        self.assertIn('Delete /REBOOTOK "${root}\\NovaKeyHookHost.exe"', cleanup)
        remove_old = nsi.split('Function RemoveOld\n', 1)[1].split('FunctionEnd', 1)[0]
        self.assertLess(remove_old.index('"$OldRoot\\weasel.dll"'), remove_old.index('!insertmacro RemoveLegacyHookHost "$OldRoot"'))
        self.assertLess(remove_old.index('!insertmacro RemoveLegacyHookHost "$OldRoot"'), remove_old.index('RMDir /r /REBOOTOK "$OldRoot"'))
        uninstall = nsi.split('Section "Uninstall"\n', 1)[1]
        self.assertIn('!insertmacro RemoveLegacyHookHost "$INSTDIR"', uninstall)

    def test_letter_cursor_is_distributed_separately(self):
        repo = SOURCE.parents[2]
        prepare = (SOURCE.parent / "prepare-installer-data.ps1").read_text(encoding="utf-8")
        package = (SOURCE.parent / "package-installer.ps1").read_text(encoding="utf-8")
        smoke = (repo / "nova/tests/installer_smoke.ps1").read_text(encoding="utf-8")
        workflow = (repo / ".github/workflows/nova-installer.yml").read_text(encoding="utf-8")
        for text in (prepare, package):
            self.assertNotIn("--plugin ", text)
            self.assertNotIn("nova/plugins/keymap-letter-cursor", text)
        self.assertIn("must not bundle", package)
        self.assertIn("letter_cursor_plugin_bundled", smoke)
        self.assertIn("Fresh host installation unexpectedly bundled", smoke)
        self.assertIn("plugin-package:", workflow)
        self.assertIn("NOVA_PLUGINS_COMMIT", workflow)
        self.assertIn("actions/download-artifact@v4", workflow)
        self.assertIn("-PluginPackage", workflow)
        fixture = "../independent-plugin/keymap-letter-cursor"
        self.assertIn(f"-m zipfile -e {fixture}.novaplugin {fixture}\n", workflow)
        self.assertIn(f"--plugin-dir {fixture}\n", workflow)
        self.assertFalse((repo / "nova/plugins/keymap-letter-cursor").exists())
        self.assertFalse((repo / "output/keymap-letter-cursor-1.0.0.novaplugin").exists())

    def test_shared_commit_matches_staging_packaging_and_ci(self):
        import re
        staging = (SOURCE.parent / 'stage_navigation_runtime.py').read_text(encoding='utf-8')
        package = (SOURCE.parent / 'package-installer.ps1').read_text(encoding='utf-8')
        workflow = (SOURCE.parents[2] / '.github/workflows/nova-installer.yml').read_text(encoding='utf-8')
        pins = re.findall(r'^SHARED_BASE = "([0-9a-f]{40})"$', staging, re.MULTILINE)
        self.assertEqual(len(pins), 1)
        self.assertIn(f"if ($sharedCommit -ne '{pins[0]}')", package)
        self.assertIn(f'NOVA_MACOS_COMMIT: {pins[0]}', workflow)
        repo = SOURCE.parents[2]
        release = (repo / '.github/workflows/release.yml').read_text(encoding='utf-8')
        self.assertIn(f'NOVA_MACOS_COMMIT: {pins[0]}', release)
        self.assertIn('ref: ${{ inputs.macos_ref || env.NOVA_MACOS_COMMIT }}', release)
        self.assertIn('(git -C nova-macos rev-parse HEAD) -ne $env:NOVA_MACOS_COMMIT', release)
        self.assertIn('ref: ${{ env.NOVA_MACOS_COMMIT }}', release.split('  package-installer:', 1)[1])
        local = (repo / 'nova/package.sh').read_text(encoding='utf-8')
        self.assertIn(f'checkout -q --detach {pins[0]}', local)

    def test_release_and_mac_package_stage_the_bridge_before_packing(self):
        repo = SOURCE.parents[2]
        release = (repo / '.github/workflows/release.yml').read_text(encoding='utf-8')
        package = (repo / 'nova/package.sh').read_text(encoding='utf-8')
        for text, before, after in ((release, 'cp -R plugins', 'rime_deployer.exe" --build'),
                                    (package, 'rsync -a', 'NOVA_SKIP_DATA')):
            block = text[text.index(before):text.index(after)]
            self.assertIn('stage_navigation_runtime.py', block)
            self.assertIn('--data "$D"', block)
            self.assertIn('shared-navigation.patch', block)
            self.assertNotIn('patch_letter_focus.py', text)
        self.assertNotIn('cp nova-schema/lua/', release)
        reuse = package.split('NOVA_SKIP_DATA', 1)[1].split('else', 1)[0]
        self.assertIn('wput "$D"/lua/*.lua', reuse)
        self.assertIn('rmdir /s /q', reuse)
        self.assertIn('output\\nova-data\\lua', reuse)
        self.assertIn(r'plugins\keymap-letter-cursor', reuse)

    def test_synced_weasel_config_is_staged_and_hashed(self):
        repo = SOURCE.parents[2]
        prepare = (SOURCE.parent / 'prepare-installer-data.ps1').read_text(encoding='utf-8')
        package = (SOURCE.parent / 'package-installer.ps1').read_text(encoding='utf-8')
        config = (repo / 'output/data/weasel.yaml').read_text(encoding='utf-8')
        self.assertIn("Join-Path $repo 'output/data/weasel.yaml'", prepare)
        self.assertIn('Copy-Item -LiteralPath $weaselConfigSource -Destination $weaselConfig -Force', prepare)
        self.assertIn('weasel_config_sha256 = $weaselConfigHash', prepare)
        self.assertIn('$dataSource.weasel_config_sha256 -cne (Get-Digest $weaselConfig)', package)
        self.assertIn('config_version: "0.25"', config)
        self.assertIn('steam.exe:', config)
        self.assertIn('dota2.exe:', config)

    def test_package_does_not_rewrite_tracked_service_scripts(self):
        repo = SOURCE.parents[2]
        package = (SOURCE.parent / 'package-installer.ps1').read_text(encoding='utf-8')
        start = (repo / 'output/start_service.bat').read_text(encoding='utf-8')
        stop = (repo / 'output/stop_service.bat').read_text(encoding='utf-8')
        self.assertIn('start "" "%~dp0NovaServer.exe"', start)
        self.assertIn('"%~dp0NovaServer.exe" /q', stop)
        self.assertNotIn('Set-Content -LiteralPath "$output/start_service.bat"', package)
        self.assertNotIn('Set-Content -LiteralPath "$output/stop_service.bat"', package)

    def test_syllable_focus_patch_is_exact_and_idempotent(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "lua").mkdir()
            for filename in {row[0] for row in focus_patch.PATCHES}:
                source = "\n".join(row[1] for row in focus_patch.PATCHES if row[0] == filename)
                (root / "lua" / filename).write_bytes(source.encode("utf-8"))
            lua = root / "lua" / "nova_sentences.lua"
            self.assertTrue(focus_patch.patch(root))
            for filename, _, new_text in focus_patch.PATCHES:
                self.assertIn(new_text.encode(), (root / "lua" / filename).read_bytes())
            snapshots = {path.name: path.read_bytes() for path in (root / "lua").iterdir()}
            self.assertFalse(focus_patch.patch(root))
            self.assertEqual(snapshots, {path.name: path.read_bytes() for path in (root / "lua").iterdir()})

    def test_ambiguous_syllable_focus_source_is_rejected_without_writes(self):
        for filename, old_text, new_text in focus_patch.PATCHES:
            for state in ("duplicate old", "duplicate new", "mixed"):
                with self.subTest(filename=filename, anchor=old_text, state=state):
                    with tempfile.TemporaryDirectory() as tmp:
                        root = Path(tmp)
                        (root / "lua").mkdir()
                        patched = state != "duplicate old"
                        for name in {row[0] for row in focus_patch.PATCHES}:
                            source = "\n".join(row[2 if patched else 1] for row in focus_patch.PATCHES
                                               if row[0] == name)
                            (root / "lua" / name).write_bytes(source.encode())
                        path = root / "lua" / filename
                        extra = new_text if state == "duplicate new" else old_text
                        path.write_bytes(path.read_bytes() + extra.encode())
                        snapshots = {path.name: path.read_bytes() for path in (root / "lua").iterdir()}
                        with self.assertRaisesRegex(ValueError, "Unsupported"):
                            focus_patch.patch(root)
                        self.assertEqual(snapshots, {path.name: path.read_bytes()
                                                     for path in (root / "lua").iterdir()})

    def test_unknown_late_syllable_focus_source_is_rejected_without_writes(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "lua").mkdir()
            for filename in {row[0] for row in focus_patch.PATCHES}:
                source = "\n".join(row[1] for row in focus_patch.PATCHES if row[0] == filename)
                (root / "lua" / filename).write_bytes(source.encode())
            (root / "lua" / "nova_quanpin.lua").write_bytes(b"unsupported source")
            snapshots = {path.name: path.read_bytes() for path in (root / "lua").iterdir()}
            with self.assertRaisesRegex(ValueError, "Unsupported"):
                focus_patch.patch(root)
            self.assertEqual(snapshots, {path.name: path.read_bytes() for path in (root / "lua").iterdir()})

    def test_unknown_syllable_focus_source_is_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "lua").mkdir()
            lua = root / "lua" / "nova_sentences.lua"
            lua.write_bytes(b"unsupported source")
            with self.assertRaisesRegex(ValueError, "Unsupported"):
                focus_patch.patch(root)
            self.assertEqual(lua.read_bytes(), b"unsupported source")

    def test_windows_device_names(self):
        for name in ("aux.tsv", "AUX", "aux.TSV", "CON.txt", "LPT1.yaml", "COM9", "COM¹.txt",
                     "NUL.", "PRN.data", "CONIN$", "bad.", "bad ", "bad:name"):
            with self.subTest(name=name):
                self.assertFalse(module.windows_name(name))
        for name in ("_aux.tsv", "aux-flypy", "COM10.tsv", "keys.tsv", "manifest.yaml"):
            self.assertTrue(module.windows_name(name))

    def fixture(self, root, table_name="_aux.tsv", digest=None):
        plugin = root / "plugins" / "aux-flypy"
        plugin.mkdir(parents=True)
        data = "你\tab\n".encode()
        table = plugin / table_name
        table.write_bytes(data)
        digest = digest or hashlib.sha256(data).hexdigest()
        (plugin / "manifest.yaml").write_text(
            f"id: aux-flypy\ntype: aux\nfiles:\n  aux.tsv: {digest}\n", encoding="utf-8")
        return plugin

    def test_modern_codes_table_is_verified_and_preserved(self):
        for bad in (False, True):
            with self.subTest(bad=bad), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                plugin = self.fixture(root, "codes.tsv", digest="0" * 64 if bad else None)
                manifest = plugin / "manifest.yaml"
                manifest.write_bytes(manifest.read_bytes().replace(b"aux.tsv:", b"codes.tsv:"))
                before = {p.name: p.read_bytes() for p in plugin.iterdir()}
                if bad:
                    with self.assertRaisesRegex(ValueError, "digest mismatch"):
                        module.normalize_data(root)
                else:
                    self.assertEqual(module.normalize_data(root), 0)
                    self.assertEqual(module.normalize_data(root, check_only=True), 0)
                self.assertEqual(before, {p.name: p.read_bytes() for p in plugin.iterdir()})

    def test_ambiguous_table_manifest_is_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            plugin = self.fixture(root)
            manifest = plugin / "manifest.yaml"
            manifest.write_bytes(manifest.read_bytes() + b"  codes.tsv: " + b"0" * 64 + b"\n")
            with self.assertRaisesRegex(ValueError, "ambiguous"):
                module.normalize_data(root)

    def test_existing_safe_filename_and_manifest_are_preserved(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            plugin = self.fixture(root)
            before = (plugin / "manifest.yaml").read_bytes()
            self.assertEqual(module.normalize_data(root), 0)
            self.assertEqual(module.normalize_data(root, check_only=True), 0)
            self.assertEqual((plugin / "manifest.yaml").read_bytes(), before)

    def test_renames_portable_aux_name(self):
        # POSIX can create AUX.tsv; Windows extraction is tested with _aux.tsv above.
        import os
        if os.name == "nt":
            self.skipTest("ordinary Win32 paths reject AUX.tsv")
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            plugin = self.fixture(root, "aux.tsv")
            with self.assertRaisesRegex(ValueError, "Reserved Windows"):
                module.normalize_data(root, check_only=True)
            self.assertEqual(module.normalize_data(root), 1)
            self.assertTrue((plugin / "_aux.tsv").is_file())
            self.assertFalse((plugin / "aux.tsv").exists())

    def test_conflicting_portable_and_windows_tables_rejected(self):
        import os
        if os.name == "nt":
            self.skipTest("ordinary Win32 paths reject AUX.tsv")
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            plugin = self.fixture(root, "aux.tsv")
            (plugin / "_aux.tsv").write_bytes((plugin / "aux.tsv").read_bytes())
            with self.assertRaisesRegex(ValueError, "Conflicting"):
                module.normalize_data(root)
            self.assertTrue((plugin / "aux.tsv").is_file())

    def test_wrong_digest_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self.fixture(root, digest="0" * 64)
            with self.assertRaisesRegex(ValueError, "digest mismatch"):
                module.normalize_data(root)

    def test_missing_auxiliary_table_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            plugin = self.fixture(root)
            (plugin / "_aux.tsv").unlink()
            with self.assertRaisesRegex(ValueError, "Missing auxiliary"):
                module.normalize_data(root)

    def test_missing_data_directory_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(FileNotFoundError):
                module.normalize_data(Path(tmp) / "missing")

    def test_linked_data_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self.fixture(root)
            try:
                (root / "linked.txt").symlink_to(root / "plugins" / "aux-flypy" / "_aux.tsv")
            except OSError:
                self.skipTest("symlink privilege unavailable")
            with self.assertRaisesRegex(ValueError, "Links/reparse"):
                module.normalize_data(root)


if __name__ == "__main__":
    unittest.main(verbosity=2)
