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

#include "Gui/Controls/WaveformView.hpp"

#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace gui {

namespace {

constexpr int32_t kWheelStep = 60;
constexpr int32_t kMaxPixels = int32_t{1} << 29;

int32_t clamp_i32(int64_t v) {
  if (v > kMaxPixels) return kMaxPixels;
  if (v < -kMaxPixels) return -kMaxPixels;
  return static_cast<int32_t>(v);
}

}  // namespace

WaveformView::WaveformView(allocators::IAllocator& allocator)
    : Control(allocator), hscroll_(allocator, Orientation::Horizontal), low_(allocator), high_(allocator) {
  hscroll_.on_value_changed(Handler::immediate(&WaveformView::scrolled, this));
  hscroll_.set_step(kWheelStep);
  add(&hscroll_);
}

void WaveformView::set_document(audioedit::Document* document) {
  UiGuard lock(this);
  document_ = document;
  playhead_ = 0;
  scroll_frames_ = 0;
  cached_doc_ = nullptr;
  cached_revision_ = 0;
  zoom_to_fit();
  invalidate();
}

void WaveformView::document_changed() {
  UiGuard lock(this);
  cached_revision_ = 0;   // (peaks are made again on the next paint)
  if (document_) {
    if (playhead_ > document_->frames()) playhead_ = document_->frames();
    clamp_scroll();
  }
  update_scroll_bars();
  invalidate();
}

void WaveformView::set_zoom_level(uint32_t level) {
  UiGuard lock(this);
  if (level >= kZoomCount) level = kZoomCount - 1;
  if (zoom_ == level) return;
  zoom_ = level;
  clamp_scroll();
  update_scroll_bars();
  invalidate();
}

void WaveformView::zoom_to_fit() {
  UiGuard lock(this);
  const Rect2D plot = plot_rect();
  const uint64_t frames = document_ ? document_->frames() : 0;
  const uint32_t width = plot.width ? plot.width : 640;
  uint32_t level = kZoomCount - 1;
  for (uint32_t i = 0; i < kZoomCount; ++i) {
    if (uint64_t{kZooms[i]} * width >= frames) {
      level = i;
      break;
    }
  }
  zoom_ = level;
  scroll_frames_ = 0;
  update_scroll_bars();
  invalidate();
}

void WaveformView::clamp_scroll() {
  const Rect2D plot = plot_rect();
  const uint64_t spp = kZooms[zoom_];
  const uint64_t frames = document_ ? document_->frames() : 0;
  const uint64_t page = plot.width ? uint64_t{plot.width} * spp : 0;
  const uint64_t max = frames > page ? frames - page : 0;
  if (scroll_frames_ > max) scroll_frames_ = max;
  // Align to a pixel so columns do not jitter.
  scroll_frames_ = scroll_frames_ / spp * spp;
}

void WaveformView::set_scroll_frames(uint64_t frame) {
  UiGuard lock(this);
  scroll_frames_ = frame;
  clamp_scroll();
  update_scroll_bars();
  invalidate();
}

void WaveformView::update_scroll_bars() {
  const Rect2D plot = plot_rect();
  const uint64_t spp = kZooms[zoom_];
  const uint64_t frames = document_ ? document_->frames() : 0;
  const uint64_t total = (frames + spp - 1) / spp;
  const uint64_t page = plot.width ? plot.width : 1;
  const int32_t total_px = total > static_cast<uint64_t>(kMaxPixels) ? kMaxPixels : static_cast<int32_t>(total);
  const int32_t page_px = page > static_cast<uint64_t>(kMaxPixels) ? kMaxPixels : static_cast<int32_t>(page);
  const int32_t scroll_px = total_px > page_px ? total_px - page_px : 0;
  const int32_t at = spp ? clamp_i32(static_cast<int64_t>(scroll_frames_ / spp)) : 0;
  hscroll_.set_metrics(total_px, page_px);
  hscroll_.set_value(at > scroll_px ? scroll_px : at);
  hscroll_.set_enabled(total_px > page_px);
}

void WaveformView::scrolled(void* self, Control&) {
  auto* v = static_cast<WaveformView*>(self);
  UiGuard lock(v);
  const uint64_t spp = kZooms[v->zoom_];
  const int32_t value = v->hscroll_.value();
  v->scroll_frames_ = value > 0 ? static_cast<uint64_t>(value) * spp : 0;
  v->invalidate();
}

