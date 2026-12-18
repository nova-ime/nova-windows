// Optional image decoding and painting. All static geometry comes from nova-ui.
#include <nova_skin.h>
#include <NovaPlugins.h>
#include "Api.h"

#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <memory>

#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")

namespace nova_skin {
namespace {
namespace np = nova_plugins;
namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

class Skin {
 public:
  bool Read(const fs::path& dir);
  bool Arrange(const NovaUIRegions& regions, Layout& result);
  bool Paint(ID2D1RenderTarget* target);
  void Invalidate() { plan_.reset(); }

 private:
  struct Image {
    UINT width, height;
    std::vector<BYTE> pixels;
  };
  static bool Decode(IWICImagingFactory* factory,
                     std::string& bytes,
                     Image& image,
                     UINT edge,
                     size_t& remaining);
  std::unique_ptr<NovaSkinSpec, decltype(&nova_skin_spec_free)> spec_{
      nullptr, nova_skin_spec_free};
  std::unique_ptr<NovaSkinPlanHandle, decltype(&nova_skin_plan_free)> plan_{
      nullptr, nova_skin_plan_free};
  std::vector<Image> images_;
  std::vector<NovaSkinImageSize> sizes_;
  ComPtr<ID2D1RenderTarget> target_;
  std::vector<ComPtr<ID2D1Bitmap>> bitmaps_;
};

// The plugin centre already checks the archive. Bound reads and verify the
// actual bytes again here: installed data may have changed since import.
bool ReadFileBytes(const fs::path& path, size_t limit, std::string& out) {
  const DWORD attrs = GetFileAttributesW(path.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES ||
      (attrs & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)))
    return false;
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  const auto size = file.tellg();
  if (size <= 0 || static_cast<size_t>(size) > limit)
    return false;
  out.resize(static_cast<size_t>(size));
  return file.seekg(0) && file.read(out.data(), out.size());
}

bool Skin::Read(const fs::path& dir) {
  std::string bytes;
  std::vector<std::string> errors;
  const auto attrs = GetFileAttributesW(dir.c_str());
  if (dir.empty() || attrs == INVALID_FILE_ATTRIBUTES ||
      (attrs & FILE_ATTRIBUTE_REPARSE_POINT) ||
      !ReadFileBytes(dir / L"skin.yaml", 16384, bytes) ||
      !np::valid_utf8(bytes))
    return false;
  std::string manifest;
  if (!ReadFileBytes(dir / L"manifest.yaml", 65536, manifest) ||
      !np::valid_utf8(manifest))
    return false;
  auto package = np::parse_manifest(manifest, &errors);
  auto& hashes = package.maps["files"];
  if (!errors.empty() || package.str("type") != "theme" ||
      np::lower(hashes["skin.yaml"]) != np::sha256(bytes))
    return false;
  std::string theme;
  if (!ReadFileBytes(dir / L"theme.yaml", 65536, theme) ||
      !np::valid_utf8(theme) ||
      np::lower(hashes["theme.yaml"]) != np::sha256(theme))
    return false;
  if (bytes.find('\0') != std::string::npos)
    return false;
  spec_.reset(nova_skin_spec_parse(bytes.c_str(), nullptr, 0));
  if (!spec_)
    return false;
  ComPtr<IWICImagingFactory> factory;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                              CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))))
    return false;
  size_t budget = 8 * 1024 * 1024, remaining = NOVA_SKIN_MAX_TOTAL_PIXELS;
  const int count = nova_skin_spec_image_count(spec_.get());
  for (int i = 0; i < count; ++i) {
    const std::string name = nova_skin_spec_image_name(spec_.get(), i);
    if (!np::valid_file_name(name) || np::is_win_reserved_name(name) ||
        np::lower(np::path_extension(name)) != "png" || !hashes.count(name))
      return false;
    Image image{};
    if (!ReadFileBytes(dir / name, budget, bytes) ||
        np::lower(hashes[name]) != np::sha256(bytes) ||
        !Decode(factory.Get(), bytes, image, NOVA_SKIN_MAX_EDGE, remaining))
      return false;
    budget -= bytes.size();
    sizes_.push_back({int(image.width), int(image.height)});
    images_.push_back(std::move(image));
  }
  return !images_.empty();
}

bool Skin::Decode(IWICImagingFactory* factory,
                  std::string& bytes,
                  Image& image,
                  UINT edge,
                  size_t& remaining) {
  if (!np::starts_with(bytes, "\x89PNG\r\n\x1a\n"))
    return false;
  ComPtr<IWICStream> stream;
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  ComPtr<IWICFormatConverter> converter;
  if (FAILED(factory->CreateStream(&stream)) ||
      FAILED(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(bytes.data()),
                                          static_cast<DWORD>(bytes.size()))) ||
      FAILED(CoCreateInstance(CLSID_WICPngDecoder, nullptr,
                              CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&decoder))) ||
      FAILED(
          decoder->Initialize(stream.Get(), WICDecodeMetadataCacheOnDemand)) ||
      FAILED(decoder->GetFrame(0, &frame)) ||
      FAILED(frame->GetSize(&image.width, &image.height)) || !image.width ||
      !image.height || image.width > edge || image.height > edge)
    return false;
  const size_t pixels = image.width * image.height;
  if (pixels > remaining ||
      FAILED(factory->CreateFormatConverter(&converter)) ||
      FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA,
                                   WICBitmapDitherTypeNone, nullptr, 0,
                                   WICBitmapPaletteTypeCustom)))
    return false;
  image.pixels.resize(image.width * image.height * 4);
  if (FAILED(converter->CopyPixels(nullptr, image.width * 4,
                                   static_cast<UINT>(image.pixels.size()),
                                   image.pixels.data())))
    return false;
  remaining -= pixels;
  return true;
}

