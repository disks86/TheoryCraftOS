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

#include "Gui/Controls/VideoMonitor.hpp"

#include "Gui/Window.hpp"

namespace gui {

void VideoMonitor::set_aspect(uint32_t width, uint32_t height) {
  UiGuard lock(this);
  aspect_w_ = width ? width : 16;
  aspect_h_ = height ? height : 9;
  invalidate();
}

Rect2D VideoMonitor::picture_rect() const {
  const int64_t w = bounds_.width > 4 ? bounds_.width - 4 : 0, h = bounds_.height > 4 ? bounds_.height - 4 : 0;
  // As wide as fits, unless that is too tall. (Even sizes: the renderer and the encoders like them.)
  int64_t pw = w, ph = aspect_w_ ? w * aspect_h_ / aspect_w_ : h;
  if (ph > h) {
    ph = h;
    pw = aspect_h_ ? h * aspect_w_ / aspect_h_ : w;
  }
  pw &= ~int64_t{1};
  ph &= ~int64_t{1};
  return {static_cast<int32_t>((int64_t{bounds_.width} - pw) / 2), static_cast<int32_t>((int64_t{bounds_.height} - ph) / 2), static_cast<uint32_t>(pw), static_cast<uint32_t>(ph)};
}

void VideoMonitor::set_picture(const graphics::Surface* picture) {
  UiGuard lock(this);
  picture_ = picture;
  invalidate();
}

void VideoMonitor::set_caption(StringView text) {
  UiGuard lock(this);
  if (!text.equals(caption_.view())) static_cast<void>(caption_.assign(text));
}

void VideoMonitor::set_playing(bool playing, uint64_t interval_us) {
  UiGuard lock(this);
  playing_ = playing;
  interval_us_ = interval_us ? interval_us : 33333;
  invalidate();
}

void VideoMonitor::paint(Painter& painter) {
  const Theme& t = painter.theme();
  const Rect2D all{0, 0, bounds_.width, bounds_.height};
  painter.fill(all, t.dark);
  painter.bevel(all, true);
  if (playing_) {
    fire(tick_);   // (the program puts the newest frame in)
    if (Window* w = window()) w->request_frame_interval(interval_us_);
    invalidate();   // (and the next one is drawn after the interval)
  }
  const Rect2D r = picture_rect();
  if (picture_ && picture_->valid() && r.width && r.height) {
    const uint32_t width = picture_->width < r.width ? picture_->width : r.width, height = picture_->height < r.height ? picture_->height : r.height;
    painter.image(*picture_, {0, 0, width, height}, r.x + static_cast<int32_t>((r.width - width) / 2), r.y + static_cast<int32_t>((r.height - height) / 2));
  } else if (r.width && r.height) {
    painter.fill(r, 0xFF000000u);   // (the picture itself: black, as a frame with nothing on it is)
  }
}

void VideoMonitor::describe(ControlDescription* out) const {
  out->is("video monitor", caption_.view());
  if (playing_) out->mark = ControlDescription::Mark::On;
}

}  // namespace gui
