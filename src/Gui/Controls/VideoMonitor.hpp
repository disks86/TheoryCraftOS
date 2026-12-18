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

// The monitor of the video editor: the frame at the playhead, as large as fits the control with the project's shape (the rest is
// dark). The program draws the frame at exactly picture_rect()'s size (VideoEditor/Render.hpp draws at any size), so nothing is scaled
// here. While the program plays, the monitor asks the window for a frame every `interval` microseconds and fires on_tick() as it is
// drawn: the program then takes the newest frame its player made (set_picture()).
#pragma once
#include "Gui/Control.hpp"

namespace gui {

class VideoMonitor : public Control {
 public:
  explicit VideoMonitor(allocators::IAllocator& allocator) : Control(allocator), caption_(allocator) {}

  // The shape of the frames (the project's size).
  void set_aspect(uint32_t width, uint32_t height);
  // Where a frame goes: the largest rectangle of that shape in the control, in the middle.
  Rect2D picture_rect() const;
  // The frame shown (it must stay valid until the next call; nullptr: none). It is drawn at its own size in picture_rect().
  void set_picture(const graphics::Surface* picture);
  // What the monitor shows, in words (the time of the frame): for describe().
  void set_caption(StringView text);
  StringView caption() const { return caption_.view(); }
  // While on, the window draws the monitor every `interval_us` and on_tick() fires each time (Handler::immediate: in the drawing).
  void set_playing(bool playing, uint64_t interval_us);
  bool playing() const { return playing_; }
  void on_tick(Handler handler) { UiGuard lock(this); tick_ = handler; }

  void paint(Painter& painter) override;
  void describe(ControlDescription* out) const override;

 protected:
  Size default_size() const override { return {480, 270}; }

 private:
  const graphics::Surface* picture_ = nullptr;
  uint32_t aspect_w_ = 16, aspect_h_ = 9;
  bool playing_ = false;
  uint64_t interval_us_ = 33333;
  Handler tick_;
  String caption_;
};

}  // namespace gui
