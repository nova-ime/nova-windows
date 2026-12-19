-- Run from repository root: lua scripts/test-navigation.lua (Lua 5.3+).
package.path = "nova-schema/lua/?.lua;" .. package.path
log = { error = function() end, warning = function() end }
rime_api = { get_user_data_dir = function() return "nova-schema" end, get_shared_data_dir = function() return "." end }
local tree = require("nova_tree_keys")
local qp = require("nova_quanpin")
local navigation = require("nova_navigation")
local sentences = require("nova_sentences")
local learn = require("nova_learn")
local migrate = learn.migrate
learn.migrate = function() return false end
local checks = 0
local function eq(actual, expected, label)
    checks = checks + 1
    assert(actual == expected, (label or "value") .. ": expected " .. tostring(expected) .. ", got " .. tostring(actual))
end
local function notifier()
    local n = { callbacks = {} }
    function n:connect(fn)
        local i = #self.callbacks + 1
        self.callbacks[i] = fn
        return { disconnect = function() self.callbacks[i] = function() end end }
    end
    function n:emit(ctx) for _, fn in ipairs(self.callbacks) do fn(ctx) end end
    return n
end
local function session(input, options)
    local ctx = { input = input, properties = {}, options = options or {}, active = true, refreshes = 0,
        commit_notifier = notifier(), update_notifier = notifier() }
    function ctx:get_property(k) return self.properties[k] or "" end
    function ctx:set_property(k, v) self.properties[k] = v end
    function ctx:get_option(k) return self.options[k] == true end
    function ctx:is_composing() return self.active and self.input ~= "" end
    function ctx:refresh_non_confirmed_composition() self.refreshes = self.refreshes + 1 end
    function ctx:get_commit_text() return "" end
    ctx.seg = { _start = 0, _end = #input, selected_index = 0 }
    ctx.composition = { back = function() return ctx.seg end }
    local env = { engine = { context = ctx, schema = { schema_id = "nova",
        config = { get_bool = function(_, k) return k == "nova_tree/enabled" end } } } }
    tree.init(env)
    return ctx, env
end
local function block(ctx, flags, from, to)
    return flags .. "\t" .. from .. "\t" .. to .. "\t" .. ctx.input:sub(from + 1, to) .. "\ttext"
end
local function set_tree(ctx, lines)
    ctx:set_property("nova_tree", table.concat(lines, "\n"))
    ctx:set_property("nova_tree_input", ctx.input)
end
local function pieces(ctx)
    local state = assert(navigation.snapshot(ctx))
    local out, last = {}, 0
    for _, segment in ipairs(state.segments) do
        eq(state.raw:sub(last + 1, segment.from):match("^[' ]*$") ~= nil, true, "ranges only skip explicit separators")
        assert(segment.to > segment.from and segment.to <= #state.raw)
        out[#out + 1] = state.raw:sub(segment.from + 1, segment.to)
        last = segment.to
    end
    eq(state.raw:sub(last + 1):match("^[' ]*$") ~= nil, true, "remaining raw only separators")
    return table.concat(out, "|")
end

-- These fixtures follow the UI LetterBreaks examples, rather than QP tokenizer units.
local c, env = session("nihcabc")
set_tree(c, { block(c, "0", 0, 4), block(c, "0t", 4, 7) })
eq(pieces(c), "ni|hc|abc", "ordinary candidate plus literal tail")
eq(navigation.snapshot(c).cursor, 7, "unfocused cursor")
eq(navigation.snapshot(c).focused, false, "unfocused")
local semicolon = session("a;b;")
set_tree(semicolon, { block(semicolon, "0", 0, 4) })
eq(pieces(semicolon), "a;|b;", "semicolon layout syllables")
local e = session("abcdef")
set_tree(e, { block(e, "0e", 0, 6) })
eq(pieces(e), "abcdef", "English stays whole")
local a = session("niABhc`xyde")
set_tree(a, { block(a, "0", 0, #a.input) })
eq(pieces(a), "niAB|hc`xy|de", "auxiliary letters attach")
local j = session("nVhVq")
set_tree(j, { block(j, "0", 0, 4) })
eq(pieces(j), "nV|hV|q", "abbreviation and pending tail")
local sep = session("ni'hc")
set_tree(sep, { block(sep, "0", 0, 5) })
eq(pieces(sep), "ni|hc", "explicit separator separates navigation ranges")
local words = session("wo'ni")
set_tree(words, { block(words, "0", 0, #words.input) })
eq(pieces(words), "wo|ni", "visible explicit word separator")
eq(navigation.snapshot(words).segments[2].from, 3, "second word preserves raw offset")
assert(navigation.move(words, 3, true))
eq(words:get_property("nova_cursor"), "3", "before second explicit word")
local leading = session(" 'wo ni '")
set_tree(leading, { block(leading, "0", 0, #leading.input) })
eq(pieces(leading), "wo|ni", "leading and trailing separators excluded")
eq(navigation.snapshot(leading).segments[1].from, 2, "leading separator offset")
eq(navigation.move(leading, 0, true), false, "before cannot target a separator")
assert(navigation.move(leading, 2, true))
c:set_property("nova_tree_input", "stale")
eq(pieces(c), "nihcabc", "stale tree ignored")
set_tree(c, { block(c, "0", 0, 2), block(c, "0", 2, 4), block(c, "0t", 4, 7) })

local function upvalue(fn, wanted)
    for i = 1, 100 do
        local name, value = debug.getupvalue(fn, i)
        if not name then break end
        if name == wanted then return value end
    end
    error("missing upvalue " .. wanted)
end
local focused_index = upvalue(sentences._build_tree, "focused_index")
local function focus(ctx)
    return focused_index({ engine = { context = ctx } }, { { first = 1, last = 1 }, { first = 2, last = 2 } },
        { 0, 2 }, { "ni", "hc" }, { _start = 0 })
end
c:set_property("nova_alt_page", "old")
c:set_property("nova_cycle", "old")
c:set_property("nova_focus_next", "old")
c:set_property("nova_list", c.input)
assert(navigation.move(c, 2, true))
eq(c.refreshes, 1, "single refresh")
eq(c:get_property("nova_cursor"), "2", "raw before target")
eq(c:get_property("nova_jump_before"), "nihcabc|2", "before stamp")
c.update_notifier:emit(c)
eq(c:get_property("nova_jump_before"), "nihcabc|2", "refresh preserves exact affinity")
eq(focus(c), 2, "before focuses right target")
local _, _, whole = focus(c)
eq(whole, false, "before is not whole-block selection")
for _, k in ipairs({ "nova_alt_page", "nova_cycle", "nova_focus_next", "nova_list" }) do eq(c:get_property(k), "", k .. " cleared") end
assert(navigation.move(c, 2, false))
eq(focus(c), 1, "ordinary after focuses left")
eq(c:get_property("nova_jump_before"), "", "ordinary move clears before")
assert(navigation.move(c, 0, true))
eq(focus(c), 1, "before first block")
assert(navigation.move(c, 7, false))
eq(navigation.snapshot(c).focused, true, "explicit end remains focused")

local before_refreshes = c.refreshes
for _, position in ipairs({ -1, 8, 1.5, math.huge, -math.huge, 0/0, "2", false, {} }) do
    eq(navigation.move(c, position, false), false, "reject invalid position")
end
eq(navigation.move(c, 1, true), false, "before cannot be inside syllable")
eq(navigation.move(c, 7, true), false, "before cannot target end")
eq(navigation.move(c, 2, "yes"), false, "reject nonboolean affinity")
eq(c.refreshes, before_refreshes, "rejections do not refresh")
assert(navigation.move(c, 2, true))
tree.set_cursor(c, 3, true)
eq(c:get_property("nova_jump_before"), "", "host movement clears affinity")
assert(navigation.move(c, 2, true))
tree.replace_input(c, 0, 1, "m")
eq(c:get_property("nova_jump_before"), "", "edit clears affinity")
c.input = "nihcabc"
set_tree(c, { block(c, "0", 0, 2), block(c, "0", 2, 4), block(c, "0t", 4, 7) })
assert(navigation.move(c, 2, true))
c.input = "nihcabcd"
c.update_notifier:emit(c)
eq(c:get_property("nova_jump_before"), "", "external input change clears affinity")
c.input = "nihcabc"
set_tree(c, { block(c, "0", 0, 2), block(c, "0", 2, 4), block(c, "0t", 4, 7) })
assert(navigation.move(c, 2, true))
c:set_property("nova_cursor", "3")
c.update_notifier:emit(c)
eq(c:get_property("nova_jump_before"), "", "external cursor change clears affinity")
c:set_property("nova_cursor", "")
assert(navigation.move(c, 2, true))
c.input = ""
c.update_notifier:emit(c)
eq(c:get_property("nova_jump_before"), "", "clear lifecycle")
c.input = "nihcabc"
c:set_property("nova_cursor", "")

-- An actual QP env is registered at init; fixture units only avoid probabilistic segmentation.
local q, qtree = session("uihc", { quanpin = true })
local qenv = { engine = qtree.engine }
qp.init(qenv)
-- librime-lua wrappers share properties but have no __eq or stable identity.
local alias = setmetatable({}, { __index = q })
eq(rawequal(alias, q), false, "distinct Context wrapper identities")
eq(alias == q, false, "Context wrappers have no equality")
qenv.layout, qenv.code = "quanpin", q.input
qenv.units = { { raw = "shi", code = "ui", kind = "s" }, { raw = "hao", code = "hc", kind = "s" } }
set_tree(q, { block(q, "0", 0, 4) })
eq(pieces(q), "shi|hao", "code break maps to raw")
eq(navigation.snapshot(alias).raw, "shihao", "registry resolves a distinct Context wrapper")
assert(navigation.move(alias, 2, false))
eq(navigation.snapshot(q).cursor, 2, "distinct wrapper uses original QP env")
local outsider = setmetatable({ properties = {} }, { __index = q })
eq(navigation.snapshot(outsider), nil, "different Context never shares env")
assert(navigation.move(q, 1, false))
eq(q:get_property("nova_cursor"), "1", "existing code_cursor conversion")
eq(q:get_property("nova_qp_caret"), "1:1", "exact raw caret retained")
eq(navigation.snapshot(q).cursor, 1, "exact raw snapshot")
assert(navigation.move(q, 2, false))
eq(q:get_property("nova_cursor"), "1", "two raw positions share internal caret")
eq(navigation.snapshot(q).cursor, 2, "snapshot does not approximate shared caret")
assert(navigation.move(q, 3, true))
eq(q:get_property("nova_jump_before"), "uihc|2", "QP affinity uses internal code position")
local qi = focused_index(qtree, { { first = 1, last = 1 }, { first = 2, last = 2 } }, { 0, 2 }, { "ui", "hc" }, q.seg)
eq(qi, 2, "QP before target focus")
assert(qp.navigation_move(q, 4))
eq(q:get_property("nova_jump_before"), "", "QP setter clears affinity")
q:set_property("nova_qp_caret", "1:2")
eq(navigation.snapshot(q).cursor, 3, "stale exact caret falls back through raw_cursor_of")
local state = assert(qp.navigation_snapshot(q))
state.map[1], state.raw = 999, "mutated"
eq(qp.navigation_snapshot(q).map[1], 0, "read helper does not expose units/map")
qenv.passthrough = true
eq(navigation.snapshot(q), nil, "passthrough refused")
qenv.passthrough = false
qenv.code = "stale"
eq(navigation.snapshot(q), nil, "stale QP env refused")
qenv.code = q.input
qp.fini(qenv)
eq(navigation.snapshot(q), nil, "destroyed converter refused")

local sessions = require("nova_navigation_session")
local life, life_tree = session("nihc")
local converter = { engine = life_tree.engine }
local token = sessions.attach(life, "quanpin", converter)
eq(token, sessions.canonical_session(life), "shared token")
sessions.release(life, "quanpin", converter)
eq(sessions.canonical_session(life), token, "one owner release preserves session")
tree.fini(life_tree)
eq(sessions.canonical_session(life), nil, "last owner release removes session")
eq(life:get_property("nova_navigation_session"), "", "last owner clears property")
local new_env = { engine = life_tree.engine }
local new_token = sessions.attach(life, "quanpin", new_env)
eq(new_token ~= token, true, "new lifecycle uses a new token")
sessions.release(life, "quanpin", converter)
eq(sessions.lookup(life, "quanpin"), new_env, "old release cannot erase new owner")
sessions.release(life, "quanpin", new_env)
local dead = { properties = {}, get_property = life.get_property, set_property = life.set_property }
do
    local discarded = {}
    sessions.attach(dead, "test", discarded)
end
collectgarbage("collect")
eq(sessions.canonical_session(dead), nil, "weak slots do not retain discarded envs")

local invalid = {
    function(x) x.options.ascii_mode = true end,
    function(x) x.properties.nova_layout_type = "table" end,
    function(x) x.active = false end,
    function(x) x.seg._start = 1 end,
    function(x) x.seg = nil end,
    function(x) x.input = "ni你好" end,
    function(x) x.input = "" end,
    function(x) x.properties.nova_cursor = "1.2" end,
    function(x) x.properties.nova_cursor = "bad" end,
    function(x) x.properties.nova_cursor = "99" end,
    function(x) x.properties.nova_qp_raw = "stale" end,
}
for _, change in ipairs(invalid) do
    local x = session("nihc")
    change(x)
    eq(navigation.snapshot(x), nil, "inactive snapshot")
    eq(navigation.move(x, 0, false), false, "inactive move")
    eq(x.refreshes, 0, "inactive no refresh")
end
local disabled, denv = session("nihc")
denv.enabled = false
eq(navigation.snapshot(disabled), nil, "tree disabled")
denv.enabled = true
denv.engine.schema.schema_id = "other"
eq(navigation.snapshot(disabled), nil, "foreign schema")
tree.fini(env)
eq(navigation.snapshot(c), nil, "destroyed tree refused")

learn.migrate = migrate
print("navigation tests passed: " .. checks .. " assertions")
