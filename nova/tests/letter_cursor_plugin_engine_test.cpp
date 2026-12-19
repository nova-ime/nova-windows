// Real installed Rime/Lua/plugin acceptance; run run_letter_cursor_plugin_engine.py.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <rime_api.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;
static int checks = 0;
static int generation = 0;
static fs::path user_dir, shared_dir;
static std::string plugin_dir;
static void require(bool ok, const std::string& message) {
  ++checks;
  if (!ok) throw std::runtime_error(message);
}
static std::string property(RimeApi* api, RimeSessionId session, const char* name) {
  char value[32768] = {};
  api->get_property(session, name, value, sizeof(value));
  require(value[sizeof(value) - 1] == 0, std::string(name) + " truncated");
  return value;
}
static std::string input(RimeApi* api, RimeSessionId session) {
  const char* value = api->get_input(session);
  require(value != nullptr, "get_input returned null");
  return value;
}
static std::vector<std::string> split(const std::string& text, char delimiter) {
  std::vector<std::string> result;
  std::istringstream stream(text);
  std::string part;
  while (std::getline(stream, part, delimiter)) result.push_back(part);
  return result;
}
static std::string commit(RimeApi* api, RimeSessionId session) {
  RIME_STRUCT(RimeCommit, value);
  const bool present = !!api->get_commit(session, &value);
  const std::string result = present && value.text ? value.text : "";
  if (present) api->free_commit(&value);
  return result;
}
static std::string candidates(RimeApi* api, RimeSessionId session) {
  // Translations, tree construction and on_filter capture publication are lazy.
  RIME_STRUCT(RimeContext, context);
  require(!!api->get_context(session, &context), "get_context failed");
  const std::string top = context.menu.num_candidates > 0 && context.menu.candidates[0].text ?
      context.menu.candidates[0].text : "";
  api->free_context(&context);
  require(!top.empty(), "no candidates; inspect isolated Rime logs");
  require(property(api, session, "test_errors").empty(), "Lua error: " + property(api, session, "test_errors"));
  require(property(api, session, "test_plugin_disabled").empty(), "hook disabled after Lua error");
  return top;
}
struct Nav {
  std::string raw;
  size_t cursor = 0;
  bool focused = false;
  std::vector<std::pair<size_t, size_t>> segments;
};
static Nav navigation(RimeApi* api, RimeSessionId session) {
  const auto fields = split(property(api, session, "test_navigation"), '\t');
  require(fields.size() == 4, "navigation snapshot missing: " + property(api, session, "test_navigation"));
  Nav nav;
  nav.raw = fields[0];
  nav.cursor = std::stoul(fields[1]);
  nav.focused = fields[2] == "1";
  for (const auto& range : split(fields[3], ',')) {
    const auto ends = split(range, ':');
    require(ends.size() == 2, "malformed navigation segment");
    nav.segments.emplace_back(std::stoul(ends[0]), std::stoul(ends[1]));
  }
  require(!nav.segments.empty(), "navigation has no segments");
  return nav;
}
static void reload(RimeApi* api, RimeSessionId session, const std::string& mode,
                   const std::string& modifier, bool enabled = true,
                   const std::string& scope = "matched", bool hook = false) {
  std::ofstream settings(user_dir / "plugin_settings/keymap-letter-cursor.tsv", std::ios::binary);
  settings << "mode\t" << mode << "\nmodifier\t" << modifier << "\nscope\t" << scope
           << "\nhook\t" << (hook ? "on" : "off") << '\n';
  settings.close();
  require(!settings.fail(), "cannot write isolated plugin settings");
  api->set_property(session, "nova_hooks", enabled ? plugin_dir.c_str() : "");
  api->set_property(session, "nova_plugins_gen", std::to_string(++generation).c_str());
  if (!input(api, session).empty()) {
    require(!!api->process_key(session, 0xffd1, 0), "F20 refresh rejected");
    candidates(api, session);
    require(property(api, session, "test_plugin_count") == (enabled ? "1" : "0"), "hot reload plugin count mismatch");
    if (enabled)
      require(property(api, session, "test_settings") == mode + "," + modifier + "," + scope,
              "settings not reloaded: " + property(api, session, "test_settings"));
  }
}
static void layout(RimeApi* api, RimeSessionId session, const std::string& id) {
  api->clear_composition(session);
  for (const char* name : {"flypy", "mspy", "sogou", "ascii_mode", "english", "sp_abbrev", "quanpin_partial"})
    api->set_option(session, name, False);
  api->set_option(session, "zrm", id == "zrm");
  api->set_option(session, "quanpin", id == "quanpin");
  api->set_property(session, "nova_layout", id.c_str());
  api->set_property(session, "nova_layout_type", "shuangpin");
  const std::string dir = id == "quanpin" ? "" : (shared_dir / "plugins" / id).generic_u8string() + "/";
  api->set_property(session, "nova_layout_dir", dir.c_str());
}
static std::string compose(RimeApi* api, RimeSessionId session, const std::string& raw) {
  api->clear_composition(session);
  require(commit(api, session).empty(), "previous commit was not drained");
  for (unsigned char key : raw)
    require(!!api->process_key(session, key, 0), "input key rejected: " + raw);
  const std::string top = candidates(api, session);
  const auto nav = navigation(api, session);
  require(nav.raw == raw, "snapshot raw differs: " + nav.raw);
  require(!nav.focused && property(api, session, "nova_cursor").empty(), "fresh composition retained focus");
  require(property(api, session, "nova_jump_before").empty(), "fresh composition retained before marker");
  require(commit(api, session).empty(), "typing committed text");
  return top;
}
static void capture(RimeApi* api, RimeSessionId session, const std::string& mode,
                    unsigned modifier, unsigned scope = 0, bool hook = false) {
  const auto nav = navigation(api, session);
  unsigned mask = 0;
  const auto add = [&](char c) { if (c >= 'a' && c <= 'z') mask |= 1u << (c - 'a'); };
  if (mode == "any") for (char c : nav.raw) add(c);
  else for (const auto& segment : nav.segments) add(nav.raw.at(segment.first));
  const std::string expected = "v1," + std::to_string(modifier) + "," + std::to_string(scope) + "," +
      std::to_string(mask) + (hook ? ",1,0" : ",0,0");
  require(property(api, session, "nova_key_capture") == expected,
          "capture mismatch: " + property(api, session, "nova_key_capture") + " expected " + expected);
}
static std::string tree_text(RimeApi* api, RimeSessionId session) {
  std::string result;
  for (const auto& row : split(property(api, session, "nova_tree"), '\n')) {
    const auto fields = split(row, '\t');
    require(fields.size() >= 5, "invalid tree row");
    result += fields[4].substr(0, fields[4].find('\x1f'));
  }
  return result;
}
static void focused_tree(RimeApi* api, RimeSessionId session, bool before) {
  const size_t cursor = std::stoul(property(api, session, "nova_cursor"));
  bool found = false, target_is_text = false;
  for (const auto& row : split(property(api, session, "nova_tree"), '\n')) {
    const auto fields = split(row, '\t');
    require(fields.size() >= 5, "invalid focused tree row");
    const size_t from = std::stoul(fields[1]), to = std::stoul(fields[2]);
    const bool contains = before ? from <= cursor && cursor < to : from < cursor && cursor <= to;
    if (contains && fields[0].find('t') != std::string::npos) target_is_text = true;
    if (fields[0].find('f') != std::string::npos) {
      require(contains, "focus leaked to another tree block");
      require(!found, "multiple focused tree blocks");
      found = true;
    }
  }
  // Raw t tails have no candidates and deliberately do not acquire a false f flag.
  require(found || target_is_text, "target block did not receive focus");
}
static void jump(RimeApi* api, RimeSessionId session, char letter, unsigned modifier,
                 size_t raw_target, const std::string& mode, const std::string& top) {
  const std::string code = input(api, session), raw = property(api, session, "nova_qp_raw"),
      map = property(api, session, "nova_qp_map"), pins = property(api, session, "nova_pins"),
      sentence = tree_text(api, session);
  require(!!api->process_key(session, letter, static_cast<int>(modifier)), "plugin shortcut not handled");
  require(property(api, session, "test_key_result") == "1", "real hook processor did not accept shortcut");
  const std::string got_top = candidates(api, session);
  const auto nav = navigation(api, session);
  require(nav.focused && nav.cursor == raw_target, "raw target wrong: " + std::to_string(nav.cursor));
  require(input(api, session) == code && property(api, session, "nova_qp_raw") == raw &&
              property(api, session, "nova_qp_map") == map && property(api, session, "nova_pins") == pins,
          "navigation mutated input/raw/map/pins");
  require(got_top == top, "navigation changed top candidate: before=" + top + " after=" + got_top);
  require(tree_text(api, session) == sentence, "navigation changed sentence tree: before=" + sentence + " after=" + tree_text(api, session));
  require(api->get_caret_pos(session) == code.size(), "Rime insertion caret moved");
  const std::string cursor = property(api, session, "nova_cursor");
  require(property(api, session, "nova_jump_before") == (mode == "before" ? code + "|" + cursor : ""),
          "before focus marker stale or missing");
  if (!raw.empty())
    require(property(api, session, "nova_qp_caret") == std::to_string(raw_target) + ":" + cursor, "QP raw caret differs");
  focused_tree(api, session, mode == "before");
  require(commit(api, session).empty(), "navigation committed text");
  capture(api, session, mode, modifier);
}
static void pass_key(RimeApi* api, RimeSessionId session, char letter, unsigned modifier,
                     const std::string& processor_result) {
  const char* names[] = {"nova_cursor", "nova_qp_caret", "nova_tree", "nova_qp_raw", "nova_qp_map",
                         "nova_pins", "nova_jump_before", "nova_cycle", "nova_key_capture"};
  std::vector<std::string> saved;
  for (const char* name : names) saved.push_back(property(api, session, name));
  const std::string code = input(api, session), top = candidates(api, session);
  const bool accepted = !!api->process_key(session, letter, static_cast<int>(modifier));
  require(property(api, session, "test_key_result") == processor_result,
          "unexpected hook pass result: " + property(api, session, "test_key_result"));
  if (processor_result == "0") require(!accepted, "matched-only miss was consumed downstream");
  require(candidates(api, session) == top && input(api, session) == code, "pass-through changed composition");
  for (size_t i = 0; i < saved.size(); ++i)
    require(property(api, session, names[i]) == saved[i], std::string("pass-through changed ") + names[i]);
  require(commit(api, session).empty(), "pass-through committed text");
}
static void space(RimeApi* api, RimeSessionId session, const std::string& top) {
  require(!!api->process_key(session, ' ', 0), "Space rejected");
  require(commit(api, session) == top, "Space did not commit current complete sentence");
  require(input(api, session).empty() && property(api, session, "nova_cursor").empty() &&
              property(api, session, "nova_tree").empty() && property(api, session, "nova_jump_before").empty() &&
              property(api, session, "nova_key_capture").empty(), "Space left composition/capture state");
}
static std::vector<std::pair<std::string, std::string>> space_trace(RimeApi* api, RimeSessionId session) {
  std::vector<std::pair<std::string, std::string>> trace;
  for (int count=0; count<2 && !input(api,session).empty(); ++count) {
    require(!!api->process_key(session, ' ', 0), "Space rejected");
    const auto text=commit(api,session), remaining=input(api,session);
    trace.emplace_back(text,remaining);
    if (!remaining.empty()) candidates(api,session);
  }
  require(input(api,session).empty(), "Space sequence did not finish composition");
  require(property(api,session,"nova_key_capture").empty(), "Space sequence retained capture");
  return trace;
}
static void run_layout(RimeApi* api, const std::string& id) {
  const RimeSessionId session = api->create_session();
  require(session != 0, "create_session failed");
  try {
    require(!!api->select_schema(session, "nova"), "select_schema failed");
    api->set_property(session, "nova_user_lua_dir", user_dir.generic_u8string().c_str());
    layout(api, session, id);
    for (const char* mode : {"before", "after", "any"}) {
      reload(api, session, mode, "ctrl");
      compose(api, session, "nihcabc");
      const auto original_space=space_trace(api,session);
      std::string top = compose(api, session, "nihcabc");
      const auto nav = navigation(api, session);
      std::printf("OBS layout=%s raw=%s code=%s segments=%s capture=%s top=%s\n", id.c_str(), nav.raw.c_str(),
                  input(api, session).c_str(), property(api, session, "test_segments").c_str(),
                  property(api, session, "nova_key_capture").c_str(), top.c_str());
      if (id == "flypy")
        require(nav.segments == std::vector<std::pair<size_t, size_t>>{{0, 2}, {2, 4}, {4, 7}}, "flypy nihcabc must be ni|hc|abc");
      capture(api, session, mode, 4);
      pass_key(api, session, 'a', 12, "2");
      if (std::string(mode) != "any" && id != "quanpin") {
        pass_key(api, session, 'b', 4, "0");
        pass_key(api, session, 'c', 4, "0");
      }
      size_t target = 5;
      if (std::string(mode) != "any") {
        bool matched = false;
        for (const auto& segment : nav.segments) if (nav.raw.at(segment.first) == 'a') {
          target = std::string(mode) == "before" ? segment.first : segment.second;
          matched = true;
          break;
        }
        if (!matched) {
          pass_key(api, session, 'a', 4, "0");
          std::printf("PASS layout=%s mode=%s A=miss (live tree has no A initial)\n", id.c_str(), mode);
          for (const auto& segment : nav.segments) if (nav.raw.at(segment.first) == 'h') {
            target = std::string(mode) == "before" ? segment.first : segment.second;
            jump(api, session, 'h', 4, target, mode, top);
            break;
          }
        } else jump(api, session, 'a', 4, target, mode, top);
      } else jump(api, session, 'a', 4, target, mode, top);
      std::printf("PASS layout=%s mode=%s raw_target=%zu CtrlAlt12=pass input/top=preserved\n", id.c_str(), mode, target);
      require(space_trace(api,session)==original_space, "navigation changed upstream typo Space sequence");
      // A real repeated-word composition proves cycling uses current raw focus, not old env/session state.
      const std::string repeated = id == "quanpin" ? "kankan" : "kjkj";
      top = compose(api, session, repeated);
      const auto repeat_nav = navigation(api, session);
      require(repeat_nav.segments.size() == 2, "repeated word segmentation differs");
      const size_t first = std::string(mode) == "before" ? 0 : std::string(mode) == "any" ? 1 : repeat_nav.segments[0].second;
      const size_t second = std::string(mode) == "before" ? repeat_nav.segments[1].first :
          std::string(mode) == "any" ? repeat_nav.segments[1].first + 1 : repeat_nav.segments[1].second;
      for (size_t at : {first, second, first}) jump(api, session, 'k', 4, at, mode, top);
      std::printf("PASS layout=%s mode=%s cycle=%zu,%zu,%zu word/focus/snapshot=preserved\n", id.c_str(), mode, first, second, first);
      space(api, session, top);
    }
    reload(api, session, "before", "alt");
    std::string top = compose(api, session, id == "quanpin" ? "nihao" : id == "zrm" ? "nihk" : "nihc");
    jump(api, session, 'h', 8, 2, "before", top);
    pass_key(api, session, 'n', 12, "2");
    reload(api, session, "after", "ctrl");
    capture(api, session, "after", 4);
    jump(api, session, 'n', 4, 2, "after", top);
    reload(api, session, "after", "ctrl", false);
    require(property(api, session, "nova_key_capture").empty(), "plugin disable retained capture");
    pass_key(api, session, 'h', 4, "2");
    reload(api, session, "before", "ctrl");
    capture(api, session, "before", 4);
    jump(api, session, 'n', 4, 0, "before", top);
    reload(api, session, "before", "off");
    require(property(api, session, "nova_key_capture").empty(), "modifier off retained capture");
    pass_key(api, session, 'h', 4, "2");
    reload(api, session, "before", "alt", true, "all");
    capture(api, session, "before", 8, 1);
    reload(api, session, "before", "alt", true, "all", true);
    capture(api, session, "before", 8, 1, true);
    reload(api, session, "before", "off", true, "all", true);
    require(property(api, session, "nova_key_capture").empty(), "modifier off retained capture");
    reload(api, session, "before", "alt", false, "all", true);
    require(property(api, session, "nova_key_capture").empty(), "plugin disable retained capture");
    reload(api, session, "before", "alt", true, "all", true);
    capture(api, session, "before", 8, 1, true);
    std::printf("PASS layout=%s hook off=>0 on=>1 modifier-off/disable=clear\n", id.c_str());
    pass_key(api, session, 'x', 8, "1");
    reload(api, session, "before", "alt");
    jump(api, session, 'n', 8, 0, "before", top);
    space(api, session, top);
    std::printf("PASS layout=%s Alt8/reload/disable/reenable/off/capture/Space\n", id.c_str());
  } catch (...) {
    std::fprintf(stderr, "STATE layout=%s input=%s raw=%s caret=%s cursor=%s capture=%s\nnav=%s\ntree=%s\nerrors=%s\n",
                 id.c_str(), input(api, session).c_str(), property(api, session, "nova_qp_raw").c_str(),
                 property(api, session, "nova_qp_caret").c_str(), property(api, session, "nova_cursor").c_str(),
                 property(api, session, "nova_key_capture").c_str(), property(api, session, "test_navigation").c_str(),
                 property(api, session, "nova_tree").c_str(), property(api, session, "test_errors").c_str());
    api->destroy_session(session);
    throw;
  }
  api->destroy_session(session);
}
int main(int argc, char** argv) {
  HMODULE dll = nullptr;
  RimeApi* api = nullptr;
  bool initialized = false;
  int result = 1;
  try {
    require(argc == 5, "usage: test isolated-shared isolated-user runtime-dir plugin-dir");
    shared_dir = fs::absolute(fs::u8path(argv[1]));
    user_dir = fs::absolute(fs::u8path(argv[2]));
    const fs::path binary = fs::absolute(fs::u8path(argv[3])) / "rime.dll";
    plugin_dir = fs::absolute(fs::u8path(argv[4])).generic_u8string() + "/";
    require(fs::is_regular_file(user_dir / "rime.lua") && fs::is_regular_file(user_dir / "lua/nova_navigation.lua"), "isolated current Lua missing");
    require(fs::is_regular_file(shared_dir / "build/nova.schema.yaml"), "isolated compiled schema missing");
    require(fs::is_regular_file(binary), "real installed rime.dll missing");
    dll = LoadLibraryExW(binary.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    require(dll != nullptr, "LoadLibrary rime.dll failed: " + std::to_string(GetLastError()));
    const FARPROC symbol = GetProcAddress(dll, "rime_get_api");
    require(symbol != nullptr, "rime_get_api missing");
    RimeApi* (*get_api)() = nullptr;
    static_assert(sizeof(get_api) == sizeof(symbol), "function pointer size");
    std::memcpy(&get_api, &symbol, sizeof(get_api));
    api = get_api();
    require(RIME_API_AVAILABLE(api, get_caret_pos) && RIME_API_AVAILABLE(api, find_module), "Rime API too old");
    const std::string shared = shared_dir.generic_u8string(), user = user_dir.generic_u8string(),
        prebuilt = (shared_dir / "build").generic_u8string(), staging = (user_dir / "build").generic_u8string();
    const char* modules[] = {"default", "lua", "octagram", "nova_lm", nullptr};
    RIME_STRUCT(RimeTraits, traits);
    traits.shared_data_dir = shared.c_str();
    traits.user_data_dir = user.c_str();
    traits.prebuilt_data_dir = prebuilt.c_str();
    traits.staging_dir = staging.c_str();
    traits.log_dir = user.c_str();
    traits.app_name = "rime.nova-letter-cursor-plugin-test";
    traits.distribution_name = "Nova plugin real-engine acceptance";
    traits.distribution_code_name = "nova-letter-cursor-plugin-test";
    traits.distribution_version = "1";
    traits.modules = modules;
    api->setup(&traits);
    for (const char* name : {"lua", "octagram", "nova_lm"})
      require(api->find_module(name) != nullptr, std::string("missing module: ") + name);
    api->initialize(nullptr);
    initialized = true;
    // Prebuilt data is ready. Do not deploy or rewrite installed shared files.
    const RimeSessionId warmup = api->create_session();
    require(warmup != 0 && !!api->select_schema(warmup, "nova"), "warmup session failed");
    layout(api, warmup, "zrm");
    for (char c : std::string("nihk")) api->process_key(warmup, c, 0);
    candidates(api, warmup);
    for (int attempt = 0; attempt < 300 && property(api, warmup, "nova_lm_ready") != "1"; ++attempt) {
      Sleep(100);
      api->process_key(warmup, 0xffd1, 0);
      candidates(api, warmup);
    }
    require(property(api, warmup, "nova_lm_ready") == "1", "real GPT-2 model did not become ready in 30 seconds");
    std::printf("PASS real installed GPT-2 model nova_lm_ready=1; dictionary/prism loaded read-only\n");
    api->destroy_session(warmup);
    int failures = 0;
    for (const char* id : {"zrm", "flypy", "quanpin"}) {
      try { run_layout(api, id); }
      catch (const std::exception& error) { ++failures; std::fprintf(stderr, "FAIL layout=%s: %s\n", id, error.what()); }
    }
    std::printf("%d checks, %d failures (real installed DLL, isolated current Lua/plugin chain)\n", checks, failures);
    result = failures ? 1 : 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "FAIL after %d checks: %s\n", checks, error.what());
  }
  if (initialized) api->finalize();
  if (dll) FreeLibrary(dll);
  return result;
}
