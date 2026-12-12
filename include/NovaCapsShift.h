#pragma once
// 大写锁定开着时单按
// Shift：关掉大写锁定，切回中文（nova-macos#27，设置里打开，默认关）。 移植自
// Mac 版 sources/NovaCapsShift.swift 的 CapsShiftTap：只管判断「这次 Shift
// 是不是单按」， 不碰系统和
// Rime，只用标准库，可以单独测试（nova/tests/caps_shift_test.cpp）。
//
// 输入法 DLL（WeaselTSF/KeyEventSink.cpp）每个按键事件都喂给它，它说
// kCapsOffToChinese 时才动手： 这次 Shift 松开不交给服务，用 SendInput 发一次
// Caps Lock 关灯，那次 Caps Lock 照常交给 Rime 以后再设成中文。 判断规则和
// macOS 一样：按住超过 500 毫秒、中间按了别的键、别的修饰键、两个 Shift
// 都按过，都不算单按。 大写锁定没开、或者设置没打开时，它什么都不记。
#include <cstdint>

namespace nova {

class CapsShiftTap {
 public:
  enum Action {
    kPassThrough,       // 照原来的路径处理这个事件
    kCapsOffToChinese,  // 单按 Shift
                        // 松开：关大写锁定、切中文，这个事件不再交给服务
  };
  enum Key { kOther = 0, kLeftShift = 1, kRightShift = 2 };

  // 和 ascii_composer 一样：按住超过 500ms 不算单按。
  static constexpr uint64_t kMaxDurationMs = 500;

  // 修饰键变化。key 是事件里变化的那个键（Shift 以外的修饰键，包括大写锁定，传
  // kOther）， shift_down 是这次事件后还有没有 Shift 按着，other_modifiers 是
  // Ctrl、Alt、Win 有没有按着。
  Action modifier(Key key,
                  bool shift_down,
                  bool other_modifiers,
                  bool caps_on,
                  bool enabled,
                  uint64_t now_ms) {
    if (key == kOther) {
      // 别的修饰键（Ctrl、Alt、Win、大写锁定）变了：这次 Shift 不算单按。
      if (pending_ != kOther)
        used_ = true;
      return kPassThrough;
    }
    if (shift_down) {
      if (pending_ == kOther) {
        if (enabled && caps_on && !other_modifiers) {
          pending_ = key;
          press_ = now_ms;
          used_ = false;
        }
      } else {
        // 另一个 Shift 也按下了，或者两个 Shift 交替按放（看不出是不是单按）。
        used_ = true;
      }
      return kPassThrough;
    }
    // 两个 Shift 都松开了。
    if (pending_ == kOther)
      return kPassThrough;
    if (pending_ != key) {
      reset();
      return kPassThrough;
    }
    const bool tap = !used_ && caps_on && enabled && !other_modifiers &&
                     now_ms - press_ < kMaxDurationMs;
    reset();
    return tap ? kCapsOffToChinese : kPassThrough;
  }

  // 按下了别的键（包括 Shift+字母、Shift+方向键）。
  void key_down() {
    if (pending_ != kOther)
      used_ = true;
  }

  void reset() {
    pending_ = kOther;
    press_ = 0;
    used_ = false;
  }

  bool pending() const { return pending_ != kOther; }

 private:
  Key pending_ = kOther;
  uint64_t press_ = 0;
  bool used_ = false;
};

}  // namespace nova
