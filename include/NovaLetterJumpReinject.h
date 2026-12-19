#pragma once
// Nova 定位快捷键「不命中 → 整条快捷键放行」的补注入状态机。
//
// 背景：候选框出现时，定位修饰键（Ctrl/Alt）的按下由输入法吞掉，应用看不到它的
// down/up。如果随后来的键不构成定位命中，而把这个键照常放行，应用就会收到一个
// 「裸键」（例如裸字母），行为与改造前（应用收到完整的 Ctrl+字母）完全不同。
//
// 本状态机负责三件事：
//   1. 记住被输入法占住的修饰键边沿（vk + extended），补注入时原样复现同一侧；
//   2. 生成一条自平衡的补注入批次：修饰键 down → 键 down → 键 up → 修饰键 up；
//   3. 识别注入回来的合成事件，避免「注入 → 被吞 → 再注入」的循环。
//
// 纯逻辑（只用标准库），不依赖 Win32：时间由调用方以毫秒传入，便于测试。
#include <algorithm>
#include <array>
#include <cstddef>
#include <utility>
#include <vector>

namespace nova::tsf {

// 补注入批次里的一个事件。
struct LetterJumpChordEvent {
  unsigned vk = 0;        // 虚拟键码（字母用 'A'..'Z' 大写）
  bool extended = false;  // 右扩展位（KEYEVENTF_EXTENDEDKEY）
  bool up = false;        // true = key up
};

class LetterJumpReinject {
 public:
  static constexpr std::size_t kEdgeSlots = 12;
  static constexpr unsigned long long kSyntheticWindowMs = 1000;
  static constexpr unsigned long long kHeldWindowMs = 10000;

  // ---------------------------------------------------------------------
  // 被输入法占住的修饰键边沿（应用看不到它的 down/up）
  // ---------------------------------------------------------------------
  void NoteOwnedEdge(std::size_t slot, unsigned vk, bool extended) {
    if (slot >= kEdgeSlots)
      return;
    Edge& edge = edges_[slot];
    if (!edge.active)
      edge.order = ++order_;
    edge.active = true;
    edge.vk = vk;
    edge.extended = extended;
  }

  void ClearOwnedEdge(std::size_t slot) {
    if (slot >= kEdgeSlots)
      return;
    edges_[slot] = Edge();
  }

  bool OwnsAnyEdge() const {
    for (const auto& edge : edges_)
      if (edge.active)
        return true;
    return false;
  }

  // 按下的先后顺序返回当前被输入法占住的修饰键（down 事件）。
  std::vector<LetterJumpChordEvent> OwnedEdges() const {
    std::vector<std::pair<unsigned long long, LetterJumpChordEvent>> ordered;
    ordered.reserve(kEdgeSlots);
    for (const auto& edge : edges_) {
      if (!edge.active)
        continue;
      ordered.push_back(
          {edge.order, LetterJumpChordEvent{edge.vk, edge.extended, false}});
    }
    std::sort(ordered.begin(), ordered.end(),
              [](const std::pair<unsigned long long, LetterJumpChordEvent>& a,
                 const std::pair<unsigned long long, LetterJumpChordEvent>& b) {
                return a.first < b.first;
              });
    std::vector<LetterJumpChordEvent> edges;
    edges.reserve(ordered.size());
    for (const auto& item : ordered)
      edges.push_back(item.second);
    return edges;
  }

  // ---------------------------------------------------------------------
  // 被吞掉的物理键：它的抬起也必须吞掉（应用已经收到注入的那一份）
  // ---------------------------------------------------------------------
  void HoldKey(unsigned vk, bool extended, unsigned long long now) {
    ExpireHeld(now);
    for (const auto& held : held_) {
      if (held.vk == vk && held.extended == extended)
        return;
    }
    held_.push_back(Held{vk, extended, now + kHeldWindowMs});
  }

  bool HoldsKey(unsigned vk, bool extended, unsigned long long now) {
    ExpireHeld(now);
    for (const auto& held : held_) {
      if (held.vk == vk && held.extended == extended)
        return true;
    }
    return false;
  }