void WaveformView::ensure_frame_visible(uint64_t frame) {
  const Rect2D plot = plot_rect();
  const uint64_t spp = kZooms[zoom_];
  const uint64_t page = plot.width ? uint64_t{plot.width} * spp : 0;
  if (page == 0) return;
  if (frame < scroll_frames_) scroll_frames_ = frame / spp * spp;
  else if (frame >= scroll_frames_ + page) scroll_frames_ = (frame > page / 8 ? frame - page + page / 8 : 0) / spp * spp;
  clamp_scroll();
  update_scroll_bars();
  invalidate();
}

void WaveformView::set_playing(bool playing) {
  UiGuard lock(this);
  playing_ = playing;
  invalidate();
}

void WaveformView::set_playhead(uint64_t frame) {
  UiGuard lock(this);
  if (document_ && frame > document_->frames()) frame = document_->frames();
  if (frame == playhead_) return;
  playhead_ = frame;
  ensure_frame_visible(frame);
  invalidate();
}

Rect2D WaveformView::plot_rect() const {
  const int32_t h = bounds_.height > ScrollBar::kThickness ? bounds_.height - ScrollBar::kThickness : 0;
  return {0, 0, bounds_.width, static_cast<uint32_t>(h)};
}

uint64_t WaveformView::frame_at(int32_t x) const {
  const uint64_t spp = kZooms[zoom_];
  if (x < 0) x = 0;
  const uint64_t frame = scroll_frames_ + static_cast<uint64_t>(x) * spp;
  const uint64_t frames = document_ ? document_->frames() : 0;
  return frame > frames ? frames : frame;
}

int32_t WaveformView::x_of_frame(uint64_t frame) const {
  const uint64_t spp = kZooms[zoom_];
  if (frame <= scroll_frames_) return 0;
  return clamp_i32(static_cast<int64_t>((frame - scroll_frames_) / spp));
}

bool WaveformView::format_time(uint32_t sample_rate, uint64_t frame, String* out) {
  out->clear();
  const uint64_t rate = sample_rate ? sample_rate : 48000;
  const uint64_t ms = frame * 1000 / rate;
  const uint64_t hours = ms / 3600000, minutes = ms / 60000 % 60, seconds = ms / 1000 % 60, millis = ms % 1000;
  if (hours >= 100) return out->append_uint(hours);
  const uint64_t parts[] = {hours, minutes, seconds};
  for (uint32_t i = 0; i < 3; ++i) {
    if (i && !out->push_back(':')) return false;
    if (parts[i] < 10 && !out->push_back('0')) return false;
    if (!out->append_uint(parts[i])) return false;
  }
  if (!out->push_back('.')) return false;
  for (uint64_t scale = 100; scale > 0; scale /= 10) {
    if (!out->push_back(static_cast<char>('0' + (millis / scale) % 10))) return false;
  }
  return true;
}

void WaveformView::layout() {
  const int32_t w = bounds_.width, h = bounds_.height;
  place(hscroll_, {0, h > ScrollBar::kThickness ? h - ScrollBar::kThickness : 0, bounds_.width, static_cast<uint32_t>(ScrollBar::kThickness)});
  update_scroll_bars();
  (void)w;
}

void WaveformView::ensure_peaks() {
  if (!document_) {
    low_.clear();
    high_.clear();
    cached_doc_ = nullptr;
    return;
  }
  if (cached_doc_ == document_ && cached_revision_ == document_->revision() && cached_frames_ == document_->frames() &&
      cached_channels_ == document_->channels())
    return;
  cached_doc_ = document_;
  cached_revision_ = document_->revision();
  cached_frames_ = document_->frames();
  cached_channels_ = document_->channels();
  low_.clear();
  high_.clear();
  const uint64_t frames = document_->frames();
  if (frames == 0) return;
  const uint64_t bins = (frames + kPeakBin - 1) / kPeakBin;
  if (!low_.resize(bins) || !high_.resize(bins)) {
    low_.clear();
    high_.clear();
    return;
  }
  for (uint64_t b = 0; b < bins; ++b) {
    low_[b] = 0;
    high_[b] = 0;
  }
  const ArrayView<const int16_t> s = document_->samples();
  const uint32_t c = document_->channels();
  const uint64_t n = s.size();
  for (uint64_t i = 0; i < n; ++i) {
    const uint64_t frame = i / c;
    const uint64_t bin = frame / kPeakBin;
    const int16_t v = s[i];
    if (v < low_[bin]) low_[bin] = v;
    if (v > high_[bin]) high_[bin] = v;
  }
}

