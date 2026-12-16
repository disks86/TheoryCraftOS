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

#include "Desktop/ChatView.hpp"
#include "Gui/ClipboardText.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Kernel/Clipboard.hpp"
#include "Utility/Move.hpp"

namespace desktop {

using namespace gui;

namespace {
constexpr int32_t kGlyph = Painter::kGlyphWidth;
constexpr uint8_t kHome = 0x4A, kEnd = 0x4D;      // (HID usages)

bool continues(char c) { return (static_cast<uint8_t>(c) & 0xC0) == 0x80; }      // (a byte inside a UTF-8 character)

// The bytes of the first `count` characters of `text`.
uint64_t characters(StringView text, uint64_t count) {
  uint64_t at = 0;
  for (; at < text.size() && count; --count) {
    ++at;
    while (at < text.size() && continues(text[at])) ++at;
  }
  return at;
}
}  // namespace

ChatView::ChatView(allocators::IAllocator& allocator)
    : Control(allocator), bar_(allocator, Orientation::Vertical), menu_(allocator), text_(allocator), fresh_(allocator), copied_(allocator), styles_(allocator), fresh_styles_(allocator), lines_(allocator) {
  add(&bar_);
  bar_.set_step(kLineHeight * 3);
  bar_.on_value_changed(Handler::immediate(&ChatView::on_scrolled, this));
  copy_item_ = menu_.add_item("Copy", {&ChatView::on_copy, this}, "Ctrl+C");
  all_item_ = menu_.add_item("Select All", {&ChatView::on_select_all, this}, "Ctrl+A");
  menu_.on_opening(Handler::immediate(&ChatView::on_menu, this));
  set_context_menu(&menu_);
}

// --- The content ------------------------------------------------------------

void ChatView::begin() {
  UiGuard lock(this);
  fresh_.clear();
  fresh_styles_.clear();
}

bool ChatView::put(StringView text, uint8_t style) {
  const uint64_t had = fresh_.size();
  if (had + text.size() > UINT32_MAX / 2 || !fresh_.append(text)) [[unlikely]] return false;
  if (!fresh_styles_.append_filled(text.size(), [&](ByteView to) {
        to.fill(style);
        return true;
      })) [[unlikely]] {
    fresh_.truncate(had);
    return false;
  }
  return true;
}

void ChatView::add_heading(StringView text) {
  UiGuard lock(this);
  (void)((fresh_.empty() || put("\n", kPlain)) && put(text, kBold) && put("\n", kPlain));
}

void ChatView::add_note(StringView text) {
  UiGuard lock(this);
  (void)(put(text, kQuiet) && put("\n", kPlain));
}

// One line with **bold** and `code` in it.
void ChatView::put_line(StringView line, uint8_t style) {
  uint64_t start = 0;
  for (uint64_t i = 0; i < line.size();) {
    const bool bold = (line.without_prefix(i).starts_with("**") || line.without_prefix(i).starts_with("__")) && !(style & kCode);
    const bool code = line[i] == '`';
    if (!bold && !code) {
      ++i;
      continue;
    }
    // A mark that begins something needs its other half later in the line (or it is just a character): "2 ** 3".
    const uint64_t length = bold ? 2 : 1;
    const uint8_t kind = bold ? kBold : kCode;
    const StringView mark = line.substr(i, length);
    if (!(style & kind) && line.without_prefix(i + length).find(mark) == StringView::npos) {
      i += length;
      continue;
    }
    (void)put(line.substr(start, i - start), style);
    style = static_cast<uint8_t>(style ^ kind);
    i += length;
    start = i;
  }
  (void)put(line.without_prefix(start), style);
}

void ChatView::add_text(StringView text, bool markup) {
  UiGuard lock(this);
  bool code = false;
  while (!text.empty()) {
    const uint64_t end = text.find('\n');
    StringView line = end == StringView::npos ? text : text.first(end);
    text = end == StringView::npos ? StringView() : text.without_prefix(end + 1);
    if (line.ends_with('\r')) line = line.without_suffix(1);
    if (markup && line.trimmed().starts_with("```")) {
      code = !code;
      continue;
    }
    if (!markup || code) {
      (void)put(line, code ? kCode : kPlain);
    } else {
      uint64_t level = 0;
      while (level < line.size() && line[level] == '#') ++level;
      const bool heading = level > 0 && level <= 6 && level < line.size() && line[level] == ' ';
      put_line(heading ? line.without_prefix(level + 1) : line, heading ? kBold : kPlain);
    }
    (void)put("\n", code ? kCode : kPlain);
  }
}

void ChatView::end() {
  UiGuard lock(this);
  // What was selected stays so if it is still there.
  uint64_t same = 0;
  while (same < text_.size() && same < fresh_.size() && text_.view()[same] == fresh_.view()[same]) ++same;
  if (same == text_.size() && same == fresh_.size() && styles_.size() == fresh_styles_.size()) return;      // (nothing new: no repaint)
  if (anchor_ > same || caret_ > same) anchor_ = caret_ = 0;
  String text = util::move(text_);
  text_ = util::move(fresh_);
  fresh_ = util::move(text);
  styles_.clear();
  (void)styles_.append(fresh_styles_.view());
  columns_ = 0;
  if (bounds().width) layout();
  invalidate();
}

// --- Lines ------------------------------------------------------------------

Rect2D ChatView::body() const {
  const int32_t width = static_cast<int32_t>(bounds().width) - 2 * kBorder - ScrollBar::kThickness, height = static_cast<int32_t>(bounds().height) - 2 * kBorder;
  return {kBorder, kBorder, static_cast<uint32_t>(width > 0 ? width : 0), static_cast<uint32_t>(height > 0 ? height : 0)};
}

void ChatView::wrap() {
  const StringView all = text_;
  lines_.clear();
  uint64_t at = 0;
  while (at < all.size()) {
    uint64_t end = all.find('\n', at);
    if (end == StringView::npos) end = all.size();
    const bool code = at < styles_.size() && (styles_.view()[at] & kCode);
    do {
      uint64_t take = characters(all.substr(at, end - at), columns_);
      if (at + take < end && !code) {      // break at the last blank that fits, if there is one
        uint64_t blank = take;
        while (blank > 0 && all[at + blank] != ' ') --blank;
        take = blank ? blank : take;
      }
      if (!lines_.push_back(Line{static_cast<uint32_t>(at), static_cast<uint32_t>(take)})) [[unlikely]] return;
      at += take;
      if (!code && at < end && all[at] == ' ') ++at;
    } while (at < end);
    at = end + 1;
  }
}

void ChatView::update_bar() {
  const int32_t page = static_cast<int32_t>(body().height);
  const uint64_t total = lines_.count() * static_cast<uint64_t>(kLineHeight) + 2 * kPad;
  syncing_ = true;
  bar_.set_metrics(total < INT32_MAX ? static_cast<int32_t>(total) : INT32_MAX, page);
  if (follow_) bar_.set_value(bar_.maximum_value());
  syncing_ = false;
}

void ChatView::layout() {
  const Rect2D area = body();
  place(bar_, {static_cast<int32_t>(bounds().width) - kBorder - ScrollBar::kThickness, kBorder, static_cast<uint32_t>(ScrollBar::kThickness), area.height});
  const int32_t wide = (static_cast<int32_t>(area.width) - 2 * kPad) / kGlyph;
  const uint32_t columns = wide < 8 ? 8 : static_cast<uint32_t>(wide);
  if (columns == columns_ && bar_.page() == static_cast<int32_t>(area.height)) return;
  if (columns != columns_) {
    columns_ = columns;
    wrap();
  }
  update_bar();
}

uint32_t ChatView::offset_at(int32_t x, int32_t y) const {
  if (lines_.count() == 0) return 0;
  int64_t row = (int64_t{y} - kBorder - kPad + bar_.value()) / kLineHeight;
  if (y - kBorder - kPad + bar_.value() < 0) return 0;
  if (row >= static_cast<int64_t>(lines_.count())) return static_cast<uint32_t>(text_.size());
  const Line& line = lines_[static_cast<uint64_t>(row)];
  const int32_t column = (x - kBorder - kPad + kGlyph / 2) / kGlyph;
  return line.start + static_cast<uint32_t>(characters(text_.view().substr(line.start, line.length), column > 0 ? static_cast<uint64_t>(column) : 0));
}

// --- Painting ---------------------------------------------------------------

void ChatView::paint(Painter& painter) {
  const Theme& theme = painter.theme();
  const Rect2D whole{0, 0, bounds().width, bounds().height}, area = body();
  painter.bevel(whole, true);
  painter.fill(area, theme.field);
  painter.push_frame(area);
  const uint32_t from = anchor_ < caret_ ? anchor_ : caret_, to = anchor_ < caret_ ? caret_ : anchor_;
  const int32_t scroll = bar_.value();
  for (uint64_t i = static_cast<uint64_t>(scroll > kPad ? (scroll - kPad) / kLineHeight : 0); i < lines_.count(); ++i) {
    const int32_t y = kPad + static_cast<int32_t>(i) * kLineHeight - scroll;
    if (y >= static_cast<int32_t>(area.height)) break;
    const Line& line = lines_[i];
    const StringView text = text_.view().substr(line.start, line.length);
    const uint8_t first = line.start < styles_.size() ? styles_.view()[line.start] : uint8_t{kPlain};
    const bool block = (first & kCode) && (line.start == 0 || text_.view()[line.start - 1] == '\n' || (styles_.view()[line.start - 1] & kCode));      // (a whole line of code, not a word)
    if (block) painter.fill({kPad - 2, y - 1, area.width - 2 * kPad + 4, static_cast<uint32_t>(kLineHeight)}, theme.face);
    int32_t x = kPad;
    for (uint64_t at = 0; at < text.size();) {      // a run of one style, all selected or all not
      const uint64_t place = line.start + at;
      const uint8_t style = styles_.view()[place];
      const bool selected = place >= from && place < to;
      uint64_t n = 1;
      while (at + n < text.size() && styles_.view()[place + n] == style && (place + n >= from && place + n < to) == selected) ++n;
      const StringView run = text.substr(at, n);
      const int32_t width = Painter::text_width(run);
      const Rect2D behind{x, y - 1, static_cast<uint32_t>(width), static_cast<uint32_t>(kLineHeight)};
      if (selected) painter.fill(behind, theme.selection);
      else if ((style & kCode) && !block) painter.fill(behind, theme.face);
      const uint32_t color = selected ? theme.selection_text : (style & kQuiet) ? theme.disabled_text : theme.text;
      painter.text(x, y, run, color);
      if (style & kBold) painter.text(x + 1, y, run, color);      // (the face has no bold of its own: drawn twice)
      x += width;
      at += n;
    }
  }
  painter.pop_frame();
  if (focused()) painter.focus_frame({area.x + 1, area.y + 1, area.width > 2 ? area.width - 2 : 0, area.height > 2 ? area.height - 2 : 0});
}

// --- Input ------------------------------------------------------------------

CursorShape ChatView::cursor_shape(int32_t x, int32_t y) const { return contains(body(), x, y) ? CursorShape::IBeam : CursorShape::Arrow; }

void ChatView::on_mouse_down(const MouseArgs& args) {
  if (args.button != MouseButton::Left) return;
  caret_ = anchor_ = offset_at(args.x, args.y);
  dragging_ = true;
  invalidate();
}

void ChatView::on_mouse_move(const MouseArgs& args) {
  if (!dragging_) return;
  if (args.y < kBorder) bar_.set_value(bar_.value() - kLineHeight);      // (beyond the edge it scrolls on)
  if (args.y > static_cast<int32_t>(bounds().height) - kBorder) bar_.set_value(bar_.value() + kLineHeight);
  caret_ = offset_at(args.x, args.y);
  invalidate();
}

void ChatView::on_mouse_up(const MouseArgs& args) {
  if (args.button == MouseButton::Left) dragging_ = false;
}

StringView ChatView::selection() const {
  const uint32_t from = anchor_ < caret_ ? anchor_ : caret_, to = anchor_ < caret_ ? caret_ : anchor_;
  return text_.view().substr(from, to - from);
}

bool ChatView::copy_selection() {
  UiGuard lock(this);
  return has_selection() && clipboard_put_text(clipboard(), &copied_, selection());
}

void ChatView::select_all() {
  UiGuard lock(this);
  anchor_ = 0, caret_ = static_cast<uint32_t>(text_.size());
  invalidate();
}

bool ChatView::on_key(const KeyArgs& args) {
  using namespace hardware;
  const bool ctrl = args.modifiers & modifier::kControl;
  if (ctrl && args.usage == key::kA + ('c' - 'a')) return (void)copy_selection(), true;
  if (ctrl && args.usage == key::kA) return select_all(), true;
  const int32_t page = bar_.page() > kLineHeight ? bar_.page() - kLineHeight : kLineHeight;
  switch (args.usage) {
    case key::kUp: bar_.set_value(bar_.value() - kLineHeight); return true;
    case key::kDown: bar_.set_value(bar_.value() + kLineHeight); return true;
    case key::kPageUp: bar_.set_value(bar_.value() - page); return true;
    case key::kPageDown: bar_.set_value(bar_.value() + page); return true;
    case kHome: bar_.set_value(0); return true;
    case kEnd: bar_.set_value(bar_.maximum_value()); return true;
    default: return false;
  }
}

void ChatView::on_scrolled(void* self, Control&) {
  ChatView& v = *static_cast<ChatView*>(self);
  if (!v.syncing_) v.follow_ = v.at_end();
  v.invalidate();
}
void ChatView::on_copy(void* self, Control&) { (void)static_cast<ChatView*>(self)->copy_selection(); }
void ChatView::on_select_all(void* self, Control&) { static_cast<ChatView*>(self)->select_all(); }
void ChatView::on_menu(void* self, Control&) {
  ChatView& v = *static_cast<ChatView*>(self);
  if (v.copy_item_) v.copy_item_->set_enabled(v.has_selection());
  if (v.all_item_) v.all_item_->set_enabled(!v.text_.empty());
}

void ChatView::describe(gui::ControlDescription* out) const {
  out->is("conversation");
  out->holds(text_, true);
}

}  // namespace desktop
