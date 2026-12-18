#pragma once
// Nova 插件市场客户端与协议解析：
// - 零依赖、跨平台可单测的 UTF-8 JSON 解析器（支持完整转义与 UTF-16 代理对）
// - registry.json 解析、多镜像源回退 URL 推导、版本号比较与流式 SHA-256 校验
// - Windows 下基于 WinHTTP + BCrypt 的异步索引拉取与一键下载校验安装

#include <NovaPlugins.h>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace nova_market {

inline constexpr size_t kMaxRegistryBytes = 8ULL * 1024ULL * 1024ULL;          // 8 MB
inline constexpr uint64_t kMaxPluginBytes = 32ULL * 1024ULL * 1024ULL;         // 32 MB
inline constexpr uint64_t kMaxModelBytes = 4ULL * 1024ULL * 1024ULL * 1024ULL; // 4 GB

// MARK: - 轻量 UTF-8 JSON 解析器

enum class JsonType {
  kNull,
  kBool,
  kNumber,
  kString,
  kArray,
  kObject,
};

struct JsonValue {
  JsonType type = JsonType::kNull;
  bool bool_val = false;
  double num_val = 0.0;
  int64_t int_val = 0;
  bool is_int = false;
  std::string str_val;
  std::vector<JsonValue> arr_val;
  std::map<std::string, JsonValue> obj_val;

  bool is_null() const { return type == JsonType::kNull; }
  bool is_bool() const { return type == JsonType::kBool; }
  bool is_number() const { return type == JsonType::kNumber; }
  bool is_string() const { return type == JsonType::kString; }
  bool is_array() const { return type == JsonType::kArray; }
  bool is_object() const { return type == JsonType::kObject; }

  const JsonValue* get(const std::string& key) const {
    if (type != JsonType::kObject)
      return nullptr;
    auto it = obj_val.find(key);
    return it == obj_val.end() ? nullptr : &it->second;
  }

  std::string str(const std::string& key, const std::string& fallback = "") const {
    const JsonValue* v = get(key);
    return (v && v->is_string()) ? v->str_val : fallback;
  }

  int64_t integer(const std::string& key, int64_t fallback = 0) const {
    const JsonValue* v = get(key);
    if (!v || !v->is_number())
      return fallback;
    return v->is_int ? v->int_val : static_cast<int64_t>(v->num_val);
  }
};

bool parse_json(const std::string& utf8, JsonValue* out, std::string* error);

// MARK: - 流式 SHA-256 与版本比较

class Sha256Stream {
 public:
  Sha256Stream();
  void update(const void* data, size_t len);
  std::string final_hex();

 private:
  void transform(const unsigned char block[64]);
  uint32_t h_[8];
  unsigned char buf_[64];
  size_t buf_len_ = 0;
  uint64_t total_bytes_ = 0;
  bool finalized_ = false;
};

std::string sha256_hex_bytes(const void* data, size_t len);
bool sha256_hex_file(const std::filesystem::path& path, std::string* hex_out);
bool is_valid_sha256_hex(const std::string& s);

// 版本比较：忽略末尾多余的 .0（例如 "1.0" == "1.0.0"，"1.0.5" < "1.0.6"）。
int compare_versions(const std::string& a, const std::string& b);
bool version_less(const std::string& a, const std::string& b);

// MARK: - 插件市场索引模型与源回退推导

struct MarketEntry {
  std::string id;
  std::string type;
  std::string name;
  std::string version;
  std::string min_nova_version;
  // 只在索引里出现：插件从这个 Nova 版本起被本体取代，本机版本（去掉测试版后缀）
  // 大于等于它时不列出（如 1.0.6.3 起内置模糊音；1.0.6.2 的补丁版 1.0.6.2.x 仍列出）。
  std::string replaced_in_nova;
  std::string author;
  std::string license;
  std::string description;
  std::string homepage;
  std::string package;       // 相对仓库根路径，如 "dist/shuangpin-pro.novaplugin"
  std::string download_url;  // 可选绝对 https:// 链接
  std::string sha256;
  int64_t size = 0;
  std::string readme;
  std::vector<std::string> tags;

  std::string type_name() const;
};

struct MarketRegistry {
  int schema_version = 1;
  std::string updated_at;
  std::vector<MarketEntry> plugins;
};

bool parse_registry_json(const std::string& utf8,
                         MarketRegistry* out,
                         std::string* error);

struct RegistryEndpoint {
  std::string registry_url;
  std::string base_url;
};

// 按优先级构造候选索引源：
// 1. 自定义源（若非空：以 .json 结尾则直接拉取并取父路径为 base_url，
//    否则去尾斜杠拼 /registry.json）
// 2. 上次成功的默认镜像（preferred_base_utf8，仅在默认镜像列表内时优先）
// 3. 其余默认镜像（GitHub Raw / jsDelivr / Fastly jsDelivr）
std::vector<RegistryEndpoint> build_registry_endpoints(
    const std::string& custom_url_utf8,
    const std::string& preferred_base_utf8 = "");

// 解析插件包下载候选 URL 列表（去重保序）：
// - 若 entry.download_url 以 https:// 或 http:// 开头，优先尝试；
// - 随后若 entry.package 非空，依次尝试 succeeded_base + "/" + package，再回退其余候选源 base_url。
std::vector<std::string> resolve_download_urls(const MarketEntry& entry,
                                               const std::string& succeeded_base,
                                               const std::string& custom_url_utf8);

#ifdef _WIN32
// 读写 HKCU\Software\Nova 下的自定义源地址 NovaPluginRegistryUrl。
std::wstring custom_registry_url();
void set_custom_registry_url(const std::wstring& url);

struct FetchRegistryOutcome {
  bool ok = false;
  MarketRegistry registry;
  std::string succeeded_base;
  std::string used_registry_url;
  std::wstring error;
};

FetchRegistryOutcome FetchRegistry();

using ProgressCallback = std::function<void(uint64_t downloaded,
                                            uint64_t total,
                                            const std::wstring& status_text)>;

struct InstallOutcome {
  bool ok = false;
  std::string installed_id;
  nova_plugins::Plugin plugin;
  std::wstring message;
};

InstallOutcome DownloadAndInstall(const MarketEntry& entry,
                                  const std::string& succeeded_base,
                                  const ProgressCallback& on_progress = nullptr);

struct ThemePreview {
  std::string id;
  std::string sha256;
  std::string readme;
  std::string png;
  std::wstring error;
};

// 索引不含图片。用户点「下载预览」后仅从校验过的包中读取，不安装。
ThemePreview DownloadThemePreview(
    const MarketEntry& entry,
    const std::string& succeeded_base,
    const ProgressCallback& on_progress = nullptr);
#endif

}  // namespace nova_market
