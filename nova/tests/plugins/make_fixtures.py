#!/usr/bin/env python3
"""造一批插件文件夹，给 run.sh 比对 Python（nova-macos scripts/novaplugin.py）和 C++（include/NovaPlugins.h）的校验。
每个报错文字至少碰到一次。

  python3 -I make_fixtures.py <nova-macos 的 plugins 目录> <辅助码 codes.tsv> <输出目录>
"""
import hashlib
import os
import shutil
import sys
from pathlib import Path

SRC, AUX, OUT = Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3])
FLYPY = (SRC / "flypy" / "keys.tsv").read_text(encoding="utf-8")
MSPY = (SRC / "mspy" / "keys.tsv").read_text(encoding="utf-8")


def sha(data):
    return hashlib.sha256(data).hexdigest()


def make(name, manifest, files=None, seal=True, extra_files=None):
    """manifest：不含 files: 的部分；seal 时按 files 写 files:。extra_files 不进 files:。"""
    d = OUT / name
    d.mkdir(parents=True)
    files = files or {}
    for fname, data in {**files, **(extra_files or {})}.items():
        (d / fname).write_bytes(data if isinstance(data, bytes) else data.encode("utf-8"))
    text = manifest
    if seal:
        text += "files:\n" + "".join(
            f"  {f}: {sha(data if isinstance(data, bytes) else data.encode('utf-8'))}\n" for f, data in sorted(files.items()))
    (d / "manifest.yaml").write_bytes(text.encode("utf-8") if isinstance(text, str) else text)
    return d


def sp(id_, extra=""):
    return f"id: {id_}\ntype: shuangpin\nname: 测试 {id_}\nversion: 1.0.0\nauthor: 测试\nlicense: MIT\n{extra}"


def aux(id_, extra=""):
    return f"id: {id_}\ntype: aux\nname: 测试 {id_}\nversion: 1.0.0\nauthor: 测试\nlicense: MIT\n{extra}"


if OUT.exists():
    shutil.rmtree(OUT)
OUT.mkdir(parents=True)

# 内置插件原样拷一份（都应通过）。
for p in sorted(SRC.iterdir()):
    if (p / "keys.tsv").exists():
        shutil.copytree(p, OUT / p.name)

# 双拼
make("bom-crlf", sp("bom-crlf"), {"keys.tsv": "﻿" + FLYPY.replace("\n", "\r\n")})
lines = FLYPY.splitlines()
make("missing-syllables", sp("missing-syllables"),
     {"keys.tsv": "\n".join(l for l in lines if l.split("\t")[1] not in ("zhuang", "a", "nve", "lve", "ou")) + "\n"})
make("dup-keys", sp("dup-keys"), {"keys.tsv": FLYPY + "aa\tai\n"})
make("bad-syllable", sp("bad-syllable"), {"keys.tsv": FLYPY + "zx\txx\nzq\tlü\n"})
make("bad-keys", sp("bad-keys"), {"keys.tsv": FLYPY + "a\ta\nabc\ta\nA;\ta\n;a\ta\naé\ta\n"})
make("bad-line", sp("bad-line"), {"keys.tsv": FLYPY + "aa\ta\textra\nnotab\n\n"})
make("semicolon-missing", sp("semicolon-missing"), {"keys.tsv": FLYPY + "z;\tzang\n"})
make("semicolon-unused", sp("semicolon-unused", "semicolon: true\n"), {"keys.tsv": FLYPY})
make("semicolon-bad", sp("semicolon-bad", "semicolon: yes\n"), {"keys.tsv": MSPY})
make("semicolon-ok", sp("semicolon-ok", "semicolon: true  # 用到 ;\n"), {"keys.tsv": MSPY})
make("unreachable-wrong", sp("unreachable-wrong", "unreachable: [a, qq, den]\n"), {"keys.tsv": FLYPY})
make("unreachable-block", sp("unreachable-block", "unreachable:\n  - zhuang\n  - nve\n"),
     {"keys.tsv": "\n".join(l for l in lines if l.split("\t")[1] not in ("zhuang", "nve", "a")) + "\n"})
make("unreachable-scalar", sp("unreachable-scalar", "unreachable: den\nkeymap: abc\n"), {"keys.tsv": FLYPY})
make("keymap-ok", sp("keymap-ok", "keymap:\n  initials: {zh: v, ch: i, sh: u}\n  finals: {iu: q}\n"),
     {"keys.tsv": FLYPY})
