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

// The panel that opens from <input type=color>. Like DatePicker this is the model: the painter draws it (PaintBuilder::paint_colors), and the page hands it the
// keys and the pointer while it is open.
//
// There are swatches (the colours of the field's <datalist>, if it has one with colours, else a palette), a bar for each of red, green and blue, the colour as
// #rrggbb, and a button that closes it. Every change is the field's value at once; Escape gives it back what it had.
//
// Keys: Tab goes from part to part, arrows move among the swatches and along a bar (Page Up and Page Down by 16, Home and End to its ends), digits and letters
// type a colour from any part, Enter closes it.
#pragma once
#include <stdint.h>

#include "Browser/DatePicker.hpp"
#include "Dom/Form.hpp"
#include "Paint/DisplayList.hpp"
#include "Utility/String.hpp"

namespace browser {

class ColorPanel {
 public:
  using Key = DatePicker::Key;
  using Outcome = DatePicker::Outcome;
  enum class Part : uint8_t { Swatches, Red, Green, Blue, Code, Done };

  explicit ColorPanel(allocators::IAllocator& allocator) : value_(allocator) {}
  ColorPanel(const ColorPanel&) = delete;
  ColorPanel& operator=(const ColorPanel&) = delete;

  void open(const dom::Node* input);
  void close() { open_for_ = 0; }
  uint32_t open_for() const { return open_for_; }
  StringView value();        // #rrggbb
  uint32_t color() const { return color_; }   // 0xRRGGBB

  // As DatePicker::place().
  void place(const paint::IRect& field, int32_t row, int32_t width, int32_t top, int32_t bottom, bool in_window);
  bool in_window() const { return in_window_; }
  const paint::IRect& panel() const { return panel_; }

  // What is in it, for the painter (the coordinates as for DatePicker::Item).
  static constexpr uint32_t kColumns = 10, kMostSwatches = 40, kNoSwatch = ~uint32_t{0};
  uint32_t swatches() const { return count_; }
  uint32_t swatch_color(uint32_t i) const { return i < count_ ? swatches_[i] : 0; }
  paint::IRect swatch(uint32_t i) const;
  uint32_t marked() const { return marked_; }               // the one the keys are on, or kNoSwatch
  Part part() const { return part_; }
  paint::IRect bar(uint32_t channel) const;                 // 0 red, 1 green, 2 blue
  int32_t level(uint32_t channel) const { return static_cast<int32_t>(color_ >> (16 - 8 * channel) & 255); }
  uint32_t color_at(uint32_t channel, int32_t level) const; // the colour with that much of one of them
  paint::IRect sample() const;
  paint::IRect code() const;
  void code_text(char out[8]) const;                        // "#12ab__": what has been typed so far
  paint::IRect done() const;

  Outcome key(Key key, char character, bool shift);
  // The pointer: a press in the panel, its moves while the button is down, and the release.
  Outcome press(int32_t x, int32_t y);
  Outcome drag(int32_t x);
  void release() { dragged_ = kNotDragged; }
  bool dragging() const { return dragged_ != kNotDragged; }

 private:
  static constexpr uint32_t kNotDragged = 3;
  Outcome take(uint32_t color);
  void mark_color();

  uint32_t open_for_ = 0;
  uint32_t color_ = 0, original_ = 0;
  uint32_t swatches_[kMostSwatches] = {};
  uint32_t count_ = 0, marked_ = kNoSwatch;
  Part part_ = Part::Swatches;
  uint32_t typed_ = 0, typed_digits_ = 0;
  uint32_t dragged_ = kNotDragged;
  String value_;
  paint::IRect panel_;
  bool in_window_ = false;
  int32_t row_ = 22;
};

}  // namespace browser
