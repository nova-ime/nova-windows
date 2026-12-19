"""Build and run the real installed Rime plugin chain with isolated current Lua.

No IME/server is started. Installed data and DLLs are read directly, never deployed,
linked or copied. Only a compiled test schema and small Lua files enter build/.
"""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
from datetime import datetime


BOOTSTRAP = r'''
local root = rime_api.get_user_data_dir():gsub("\\", "/")
package.path = root .. "/lua/?.lua;" .. root .. "/lua/?/init.lua;" .. package.path
_G.test_lua_errors = {}
_G.test_lua_paths = {}
local original_require = require
require = function(name)
    local path = package.searchpath(name, package.path)
    local module = original_require(name)
    if path and not test_lua_paths[name] then
        test_lua_paths[name] = path
        local f = assert(io.open(root .. "/lua-load-paths.tsv", "ab"))
        f:write(name, "\t", path, "\n")
        f:close()
    end
    return module
end
local original_error = log.error
log.error = function(message)
    test_lua_errors[#test_lua_errors + 1] = tostring(message)
    local f = assert(io.open(root .. "/lua-errors.log", "ab"))
    f:write(tostring(message), "\n")
    f:close()
    return original_error(message)
end
'''

HOOK_OBSERVER = r'''
-- Test-only transparent wrapper: retain original callback return and side effects.
local hooks = require("nova_hooks")
local function state(ctx)
    local plugins = hooks._plugins()
    ctx:set_property("test_plugin_count", tostring(#plugins))
    ctx:set_property("test_plugin_disabled", "")
    ctx:set_property("test_settings", "")
    for _, plugin in ipairs(plugins) do
        if plugin.disabled then ctx:set_property("test_plugin_disabled", plugin.id) end
        local s = plugin.settings or {}
        ctx:set_property("test_settings", tostring(s.mode) .. "," .. tostring(s.modifier) .. "," .. tostring(s.scope))
    end
    ctx:set_property("test_errors", table.concat(test_lua_errors or {}, "\n"))
end
return {
    processor = {
        init = hooks.processor.init,
        fini = hooks.processor.fini,
        func = function(key, env)
            local result = hooks.processor.func(key, env)
            local ctx = env.engine.context
            ctx:set_property("test_key_result", tostring(result))
            state(ctx)
            return result
        end,
    },
    translator = hooks.translator,
    filter = hooks.filter,
    state = state,
}
'''