make("keymap-nested-bad", sp("keymap-nested-bad", "keymap:\n  initials: {zh}\n"), {"keys.tsv": FLYPY})
make("not-utf8", sp("not-utf8"), {"keys.tsv": b"aa\ta\n\xff\xfe\tb\n"})
make("no-keys", sp("no-keys"), {"other.txt": "x"})

# manifest
make("manifest-syntax",
     "id: manifest-syntax\ntype: shuangpin\n\tname: tab\nname: '引号 # 不是注释'  # 注释\n"
     "name: 重复\nversion: 1.0\n    deep: x\nauthor\n: novalue\nlicense: MIT\nlist:\n  - a\n  b: c\n"
     "map:\n  k: v\n  - x\nbad: {a, b}\nflow: [x, 'y', \"z\"]\nempty:\n",
     {"keys.tsv": FLYPY})
make("manifest-missing", "id: Bad_ID!\ntype: shuangpin\nname: x\nversion:\nlicense: ''\n", {"keys.tsv": FLYPY})
make("folder-mismatch", sp("other-id"), {"keys.tsv": FLYPY})
make("quanpin", sp("quanpin"), {"keys.tsv": FLYPY})
make("type-bad", sp("type-bad").replace("type: shuangpin", "type: foo"), {"keys.tsv": FLYPY})
make("type-model", sp("type-model").replace("type: shuangpin", "type: model"), {"model.gguf": "x"})
make("min-nova", sp("min-nova", "min_nova: 9.9\n"), {"keys.tsv": FLYPY})
make("min-nova-ok", sp("min-nova-ok", "min_nova: 1.0.5\n"), {"keys.tsv": FLYPY})
d = make("files-mess", sp("files-mess") + "files:\n  keys.tsv: 00\n  gone.txt: 11\n  run.lua: 22\n",
         seal=False, extra_files={"keys.tsv": FLYPY, "run.lua": "print(1)", "bad name.txt": "x", "extra.txt": "y",
                                  "UPPER.TSV": "z", ".DS_Store": "ignored"})
(d / "sub").mkdir()
(d / "sub" / "x.txt").write_text("x")
os.symlink("keys.tsv", d / "link.tsv")
make("files-upper-hash", sp("files-upper-hash") + f"files:\n  keys.tsv: {sha(FLYPY.encode()).upper()}\n",
     seal=False, extra_files={"keys.tsv": FLYPY})
make("files-scalar", sp("files-scalar") + "files: abc\n", seal=False, extra_files={"keys.tsv": FLYPY})
make("files-list", sp("files-list") + "files:\n  - keys.tsv\n", seal=False, extra_files={"keys.tsv": FLYPY})
(OUT / "no-manifest").mkdir()
(OUT / "no-manifest" / "keys.tsv").write_text(FLYPY)

# 辅助码
AUXTEXT = AUX.read_text(encoding="utf-8")
make("aux-good", aux("aux-good", "label: 测试\n"), {"codes.tsv": AUXTEXT})
make("aux-small", aux("aux-small"), {"codes.tsv": "".join(AUXTEXT.splitlines(True)[:200])})
make("aux-bad", aux("aux-bad"),
     {"codes.tsv": "你\tab\n你好\tab\n好\tabc\n们\tA1,ab\n我\tab,\n你\tcd\nnotab\n字\tab\tcd\n"})
make("aux-not-utf8", aux("aux-not-utf8"), {"codes.tsv": b"\xe4\xbd\n"})
make("aux-missing", aux("aux-missing"), {"keys.tsv": FLYPY})
make("win-reserved-name", sp("win-reserved-name"), {"keys.tsv": FLYPY, "aux.tsv": "x", "CON.yaml": "y"})

# README.md
make("readme-ok", sp("readme-ok"), {"keys.tsv": FLYPY, "README.md": "# 说明\n\n支持 UTF-8。\n"})
make("readme-not-utf8", sp("readme-not-utf8"), {"keys.tsv": FLYPY, "README.md": b"\xff\xfeinvalid"})
make("readme-too-big", sp("readme-too-big"), {"keys.tsv": FLYPY, "README.md": "a" * (256 * 1024 + 1)})

# 模型插件
def mdl(id_, extra=""):
    return f"id: {id_}\ntype: model\nname: 测试 {id_}\nversion: 1.0.0\nauthor: 测试\nlicense: MIT\n{extra}"

make("model-ok", mdl("model-ok", "arch: llama\ntokenizer: tokenizer.json\ncontext: 512\ntau: 0.35\nrepick_tau: 0.8\neval:\n  dataset: nova-eval v1\n  exact: 0.8298\n  strict: 0.7955\n"),
     {"model.gguf": b"GGUF\x03\x00\x00\x00", "tokenizer.json": "{}", "README.md": "# Model\n"})
