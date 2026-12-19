#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace nova::tsf {

enum LetterJumpModifier : unsigned {
  kNoModifier = 0,
  kControl = 1,
  kAlt = 2,
  kShift = 4,
  kWindows = 8,
  kAltGr = 16,
};

inline bool ExactLetterJumpModifier(unsigned configured, unsigned physical) {
  return (configured == kControl || configured == kAlt ||
          configured == (kControl | kAlt)) &&
         physical == configured;
}

inline bool CanDispatchPreservedLetterJump(bool owned,
                                           bool authorized,
                                           unsigned ownerModifier,
                                           unsigned physicalModifier) {
  return owned && authorized &&
         ExactLetterJumpModifier(ownerModifier, physicalModifier);
}

// Pair callback phases by scan/extended identity, never repeat count or time.
// Preserved has no event id, so P-only repeat boundaries are unobservable.
class LetterJumpDispatch {
 public:
  enum class Phase { Test, Real, Preserved };
  bool claim(unsigned letter,
             Phase phase,
             std::uint32_t keyInfo = 0,
             unsigned modifier = 0) {
    Event& event = events_[letter];
    // shortcut: P has no event id; pair one P with a T/R cycle, then treat P as
    // a new repeat. Repeated same-phase bit30 probes are indistinguishable from
    // real repeats.
    const bool keyboardPhase = phase != Phase::Preserved;
    if (event.active) {
      if (event.modifier != modifier)
        return false;
      if (keyboardPhase && event.hasKeyInfo && !SameKey(event.keyInfo, keyInfo))
        return false;
      if (phase == Phase::Preserved) {
        if (!event.preserved) {
          event.preserved = true;
          return false;
        }
      } else if (!event.hasKeyInfo || SameKey(event.keyInfo, keyInfo)) {
        const bool seen = phase == Phase::Test ? event.test : event.real;
        if (!seen) {
          event.test |= phase == Phase::Test;
          event.real |= phase == Phase::Real;
          Remember(event, keyInfo);
          return false;
        }
        if (!(keyInfo & 0x40000000u))
          return false;
      }
    }
    event = {};
    event.active = true;

    event.test = phase == Phase::Test;
    event.real = phase == Phase::Real;
    event.preserved = phase == Phase::Preserved;
    event.modifier = modifier;
    if (keyboardPhase)
      Remember(event, keyInfo);
    return true;
  }
  bool held(unsigned letter) const { return events_[letter].active; }
  // 这次按键是不是和记着的那次同一个物理键(扫描码/扩展位一致)。
  // 路由用它区分「同一次按下的第二阶段」和「真的又按了一次」——
  // 后者绝不能吞,否则快速连打同一个字母就会丢字。
  bool sameKey(unsigned letter, std::uint32_t keyInfo) const {
    const Event& event = events_[letter];
    return event.active &&
           (!event.hasKeyInfo || SameKey(event.keyInfo, keyInfo));
  }
  unsigned modifier(unsigned letter) const { return events_[letter].modifier; }
  bool paired(unsigned letter, Phase phase, std::uint32_t keyInfo) const {
    const Event& event = events_[letter];
    return event.active && phase != Phase::Preserved &&
           (!event.hasKeyInfo || SameKey(event.keyInfo, keyInfo)) &&
           !(phase == Phase::Test ? event.test : event.real);
  }
  void release(unsigned letter) { events_[letter] = {}; }
  void release(unsigned letter, std::uint32_t keyInfo) {
    Event& event = events_[letter];
    if (!event.hasKeyInfo || SameKey(event.keyInfo, keyInfo))
      event = {};
  }
  void clear() { events_ = {}; }

 private:
  struct Event {
    bool active = false, test = false, real = false, preserved = false;
    bool hasKeyInfo = false;
    unsigned modifier = 0;
    std::uint32_t keyInfo = 0;
  };
  static constexpr std::uint32_t kKeyIdentityMask = 0x01ff0000u;
  static bool SameKey(std::uint32_t a, std::uint32_t b) {
    return (a & kKeyIdentityMask) == (b & kKeyIdentityMask);
  }
  static void Remember(Event& event, std::uint32_t keyInfo) {
    event.keyInfo = keyInfo;
    event.hasKeyInfo = true;
  }
  std::array<Event, 26> events_{};
};

}  // namespace nova::tsf