D2D1_RECT_F Rect(const NovaUIRect& r) {
  return D2D1::RectF(float(r.x), float(r.y), float(r.x + r.width),
                     float(r.y + r.height));
}

bool Skin::Arrange(const NovaUIRegions& regions, Layout& result) {
  plan_.reset(nova_skin_arrange(spec_.get(), sizes_.data(),
                                static_cast<int>(sizes_.size()), &regions));
  const auto* plan = nova_skin_plan_view(plan_.get());
  if (!plan || !plan->cmd_count)
    return false;
  const auto& e = plan->extra;
  result.extra = {float(e.left), float(e.top), float(e.right), float(e.bottom)};
  result.frame = Rect(plan->frame_rect);
  return true;
}

bool Skin::Paint(ID2D1RenderTarget* target) {
  const auto* plan = nova_skin_plan_view(plan_.get());
  if (!target || !plan || !plan->cmd_count)
    return false;
  if (target_.Get() != target) {
    bitmaps_.clear();
    target_.Reset();
    std::vector<ComPtr<ID2D1Bitmap>> fresh;
    fresh.reserve(images_.size());
    const auto props =
        D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                                                 D2D1_ALPHA_MODE_PREMULTIPLIED),
                               96, 96);
    for (const auto& im : images_) {
      ComPtr<ID2D1Bitmap> bmp;
      if (FAILED(target->CreateBitmap(D2D1::SizeU(im.width, im.height),
                                      im.pixels.data(), im.width * 4, props,
                                      &bmp)))
        return false;
      fresh.push_back(std::move(bmp));
    }
    bitmaps_.swap(fresh);
    target_ = target;
  }
  // Snap shared patch edges to the same physical pixel. Independent
  // antialiasing of two fractional rectangles otherwise leaves a hairline.
  D2D1_MATRIX_3X2_F matrix;
  target->GetTransform(&matrix);
  for (int i = 0; i < plan->cmd_count; ++i) {
    const auto& cmd = plan->cmds[i];
    auto dest = Rect(cmd.dst_rect);
    if (cmd.is_frame_patch && matrix._11 > 0 && matrix._22 > 0 &&
        matrix._12 == 0 && matrix._21 == 0) {
      auto snap = [](float x, float scale, float offset) {
        return (std::round(x * scale + offset) - offset) / scale;
      };
      dest.left = snap(dest.left, matrix._11, matrix._31);
      dest.right = snap(dest.right, matrix._11, matrix._31);
      dest.top = snap(dest.top, matrix._22, matrix._32);
      dest.bottom = snap(dest.bottom, matrix._22, matrix._32);
    }
    target->DrawBitmap(
        bitmaps_[cmd.image_index].Get(), dest, float(cmd.opacity),
        D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, Rect(cmd.src_rect));
  }
  return true;
}

void* WINAPI Open(const wchar_t* theme_path) noexcept {
  try {
    if (!theme_path)
      return nullptr;
    const fs::path file(theme_path);
    if (file.filename() != L"theme.yaml")
      return nullptr;
    auto skin = std::make_unique<Skin>();
    if (skin->Read(file.parent_path()))
      return skin.release();
  } catch (...) {
    // An unavailable or invalid visual component must never break composition.
  }
  return nullptr;
}

void WINAPI Close(void* handle) noexcept {
  delete static_cast<Skin*>(handle);
}

BOOL WINAPI Arrange(void* handle,
                    const NovaUIRegions* view,
                    Layout* result) noexcept {
  if (result)
    *result = {};
  auto* skin = static_cast<Skin*>(handle);
  if (!skin)
    return FALSE;
  skin->Invalidate();
  if (!view || !result)
    return FALSE;
  try {
    return skin->Arrange(*view, *result);
  } catch (...) {
    skin->Invalidate();
    return FALSE;
  }
}

BOOL WINAPI Paint(void* handle, ID2D1RenderTarget* target) noexcept {
  try {
    return handle && static_cast<Skin*>(handle)->Paint(target);
  } catch (...) {
    return FALSE;
  }
}

}  // namespace
}  // namespace nova_skin

extern "C" __declspec(dllexport) const nova_skin::Api* WINAPI
NovaSkinGetApi(UINT version) noexcept {
  static constexpr nova_skin::Api api{nova_skin::Open, nova_skin::Close,
                                      nova_skin::Arrange, nova_skin::Paint};
  return version == nova_skin::kVersion ? &api : nullptr;
}