for _arch in ("qwen2", "qwen3", "qwen35"):
    make(f"model-{_arch}", mdl(f"model-{_arch}", f"arch: {_arch}\ntokenizer: tokenizer.json\ncontext: 512\ntau: 0.35\nrepick_tau: 0.8\neval:\n  dataset: nova-eval v1\n  exact: 0.8298\n  strict: 0.7955\n"),
         {"model.gguf": b"GGUF\x03\x00\x00\x00", "tokenizer.json": "{}", "README.md": "# Model\n"})
make("model-minimal", mdl("model-minimal"), {"model.gguf": b"GGUF\x03\x00\x00\x00"})
make("model-empty", mdl("model-empty"), {"model.gguf": b""})
make("model-missing", mdl("model-missing"), {"README.md": "# Missing\n"})
make("model-bad-fields", mdl("model-bad-fields", "arch: bert\ntokenizer: missing.json\ncontext: 0\ntau: 1.0\nrepick_tau: 0.0\n"),
     {"model.gguf": b"GGUF\x03\x00\x00\x00"})
make("model-bad-tok", mdl("model-bad-tok", "tokenizer: ../evil.json\ncontext: -5\ntau: 1.5\nrepick_tau: abc\n"),
     {"model.gguf": b"GGUF\x03\x00\x00\x00"})
make("non-model-gguf", sp("non-model-gguf"), {"keys.tsv": FLYPY, "extra.gguf": b"GGUF", "tok.json": "{}"})

# 声明式 settings 与 hook v2
def hk(id_, extra=""):
    return f"id: {id_}\ntype: hook\nname: 测试 {id_}\nversion: 1.0.0\nauthor: 测试\nlicense: MIT\n{extra}"

make("hook-settings-ok",
     hk("hook-settings-ok",
        'settings:\n'
        '  flag_a: {type: bool, label: "开关,带逗号", default: true}\n'
        '  delay_s: {type: slider, label: "停顿时间", min: 0, max: 5, step: 0.5, default: 2.0, unit: "秒"}\n'
        '  mode: {type: select, label: "模式", options: "f8:F8 键|none:关闭", default: "f8"}\n'),
     {"hook.lua": "return {}\n"})
make("hook-settings-empty", hk("hook-settings-empty", "settings:\n"), {"hook.lua": "return {}\n"})
make("hook-settings-bad",
     hk("hook-settings-bad",
        'settings:\n'
        '  bad-key: {type: bool, label: "x", default: true}\n'
        '  not_map: plain_scalar\n'
        '  bad_type: {type: color, label: "颜色"}\n'
        '  no_lbl: {type: bool, default: maybe}\n'
        '  bad_slider: {type: slider, label: "滑块", min: 5, max: 2, step: -1, default: 3}\n'
        '  bad_select1: {type: select, label: "选择1", options: "broken", default: "a"}\n'
        '  bad_select2: {type: select, label: "选择2", options: "a:甲|b:乙", default: "c"}\n'),
     {"hook.lua": "return {}\n"})

# 补全其余 6 种类型 + 新增 punct + hook 静态扫描 + manifest 白名单 + model role/reranker_weight
def base_m(id_, ptype, extra=""):
    return f"id: {id_}\ntype: {ptype}\nname: 测试 {id_}\nversion: 1.0.0\nauthor: 测试\nlicense: MIT\n{extra}"

# table
make("table-ok", base_m("table-ok", "table", "max_code_len: 4\nalphabet: abcdefghijklmnopqrstuvwxy\n"),
     {"table.tsv": "".join(f"{chr(97 + i // 25)}{chr(97 + i % 25)}\t词{i}\n" for i in range(100))})
make("table-bad", base_m("table-bad", "table", "max_code_len: 99\n"), {"table.tsv": "badline\n"})

# dict (zh & en)
make("table-len-padded", base_m("table-len-padded", "table", "max_code_len: 04\n"), {"table.tsv": "a\t工\n"})
make("table-len-plus", base_m("table-len-plus", "table", "max_code_len: +4\n"), {"table.tsv": "a\t工\n"})
make("table-delim-empty", base_m("table-delim-empty", "table", "delimiter: \"\"\n"), {"table.tsv": "a\t工\n"})
# 组合字符（e + U+0301）：按码点数 2 ≠ 1 个音节，三端都应报字数不符。
make("dict-zh-combining", base_m("dict-zh-combining", "dict"), {"words.tsv": "e\u0301\tce\n"})
make("dict-zh-ok", base_m("dict-zh-ok", "dict"), {"words.tsv": "测试\tce shi\t100\n"})
make("dict-en-ok", base_m("dict-en-ok", "dict", "lang: en\n"), {"words.tsv": "TypeScript\t500\nNova-IME\n"})
make("dict-en-bad", base_m("dict-en-bad", "dict", "lang: en\n"), {"words.tsv": "123bad\tnotnum\n"})
make("dict-bad-lang", base_m("dict-bad-lang", "dict", "lang: jp\n"), {"words.tsv": "测试\tce shi\n"})

