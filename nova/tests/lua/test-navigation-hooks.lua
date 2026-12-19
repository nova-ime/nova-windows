-- Run from nova-macos root with Lua 5.3+.
package.path = "nova-schema/lua/?.lua;" .. package.path
local root = os.tmpname()
os.remove(root)
assert(os.execute('mkdir -p "' .. root .. '/user"'))
local function write(path, text)
    local f = assert(io.open(path, "wb")); f:write(text); f:close()
end
rime_api = { get_shared_data_dir = function() return "nova-schema" end,
    get_user_data_dir = function() return root .. "/user" end }
local moves, checks = {}, 0
log = { error = function() end }
package.loaded.nova_navigation = {
    snapshot = function(ctx)
        if ctx.input == "" or ctx:get_option("ascii_mode") then return nil end
        return { input = ctx.input, raw = ctx.input, cursor = 0, focused = false,
            segments = { {from = 0, to = #ctx.input} } }
    end,
    move = function(ctx, position, before)
        assert(debug.gethook() == nil, "navigation must execute after sandbox debug hook is restored")
        moves[#moves + 1] = {ctx, position, before}
        return not ctx.reject_move
    end,
}
local hooks = require("nova_hooks")
local function check(value, label) checks = checks + 1; assert(value, label) end
local serial = 0
local function notifier()
    local callbacks = {}
    return {connect=function(_, fn)
        callbacks[#callbacks+1]=fn
        return {disconnect=function() end}
    end, emit=function(_, ctx) for _, fn in ipairs(callbacks) do fn(ctx) end end}
end
local function session(body)
    serial = serial + 1
    local dir = root .. "/plugin" .. serial
    assert(os.execute('mkdir -p "' .. dir .. '"'))
    write(dir .. "/manifest.yaml", "id: plugin" .. serial .. "\ntype: hook\n")
    write(dir .. "/hook.lua", body)
    local ctx = { input = "nihcabc", props = {nova_hooks = dir, nova_plugins_gen = tostring(serial)},
        update_notifier=notifier(), commit_notifier=notifier() }
    function ctx:get_commit_text() return "" end
    function ctx:get_property(k) return self.props[k] or "" end
    function ctx:set_property(k, v) self.props[k] = v end
    function ctx:get_option(k) return self.ascii == true end
    local env = {engine = {context = ctx}}
    hooks.processor.init(env)
    return ctx, env
end
local key = {keycode = 97, modifier = 4, release = function() return false end}
local ctx, env = session([[return {on_key = function(key, ctx)
    assert(nova.navigation(ctx).raw == ctx.input)
    assert(nova.navigation({}) == nil)
    assert(not nova.move_cursor({}, 0, true))
    assert(not nova.move_cursor(ctx, -1, true))
    assert(not nova.move_cursor(ctx, 1.5, true))
    assert(not nova.move_cursor(ctx, 1, true))
    assert(nova.move_cursor(ctx, 0, true))
    assert(not nova.move_cursor(ctx, 0, true))
    return nil
end}]])
check(hooks.processor.func(key, env) == 1, "queued navigation forces accepted even when plugin returns nil")
check(#moves == 1 and moves[1][1] == ctx and moves[1][2] == 0, "exact context and target")
local failed, failed_env = session([[return {on_key = function(key, ctx)
    assert(nova.move_cursor(ctx, 0, true)); error("reject request")
end}]])
check(hooks.processor.func(key, failed_env) == 2 and #moves == 1, "failed callback discards navigation")
local rejected, rejected_env = session([[return {on_key = function(key, ctx)
    assert(nova.move_cursor(ctx, 0, true))
    return true
end}]])
rejected.reject_move = true
local result = hooks.processor.func(key, rejected_env)
check(#moves == 2 and moves[2][1] == rejected, "queued move attempted once")
check(result == 0, "failed move must override true with kRejected, got " .. tostring(result))
local stale, stale_env = session([[return {on_key = function(key, ctx)
    assert(nova.move_cursor(ctx, 0, true))
    assert(nova.commit_text("x"))
    return 1
end}]])
function stale_env.engine:commit_text() stale.input = "changed" end
check(hooks.processor.func(key, stale_env) == 0 and #moves == 2, "stale request rejects without moving")
local capture, capture_env = session([[return {on_key = function(key, ctx)
    assert(not nova.capture_keys(ctx, {modifier=12,scope=0,mask=1}))
    assert(not nova.capture_keys(ctx, {modifier=4,scope=0,mask=67108864}))
    assert(nova.capture_keys(ctx, {modifier=4,scope=0,mask=129,hook=false}))
    return 1
end}]])
check(hooks.processor.func(key, capture_env) == 1, "capture callback")
check(capture.props.nova_key_capture == "v1,4,0,129,0,0", "capture protocol")
capture.input = "changed"
capture.update_notifier:emit(capture)
check(capture.props.nova_key_capture == "", "input update revokes capture immediately")
capture.input = "nihcabc"
hooks.processor.func(key, capture_env)
capture.commit_notifier:emit(capture)
check(capture.props.nova_key_capture == "", "commit revokes capture before next key")
capture.input = "nihcabc"
hooks.processor.func(key, capture_env)
capture.ascii = true
hooks.sync(capture)
check(capture.props.nova_key_capture == "", "ascii mode revokes capture")
capture.ascii = false
hooks.processor.func(key, capture_env)
capture.props.nova_hooks = ""
hooks.sync(capture)
check(capture.props.nova_key_capture == "", "plugin unload revokes capture")
local broken, broken_env = session([[return {on_key=function(key, ctx)
    nova.capture_keys(ctx,{modifier=8,scope=1,mask=1,hook=true})
    error("disable plugin")
end}]])
hooks.processor.func(key, broken_env)
check(broken.props.nova_key_capture == "", "plugin failure revokes capture")
os.execute('rm -rf "' .. root .. '"')
print("PASS " .. checks .. " navigation hook transaction checks")