void WaveformView::paint_wave(Painter& painter, const Theme& t, const Rect2D& plot) {
  ensure_peaks();
  const int32_t mid = plot.y + static_cast<int32_t>(plot.height) / 2;
  const int32_t half = plot.height > 4 ? static_cast<int32_t>(plot.height) / 2 - 2 : 0;
  painter.line(plot.x, mid, plot.x + static_cast<int32_t>(plot.width) - 1, mid, t.shadow);
  if (!document_ || document_->frames() == 0 || plot.width == 0 || half <= 0) return;
  const uint64_t frames = document_->frames();
  const uint32_t channels = document_->channels();
  const ArrayView<const int16_t> samples = document_->samples();
  const uint64_t spp = kZooms[zoom_];
  const uint64_t bins_ok = low_.count() == (frames + kPeakBin - 1) / kPeakBin;
  const uint32_t wave_color = t.title;   // a dark blue that reads on the light field, and on the dark one too
  const int32_t left = plot.x, right = plot.x + static_cast<int32_t>(plot.width);
  for (int32_t x = left; x < right; ++x) {
    const uint64_t f0 = scroll_frames_ + static_cast<uint64_t>(x - left) * spp;
    if (f0 >= frames) break;
    uint64_t f1 = f0 + spp;
    if (f1 > frames) f1 = frames;
    int32_t lo = 0, hi = 0;
    if (spp <= kPeakBin || !bins_ok) {
      bool any = false;
      const uint64_t end = f1 * channels;
      for (uint64_t i = f0 * channels; i < end; ++i) {
        const int32_t v = samples[i];
        if (!any) {
          lo = hi = v;
          any = true;
        } else {
          if (v < lo) lo = v;
          if (v > hi) hi = v;
        }
      }
    } else {
      const uint64_t b0 = f0 / kPeakBin, b1 = (f1 + kPeakBin - 1) / kPeakBin;
      bool any = false;
      for (uint64_t b = b0; b < b1 && b < low_.count(); ++b) {
        if (!any) {
          lo = low_[b];
          hi = high_[b];
          any = true;
        } else {
          if (low_[b] < lo) lo = low_[b];
          if (high_[b] > hi) hi = high_[b];
        }
      }
    }
    const int32_t y0 = mid - static_cast<int32_t>(int64_t{hi} * half / 32768);
    const int32_t y1 = mid - static_cast<int32_t>(int64_t{lo} * half / 32768);
    if (y1 - y0 <= 1) painter.line(x, y0, x, y0 + 1, wave_color);
    else painter.line(x, y0, x, y1, wave_color);
  }
}

void WaveformView::paint(Painter& painter) {
  if (playing_) {
    fire(tick_);
    if (Window* w = window()) w->request_frame_interval(33333);
    invalidate();
  }
  const Theme& t = painter.theme();
  const Rect2D all{0, 0, bounds_.width, bounds_.height};
  painter.fill(all, t.face);
  const Rect2D plot = plot_rect();
  if (plot.width == 0 || plot.height == 0) return;
  painter.fill(plot, t.field);
  painter.bevel(plot, true);
  const Rect2D inner{plot.x + 2, plot.y + 2, plot.width > 4 ? plot.width - 4 : 0, plot.height > 4 ? plot.height - 4 : 0};
  if (inner.width == 0 || inner.height == 0) return;
  ensure_peaks();
  // The selected range.
  if (document_ && document_->has_selection()) {
    const Rect2D wave_area = inner;
    const uint64_t spp = kZooms[zoom_];
    const uint64_t a = document_->selection_start(), b = document_->selection_end();
    const uint64_t first = scroll_frames_;
    const uint64_t last = scroll_frames_ + uint64_t{wave_area.width} * spp;
    if (b > first && a < last) {
      const uint64_t vis_a = a < first ? first : a;
      const uint64_t vis_b = b > last ? last : b;
      const int32_t x0 = wave_area.x + clamp_i32(static_cast<int64_t>((vis_a - first) / spp));
      int32_t x1 = wave_area.x + clamp_i32(static_cast<int64_t>((vis_b - first + spp - 1) / spp));
      if (x1 <= x0) x1 = x0 + 1;
      if (x1 > wave_area.x + static_cast<int32_t>(wave_area.width)) x1 = wave_area.x + static_cast<int32_t>(wave_area.width);
      const int32_t width = x1 - x0 > 0 ? x1 - x0 : 1;
      painter.fill({x0, wave_area.y, static_cast<uint32_t>(width), wave_area.height}, t.light);
      painter.outline({x0, wave_area.y, static_cast<uint32_t>(width), wave_area.height}, t.selection);
    }
  }
  paint_wave(painter, t, inner);
  // The playhead.
  if (document_) {
    const int32_t x = inner.x + x_of_frame(playhead_);
    if (x >= inner.x && x < inner.x + static_cast<int32_t>(inner.width)) painter.line(x, inner.y, x, inner.y + static_cast<int32_t>(inner.height) - 1, t.error);
  }
}