# theme (valid with version: 1, bad appearance, unknown field, manifest appearance)
make("theme-ok", base_m("theme-ok", "theme"),
     {"theme.yaml": "version: 1\nname: 清风\nappearance: light\nfont:\n  size: 15\ncolors:\n  card: '#ffffff'\n  text: '#111111'\n"})
make("theme-bad-field", base_m("theme-bad-field", "theme"),
     {"theme.yaml": "name: 坏主题\nappearance: sepia\nunknown_top: 1\ncolors:\n  bogus_color: '#000'\n"})
make("theme-manifest-appearance-ok", base_m("theme-manifest-appearance-ok", "theme", "appearance: dark\n"),
     {"theme.yaml": "version: 1\nname: 夜空\nappearance: dark\n"})
make("theme-manifest-appearance-bad", base_m("theme-manifest-appearance-bad", "theme", "appearance: sepia\n"),
     {"theme.yaml": "version: 1\nname: 坏外观\nappearance: light\n"})

# keymap (valid, empty, bare printable/control keys rejected, shift-only rejected, unknown key/action, tab indent, fn bare ok)
make("keymap-plugin-ok", base_m("keymap-plugin-ok", "keymap"), {"keys.yaml": "focus: tab\nbindings:\n  ctrl+k: page:1\n"})
make("keymap-plugin-empty", base_m("keymap-plugin-empty", "keymap"), {"keys.yaml": "# only comment\n"})
make("keymap-plugin-bare-key", base_m("keymap-plugin-bare-key", "keymap"), {"keys.yaml": "bindings:\n  a: toggle_ascii\n  1: commit\n"})
make("keymap-shift-letter-bad", base_m("keymap-shift-letter-bad", "keymap"), {"keys.yaml": "bindings:\n  shift+a: toggle_ascii\n"})
make("keymap-bare-semi-bad", base_m("keymap-bare-semi-bad", "keymap"), {"keys.yaml": "bindings:\n  ';': toggle_ascii\n  semicolon: commit\n"})
make("keymap-bare-space-bad", base_m("keymap-bare-space-bad", "keymap"),
     {"keys.yaml": "bindings:\n  space: toggle_ascii\n  shift+space: toggle_full_shape\n  enter: commit\n  backspace: delete_word\n  tab: focus:1\n  escape: toggle_ascii\n"})
make("keymap-unknown-action-bad", base_m("keymap-unknown-action-bad", "keymap"),
     {"keys.yaml": "bindings:\n  ctrl+k: fly_to_moon\n  alt+1: page:abc\n"})
make("keymap-unknown-key-bad", base_m("keymap-unknown-key-bad", "keymap"),
     {"keys.yaml": "bindings:\n  ctrl+notakey: toggle_ascii\n  super+k: page:1\n"})
make("keymap-tab-indent-bad", base_m("keymap-tab-indent-bad", "keymap"),
     {"keys.yaml": "bindings:\n\tctrl+k: toggle_ascii\n"})
make("keymap-fn-bare-ok", base_m("keymap-fn-bare-ok", "keymap"),
     {"keys.yaml": "bindings:\n  f2: toggle_ascii\n  f12: toggle_punct\n  pgup: page:-1\n  home: home\n  delete: delete_word\n"})
make("keymap-bad-step-bad", base_m("keymap-bad-step-bad", "keymap"),
     {"keys.yaml": "bindings:\n  alt+1: select_num:10\n  alt+2: select_num\n  ctrl+j: page:0\n  ctrl+k: page:5\n  ctrl+m: commit:1\n"})
make("manifest-bom-ok", "\ufeff" + sp("manifest-bom-ok"), {"keys.tsv": FLYPY})
make("keymap-bom-ok", base_m("keymap-bom-ok", "keymap"),
     {"keys.yaml": "\ufeffbindings:\n  ctrl+k: page:1\n  alt+2: select_num:2\n  ctrl+m: commit\n  ctrl+j: page\n"})