  void ReleaseHeldKey(unsigned vk, bool extended) {
    for (auto it = held_.begin(); it != held_.end(); ++it) {
      if (it->vk == vk && it->extended == extended) {
        held_.erase(it);
        return;
      }
    }
  }

  // ---------------------------------------------------------------------
  // 合成事件（输入法自己注入的）期望队列
  // ---------------------------------------------------------------------
  void ExpectSent(const std::vector<LetterJumpChordEvent>& events,
                  unsigned long long now) {
    for (const auto& event : events) {
      synthetic_.push_back(Synthetic{event.vk, event.extended, event.up,
                                     now + kSyntheticWindowMs});
    }
  }

  // 0 = 不是合成事件；1 = 合成事件的 Test 阶段（交给应用，应用应当收到）；
  // 2 = 合成事件的 Real 阶段（Test 阶段已经交付，吞掉以免重复投递）。
  int MatchSynthetic(unsigned vk,
                     bool extended,
                     bool up,
                     bool realEvent,
                     unsigned long long now) {
    ExpireSynthetic(now);
    if (!realEvent) {
      if (synthetic_.empty())
        return 0;
      const Synthetic& head = synthetic_.front();
      // 严格按队列头匹配：认准了才出队，认不准就当普通事件，绝不误吃真实按键。
      if (head.vk != vk || head.extended != extended || head.up != up)
        return 0;
      synthetic_.erase(synthetic_.begin());
      last_.vk = vk;
      last_.extended = extended;
      last_.up = up;
      last_.valid = true;
      return 1;
    }
    // Real 阶段：只有紧跟在 Test 阶段之后的那一次才算合成事件。
    if (!last_.valid || last_.vk != vk || last_.extended != extended ||
        last_.up != up)
      return 0;
    last_.valid = false;
    // 补注入吞掉的那次物理按下的 Real 阶段不能被当成合成事件：
    // 它的抬起还要由 held 账本收尾。
    if (HoldsKey(vk, extended, now))
      return 0;
    return 2;
  }

  // ---------------------------------------------------------------------
  // 补注入批次：修饰键 down → 键 down → 键 up → 修饰键 up
  // ---------------------------------------------------------------------
  std::vector<LetterJumpChordEvent> BuildChord(unsigned keyVk,
                                               bool keyExtended) const {
    const std::vector<LetterJumpChordEvent> edges = OwnedEdges();
    std::vector<LetterJumpChordEvent> events;
    events.reserve(edges.size() * 2 + 2);
    for (const auto& edge : edges)
      events.push_back(edge);
    events.push_back(LetterJumpChordEvent{keyVk, keyExtended, false});
    events.push_back(LetterJumpChordEvent{keyVk, keyExtended, true});
    for (auto it = edges.rbegin(); it != edges.rend(); ++it)
      events.push_back(LetterJumpChordEvent{it->vk, it->extended, true});
    return events;
  }

  void Clear() {
    edges_ = {};
    held_.clear();
    synthetic_.clear();
    last_ = Last{};
    order_ = 0;
  }

 private:
  struct Edge {
    bool active = false;
    unsigned vk = 0;
    bool extended = false;
    unsigned long long order = 0;
  };
  struct Held {
    unsigned vk = 0;
    bool extended = false;
    unsigned long long expires = 0;
  };
  struct Synthetic {
    unsigned vk = 0;
    bool extended = false;
    bool up = false;
    unsigned long long expires = 0;
  };
  struct Last {
    unsigned vk = 0;
    bool extended = false;
    bool up = false;
    bool valid = false;
  };

  void ExpireHeld(unsigned long long now) {
    for (auto it = held_.begin(); it != held_.end();) {
      if (it->expires <= now)
        it = held_.erase(it);
      else
        ++it;
    }
  }

  void ExpireSynthetic(unsigned long long now) {
    for (auto it = synthetic_.begin(); it != synthetic_.end();) {
      if (it->expires <= now)
        it = synthetic_.erase(it);
      else
        ++it;
    }
  }

  std::array<Edge, kEdgeSlots> edges_{};
  std::vector<Held> held_{};
  std::vector<Synthetic> synthetic_{};
  Last last_{};
  unsigned long long order_ = 0;
};

}  // namespace nova::tsf