NAV_OBSERVER = r'''
-- Observe the real candidate stream and navigation module without replacing either.
local nav = require("nova_navigation")
local observer = require("test_nova_hooks")
local function capture(ctx)
    observer.state(ctx)
    local info = nav.snapshot(ctx)
    if not info then
        local composition = ctx.composition
        local seg = composition and composition:back()
        local detail = "snapshot_nil composing=" .. tostring(ctx:is_composing()) .. " enabled=" .. tostring(require("nova_tree_keys").navigation_enabled(ctx))
            .. " ascii=" .. tostring(ctx:get_option("ascii_mode")) .. " start=" .. tostring(seg and seg._start)
            .. " qp=" .. tostring(require("nova_quanpin").navigation_snapshot(ctx))
        local f = assert(io.open(rime_api.get_user_data_dir() .. "/snapshot-rejections.log", "ab"))
        f:write(detail, "\n")
        local enabled = require("nova_tree_keys").navigation_enabled
        local first_name, first_value = debug.getupvalue(enabled, 1)
        if first_name == "navigation_env" then enabled = first_value end
        for index = 1, 8 do
            local name, value = debug.getupvalue(enabled, index)
            if not name then break end
            f:write("upvalue=", name, " type=", type(value), "\n")
            if name == "navigation_envs" then
                local count = 0
                for key, registry_env in pairs(value) do
                    count = count + 1
                    if type(registry_env) == "boolean" then registry_env = key end
                    local envctx = registry_env.engine.context
                    local mt = getmetatable(envctx)
                    f:write("registry key=", tostring(key), " ctx=", tostring(ctx), " envctx=", tostring(envctx),
                        " rawequal=", tostring(rawequal(envctx, ctx)), " envctx_equal=", tostring(envctx == ctx),
                        " enabled=", tostring(registry_env.enabled), " schema=", tostring(registry_env.engine.schema.schema_id),
                        " eq_method=", tostring(type(mt) == "table" and mt.__eq), "\n")
                end
                f:write("registry_count=", count, "\n")
            end
        end
        f:close()
        ctx:set_property("test_navigation", "")
        return
    end
    local ranges = {}
    for _, segment in ipairs(info.segments) do ranges[#ranges + 1] = segment.from .. ":" .. segment.to end
    local segments = table.concat(ranges, ",")
    ctx:set_property("test_segments", segments)
    ctx:set_property("test_navigation", info.raw .. "\t" .. info.cursor .. "\t" .. (info.focused and "1" or "0") .. "\t" .. segments)
end
return {
    func = function(translation, env)
        local first = true
        for candidate in translation:iter() do
            if first then capture(env.engine.context); first = false end
            yield(candidate)
        end
    end,
}
'''


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def build(repo, vcvars, header):
    root = repo / "build/letter-cursor-plugin-engine"
    root.mkdir(parents=True, exist_ok=True)
    compiler = root / "compile.bat"
    exe = root / "letter_cursor_plugin_engine_test.exe"
    native_compiler = shutil.which("cl")
    if native_compiler:
        subprocess.run([native_compiler, "/nologo", "/std:c++17", "/EHsc", "/W4", "/WX", "/utf-8", "/UNDEBUG",
                        "/I" + str(header.parent), str(repo / "nova/tests/letter_cursor_plugin_engine_test.cpp"),
                        "/Fo:" + str(root / "test.obj"), "/Fe:" + str(exe)], cwd=root, check=True, timeout=120)
        return root, exe
    compiler.write_text(
        '@echo off\ncall "' + str(vcvars) + '" x64 >nul\nif errorlevel 1 exit /b 1\n'
        'cl /nologo /std:c++17 /EHsc /W4 /WX /utf-8 /UNDEBUG '
        '/I"' + str(header.parent) + '" "' + str(repo / "nova/tests/letter_cursor_plugin_engine_test.cpp") + '" '
        '/Fo:"' + str(root / "test.obj") + '" /Fe:"' + str(exe) + '"\nexit /b %errorlevel%\n', encoding="utf-8")
    result = subprocess.run(["cmd.exe", "/d", "/c", str(compiler)], cwd=root, check=False)
    if result.returncode:
        raise RuntimeError(f"MSVC compilation failed: {result.returncode}")
    return root, exe


