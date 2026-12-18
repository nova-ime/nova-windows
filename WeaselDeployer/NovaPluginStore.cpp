#include "stdafx.h"
#include "NovaPluginStore.h"
#include <NovaDictImport.h>
#include <NovaOptions.h>
#define NOVA_THEME_REGISTRY_ONLY
#include <NovaTheme.h>
#include <NovaThemeChange.h>
#include <WeaselUtility.h>
#include <algorithm>
#include <vector>

namespace fs = std::filesystem;
namespace np = nova_plugins;

namespace nova_store {

fs::path builtin_dir() {
  return WeaselSharedDataPath() / L"plugins";
}

fs::path user_dir() {
  return WeaselUserDataPath() / L"plugins";
}

std::vector<np::Plugin> scan() {
  return np::scan(builtin_dir(), user_dir());
}

std::vector<np::Plugin> usable(const std::vector<np::Plugin>& all,
                               const std::string& type) {
  std::vector<np::Plugin> out;
  for (const auto& p : all)
    if (p.type == type && p.usable())
      out.push_back(p);
  return out;
}

const np::Plugin* find(const std::vector<np::Plugin>& all,
                       const std::string& id,
                       const std::string& type) {
  for (const auto& p : all)
    if (p.type == type && p.usable() && p.id == id)
      return &p;
  return nullptr;
}

static std::map<std::string, bool> choices_map() {
  std::map<std::string, bool> out;
  for (const auto& kv : nova::plugin_choices())
    out[wtou8(kv.first)] = kv.second;
  return out;
}

bool is_enabled(const np::Plugin& p) {
  return np::is_enabled(choices_map(), p.id, p.builtin, p.type);
}

// Retire just this plugin. A regular theme with the same ID takes precedence,
// and an unrelated automatic slot must survive the switch.
static void forget_theme(const np::Plugin& p) {
  const auto id = u8tow(p.id);
  const auto resolved = nova_theme::path_of(id);
  if (resolved.empty() ||
      nova_theme::paths_equal(resolved.native(),
                              (p.dir / L"theme.yaml").native())) {
    if (nova_theme::light_id() == id)
      nova_theme::set_light_id(L"light");
    if (nova_theme::dark_id() == id)
      nova_theme::set_dark_id(L"dark");
    if (nova_theme::selection() == id)
      nova_theme::set_selection(nova_theme::kAuto);
  }
  nova_theme::clear_plugin_theme_path(id);
}

static void sync_theme_plugin_path(const np::Plugin& p, bool on) {
  if (p.type != "theme")
    return;
  const std::wstring wid = u8tow(p.id);
  if (on && p.usable()) {
    std::error_code ec;
    const fs::path yaml = p.dir / L"theme.yaml";
    if (fs::is_regular_file(yaml, ec)) {
      nova_theme::set_plugin_theme_path(wid, yaml.wstring());
      return;
    }
  }
  forget_theme(p);
}

static void plugin_changed(const np::Plugin& p) {
  nova::bump_plugins_gen();
  if (p.type == "theme")
    nova_theme::notify_change();
}

bool set_enabled(const np::Plugin& p,
                 bool on,
                 const std::vector<np::Plugin>& all,
                 const std::string& building_aux) {
  if (!p.usable())
    return false;
  if (!on && p.type != "theme" && in_use(p, all, building_aux))
    return false;
  if (on && p.type == "model") {
    const auto map = choices_map();
    for (const auto& other : all) {
      if (other.type == "model" && other.model_role == p.model_role &&
          other.id != p.id &&
          np::is_enabled(map, other.id, other.builtin, other.type)) {
        nova::set_plugin_enabled(u8tow(other.id), false);
      }
    }
  }
  nova::set_plugin_enabled(u8tow(p.id), on);
  if (p.type == "theme" && is_enabled(p) != on)
    return false;
  sync_theme_plugin_path(p, on);
  plugin_changed(p);
  return true;
}

std::vector<np::Plugin> choices(const std::vector<np::Plugin>& all,
                                const std::string& type,
                                const std::string& current) {
  const auto map = choices_map();
  std::vector<np::Plugin> out;
  for (const auto& p : usable(all, type))
    if (np::is_enabled(map, p.id, p.builtin, p.type) || p.id == current)
      out.push_back(p);
  return out;
}

std::string current_layout(const std::vector<np::Plugin>& all) {
  const std::string id = wtou8(nova::layout());
  if (id == "zrm" || id == "quanpin" || find(all, id, "shuangpin") ||
      find(all, id, "table"))
    return id;
  return "zrm";
}

std::string current_aux(const std::vector<np::Plugin>& all) {
  const std::string id = wtou8(nova::aux());
  if (find(all, id, "aux"))
    return id;
  return wtou8(std::wstring(nova::kNativeAux));
}

bool in_use(const np::Plugin& p,
            const std::vector<np::Plugin>& all,
            const std::string& building_aux) {
  if (!p.usable())
    return false;
  if (p.type == "shuangpin" || p.type == "table")
    return current_layout(all) == p.id;
  if (p.type == "aux")
    return current_aux(all) == p.id || building_aux == p.id;
  if (p.type == "theme")
    return nova_theme::current_id() == u8tow(p.id) && is_enabled(p) &&
           nova_theme::paths_equal(nova_theme::current_path().native(),
                                   (p.dir / L"theme.yaml").native());
  return false;
}

// MARK: - 导入

namespace {

// 跑一个命令行，收集标准输出。返回退出码，起不来时返回 -1。
int run(const std::wstring& exe,
        const std::wstring& args,
        std::string* out,
        size_t limit = 4 * 1024 * 1024) {
  SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, TRUE};
  HANDLE read_end = NULL, write_end = NULL;
  if (!CreatePipe(&read_end, &write_end, &sa, 0))
    return -1;
  SetHandleInformation(read_end, HANDLE_FLAG_INHERIT, 0);
  STARTUPINFOW si = {sizeof(si)};
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = NULL;
  si.hStdOutput = write_end;
  si.hStdError = write_end;
  PROCESS_INFORMATION pi = {};
  std::wstring cmd = L"\"" + exe + L"\" " + args;
  std::vector<wchar_t> line(cmd.begin(), cmd.end());
  line.push_back(0);
  const BOOL started =
      CreateProcessW(exe.c_str(), line.data(), NULL, NULL, TRUE,
                     CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
  CloseHandle(write_end);
  if (!started) {
    CloseHandle(read_end);
    return -1;
  }
  char buf[4096];
  DWORD n = 0;
  bool overflow = false;
  while (ReadFile(read_end, buf, sizeof(buf), &n, NULL) && n > 0) {
    if (n > limit - out->size()) {
      overflow = true;
      break;
    }
    out->append(buf, n);
  }
  CloseHandle(read_end);
  WaitForSingleObject(pi.hProcess, 60000);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hProcess);
  CloseHandle(pi.hThread);
  return overflow ? -1 : (int)code;
}

std::wstring tar_exe() {
  wchar_t dir[MAX_PATH] = {0};
  GetSystemDirectoryW(dir, MAX_PATH);
  return std::wstring(dir) + L"\\tar.exe";
}

std::wstring quote(const fs::path& p) {
  return L"\"" + p.wstring() + L"\"";
}

// zip 里有 .. 或绝对路径就不解（和 Mac 版一样先列一遍再解）。
// 用 Windows 自带的 tar.exe（bsdtar，Windows 10 1803 起都有）解 zip。
bool unzip(const fs::path& zip,
           const fs::path& dir,
           std::vector<std::string>* problems,
           std::string* failure) {
  const std::wstring tar = tar_exe();
  std::error_code ec;
  if (!fs::exists(tar, ec)) {
    *failure =
        u8"系统里没有 tar.exe，解不开 zip。请先解压，再选解开后的文件夹。";
    return false;
  }
  std::string listing;
  if (run(tar, L"-tf " + quote(zip), &listing) != 0) {
    *failure = u8"不是有效的 .novaplugin（zip）文件";
    return false;
  }
  for (auto entry : np::split(listing, '\n')) {
    if (!entry.empty() && entry.back() == '\r')
      entry.pop_back();
    if (entry.empty())
      continue;
    std::string slashed = entry;
    std::replace(slashed.begin(), slashed.end(), '\\', '/');
    const auto parts = np::split(slashed, '/');
    const bool absolute =
        slashed[0] == '/' || (slashed.size() > 1 && slashed[1] == ':');
    if (absolute ||
        std::find(parts.begin(), parts.end(), "..") != parts.end()) {
      problems->push_back(entry + u8"：zip 里的路径不合规");
    } else if (!parts.empty() && np::is_win_reserved_name(parts.back())) {
      // 解包前先拦：Windows 无法创建保留设备名文件，tar
      // 会直接失败，只报「解不开」。
      if (parts.back() == "aux.tsv")
        problems->push_back(
            entry +
            u8"：这是 1.0.5.5 及更早的辅助码插件，aux 是 Windows 保留名，"
            u8"请把 aux.tsv 改名为 codes.tsv（manifest.yaml 的 files: "
            u8"同步改）后重新打包");
      else
        problems->push_back(
            entry + u8"：文件名是 Windows 保留设备名，无法在 Windows 上安装");
    }
  }
  if (!problems->empty())
    return false;
  std::string ignored;
  if (run(tar, L"-xf " + quote(zip) + L" -C " + quote(dir), &ignored) != 0) {
    *failure = u8"解不开 " + zip.filename().u8string();
    return false;
  }
  return true;
}

fs::path temp_dir() {
  wchar_t buf[MAX_PATH + 1] = {0};
  GetTempPathW(MAX_PATH, buf);
  return fs::path(buf) / fs::u8path("nova-plugin-" + np::random_suffix());
}

std::optional<np::BaseChars> load_base() {
  std::string data;
  if (!np::read_file(WeaselSharedDataPath() / L"nova_aux" / L"nova_wx.base.txt",
                     &data))
    return std::nullopt;
  return np::BaseChars(data);
}

uint16_t read_le16(const unsigned char* p) {
  return uint16_t(p[0]) | (uint16_t(p[1]) << 8);
}

uint32_t read_le32(const unsigned char* p) {
  return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) |
         (uint32_t(p[3]) << 24);
}

