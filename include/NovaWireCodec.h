#pragma once

#include <WeaselIPCData.h>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace nova_wire {

// Zero-exception binary wire codec replacing Boost.Archive for WeaselIPC
// CandidateInfo and UIStyle payloads. Encodes into a compact hex wstring so it
// fits directly inside WeaselIPC's line-oriented key=value\n framing with zero
// locale/stream overhead and zero C++ exceptions across DLL boundaries (#1883).
namespace detail {

constexpr uint8_t kMagic0 = 'N';
constexpr uint8_t kMagic1 = 'W';
constexpr uint8_t kVersion = 1;
constexpr uint32_t kMaxVecCount = 4096;
constexpr uint32_t kMaxStrLen = 65536;

class Writer {
 public:
  explicit Writer(size_t reserve_bytes = 256) {
    buf_.reserve(reserve_bytes);
    WriteU8(kMagic0);
    WriteU8(kMagic1);
    WriteU8(kVersion);
  }

  void WriteU8(uint8_t v) { buf_.push_back(v); }
  void WriteBool(bool v) { WriteU8(v ? 1 : 0); }
  void WriteI32(int32_t v) { WriteU32(static_cast<uint32_t>(v)); }
  void WriteU32(uint32_t v) {
    buf_.push_back(static_cast<uint8_t>(v & 0xFF));
    buf_.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    buf_.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    buf_.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
  }
  void WriteWString(const std::wstring& s) {
    const uint32_t len = static_cast<uint32_t>(s.size());
    WriteU32(len);
    for (wchar_t ch : s) {
      const uint16_t u = static_cast<uint16_t>(ch);
      buf_.push_back(static_cast<uint8_t>(u & 0xFF));
      buf_.push_back(static_cast<uint8_t>((u >> 8) & 0xFF));
    }
  }
  void WriteText(const weasel::Text& t) {
    WriteWString(t.str);
    WriteU32(static_cast<uint32_t>(t.attributes.size()));
    for (const auto& a : t.attributes) {
      WriteI32(a.range.start);
      WriteI32(a.range.end);
      WriteI32(a.range.cursor);
      WriteI32(static_cast<int32_t>(a.type));
    }
  }
  void WriteTextVec(const std::vector<weasel::Text>& vec) {
    WriteU32(static_cast<uint32_t>(vec.size()));
    for (const auto& t : vec)
      WriteText(t);
  }

  std::wstring ToHexWString() const {
    static constexpr wchar_t kHex[] = L"0123456789ABCDEF";
    std::wstring out;
    out.resize(buf_.size() * 2);
    for (size_t i = 0; i < buf_.size(); ++i) {
      out[i * 2] = kHex[(buf_[i] >> 4) & 0x0F];
      out[i * 2 + 1] = kHex[buf_[i] & 0x0F];
    }
    return out;
  }