void WaveformView::on_mouse_down(const MouseArgs& args) {
  if (args.button != MouseButton::Left || !document_) return;
  const Rect2D plot = plot_rect();
  if (!contains(plot, args.x, args.y)) return;
  UiGuard lock(this);
  pressed_ = true;
  drag_anchor_ = frame_at(args.x);
  document_->select_none();
  document_->set_selection(drag_anchor_, drag_anchor_);
  playhead_ = drag_anchor_;
  ensure_frame_visible(playhead_);
  update_scroll_bars();
  invalidate();
  fire(selection_changed_);
  fire(playhead_changed_);
}

void WaveformView::on_mouse_move(const MouseArgs& args) {
  if (!pressed_ || !document_) return;
  UiGuard lock(this);
  const uint64_t frame = frame_at(args.x);
  const uint64_t a = frame < drag_anchor_ ? frame : drag_anchor_;
  const uint64_t b = frame < drag_anchor_ ? drag_anchor_ : frame;
  document_->set_selection(a, b);
  playhead_ = frame;
  invalidate();
  fire(selection_changed_);
  fire(playhead_changed_);
}

void WaveformView::on_mouse_up(const MouseArgs& args) {
  if (!pressed_) return;
  UiGuard lock(this);
  pressed_ = false;
  if (document_) {
    if (document_->selection_start() == document_->selection_end()) {
      const uint64_t frame = frame_at(args.x);
      playhead_ = frame;
      ensure_frame_visible(playhead_);
    }
  }
  update_scroll_bars();
  invalidate();
  fire(selection_changed_);
  fire(playhead_changed_);
}

void WaveformView::on_mouse_wheel(const MouseArgs& args) {
  if (args.wheel == 0) return;
  UiGuard lock(this);
  const uint64_t spp = kZooms[zoom_];
  const int64_t delta = int64_t{args.wheel} * kWheelStep * static_cast<int64_t>(spp);
  if (delta < 0 && uint64_t(-delta) > scroll_frames_) scroll_frames_ = 0;
  else if (delta < 0) scroll_frames_ -= uint64_t(-delta);
  else scroll_frames_ += static_cast<uint64_t>(delta);
  clamp_scroll();
  update_scroll_bars();
  invalidate();
}

bool WaveformView::on_key(const KeyArgs& args) {
  if (!document_) return false;
  const bool shift = (args.modifiers & hardware::modifier::kShift) != 0;
  const bool ctrl = (args.modifiers & hardware::modifier::kControl) != 0;
  const uint64_t rate = document_->sample_rate() ? document_->sample_rate() : 48000;
  const uint64_t step = ctrl ? (rate > 1 ? rate : 1) : 1;
  const uint64_t frames = document_->frames();
  const uint64_t old = playhead_;
  uint64_t next = playhead_;
  switch (args.usage) {
    case hardware::key::kLeft: next = old > step ? old - step : 0; break;
    case hardware::key::kRight: next = old + step < frames ? old + step : frames; break;
    case 0x4A:   // Home next = 0; break;
    case 0x4D:   // End next = frames; break;
    default: return false;
  }
  UiGuard lock(this);
  playhead_ = next;
  if (shift) {
    const uint64_t anchor = document_->has_selection() ? (next < old ? document_->selection_end() : document_->selection_start()) : old;
    const uint64_t a = next < anchor ? next : anchor, b = next < anchor ? anchor : next;
    document_->set_selection(a, b);
    fire(selection_changed_);
  } else if (document_->has_selection()) {
    document_->select_none();
    fire(selection_changed_);
  }
  ensure_frame_visible(playhead_);
  update_scroll_bars();
  invalidate();
  fire(playhead_changed_);
  return true;
}

void WaveformView::describe(ControlDescription* out) const {
  out->is("waveform", document_ && document_->has_selection() ? "a range is selected" : "no selection");
}

}  // namespace gui