def prepare(root, data, lua):
    run = root / ("run-" + datetime.now().strftime("%Y%m%d-%H%M%S-%f"))
    user = run / "user"
    (user / "lua").mkdir(parents=True)
    (user / "build").mkdir()
    (user / "plugin_settings").mkdir()
    source_hashes = {}
    for source in lua.glob("*.lua"):
        shutil.copyfile(source, user / "lua" / source.name)
        source_hashes[source.name] = sha256(source)
    for name in ("nova_navigation.lua", "nova_navigation_session.lua", "nova_hooks.lua", "nova_quanpin.lua", "nova_tree_keys.lua", "nova_sentences.lua"):
        if name not in source_hashes:
            raise RuntimeError(f"Current navigation Lua missing: {name}")
    (user / "rime.lua").write_text(BOOTSTRAP, encoding="utf-8")
    (user / "lua/test_nova_hooks.lua").write_text(HOOK_OBSERVER, encoding="utf-8")
    (user / "lua/test_navigation_observer.lua").write_text(NAV_OBSERVER, encoding="utf-8")
    schema = (data / "build/nova.schema.yaml").read_text(encoding="utf-8")
    for component in ("processor", "translator", "filter"):
        needle = f'@*nova_hooks*{component}'
        if schema.count(needle) != 1:
            raise RuntimeError(f"Unexpected installed schema {needle}")
        schema = schema.replace(needle, f'@*test_nova_hooks*{component}')
    needle = '    - "lua_filter@*nova_raw_preedit"'
    if schema.count(needle) != 1:
        raise RuntimeError("Installed schema lacks raw-preedit filter")
    schema = schema.replace(needle, needle + '\n    - "lua_filter@*test_navigation_observer"')
    (user / "build/nova.schema.yaml").write_text(schema, encoding="utf-8")
    shutil.copyfile(data / "build/default.yaml", user / "build/default.yaml")
    (run / "current-lua-sha256.json").write_text(json.dumps(source_hashes, indent=2), encoding="utf-8")
    return run, user


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--installed", type=Path, default=Path("C:/Program Files/Nova/nova-1.0.6.99"))
    parser.add_argument("--data", type=Path)
    parser.add_argument("--lua-dir", type=Path)
    parser.add_argument("--plugin-dir", type=Path)
    parser.add_argument("--compile-only", action="store_true")
    args = parser.parse_args()
    repo = Path(__file__).resolve().parents[2]
    workspace = repo.parent
    lua = (args.lua_dir or workspace / "nova-macos-upstream/nova-schema/lua").resolve()
    plugin = (args.plugin_dir or workspace / "nova-plugins/plugins/keymap-letter-cursor").resolve()
    vcvars = Path("C:/Program Files (x86)/Microsoft Visual Studio/2019/BuildTools/VC/Auxiliary/Build/vcvarsall.bat")
    headers = (repo / "include/rime_api.h", repo / ".cache/rime_api.h", workspace / "nova-windows/.cache/rime_api.h")
    header = next((p for p in headers if p.is_file()), None)
    if not header or (not shutil.which("cl") and not vcvars.is_file()):
        raise RuntimeError("MSVC x64 tools or rime_api.h missing")
    root, exe = build(repo, vcvars, header)
    if args.compile_only:
        return 0
    installed = args.installed.resolve()
    data = (args.data or installed / "data").resolve()
    for source in (installed / "rime.dll", data / "build/nova.schema.yaml", plugin / "hook.lua"):
        if not source.is_file():
            raise FileNotFoundError(source)
    # Hashes and file timestamps prove the installed runtime/data were not rewritten.
    protected = [installed / "rime.dll", *sorted(data.rglob("*"))]
    protected = [p for p in protected if p.is_file()]
    before = {str(p): (p.stat().st_size, p.stat().st_mtime_ns) for p in protected}
    evidence = {"rime.dll": sha256(installed / "rime.dll"), "plugin/hook.lua": sha256(plugin / "hook.lua"),
                "plugin/manifest.yaml": sha256(plugin / "manifest.yaml")}
    run, user = prepare(root, data, lua)
    (run / "runtime-sha256.json").write_text(json.dumps(evidence, indent=2), encoding="utf-8")
    print(f"REAL DLL: {installed / 'rime.dll'}", flush=True)
    print(f"READ-ONLY DATA: {data}", flush=True)
    print(f"ISOLATED USER: {user}", flush=True)
    with (run / "stdout.log").open("wb") as out, (run / "stderr.log").open("wb") as err:
        result = subprocess.run([str(exe), str(data), str(user), str(installed), str(plugin)],
                                cwd=run, stdout=out, stderr=err, check=False, timeout=180)
    stdout = (run / "stdout.log").read_text(encoding="utf-8", errors="replace")
    stderr = (run / "stderr.log").read_text(encoding="utf-8", errors="replace")
    print(stdout)
    if stderr:
        print(stderr, file=sys.stderr)
    after = {str(p): (p.stat().st_size, p.stat().st_mtime_ns) for p in protected}
    if after != before or sha256(installed / "rime.dll") != evidence["rime.dll"]:
        raise RuntimeError("Installed runtime/data changed during the test")
    paths_file = user / "lua-load-paths.tsv"
    paths = dict(line.split("\t", 1) for line in paths_file.read_text(encoding="utf-8").splitlines()) if paths_file.is_file() else {}
    for name in ("nova_navigation", "nova_navigation_session", "nova_hooks", "nova_quanpin", "nova_tree_keys", "nova_sentences"):
        actual = Path(paths.get(name, "missing")).resolve()
        expected = (user / "lua" / f"{name}.lua").resolve()
        if actual != expected:
            raise RuntimeError(f"Wrong Lua load path for {name}: {actual}")
    print("PASS current user/lua load paths verified; installed runtime/data metadata unchanged", flush=True)
    print(f"EVIDENCE: {run}", flush=True)
    error_log = user / "lua-errors.log"
    if error_log.is_file() and error_log.stat().st_size:
        raise RuntimeError(f"Lua errors recorded: {error_log}")
    return result.returncode


if __name__ == "__main__":
    sys.exit(main())