uint64_t read_le64(const unsigned char* p) {
  return uint64_t(read_le32(p)) | (uint64_t(read_le32(p + 4)) << 32);
}

std::string norm_zip_entry(std::string s) {
  std::replace(s.begin(), s.end(), '\\', '/');
  while (np::starts_with(s, "./"))
    s.erase(0, 2);
  while (!s.empty() && s.back() == '/')
    s.pop_back();
  return s;
}

// 从 zip 的 Central Directory
// 读出指定条目的未压缩字节数（不解压文件内容，避免读几百 MB 的 gguf）。
int64_t zip_entry_size(const fs::path& zip, const std::string& target_norm) {
  std::ifstream in(zip, std::ios::binary | std::ios::ate);
  if (!in)
    return 0;
  const std::streamoff total = in.tellg();
  if (total < 22)
    return 0;
  const size_t tail_len = static_cast<size_t>(total < 65557 ? total : 65557);
  std::vector<unsigned char> tail(tail_len);
  in.seekg(total - (std::streamoff)tail_len, std::ios::beg);
  if (!in.read(reinterpret_cast<char*>(tail.data()), (std::streamsize)tail_len))
    return 0;

  size_t eocd = std::string::npos;
  for (size_t i = tail_len - 22;; --i) {
    if (read_le32(tail.data() + i) == 0x06054b50u) {
      eocd = i;
      break;
    }
    if (i == 0)
      break;
  }
  if (eocd == std::string::npos)
    return 0;

  uint64_t cd_size = read_le32(tail.data() + eocd + 12);
  uint64_t cd_off = read_le32(tail.data() + eocd + 16);

  if ((cd_size == 0xFFFFFFFFu || cd_off == 0xFFFFFFFFu) && eocd >= 20 &&
      read_le32(tail.data() + eocd - 20) == 0x07064b50u) {
    const uint64_t z64_off = read_le64(tail.data() + eocd - 20 + 8);
    unsigned char z64[56] = {};
    in.seekg((std::streamoff)z64_off, std::ios::beg);
    if (in.read(reinterpret_cast<char*>(z64), sizeof(z64)) &&
        read_le32(z64) == 0x06064b50u) {
      cd_size = read_le64(z64 + 40);
      cd_off = read_le64(z64 + 48);
    }
  }
  if (cd_size == 0 || cd_size > 16 * 1024 * 1024 ||
      cd_off + cd_size > (uint64_t)total)
    return 0;

  std::vector<unsigned char> cd((size_t)cd_size);
  in.seekg((std::streamoff)cd_off, std::ios::beg);
  if (!in.read(reinterpret_cast<char*>(cd.data()), (std::streamsize)cd_size))
    return 0;

  size_t pos = 0;
  while (pos + 46 <= cd.size()) {
    if (read_le32(cd.data() + pos) != 0x02014b50u)
      break;
    uint64_t uncomp = read_le32(cd.data() + pos + 24);
    const uint16_t name_len = read_le16(cd.data() + pos + 28);
    const uint16_t extra_len = read_le16(cd.data() + pos + 30);
    const uint16_t comment_len = read_le16(cd.data() + pos + 32);
    if (pos + 46 + name_len + extra_len + comment_len > cd.size())
      break;
    const std::string name(reinterpret_cast<const char*>(cd.data() + pos + 46),
                           name_len);
    if (norm_zip_entry(name) == target_norm) {
      if (uncomp == 0xFFFFFFFFu) {
        size_t ep = pos + 46 + name_len;
        const size_t ep_end = ep + extra_len;
        while (ep + 4 <= ep_end) {
          const uint16_t hid = read_le16(cd.data() + ep);
          const uint16_t hsz = read_le16(cd.data() + ep + 2);
          ep += 4;
          if (ep + hsz > ep_end)
            break;
          if (hid == 0x0001u && hsz >= 8) {
            uncomp = read_le64(cd.data() + ep);
            break;
          }
          ep += hsz;
        }
      }
      return (int64_t)uncomp;
    }
    pos += 46 + name_len + extra_len + comment_len;
  }
  return 0;
}

