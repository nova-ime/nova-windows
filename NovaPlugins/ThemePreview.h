#pragma once

#include "NovaPluginStore.h"
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "msimg32.lib")

namespace nova_plugins_app {

// 只支持插件根目录的 preview.png。说明仍为纯文本，绝不解析外部链接。
inline std::string theme_readme(const std::string& text, bool has_picture) {
  std::vector<std::string> lines;
  for (auto& line : nova_plugins::split(text, '\n')) {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    const auto trimmed = nova_plugins::trim(line);
    const auto end = trimmed.find(']');
    if (nova_plugins::starts_with(trimmed, "![") && end != std::string::npos &&
        trimmed.substr(end) == "](preview.png)") {
      if (!has_picture)
        lines.emplace_back(u8"预览图不可用。");
    } else {
      lines.push_back(std::move(line));
    }
  }
  return nova_plugins::join(lines, "\n");
}

// 预览图与候选窗组件相互独立。原生插件中心在 UI 线程只保留当前选择的位图。
class ThemePicture {
 public:
  ThemePicture() = default;
  ThemePicture(const ThemePicture&) = delete;
  ThemePicture& operator=(const ThemePicture&) = delete;
  ~ThemePicture() { clear(); }

  void clear() {
    if (bitmap_)
      DeleteObject(bitmap_);
    bitmap_ = nullptr;
  }

  explicit operator bool() const { return bitmap_ != nullptr; }

  bool load(std::string& png) {
    using Microsoft::WRL::ComPtr;
    clear();
    if (png.size() > nova_store::kPreviewMaxBytes ||
        !nova_plugins::starts_with(png, "\x89PNG\r\n\x1a\n"))
      return false;

    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(png.data()),
                                            static_cast<DWORD>(png.size()))) ||
        FAILED(CoCreateInstance(CLSID_WICPngDecoder, nullptr,
                                CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&decoder))) ||
        FAILED(decoder->Initialize(stream.Get(),
                                   WICDecodeMetadataCacheOnDemand)) ||
        FAILED(decoder->GetFrame(0, &frame)) ||
        FAILED(frame->GetSize(&width_, &height_)) || !width_ || !height_ ||
        width_ > 2048 || height_ > 2048 || width_ * height_ > 2 * 1024 * 1024 ||
        FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA,
                                     WICBitmapDitherTypeNone, nullptr, 0,
                                     WICBitmapPaletteTypeCustom)))
      return false;

    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = static_cast<LONG>(width_);
    info.bmiHeader.biHeight = -static_cast<LONG>(height_);
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    bitmap_ =
        CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bitmap_ ||
        FAILED(converter->CopyPixels(nullptr, width_ * 4, width_ * height_ * 4,
                                     static_cast<BYTE*>(bits)))) {
      clear();
      return false;
    }
    return true;
  }

  void draw(HDC dest, const RECT& rect) const {
    const int w = rect.right - rect.left, h = rect.bottom - rect.top;
    if (!bitmap_ || w <= 0 || h <= 0)
      return;
    HDC src = CreateCompatibleDC(dest);
    if (!src)
      return;
    auto previous = SelectObject(src, bitmap_);
    const double scale = (std::min)(double(w) / width_, double(h) / height_);
    const int sw = (std::max)(1, int(width_ * scale + .5));
    const int sh = (std::max)(1, int(height_ * scale + .5));
    AlphaBlend(dest, rect.left + (w - sw) / 2, rect.top + (h - sh) / 2, sw, sh,
               src, 0, 0, width_, height_, {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA});
    SelectObject(src, previous);
    DeleteDC(src);
  }

 private:
  HBITMAP bitmap_ = nullptr;
  UINT width_ = 0, height_ = 0;
};

}  // namespace nova_plugins_app
