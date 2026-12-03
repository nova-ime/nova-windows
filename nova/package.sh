#!/bin/bash
# 在 Mac 上打 Windows 安装包：output/archives/Nova-<版本>-installer.exe。
#
# 程序在一台 Windows 上编（NOVA_WIN_HOST，ssh 登录）。那台机器的编译环境用 nova/win-setup/setup.bat 从零搭，
# 依赖版本全部写死在 nova/win-setup/versions.bat。Nova 的数据取自 nova-macos 编好的 app，安装包用 Homebrew 的 makensis 打。
#
#   NOVA_VERSION=1.0.5 nova/package.sh            编译、取回、打包
#   NOVA_SKIP_BUILD=1 nova/package.sh             只重新打包（程序用上次取回的）
#
# 步骤：
#   1. 把这个仓库里改过的源码拷到 Windows 的 C:\nova\nova-windows，nova-macos 的 nova-ui、nova-lm 拷到 C:\nova\nova-macos，
#      运行 nova/win-setup/build.bat：编 rime.dll（带 nova-lm）和小狼毫的 x64、Win32 程序。
#   2. 取回 weasel*.dll、Weasel*.exe 和 rime.dll，
#      以及 rime_deployer.exe（设置窗口换辅助码时用它编译词库）。
#   3. output/nova-data/：nova-macos 的 SharedSupport（方案、Lua、模型、预编译词库、OpenCC），
#      去掉鼠须管的 squirrel.yaml，加上小狼毫的 weasel.yaml 和使用说明 help.html。
#      词库是在 Mac 上编的；Windows 上用同一份 .bin，200 句逐键回放和 Mac 输出一致。
#      nova_aux/ 里的词条表在 Mac 上是 xz 压缩的；Windows 版没有 xz 解压，解开后再打包（安装包本身用 LZMA 压缩）。
#      内置插件（plugins/<id>/，双拼方案的 keys.tsv、辅助码的 aux.tsv，见 nova-macos docs/plugins.md）随 SharedSupport
#      原样带上，装进 data\plugins\（rime 的共享目录，lua/nova_quanpin.lua 找插件时也看这里）。
#   4. makensis output/nova.nsi。
set -euo pipefail
cd "$(dirname "$0")/.."
VERSION="${NOVA_VERSION:-1.0.5}"
HOST="${NOVA_WIN_HOST:-192.168.1.3}"
WUSER="${NOVA_WIN_USER:-oliver}"
MACOS="${NOVA_MACOS_DIR:-../nova-macos}"
SS="$MACOS/build-release/Build/Products/Release/Squirrel.app/Contents/SharedSupport"
UPSTREAM_BASE=f96ed24   # 分叉前的小狼毫提交；之后改过的文件都要拷过去

# 用户名可能带空格，scp 的 user@host 写法不认，所以用临时 ssh 配置给这台机器起个别名。
# 启用 ControlMaster 复用同一条连接，避免连续几十次 ssh/scp 撞 Windows sshd 的 MaxStartups 被掐断。
SSHCFG=$(mktemp -t nova-ssh)
SSHCTL="/tmp/nova-ssh-ctl-$$"
trap 'ssh -F "$SSHCFG" -O exit novawin >/dev/null 2>&1 || true; rm -f "$SSHCFG" "$SSHCTL"' EXIT
printf 'Host novawin\n  HostName %s\n  User "%s"\n  BatchMode yes\n  ControlMaster auto\n  ControlPath %s\n  ControlPersist 60\n' "$HOST" "$WUSER" "$SSHCTL" >"$SSHCFG"
if [ -f ~/.ssh/config ]; then printf 'Include ~/.ssh/config\n' >>"$SSHCFG"; fi
W=novawin
wssh() { ssh -F "$SSHCFG" "$W" "$1" 2>&1 | grep -v '^\*\*' || true; }
wput() { scp -O -q -F "$SSHCFG" "$@" || { echo "上传失败：$*"; exit 1; }; }
wget_() { scp -O -q -F "$SSHCFG" "$W:$1" "$2" || { echo "下载失败：$1"; exit 1; }; }

[ -f "$SS/build/nova_wx.table.bin" ] || { echo "没有 nova-macos 编好的数据：$SS。先在 nova-macos 运行 scripts/build-nova.sh。"; exit 1; }