 private:
  std::vector<uint8_t> buf_;
};

class Reader {
 public:
  bool InitFromHex(const std::wstring& hex) {
    if ((hex.size() & 1) != 0 || hex.size() < 6)
      return false;
    const size_t n = hex.size() / 2;
    buf_.resize(n);
    for (size_t i = 0; i < n; ++i) {
      const int hi = HexVal(hex[i * 2]);
      const int lo = HexVal(hex[i * 2 + 1]);
      if (hi < 0 || lo < 0)
        return false;
      buf_[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    pos_ = 0;
    uint8_t m0 = 0, m1 = 0, ver = 0;
    if (!ReadU8(m0) || !ReadU8(m1) || !ReadU8(ver))
      return false;
    return m0 == kMagic0 && m1 == kMagic1 && ver == kVersion;
  }

  bool ReadU8(uint8_t& out) {
    if (pos_ >= buf_.size())
      return false;
    out = buf_[pos_++];
    return true;
  }
  bool ReadBool(bool& out) {
    uint8_t v = 0;
    if (!ReadU8(v))
      return false;
    out = (v != 0);
    return true;
  }
  bool ReadU32(uint32_t& out) {
    if (pos_ + 4 > buf_.size())
      return false;
    out = static_cast<uint32_t>(buf_[pos_]) |
          (static_cast<uint32_t>(buf_[pos_ + 1]) << 8) |
          (static_cast<uint32_t>(buf_[pos_ + 2]) << 16) |
          (static_cast<uint32_t>(buf_[pos_ + 3]) << 24);
    pos_ += 4;
    return true;
  }
  bool ReadI32(int32_t& out) {
    uint32_t u = 0;
    if (!ReadU32(u))
      return false;
    out = static_cast<int32_t>(u);
    return true;
  }
  template <typename EnumT>
  bool ReadEnum(EnumT& out) {
    int32_t v = 0;
    if (!ReadI32(v))
      return false;
    out = static_cast<EnumT>(v);
    return true;
  }
  bool ReadWString(std::wstring& out) {
    uint32_t len = 0;
    if (!ReadU32(len) || len > kMaxStrLen ||
        pos_ + static_cast<size_t>(len) * 2 > buf_.size())
      return false;
    out.resize(len);
    for (uint32_t i = 0; i < len; ++i) {
      const uint16_t u = static_cast<uint16_t>(buf_[pos_]) |
                         (static_cast<uint16_t>(buf_[pos_ + 1]) << 8);
      pos_ += 2;
      out[i] = static_cast<wchar_t>(u);
    }
    return true;
  }
  bool ReadText(weasel::Text& t) {
    if (!ReadWString(t.str))
      return false;
    uint32_t count = 0;
    if (!ReadU32(count) || count > kMaxVecCount)
      return false;
    t.attributes.resize(count);
    for (uint32_t i = 0; i < count; ++i) {
      int32_t ty = 0;
      if (!ReadI32(t.attributes[i].range.start) ||
          !ReadI32(t.attributes[i].range.end) ||
          !ReadI32(t.attributes[i].range.cursor) || !ReadI32(ty))
        return false;
      t.attributes[i].type = static_cast<weasel::TextAttributeType>(ty);
    }
    return true;
  }
  bool ReadTextVec(std::vector<weasel::Text>& vec) {
    uint32_t count = 0;
    if (!ReadU32(count) || count > kMaxVecCount)
      return false;
    vec.resize(count);
    for (uint32_t i = 0; i < count; ++i) {
      if (!ReadText(vec[i]))
        return false;
    }
    return true;
  }
  bool Eof() const { return pos_ == buf_.size(); }

 private:
  static int HexVal(wchar_t c) {
    if (c >= L'0' && c <= L'9')
      return c - L'0';
    if (c >= L'A' && c <= L'F')
      return 10 + (c - L'A');
    if (c >= L'a' && c <= L'f')
      return 10 + (c - L'a');
    return -1;
  }

  std::vector<uint8_t> buf_;
  size_t pos_ = 0;
};

}  // namespace detail

inline std::wstring EncodeCandidateInfo(const weasel::CandidateInfo& c) {
  detail::Writer w(512);
  w.WriteI32(c.currentPage);
  w.WriteI32(c.totalPages);
  w.WriteI32(c.highlighted);
  w.WriteBool(c.is_last_page);
  w.WriteTextVec(c.candies);
  w.WriteTextVec(c.comments);
  w.WriteTextVec(c.labels);
  return w.ToHexWString();
}

inline bool DecodeCandidateInfo(const std::wstring& hex,
                                weasel::CandidateInfo& out) {
  detail::Reader r;
  if (!r.InitFromHex(hex))
    return false;
  weasel::CandidateInfo tmp;
  if (!r.ReadI32(tmp.currentPage) || !r.ReadI32(tmp.totalPages) ||
      !r.ReadI32(tmp.highlighted) || !r.ReadBool(tmp.is_last_page) ||
      !r.ReadTextVec(tmp.candies) || !r.ReadTextVec(tmp.comments) ||
      !r.ReadTextVec(tmp.labels) || !r.Eof()) {
    return false;
  }
  out = std::move(tmp);
  return true;
}

inline std::wstring EncodeUIStyle(const weasel::UIStyle& s) {
  detail::Writer w(512);
  w.WriteWString(s.font_face);
  w.WriteWString(s.label_font_face);
  w.WriteWString(s.comment_font_face);
  w.WriteI32(static_cast<int32_t>(s.hover_type));
  w.WriteI32(s.font_point);
  w.WriteI32(s.label_font_point);
  w.WriteI32(s.comment_font_point);
  w.WriteI32(s.candidate_abbreviate_length);
  w.WriteBool(s.inline_preedit);
  w.WriteI32(static_cast<int32_t>(s.align_type));
  w.WriteI32(static_cast<int32_t>(s.antialias_mode));
  w.WriteWString(s.mark_text);
  w.WriteI32(static_cast<int32_t>(s.preedit_type));
  w.WriteBool(s.display_tray_icon);
  w.WriteBool(s.ascii_tip_follow_cursor);
  w.WriteWString(s.current_zhung_icon);
  w.WriteWString(s.current_ascii_icon);
  w.WriteWString(s.current_half_icon);
  w.WriteWString(s.current_full_icon);
  w.WriteBool(s.enhanced_position);
  w.WriteBool(s.click_to_capture);
  w.WriteWString(s.label_text_format);
  // layout
  w.WriteI32(static_cast<int32_t>(s.layout_type));
  w.WriteBool(s.vertical_text_left_to_right);
  w.WriteBool(s.vertical_text_with_wrap);
  w.WriteBool(s.vertical_right_to_left);
  w.WriteBool(s.paging_on_scroll);
  w.WriteI32(s.min_width);
  w.WriteI32(s.max_width);
  w.WriteI32(s.min_height);
  w.WriteI32(s.max_height);
  w.WriteI32(s.border);
  w.WriteI32(s.margin_x);
  w.WriteI32(s.margin_y);
  w.WriteI32(s.spacing);
  w.WriteI32(s.candidate_spacing);
  w.WriteI32(s.hilite_spacing);
  w.WriteI32(s.hilite_padding_x);
  w.WriteI32(s.hilite_padding_y);
  w.WriteI32(s.round_corner);
  w.WriteI32(s.round_corner_ex);
  w.WriteI32(s.shadow_radius);
  w.WriteI32(s.shadow_offset_x);
  w.WriteI32(s.shadow_offset_y);
  w.WriteBool(s.vertical_auto_reverse);
  // colors
  w.WriteI32(s.text_color);
  w.WriteI32(s.candidate_text_color);
  w.WriteI32(s.candidate_back_color);
  w.WriteI32(s.candidate_shadow_color);
  w.WriteI32(s.candidate_border_color);
  w.WriteI32(s.label_text_color);
  w.WriteI32(s.comment_text_color);
  w.WriteI32(s.back_color);
  w.WriteI32(s.shadow_color);
  w.WriteI32(s.border_color);
  w.WriteI32(s.hilited_text_color);
  w.WriteI32(s.hilited_back_color);
  w.WriteI32(s.hilited_shadow_color);
  w.WriteI32(s.hilited_candidate_text_color);
  w.WriteI32(s.hilited_candidate_back_color);
  w.WriteI32(s.hilited_candidate_shadow_color);
  w.WriteI32(s.hilited_candidate_border_color);
  w.WriteI32(s.hilited_label_text_color);
  w.WriteI32(s.hilited_comment_text_color);
  w.WriteI32(s.hilited_mark_color);
  w.WriteI32(s.prevpage_color);
  w.WriteI32(s.nextpage_color);
  // per client
  w.WriteI32(s.client_caps);
  w.WriteI32(s.baseline);
  w.WriteI32(s.linespacing);
  return w.ToHexWString();
}

inline bool DecodeUIStyle(const std::wstring& hex, weasel::UIStyle& out) {
  detail::Reader r;
  if (!r.InitFromHex(hex))
    return false;
  weasel::UIStyle s;
  if (!r.ReadWString(s.font_face) || !r.ReadWString(s.label_font_face) ||
      !r.ReadWString(s.comment_font_face) || !r.ReadEnum(s.hover_type) ||
      !r.ReadI32(s.font_point) || !r.ReadI32(s.label_font_point) ||
      !r.ReadI32(s.comment_font_point) ||
      !r.ReadI32(s.candidate_abbreviate_length) ||
      !r.ReadBool(s.inline_preedit) || !r.ReadEnum(s.align_type) ||
      !r.ReadEnum(s.antialias_mode) || !r.ReadWString(s.mark_text) ||
      !r.ReadEnum(s.preedit_type) || !r.ReadBool(s.display_tray_icon) ||
      !r.ReadBool(s.ascii_tip_follow_cursor) ||
      !r.ReadWString(s.current_zhung_icon) ||
      !r.ReadWString(s.current_ascii_icon) ||
      !r.ReadWString(s.current_half_icon) ||
      !r.ReadWString(s.current_full_icon) || !r.ReadBool(s.enhanced_position) ||
      !r.ReadBool(s.click_to_capture) || !r.ReadWString(s.label_text_format) ||
      !r.ReadEnum(s.layout_type) ||
      !r.ReadBool(s.vertical_text_left_to_right) ||
      !r.ReadBool(s.vertical_text_with_wrap) ||
      !r.ReadBool(s.vertical_right_to_left) ||
      !r.ReadBool(s.paging_on_scroll) || !r.ReadI32(s.min_width) ||
      !r.ReadI32(s.max_width) || !r.ReadI32(s.min_height) ||
      !r.ReadI32(s.max_height) || !r.ReadI32(s.border) ||
      !r.ReadI32(s.margin_x) || !r.ReadI32(s.margin_y) ||
      !r.ReadI32(s.spacing) || !r.ReadI32(s.candidate_spacing) ||
      !r.ReadI32(s.hilite_spacing) || !r.ReadI32(s.hilite_padding_x) ||
      !r.ReadI32(s.hilite_padding_y) || !r.ReadI32(s.round_corner) ||
      !r.ReadI32(s.round_corner_ex) || !r.ReadI32(s.shadow_radius) ||
      !r.ReadI32(s.shadow_offset_x) || !r.ReadI32(s.shadow_offset_y) ||
      !r.ReadBool(s.vertical_auto_reverse) || !r.ReadI32(s.text_color) ||
      !r.ReadI32(s.candidate_text_color) ||
      !r.ReadI32(s.candidate_back_color) ||
      !r.ReadI32(s.candidate_shadow_color) ||
      !r.ReadI32(s.candidate_border_color) || !r.ReadI32(s.label_text_color) ||
      !r.ReadI32(s.comment_text_color) || !r.ReadI32(s.back_color) ||
      !r.ReadI32(s.shadow_color) || !r.ReadI32(s.border_color) ||
      !r.ReadI32(s.hilited_text_color) || !r.ReadI32(s.hilited_back_color) ||
      !r.ReadI32(s.hilited_shadow_color) ||
      !r.ReadI32(s.hilited_candidate_text_color) ||
      !r.ReadI32(s.hilited_candidate_back_color) ||
      !r.ReadI32(s.hilited_candidate_shadow_color) ||
      !r.ReadI32(s.hilited_candidate_border_color) ||
      !r.ReadI32(s.hilited_label_text_color) ||
      !r.ReadI32(s.hilited_comment_text_color) ||
      !r.ReadI32(s.hilited_mark_color) || !r.ReadI32(s.prevpage_color) ||
      !r.ReadI32(s.nextpage_color) || !r.ReadI32(s.client_caps) ||
      !r.ReadI32(s.baseline) || !r.ReadI32(s.linespacing) || !r.Eof()) {
    return false;
  }
  out = std::move(s);
  return true;
}

}  // namespace nova_wire
