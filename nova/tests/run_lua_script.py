"""Run Lua regressions with the Lua C API exported by an existing Rime library."""
import argparse
import ctypes
from pathlib import Path
import subprocess
import glob
import shlex
import shutil
import sys
import tempfile


def fixture_execute(command, root):
    """Support the three file commands used by upstream Lua fixtures."""
    def owned(value):
        target = Path(value).resolve()
        if not target.is_relative_to(root):
            raise ValueError(f"Fixture mutation outside owned directory: {target}")
        return target

    parts = shlex.split(command)
    if parts[:2] == ["mkdir", "-p"]:
        for value in parts[2:]:
            owned(value).mkdir(parents=True, exist_ok=True)
    elif parts[:2] == ["rm", "-rf"]:
        for value in parts[2:]:
            target = owned(value)
            if target.is_dir():
                shutil.rmtree(target)
            elif target.exists():
                target.unlink()
    elif parts and parts[0] == "cp":
        sources = parts[2:-1] if parts[1] == "-R" else parts[1:-1]
        destination = owned(parts[-1])
        for pattern in sources:
            matches = glob.glob(pattern)
            if not matches:
                raise FileNotFoundError(pattern)
            for name in matches:
                source = Path(name).resolve()
                if not source.is_relative_to(Path.cwd().resolve()):
                    raise ValueError(f"Fixture source outside checkout: {source}")
                target = destination / source.name if destination.is_dir() else destination
                if source.is_dir():
                    shutil.copytree(source, target, dirs_exist_ok=True)
                else:
                    shutil.copyfile(source, target)
    else:
        raise ValueError(f"Unsupported fixture command: {command}")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("script", type=Path)
    parser.add_argument("--dll", type=Path, required=True)
    parser.add_argument("--posix-shell", type=Path)
    parser.add_argument("--fixture-filesystem", action="store_true")
    args = parser.parse_args()
    lib = ctypes.CDLL(str(args.dll.resolve()))
    state_type = ctypes.c_void_p
    lib.luaL_newstate.restype = state_type
    lib.luaL_openlibs.argtypes = [state_type]
    lib.luaL_loadfilex.argtypes = [state_type, ctypes.c_char_p, ctypes.c_char_p]
    lib.luaL_loadstring.argtypes = [state_type, ctypes.c_char_p]
    lib.lua_pcallk.argtypes = [state_type, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_ssize_t, ctypes.c_void_p]
    lib.lua_tolstring.argtypes = [state_type, ctypes.c_int, ctypes.POINTER(ctypes.c_size_t)]
    lib.lua_tolstring.restype = ctypes.c_char_p
    lib.lua_pushboolean.argtypes = [state_type, ctypes.c_int]
    lib.lua_pushnil.argtypes = [state_type]
    lib.lua_pushinteger.argtypes = [state_type, ctypes.c_longlong]
    lib.lua_pushstring.argtypes = [state_type, ctypes.c_char_p]
    lib.lua_setglobal.argtypes = [state_type, ctypes.c_char_p]
    callback_type = ctypes.CFUNCTYPE(ctypes.c_int, state_type)
    lib.lua_pushcclosure.argtypes = [state_type, callback_type, ctypes.c_int]
    lib.lua_close.argtypes = [state_type]
    state = lib.luaL_newstate()
    if not state:
        raise RuntimeError("Lua allocation failed")
    callbacks = []
    temp_root = Path(tempfile.mkdtemp(prefix="nova-lua-", dir=Path.cwd())).resolve()
    try:
        lib.luaL_openlibs(state)
        if args.posix_shell or args.fixture_filesystem:
            @callback_type
            def execute(lua_state):
                command = lib.lua_tolstring(lua_state, 1, None)
                if command is None:
                    lib.lua_pushboolean(lua_state, 1)
                    return 1
                try:
                    text = command.decode("utf-8")
                    code = fixture_execute(text, temp_root) if args.fixture_filesystem else subprocess.run(
                        [str(args.posix_shell), "-c", text], check=False, timeout=60).returncode
                    if code == 0:
                        lib.lua_pushboolean(lua_state, 1)
                    else:
                        lib.lua_pushnil(lua_state)
                    lib.lua_pushstring(lua_state, b"exit")
                    lib.lua_pushinteger(lua_state, code)
                    return 3
                except Exception as error:
                    print(f"Lua test shell failed: {error}", file=sys.stderr)
                    lib.lua_pushnil(lua_state)
                    lib.lua_pushstring(lua_state, b"exit")
                    lib.lua_pushinteger(lua_state, 1)
                    return 3
            callbacks.append(execute)
            lib.lua_pushcclosure(state, execute, 0)
            lib.lua_setglobal(state, b"_test_execute")
            fixture_root = temp_root.as_posix()
            bootstrap = ('os.execute = _test_execute; local n=0; os.tmpname=function() n=n+1; return "' + fixture_root + '/tmp-"..n end').encode("utf-8")
            if args.fixture_filesystem:
                bootstrap += b'; local open=io.open; io.open=function(p,m) m=m or "r"; if not m:find("b",1,true) then m=m.."b" end; return open(p,m) end'
            status = lib.luaL_loadstring(state, bootstrap) or lib.lua_pcallk(state, 0, 0, 0, 0, None)
            if status:
                raise RuntimeError(lib.lua_tolstring(state, -1, None).decode("utf-8", "replace"))
        status = lib.luaL_loadfilex(state, str(args.script).replace(chr(92), "/").encode("utf-8"), None)
        if status == 0:
            status = lib.lua_pcallk(state, 0, 0, 0, 0, None)
        if status:
            message = lib.lua_tolstring(state, -1, None)
            print(message.decode("utf-8", "replace") if message else f"Lua status {status}", file=sys.stderr)
            return 1
        return 0
    finally:
        lib.lua_close(state)
        if temp_root.parent == Path.cwd().resolve() and temp_root.name.startswith("nova-lua-"):
            shutil.rmtree(temp_root)


if __name__ == "__main__":
    sys.exit(main())