make("punct-bom-ok", base_m("punct-bom-ok", "punct"), {"symbols.yaml": "\ufeff'/dq': '「'\n"})

# phrase
make("phrase-ok", base_m("phrase-ok", "phrase"), {"phrases.tsv": "星语输入法\txysrf\n"})
make("phrase-bad", base_m("phrase-bad", "phrase"), {"phrases.tsv": "星语\tUPPER\n"})

# algebra
make("algebra-ok", base_m("algebra-ok", "algebra", "mode: append\n"), {"rules.tsv": "initial\tzh\tz\t1\n"})
make("algebra-replace-ok", base_m("algebra-replace-ok", "algebra", "mode: replace\n"), {"rules.tsv": "final\teng\ten\t0.5\n"})
make("algebra-bad-mode", base_m("algebra-bad-mode", "algebra", "mode: overwrite\n"), {"rules.tsv": "initial\tzh\tz\n"})

# punct (valid, empty, invalid key without leading /, forbidden /o and /u prefixes)
make("punct-ok", base_m("punct-ok", "punct"), {"symbols.yaml": "'/dq': '「'\n'/fh': ['§', '#', '※']\n"})
make("punct-empty", base_m("punct-empty", "punct"), {"symbols.yaml": "# empty\n"})
make("punct-bad-key", base_m("punct-bad-key", "punct"), {"symbols.yaml": "name: bad\npen: 'x'\n"})
make("punct-ou-bad", base_m("punct-ou-bad", "punct"), {"symbols.yaml": "'/open': 'x'\n'/uu': 'y'\n"})

# Cross-validator edge cases (api_version, priority, whitespace, capabilities, lang)
make("edge-api-leading-zero", hk("edge-api-leading-zero", "api_version: 01\n"), {"hook.lua": "return {}\n"})
make("edge-priority-huge", hk("edge-priority-huge", "priority: 99999999999999999999\n"), {"hook.lua": "return {}\n"})
make("edge-priority-zero-ok", hk("edge-priority-zero-ok", "priority: 0\n"), {"hook.lua": "return {}\n"})
make("edge-priority-leadzero-bad", hk("edge-priority-leadzero-bad", "priority: 01\n"), {"hook.lua": "return {}\n"})
make("edge-priority-negzero-bad", hk("edge-priority-negzero-bad", "priority: -0\n"), {"hook.lua": "return {}\n"})
make("edge-priority-arabic-bad", hk("edge-priority-arabic-bad", "priority: ١٢\n"), {"hook.lua": "return {}\n"})
make("edge-nbsp-bad", hk("edge-nbsp-bad", "priority: \u00a010\ndescription: 含全角\u3000空格\n"), {"hook.lua": "return {}\n"})
make("edge-caps-map", hk("edge-caps-map", "capabilities:\n  a: b\n"), {"hook.lua": "return {}\n"})
make("edge-lang-list", base_m("edge-lang-list", "dict", "lang: [en]\n"), {"words.tsv": "hello\t10\n"})

# hook static scan & new manifest fields (priority, hook_point, capabilities, api_version)
make("hook-meta-ok",
     hk("hook-meta-ok", "api_version: 2\npriority: 50\nhook_point: key, filter\ncapabilities: clear_composition, override_empty_tree\n"),
     {"hook.lua": "-- os.execute('safe in comment')\nlocal s = 'io.open'\nreturn {}\n"})
make("hook-meta-bad",
     hk("hook-meta-bad", "api_version: 9\npriority: high\nhook_point: bogus\ncapabilities: god_mode\n"),
     {"hook.lua": "return {}\n"})
make("hook-banned-apis", hk("hook-banned-apis"),
     {"hook.lua": "os.execute('x')\nio.open('y')\npackage.loaded.a = 1\ndebug.sethook()\nrequire('z')\ndofile('a')\nloadfile('b')\nreturn {}\n"})

# model role / reranker_weight & manifest unknown key
make("model-reranker-ok", mdl("model-reranker-ok", "role: reranker\nreranker_weight: 1.5\n"),
     {"model.gguf": b"GGUF\x03\x00\x00\x00"})
make("model-reranker-bad", mdl("model-reranker-bad", "role: scorer\nreranker_weight: 9.5\n"),
     {"model.gguf": b"GGUF\x03\x00\x00\x00"})
make("manifest-unknown-key", sp("manifest-unknown-key", "mystery_field: 123\n"), {"keys.tsv": FLYPY})

print(f"{len(list(OUT.iterdir()))} 个插件文件夹：{OUT}")
