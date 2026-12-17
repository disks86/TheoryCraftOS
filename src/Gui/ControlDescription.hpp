/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// What a control tells about itself to a program that works the interface in the user's place (the assistant's tools, a screen reader): what it is, what it
// says, what it holds, and the things inside it that are no controls of their own (the rows of a list, the menus of a menu bar, the days of a calendar).
// Control::describe() fills one; the UI lock must be held.
#pragma once
#include "Gui/GuiTypes.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/Move.hpp"
#include "Utility/String.hpp"

namespace gui {

class ControlDescription {
 public:
  enum class Mark : uint8_t { None, Off, On };         // of a check box, a switch, a menu item that can be ticked
  enum class Opens : uint8_t { No, Closed, Open };     // of a thing with more below it

  // Something inside a control.
  struct Part {
    // How it is reached: on its own place, or in a popup that the whole control opens, or another part (from >= 0: its index).
    static constexpr int32_t kItself = -1, kControl = -2;

    explicit Part(allocators::IAllocator& allocator) : text(allocator) {}
    String text;                     // all of it: "File > Save (Ctrl+S)", "letter.txt | 12 KB"
    uint32_t name_at = 0, name_size = 0;
    Rect2D area;                     // where it is on the control; empty: not on show now (Control::reveal_part(key) may bring it there)
    uint32_t key = 0;                // the control's own number for it
    int32_t from = kItself;
    bool selected = false, enabled = true;
    Mark mark = Mark::None;
    Opens opens = Opens::No;
    StringView name() const { return text.view().substr(name_at, name_size); }      // what it is called by: "Save", "letter.txt"
  };

  // Keeps at most `max_parts` of the parts and `max_value` bytes of the value. With `wanted`, only the parts of that name are kept (and all are looked at).
  explicit ControlDescription(allocators::IAllocator& allocator, uint32_t max_parts = kAll, uint64_t max_value = 4096, StringView wanted = StringView())
      : text(allocator), value(allocator), parts(allocator), allocator_(allocator), wanted_(plain(wanted)), max_parts_(max_parts), max_value_(max_value) {}
  static constexpr uint32_t kAll = ~0u;

  // --- For the control.
  void is(StringView what, StringView says = StringView()) {
    kind = what;
    lost_ |= !text.assign(says);
  }
  // Text longer than max_value is cut: at its end, or (keep_end: a terminal, whose last lines matter) at its start.
  void holds(StringView what, bool keep_end = false) {
    has_value = true;
    value_size = what.size();
    if (what.size() > max_value_) {
      uint64_t at = keep_end ? what.size() - max_value_ : max_value_;
      while (at > 0 && at < what.size() && (static_cast<uint8_t>(what[at]) & 0xC0) == 0x80) keep_end ? ++at : --at;      // (no half characters)
      what = keep_end ? what.without_prefix(at) : what.first(at);
    }
    lost_ |= !value.assign(what);
  }
  void holds_number(int64_t number) {
    has_value = true;
    value.clear();
    lost_ |= !value.append_int(number);
    value_size = value.size();
  }
  void ranges(int64_t low, int64_t high) { has_range = true, lowest = low, highest = high; }
  uint64_t max_value() const { return max_value_; }
  // Whether parts past those kept are still of interest: a control with very many may stop at false.
  bool wants_more() const { return !wanted_.empty() || parts.count() < max_parts_; }
  // Whether one part is looked for by its name, and whether this is the name: a control with very many need not read what the others say.
  bool looks_for_name() const { return !wanted_.empty(); }
  bool wants(StringView name) const { return wanted_.empty() || same_name(name, wanted_); }
  // Adds a part called `name`, with `after` behind it and `before` (what it is in) in front. The part to say more about, or null if it is not kept.
  Part* add(StringView name, const Rect2D& area, uint32_t key, StringView after = StringView(), StringView before = StringView()) {
    ++part_count;
    if (!wanted_.empty() ? !same_name(name, wanted_) && !same_path(before, name) : parts.count() >= max_parts_) return nullptr;
    Part part(allocator_);
    if (!(before.empty() || (part.text.append(before) && part.text.append(" > ")))) [[unlikely]] return lose();
    part.name_at = static_cast<uint32_t>(part.text.size());
    part.name_size = static_cast<uint32_t>(name.size());
    if (!part.text.append(name) || !part.text.append(after) || !parts.push_back(util::move(part))) [[unlikely]] return lose();
    Part* kept = parts.get(parts.count() - 1);
    if (area.width && area.height) kept->area = area;      // (what is scrolled out of view is nowhere, not a line at the edge)
    kept->key = key;
    return kept;
  }

  // --- For who asked.
  bool complete() const { return !lost_; }      // false: memory ran out, and something is missing

  // Names as people (and models) write them: without regard to case, and to the dots of "Save As...".
  static StringView plain(StringView name) {
    name = name.trimmed();
    return name.ends_with("...") ? name.first(name.size() - 3) : name;
  }
  static bool same_name(StringView a, StringView b) { return plain(a).equals_ignore_case(plain(b)); }

  StringView kind = "control";
  String text, value;
  uint64_t value_size = 0;             // of the whole value
  bool has_value = false, has_range = false, read_only = false;
  bool secret = false;                 // a password: the value is not told
  bool whole = false;                  // the controls inside it are its own workings and not told separately
  bool foreign = false;                // it shows a program of its own, which alone knows what is in it
  bool plumbing = false;               // it only holds or serves others (a panel, a scroll bar)
  Mark mark = Mark::None;
  int64_t lowest = 0, highest = 0;
  List<Part> parts;
  uint32_t part_count = 0;             // of all it has, kept or not

 private:
  Part* lose() {
    lost_ = true;
    return nullptr;
  }
  // Whether the name wanted is the whole path: "File > Save".
  bool same_path(StringView before, StringView name) const {
    const uint64_t at = wanted_.rfind('>');
    if (at == StringView::npos || before.empty()) return false;
    if (!same_name(wanted_.substr(at + 1), name)) return false;
    const StringView parent = wanted_.first(at).trimmed();
    return same_name(parent, before) || (before.size() > parent.size() && same_name(before.substr(before.size() - parent.size()), parent));
  }

  allocators::IAllocator& allocator_;
  StringView wanted_;
  uint32_t max_parts_;
  uint64_t max_value_;
  bool lost_ = false;
};

}  // namespace gui