if [ -z "${NOVA_SKIP_BUILD:-}" ]; then
  echo "== 拷源码到 Windows"
  files=$( { git diff --name-only "$UPSTREAM_BASE"; git ls-files --others --exclude-standard; } \
    | grep -E '\.(cpp|h|hpp|rc|vcxproj|filters|ico|bat|sln|manifest)$' | sort -u)
  existing=()
  while IFS= read -r f; do
    [ -f "$f" ] && existing+=("$f")
  done <<< "$files"
  COPYFILE_DISABLE=1 tar -cf - "${existing[@]}" | ssh -F "$SSHCFG" "$W" 'tar -xf - -C C:/nova/nova-windows'
  for f in "$MACOS"/nova-ui/src/*.cc "$MACOS"/nova-ui/src/*.h; do
    [ -f "$f" ] && wput "$f" "$W:C:/nova/nova-macos/nova-ui/src/"
  done
  wput "$MACOS"/nova-ui/include/*.h "$W:C:/nova/nova-macos/nova-ui/include/"
  wput "$MACOS"/nova-lm/nova_lm.cc "$MACOS"/nova-lm/tree_lm.h "$MACOS"/nova-lm/build-win.cmake "$MACOS"/nova-lm/librime-nova.patch "$MACOS"/nova-lm/mixed_tokenizer.h "$MACOS"/nova-lm/nova_context_helpers.h "$W:C:/nova/nova-macos/nova-lm/"

  echo "== 编译（rime.dll、x64、Win32）"
  out=$(wssh 'C:\nova\nova-windows\nova\win-setup\build.bat')
  echo "$out" | grep -E "error|\[build\]" | tail -20
  echo "$out" | grep -q "BUILD_OK" || { echo "编译失败，日志在 Windows 的 C:\\nova\\build-*.log"; exit 1; }

  echo "== 取回程序"
  for f in weasel.dll weaselx64.dll NovaServer.exe WeaselDeployer.exe NovaPlugins.exe WeaselSetup.exe WeaselLanguageProfile.ps1 \
           start_service.bat stop_service.bat; do
    wget_ "C:/nova/nova-windows/output/$f" output/
    [ -f "output/$f" ] || { echo "没取到 $f"; exit 1; }
  done
  wget_ "C:/nova/src/librime/dist/lib/rime.dll" output/
  wget_ "C:/nova/src/librime/dist/bin/rime_deployer.exe" output/
fi
cp LICENSE.txt output/LICENSE.txt

echo "== 准备数据"
D=output/nova-data
rm -rf "$D"
mkdir -p "$D"
rsync -a --exclude squirrel.yaml --exclude installation.yaml --exclude user.yaml "$SS/" "$D/"
cp output/data/weasel.yaml nova/help.html "$D/"
xz -dc "$D/nova_aux/nova_wx.base.xz" >"$D/nova_aux/nova_wx.base.txt"
rm "$D/nova_aux/nova_wx.base.xz"
[ -s "$D/nova_aux/nova_wx.base.txt" ] || { echo "缺少辅助码数据 nova_aux/nova_wx.base.txt"; exit 1; }
# 插件：老用户的打法、辅助码都要在（小鹤、微软、搜狗没了会悄悄回到自然码）。
for f in zrm/keys.tsv flypy/keys.tsv mspy/keys.tsv sogou/keys.tsv aux-zrm/aux.tsv aux-flypy/aux.tsv aux-moqi/aux.tsv; do
  [ -s "$D/plugins/$f" ] || { echo "缺少内置插件 plugins/$f（nova-macos 要先用 scripts/build-nova.sh 编出带插件的 app）"; exit 1; }
done
grep -q 'nova_layout' "$D/lua/nova_quanpin.lua" || { echo "nova-macos 的 lua 还不认插件（nova_layout），和这个版本的 Windows 前端对不上"; exit 1; }
# SharedSupport 里的方案比 nova-macos 源码旧时提醒一下（打出来的包用的是 SharedSupport 里的）。
cmp -s "$D/nova.schema.yaml" "$MACOS/nova-schema/nova.schema.yaml" ||
  echo "注意：SharedSupport 的 nova.schema.yaml 和 nova-macos/nova-schema 里的不一样，nova-macos 可能要重新 build-nova.sh"
echo "内置插件 $(ls "$D/plugins" | wc -l | tr -d ' ') 个"
echo "数据 $(du -sh "$D" | cut -f1)"

echo "== 打包"
mkdir -p output/archives
# 版本信息要四段：1.0.5 -> 1.0.5.0，1.0.5.1 不变
VI_VERSION="$(echo "$VERSION.0.0.0" | cut -d. -f1-4)"
(cd output && makensis -V2 -DNOVA_VERSION="$VERSION" -DNOVA_VI_VERSION="$VI_VERSION" nova.nsi)
ls -la "output/archives/Nova-$VERSION-installer.exe"
# SHA256SUMS 和安装包一起传到 Release：nova-update 脚本按它校验下载。
(cd output/archives && shasum -a 256 "Nova-${VERSION}-installer.exe" > SHA256SUMS && cat SHA256SUMS)
