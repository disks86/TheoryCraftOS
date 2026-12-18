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

#include "Gui/Controls/ToolButton.hpp"

#include "Hardware/Keyboard/KeyCodes.hpp"

namespace gui {

StringView ToolButton::name() const {
  static constexpr StringView kNames[] = {"Bold", "Italic", "Underline", "Strikethrough", "Align Left", "Center", "Align Right", "Justify", "Bulleted List", "Numbered List", "Decrease Indent", "Increase Indent",
                                          "New Slide", "Text Box", "Rectangle", "Ellipse", "Line", "Start from Beginning",
                                          "New Connection", "New Query", "Open", "Save", "Run Statement", "Run Script", "Stop", "Refresh",
                                          "Add Media", "Play", "Go to Start", "Previous Frame", "Next Frame", "Go to End", "Split Clip", "Export"};
  const uint32_t index = static_cast<uint32_t>(icon_);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : StringView();
}

void ToolButton::paint(Painter& painter) {
  const Theme& t = painter.theme();
  const Rect2D all{0, 0, bounds_.width, bounds_.height};
  const bool down = pressed_ || checked_;
  painter.fill(all, checked_ ? t.light : t.face);
  painter.bevel(all, down);
  const uint32_t color = enabled() ? t.text : t.disabled_text;
  // The picture is drawn in a 16 x 16 box in the middle (a pixel down and right while the button is down).
  const int32_t x = (static_cast<int32_t>(bounds_.width) - 16) / 2 + (down ? 1 : 0), y = (static_cast<int32_t>(bounds_.height) - 16) / 2 + (down ? 1 : 0);
  auto bar = [&](int32_t left, int32_t top, int32_t width, int32_t height = 1) {
    painter.fill({x + left, y + top, static_cast<uint32_t>(width), static_cast<uint32_t>(height)}, color);
  };
  switch (icon_) {
    case ToolGlyph::Bold:   // the letter, drawn twice a pixel apart
      painter.text(x + 3, y, "B", color);
      painter.text(x + 4, y, "B", color);
      break;
    case ToolGlyph::Italic:   // a slanted stem with its two serifs
      painter.line(x + 9, y + 3, x + 6, y + 12, color);
      bar(7, 3, 5);
      bar(4, 12, 5);
      break;
    case ToolGlyph::Underline:
      painter.text(x + 4, y - 1, "U", color);
      bar(3, 14, 10);
      break;
    case ToolGlyph::Strike:
      painter.text(x + 4, y, "S", color);
      bar(2, 8, 12);
      break;
    case ToolGlyph::AlignLeft:
    case ToolGlyph::AlignCenter:
    case ToolGlyph::AlignRight:
    case ToolGlyph::Justify: {
      // Five lines of text, the short ones standing where the alignment puts them.
      constexpr int32_t widths[5] = {12, 8, 12, 6, 10};
      for (int32_t row = 0; row < 5; ++row) {
        const int32_t width = icon_ == ToolGlyph::Justify ? 12 : widths[row];
        const int32_t left = icon_ == ToolGlyph::AlignLeft || icon_ == ToolGlyph::Justify ? 2 : icon_ == ToolGlyph::AlignRight ? 14 - width : 2 + (12 - width) / 2;
        bar(left, 3 + row * 2 + row / 2, width);
      }
      break;
    }
    case ToolGlyph::Bullets:
    case ToolGlyph::Numbers:
      for (int32_t row = 0; row < 3; ++row) {
        const int32_t top = 3 + row * 4;
        if (icon_ == ToolGlyph::Bullets) bar(2, top, 2, 2);
        else bar(2, top - 1, 1, 3 + row % 2);   // (ticks of different lengths stand for the numbers)
        bar(6, top, 8);
      }
      break;
    case ToolGlyph::Outdent:
    case ToolGlyph::Indent: {
      bar(2, 2, 12);
      bar(8, 5, 6);
      bar(8, 8, 6);
      bar(8, 11, 6);
      bar(2, 14, 12);
      // An arrow head: towards the text for more indent, away from it for less.
      const bool in = icon_ == ToolGlyph::Indent;
      for (int32_t i = 0; i < 3; ++i) bar(in ? 2 + i : 5 - i, 6 + i, 1, 5 - 2 * i);
      break;
    }
    case ToolGlyph::NewSlide:   // a slide with a plus at its corner
      painter.outline({x + 1, y + 4, 11, 9}, color);
      bar(10, 3, 5);
      bar(12, 1, 1, 5);
      break;
    case ToolGlyph::TextBox:   // a box with a letter in it
      painter.outline({x + 1, y + 2, 14, 12}, color);
      bar(5, 5, 6);
      bar(7, 5, 2, 7);
      break;
    case ToolGlyph::Rectangle:
      painter.outline({x + 1, y + 3, 14, 10}, color);
      painter.outline({x + 2, y + 4, 12, 8}, color);
      break;
    case ToolGlyph::Ellipse: {
      // The outline of an ellipse, a row at a time: where it starts on each of its eleven rows.
      constexpr int8_t kInset[11] = {5, 3, 2, 1, 1, 1, 1, 1, 2, 3, 5};
      for (int32_t row = 0; row < 11; ++row) {
        const int32_t left = kInset[row], span = (row == 0 || row == 10) ? 14 - 2 * left : row == 1 || row == 9 ? 2 : 1;
        bar(1 + left, 3 + row, span);
        bar(15 - left - span, 3 + row, span);
      }
      break;
    }
    case ToolGlyph::Line:
      painter.line(x + 2, y + 13, x + 13, y + 2, color);
      painter.line(x + 3, y + 13, x + 14, y + 2, color);
      break;
    case ToolGlyph::Play:   // a triangle that points right
      for (int32_t i = 0; i < 6; ++i) bar(4 + i, 2 + i, 1, 12 - 2 * i);
      break;
    case ToolGlyph::NewConnection:   // a drum with a plus at its corner
      painter.outline({x + 1, y + 4, 9, 11}, color);
      bar(2, 7, 7);
      bar(2, 10, 7);
      bar(10, 3, 5);
      bar(12, 1, 1, 5);
      break;
    case ToolGlyph::NewQuery:   // a page with a plus at its corner
      painter.outline({x + 1, y + 3, 9, 12}, color);
      bar(3, 7, 5);
      bar(3, 9, 5);
      bar(3, 11, 3);
      bar(10, 3, 5);
      bar(12, 1, 1, 5);
      break;
    case ToolGlyph::Open:   // a folder, open in front
      painter.outline({x + 1, y + 4, 12, 9}, color);
      bar(1, 2, 5, 2);
      painter.line(x + 3, y + 8, x + 1, y + 12, color);
      bar(3, 7, 12);
      painter.line(x + 14, y + 7, x + 12, y + 12, color);
      break;
    case ToolGlyph::Save:   // a disk
      painter.outline({x + 2, y + 2, 12, 12}, color);
      bar(5, 3, 6, 3);
      painter.outline({x + 4, y + 8, 8, 6}, color);
      break;
    case ToolGlyph::RunStatement:   // the triangle, before one line
      for (int32_t i = 0; i < 5; ++i) bar(2 + i, 3 + i, 1, 10 - 2 * i);
      bar(9, 7, 6, 2);
      break;
    case ToolGlyph::RunScript:   // the triangle, before a page of lines
      for (int32_t i = 0; i < 5; ++i) bar(2 + i, 3 + i, 1, 10 - 2 * i);
      for (int32_t row = 0; row < 4; ++row) bar(9, 3 + row * 3, 6);
      break;
    case ToolGlyph::Stop:
      bar(3, 3, 10, 10);
      break;
    case ToolGlyph::Refresh:   // an arrow that goes round
      bar(5, 3, 6);
      bar(3, 5, 1, 6);
      bar(4, 4, 1, 1);
      bar(4, 11, 1, 1);
      bar(5, 12, 6);
      bar(11, 11, 1, 1);
      bar(12, 8, 1, 3);
      bar(11, 1, 1, 5);
      bar(12, 2, 1, 3);
      bar(13, 3, 1, 1);
      break;
    case ToolGlyph::AddMedia:   // a strip of film with a plus at its corner
      painter.outline({x + 1, y + 4, 10, 10}, color);
      for (int32_t row = 0; row < 4; ++row) {
        bar(2, 5 + row * 2 + row / 2, 1);
        bar(9, 5 + row * 2 + row / 2, 1);
      }
      bar(11, 3, 5);
      bar(13, 1, 1, 5);
      break;
    case ToolGlyph::VideoPlay:   // a triangle that points right; two bars while it plays
      if (checked_) {
        bar(4, 3, 3, 10);
        bar(9, 3, 3, 10);
      } else {
        for (int32_t i = 0; i < 6; ++i) bar(4 + i, 2 + i, 1, 12 - 2 * i);
      }
      break;
    case ToolGlyph::GoToStart:   // a bar, and a triangle that points to it
      bar(3, 3, 2, 10);
      for (int32_t i = 0; i < 5; ++i) bar(6 + i, 8 - i, 1, 2 * i + 1);
      bar(11, 3, 1, 11);
      break;
    case ToolGlyph::PreviousFrame:   // a small triangle that points left, and a bar after it
      for (int32_t i = 0; i < 4; ++i) bar(4 + i, 8 - i, 1, 2 * i + 1);
      bar(10, 4, 2, 9);
      break;
    case ToolGlyph::NextFrame:   // a bar, and a small triangle that points right
      bar(4, 4, 2, 9);
      for (int32_t i = 0; i < 4; ++i) bar(8 + i, 5 + i, 1, 7 - 2 * i);
      break;
    case ToolGlyph::GoToEnd:   // a triangle that points to a bar
      bar(4, 3, 1, 11);
      for (int32_t i = 0; i < 5; ++i) bar(5 + i, 4 + i, 1, 9 - 2 * i);
      bar(11, 3, 2, 10);
      break;
    case ToolGlyph::SplitClip:   // a clip cut through by a line
      painter.outline({x + 1, y + 5, 14, 7}, color);
      bar(7, 1, 2, 15);
      break;
    case ToolGlyph::Export:   // an arrow out of a box
      painter.outline({x + 1, y + 3, 8, 10}, color);
      bar(5, 7, 9, 2);
      for (int32_t i = 0; i < 3; ++i) bar(11 + i, 5 + i, 1, 6 - 2 * i);
      break;
  }
  if (focused() && bounds_.width > 6 && bounds_.height > 6) painter.focus_frame({3, 3, bounds_.width - 6, bounds_.height - 6});
  if (focused()) painter.focus_frame({2, 2, bounds_.width - 4, bounds_.height - 4});
}

void ToolButton::on_mouse_down(const MouseArgs& args) {
  if (args.button != MouseButton::Left) return;
  held_ = pressed_ = true;
  invalidate();
}

void ToolButton::on_mouse_move(const MouseArgs& args) {
  const bool now = held_ && inside(args);
  if (now == pressed_) return;
  pressed_ = now;
  invalidate();
}

void ToolButton::on_mouse_up(const MouseArgs& args) {
  const bool fire_it = held_ && args.button == MouseButton::Left && inside(args);
  held_ = pressed_ = false;
  invalidate();
  if (fire_it) click();
}

bool ToolButton::on_key(const KeyArgs& args) {
  if (args.usage != hardware::key::kSpace && args.usage != hardware::key::kEnter) return false;
  click();
  return true;
}

void ToolButton::describe(ControlDescription* out) const {
  out->is("button", name());
  if (checked_) out->mark = ControlDescription::Mark::On;
}

}  // namespace gui
