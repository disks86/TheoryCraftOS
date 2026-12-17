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

#include "Browser/ColorPanel.hpp"

#include "Browser/Css.hpp"

namespace browser {

using paint::IRect;

namespace {

constexpr int32_t kPad = 8, kCell = 22, kLabel = 18, kNumber = 30;

// Greys, then ten hues: light, plain, dark.
constexpr uint32_t kPalette[] = {
    0x000000, 0x1C1C1C, 0x393939, 0x555555, 0x717171, 0x8E8E8E, 0xAAAAAA, 0xC6C6C6, 0xE3E3E3, 0xFFFFFF, 0xFFB3B3, 0xFFD9B3, 0xFFF5B3, 0xC8F0B3,
    0xB3F0D9, 0xB3ECFF, 0xB3CCFF, 0xCCB3FF, 0xFFB3EC, 0xE0C9B1, 0xFF0000, 0xFF8000, 0xFFE000, 0x40C000, 0x00C080, 0x00B8E6, 0x0055FF, 0x7F00FF,
    0xFF00BF, 0x996633, 0x990000, 0x994D00, 0x998600, 0x267300, 0x00734D, 0x006E8A, 0x003399, 0x4C0099, 0x990073, 0x5C3D1F};
static_assert(sizeof(kPalette) / sizeof(kPalette[0]) == ColorPanel::kMostSwatches);

bool inside(const IRect& r, int32_t x, int32_t y) { return x >= r.x && x < r.right() && y >= r.y && y < r.bottom(); }
int32_t held(int32_t v, int32_t low, int32_t high) { return v < low ? low : v > high ? high : v; }

bool color_of(StringView text, uint32_t* color) {
  uint32_t argb = 0;
  if (!parse_css_color(text.trimmed(), &argb)) return false;
  *color = argb & 0xFFFFFFu;
  return true;
}

}  // namespace

void ColorPanel::open(const dom::Node* input) {
  open_for_ = input->serial;
  String text(value_.allocator());
  dom::get_value(input, &text);
  color_ = 0;
  (void)color_of(text.view(), &color_);
  original_ = color_;
  count_ = 0;
  StringView list;
  const dom::Node* offers = dom::get_attribute(input, "list", &list) ? input->owner->element_by_id(list) : nullptr;
  if (offers && offers->is_tag("datalist"))
    for (const dom::Node* n = offers->first_child; n && count_ < kMostSwatches; n = dom::next_in_tree(n, offers)) {
      if (!n->is_tag("option") || dom::has_attribute(n, "disabled")) continue;
      dom::option_value(n, &text);
      uint32_t color;
      if (color_of(text.view(), &color)) swatches_[count_++] = color;
    }
  if (count_ == 0)
    for (const uint32_t color : kPalette) swatches_[count_++] = color;
  part_ = Part::Swatches;
  typed_ = typed_digits_ = 0;
  dragged_ = kNotDragged;
  mark_color();
}

void ColorPanel::mark_color() {
  marked_ = kNoSwatch;
  for (uint32_t i = count_; i > 0; --i)
    if (swatches_[i - 1] == color_) marked_ = i - 1;
}

StringView ColorPanel::value() {
  static constexpr char kDigits[] = "0123456789abcdef";
  char text[7] = {'#'};
  for (uint32_t i = 0; i < 6; ++i) text[i + 1] = kDigits[color_ >> (20 - 4 * i) & 15];
  return value_.assign(StringView(text, 7)) ? value_.view() : StringView();
}

void ColorPanel::place(const IRect& field, int32_t row, int32_t width, int32_t top, int32_t bottom, bool in_window) {
  in_window_ = in_window;
  row_ = row < 18 ? 18 : row > 60 ? 60 : row;
  const int32_t lines = static_cast<int32_t>((count_ + kColumns - 1) / kColumns);
  panel_.width = static_cast<int32_t>(kColumns) * kCell + 2 * kPad;
  panel_.height = lines * kCell + 4 * row_ + 4 * kPad;
  panel_.x = field.x + panel_.width > width ? width - panel_.width : field.x;
  if (panel_.x < 0) panel_.x = 0;
  panel_.y = field.bottom();
  if (panel_.bottom() > bottom && field.y - panel_.height >= top) panel_.y = field.y - panel_.height;
}

IRect ColorPanel::swatch(uint32_t i) const {
  return {panel_.x + kPad + static_cast<int32_t>(i % kColumns) * kCell, panel_.y + kPad + static_cast<int32_t>(i / kColumns) * kCell, kCell, kCell};
}
IRect ColorPanel::bar(uint32_t channel) const {
  return {panel_.x + kPad + kLabel, panel_.bottom() - 2 * kPad - (4 - static_cast<int32_t>(channel)) * row_, panel_.width - 2 * kPad - kLabel - kNumber, row_};
}
IRect ColorPanel::sample() const { return {panel_.x + kPad, panel_.bottom() - kPad - row_ + 1, 2 * kCell - 6, row_ - 2}; }
IRect ColorPanel::code() const { return {panel_.x + kPad + 2 * kCell, panel_.bottom() - kPad - row_, 4 * kCell, row_}; }
IRect ColorPanel::done() const { return {panel_.right() - kPad - 3 * kCell, panel_.bottom() - kPad - row_, 3 * kCell, row_}; }

uint32_t ColorPanel::color_at(uint32_t channel, int32_t level) const {
  const uint32_t shift = 16 - 8 * (channel < 3 ? channel : 2);
  return (color_ & ~(0xFFu << shift)) | static_cast<uint32_t>(held(level, 0, 255)) << shift;
}

void ColorPanel::code_text(char out[8]) const {
  static constexpr char kDigits[] = "0123456789abcdef";
  const uint32_t shown = typed_digits_ ? typed_ << 4 * (6 - typed_digits_) : color_;
  out[0] = '#';
  for (uint32_t i = 0; i < 6; ++i) out[i + 1] = typed_digits_ && i >= typed_digits_ ? '_' : kDigits[shown >> (20 - 4 * i) & 15];
  out[7] = 0;
}

ColorPanel::Outcome ColorPanel::take(uint32_t color) {
  Outcome out;
  out.changed = color != color_;
  color_ = color;
  typed_ = typed_digits_ = 0;
  return out;
}

ColorPanel::Outcome ColorPanel::press(int32_t x, int32_t y) {
  dragged_ = kNotDragged;
  for (uint32_t i = 0; i < count_; ++i) {
    if (!inside(swatch(i), x, y)) continue;
    part_ = Part::Swatches;
    marked_ = i;
    return take(swatches_[i]);
  }
  for (uint32_t c = 0; c < 3; ++c) {
    if (!inside(bar(c), x, y)) continue;
    part_ = static_cast<Part>(static_cast<uint32_t>(Part::Red) + c);
    dragged_ = c;
    return drag(x);
  }
  if (inside(code(), x, y)) part_ = Part::Code;
  Outcome out;
  out.close = inside(done(), x, y);
  return out;
}

ColorPanel::Outcome ColorPanel::drag(int32_t x) {
  if (dragged_ >= 3) return {};
  const IRect r = bar(dragged_);
  const Outcome out = take(color_at(dragged_, (held(x, r.x, r.right() - 1) - r.x) * 255 / (r.width - 1)));
  mark_color();
  return out;
}

ColorPanel::Outcome ColorPanel::key(Key key, char character, bool shift) {
  Outcome out;
  const bool bars = part_ == Part::Red || part_ == Part::Green || part_ == Part::Blue;
  const uint32_t channel = bars ? static_cast<uint32_t>(part_) - static_cast<uint32_t>(Part::Red) : 0;
  const auto slide = [&](int32_t to) {
    const Outcome moved = take(color_at(channel, to));
    mark_color();
    return moved;
  };
  const auto mark = [&](int64_t to) {
    marked_ = static_cast<uint32_t>(to < 0 ? 0 : to >= count_ ? count_ - 1 : to);
    return take(swatches_[marked_]);
  };
  const int64_t at = marked_ == kNoSwatch ? -1 : marked_;
  const int32_t now = level(channel);
  switch (key) {
    case Key::Escape:
      if (typed_digits_) {   // (first what is being typed)
        typed_ = typed_digits_ = 0;
        return out;
      }
      out = take(original_);
      out.close = true;
      return out;
    case Key::Tab: {
      const int32_t parts = static_cast<int32_t>(Part::Done) + 1;
      part_ = static_cast<Part>((static_cast<int32_t>(part_) + (shift ? parts - 1 : 1)) % parts);
      typed_ = typed_digits_ = 0;
      return out;
    }
    case Key::Enter: out.close = true; return out;
    case Key::Left:
    case Key::Right: {
      const int32_t by = key == Key::Right ? 1 : -1;
      return bars ? slide(now + by) : part_ == Part::Swatches ? mark(at < 0 ? 0 : at + by) : out;
    }
    case Key::Up:
    case Key::Down:
      if (bars) return slide(now + (key == Key::Up ? 1 : -1));
      if (part_ == Part::Swatches) {
        const int64_t to = at < 0 ? 0 : at + (key == Key::Down ? 1 : -1) * static_cast<int64_t>(kColumns);
        return to < 0 || to >= count_ ? out : mark(to);
      }
      return out;
    case Key::PageUp:
    case Key::PageDown: return bars ? slide(now + (key == Key::PageUp ? 16 : -16)) : out;
    case Key::Home: return bars ? slide(0) : part_ == Part::Swatches ? mark(0) : out;
    case Key::End: return bars ? slide(255) : part_ == Part::Swatches ? mark(count_ - 1) : out;
    case Key::Character: break;
  }
  if (character == ' ') {
    out.close = part_ == Part::Done;
    return part_ == Part::Swatches && at < 0 ? mark(0) : out;
  }
  if (character == '#') {
    part_ = Part::Code;
    typed_ = typed_digits_ = 0;
    return out;
  }
  const char lower = character >= 'A' && character <= 'F' ? static_cast<char>(character + 32) : character;
  const bool number = lower >= '0' && lower <= '9';
  if (!number && !(lower >= 'a' && lower <= 'f')) return out;
  part_ = Part::Code;
  typed_ = typed_ << 4 | static_cast<uint32_t>(number ? lower - '0' : lower - 'a' + 10);
  if (++typed_digits_ < 6) return out;
  out = take(typed_);
  mark_color();
  return out;
}

}  // namespace browser
