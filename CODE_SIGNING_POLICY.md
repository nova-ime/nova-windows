# Code Signing Policy

Free code signing for Nova IME (Windows) is provided by [SignPath.io](https://signpath.io/), using a certificate issued by the [SignPath Foundation](https://signpath.org/).

## Project & License

- **Repository**: <https://github.com/nova-ime/nova-windows>
- **License**: GNU General Public License v3.0 ([LICENSE.txt](LICENSE.txt)) — OSI-approved open source with no proprietary components and no commercial dual licensing.
- **Scope**: Only binaries built directly from this repository and its companion open-source repositories under the `nova-ime` organization (`nova-macos` shared UI/LM sources and `nova-model` weights/data) are signed.

## Team Roles

- **Committers & Reviewers**: Maintainers of the [`nova-ime`](https://github.com/nova-ime) GitHub organization.
- **Approvers**: Repository owners of `nova-ime/nova-windows` who review release tags and manually approve production signing requests in SignPath.

## Build & Signing Integrity

- All signed binaries (`weasel.dll`, `weaselx64.dll`, `NovaServer.exe`, `NovaPlugins.exe`, `WeaselDeployer.exe`, `WeaselSetup.exe`, `rime.dll`, `rime_deployer.exe`, and `Nova-<version>-installer.exe`) are built exclusively on GitHub-hosted Actions runners (`windows-latest`) via [`.github/workflows/release.yml`](.github/workflows/release.yml).
- External C++ dependencies (Boost, librime, librime-lua, librime-octagram, ggml) are pinned by exact commit SHA or SHA-256 digest in [`nova/win-setup/versions.bat`](nova/win-setup/versions.bat).
- Signing is performed in two stages on SignPath: first the compiled `.dll` / `.exe` binaries, and then the final NSIS installer built from those signed binaries.

## Privacy Policy

This program will not transfer any information to other networked systems unless specifically requested by the user or the person installing or operating it.

- **Zero-network IME engine**: The core input method binaries (`weasel.dll`, `weaselx64.dll`, `NovaServer.exe`, `rime.dll`) contain no network code and link no network libraries. All typing, candidate ranking, and local language model inference run 100% offline.
- **User-initiated plugin downloads**: Network access is strictly isolated to the standalone `NovaPlugins.exe` companion app, and only occurs when the user explicitly opens the plugin marketplace or installs/updates a plugin from the official `nova-ime/nova-plugins` registry with full-package SHA-256 verification.