// 预览不解包到磁盘，不打开 README 中指定的路径。目录方式下限制读取量，
// 用同一文件句柄检查类型、大小并读取，拒绝重解析点。
bool read_preview_file(const fs::path& path, size_t limit, std::string* data) {
  HANDLE file =
      CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                  OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (file == INVALID_HANDLE_VALUE)
    return false;
  BY_HANDLE_FILE_INFORMATION info{};
  bool ok = GetFileInformationByHandle(file, &info) &&
            !(info.dwFileAttributes &
              (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
            !info.nFileSizeHigh && info.nFileSizeLow <= limit;
  if (ok) {
    data->resize(info.nFileSizeLow);
    DWORD read = 0;
    ok = ReadFile(file, data->data(), info.nFileSizeLow, &read, nullptr) &&
         read == info.nFileSizeLow;
  }
  CloseHandle(file);
  return ok;
}

}  // namespace

std::string read_theme_preview(const np::Plugin& plugin) {
  std::string png;
  if (plugin.type != "theme" || !plugin.usable() ||
      plugin.preview_sha256.empty() ||
      !read_preview_file(plugin.dir / "preview.png", kPreviewMaxBytes, &png) ||
      np::sha256(png) != plugin.preview_sha256)
    return {};
  return png;
}

ImportPreview inspect_plugin(const fs::path& chosen) {
  ImportPreview out;
  fs::path source = chosen;
  if (np::lower(source.filename().u8string()) == "manifest.yaml")
    source = source.parent_path();
  std::error_code ec;
  if (!fs::exists(source, ec))
    return out;
  if (np::is_raw_dict_file(source)) {
    out.is_raw_dict = true;
    return out;
  }

  constexpr size_t kManifestMaxBytes = 1024 * 1024;
  std::string manifest_text, archive_prefix;
  const bool directory = fs::is_directory(source, ec);

  if (directory) {
    if (!read_preview_file(source / "manifest.yaml", kManifestMaxBytes,
                           &manifest_text) ||
        !np::valid_utf8(manifest_text))
      return out;
  } else {
    const std::wstring tar = tar_exe();
    if (!fs::exists(tar, ec))
      return out;
    std::string listing;
    if (run(tar, L"-tf " + quote(source), &listing) != 0)
      return out;
    std::string manifest_entry;
    std::set<std::string> top_dirs;
    std::vector<std::string> raw_entries;
    for (auto entry : np::split(listing, '\n')) {
      if (!entry.empty() && entry.back() == '\r')
        entry.pop_back();
      if (entry.empty())
        continue;
      raw_entries.push_back(entry);
      const std::string norm = norm_zip_entry(entry);
      if (norm.empty())
        continue;
      const auto parts = np::split(norm, '/');
      if (np::ignored_name(parts[0]))
        continue;
      top_dirs.insert(parts[0]);
      if (norm == "manifest.yaml")
        manifest_entry = entry;
    }
    if (manifest_entry.empty() && top_dirs.size() == 1) {
      const std::string only = *top_dirs.begin();
      const std::string wanted = only + "/manifest.yaml";
      for (const auto& entry : raw_entries) {
        if (norm_zip_entry(entry) == wanted) {
          manifest_entry = entry;
          break;
        }
      }
    }
    if (manifest_entry.empty())
      return out;
    // 防命令行注入：manifest_entry 只允许常规路径字符（不能含引号或换行）。
    if (manifest_entry.find('"') != std::string::npos)
      return out;
    if (run(tar,
            L"-xOf " + quote(source) + L" -- \"" + u8tow(manifest_entry) +
                L"\"",
            &manifest_text, kManifestMaxBytes) != 0 ||
        !np::valid_utf8(manifest_text))
      return out;
    archive_prefix =
        manifest_entry.substr(0, manifest_entry.find_last_of("/\\") + 1);
  }

  std::vector<std::string> ignore;
  const np::Manifest m = np::parse_manifest(manifest_text, &ignore);
  out.manifest_sha256 = np::sha256(manifest_text);
  out.is_model = m.str("type") == "model";
  out.is_theme = m.str("type") == "theme";
  if (!out.is_model && !out.is_theme)
    return out;
  out.id = m.str("id");
  out.name = m.str("name", out.id);
  out.author = m.str("author");
  out.license = m.str("license");
  if (out.is_model) {
    if (directory) {
      const auto gguf = source / "model.gguf";
      if (fs::is_regular_file(gguf, ec))
        out.model_size_bytes = (int64_t)fs::file_size(gguf, ec);
    } else {
      out.model_size_bytes =
          zip_entry_size(source, norm_zip_entry(archive_prefix + "model.gguf"));
      if (out.model_size_bytes <= 0)
        out.model_size_bytes = (int64_t)fs::file_size(source, ec);
    }
    return out;
  }
  const auto files = m.maps.find("files");
  if (files == m.maps.end())
    return out;
  const auto read_verified = [&](const char* name,
                                 size_t limit) -> std::string {
    auto hash = files->second.find(name);
    if (hash == files->second.end())
      return {};
    std::string data;
    if (directory) {
      if (!read_preview_file(source / name, limit, &data))
        return {};
    } else if (run(tar_exe(),
                   L"-xOf " + quote(source) + L" -- \"" +
                       u8tow(archive_prefix + name) + L"\"",
                   &data, limit) != 0) {
      return {};
    }
    if (np::sha256(data) != np::lower(hash->second))
      return {};
    return data;
  };
  out.readme = read_verified("README.md", np::Check::kReadmeMaxBytes);
  if (!np::valid_utf8(out.readme))
    out.readme.clear();
  if (np::starts_with(out.readme, "\xEF\xBB\xBF"))
    out.readme.erase(0, 3);
  out.preview_png = read_verified("preview.png", kPreviewMaxBytes);
  return out;
}

ImportOutcome import_plugin(const fs::path& chosen,
                            const std::string& confirmed_manifest) {
  ImportOutcome out;
  fs::path source = chosen;
  // 「导入插件…」里选了解开的文件夹里的 manifest.yaml：导入那个文件夹。
  if (np::lower(source.filename().u8string()) == "manifest.yaml")
    source = source.parent_path();
  const std::wstring shown = source.filename().wstring();
  auto fail = [&](const std::string& why) {
    out.message = L"没有导入 " + shown + L"：\n" + u8tow(why);
    return out;
  };
  std::error_code ec;
  if (!fs::exists(source, ec))
    return fail(u8"找不到 " + source.u8string());

  const auto all = scan();
  std::vector<np::Plugin> builtins;
  for (const auto& p : all)
    if (p.builtin)
      builtins.push_back(p);
  const auto syllables =
      np::load_syllables(WeaselSharedDataPath() / L"nova_quanpin.txt");

  fs::path temp;
  fs::path root = source;
  if (np::is_raw_dict_file(source)) {
    temp = temp_dir();
    fs::create_directories(temp, ec);
    std::string conv_err;
    if (!np::convert_raw_dict_to_plugin_folder(
            source, temp, syllables ? &*syllables : nullptr, &root,
            &conv_err)) {
      fs::remove_all(temp, ec);
      return fail(conv_err);
    }
  } else if (!fs::is_directory(source, ec)) {
    temp = temp_dir();
    fs::create_directories(temp, ec);
    std::vector<std::string> problems;
    std::string failure;
    if (!unzip(source, temp, &problems, &failure)) {
      fs::remove_all(temp, ec);
      return fail(failure.empty() ? np::join(problems, "\n") : failure);
    }
    root = np::plugin_root(temp);
  }
  const auto r = np::install_folder(
      root, user_dir(), builtins, syllables ? &*syllables : nullptr, load_base,
      np::kNovaVersion, confirmed_manifest);
  if (!temp.empty())
    fs::remove_all(temp, ec);
  if (!r.ok)
    return fail(r.message());

  // 模型插件默认关闭，需用户在插件管理器中手动勾选启用；其余导入的插件默认开着。
  if (r.plugin.type == "model")
    nova::set_plugin_enabled(u8tow(r.plugin.id), false);
  else
    nova::set_plugin_enabled(u8tow(r.plugin.id), true);
  sync_theme_plugin_path(r.plugin, r.plugin.type != "model");
  plugin_changed(r.plugin);
  out.ok = true;
  out.plugin = r.plugin;
  std::string text =
      u8"已导入「" + r.plugin.name + u8"」（" + r.plugin.type_name() + u8"）。";
  if (r.plugin.type == "model")
    text += u8"模型插件默认关闭，请在列表中勾选启用。";
  if (!r.warnings.empty())
    text += "\n" + np::join(r.warnings, "\n");
  out.message = u8tow(text);
  LOG(INFO) << "Nova: imported plugin " << r.plugin.id << " from "
            << source.u8string();
  return out;
}

bool install_archive(const fs::path& archive,
                     std::string* installed_id,
                     std::wstring* err,
                     np::Plugin* installed_plugin) {
  auto fail = [&](const std::string& why) {
    if (err)
      *err = u8tow(why);
    return false;
  };
  std::error_code ec;
  if (!fs::exists(archive, ec))
    return fail(u8"找不到安装包文件：" + archive.u8string());

  const auto all = scan();
  std::vector<np::Plugin> builtins;
  for (const auto& p : all) {
    if (p.builtin)
      builtins.push_back(p);
  }
  const auto existing_choices = choices_map();
  const auto syllables =
      np::load_syllables(WeaselSharedDataPath() / L"nova_quanpin.txt");

  fs::path temp;
  fs::path root = archive;
  if (!fs::is_directory(archive, ec)) {
    temp = temp_dir();
    fs::create_directories(temp, ec);
    std::vector<std::string> problems;
    std::string failure;
    if (!unzip(archive, temp, &problems, &failure)) {
      fs::remove_all(temp, ec);
      return fail(failure.empty() ? np::join(problems, "\n") : failure);
    }
    root = np::plugin_root(temp);
  }

  const auto r = np::install_folder(
      root, user_dir(), builtins, syllables ? &*syllables : nullptr, load_base);
  if (!temp.empty())
    fs::remove_all(temp, ec);
  if (!r.ok)
    return fail(r.message());

  bool was_installed = false;
  for (const auto& p : all) {
    if (!p.builtin && p.id == r.plugin.id) {
      was_installed = true;
      break;
    }
  }
  const bool had_choice =
      existing_choices.find(r.plugin.id) != existing_choices.end();
  if (!was_installed && !had_choice) {
    // 全新安装：非模型插件默认开启，模型插件默认关闭需手动启用。
    nova::set_plugin_enabled(u8tow(r.plugin.id), r.plugin.type != "model");
  }
  sync_theme_plugin_path(r.plugin, is_enabled(r.plugin));
  plugin_changed(r.plugin);
  if (installed_id)
    *installed_id = r.plugin.id;
  if (installed_plugin)
    *installed_plugin = r.plugin;
  LOG(INFO) << "Nova: installed archive plugin " << r.plugin.id;
  return true;
}

bool delete_plugin(const np::Plugin& p, std::wstring* message) {
  if (p.builtin)
    return false;
  std::error_code ec;
  fs::remove_all(p.dir, ec);
  if (ec) {
    *message = L"删除失败：" + u8tow(ec.message());
    return false;
  }
  bool has_builtin = false;
  for (const auto& other : scan())
    has_builtin = has_builtin || (other.builtin && other.id == p.id);
  if (!has_builtin)
    nova::forget_plugin(u8tow(p.id));
  if (p.type == "theme") {
    const auto after = scan();
    const np::Plugin* fallback = find(after, p.id, "theme");
    if (fallback && is_enabled(*fallback))
      sync_theme_plugin_path(*fallback, true);
    else
      forget_theme(p);
  }
  plugin_changed(p);
  *message = L"已删除「" + u8tow(p.name) + L"」。";
  LOG(INFO) << "Nova: deleted plugin " << p.id;
  return true;
}

}  // namespace nova_store
