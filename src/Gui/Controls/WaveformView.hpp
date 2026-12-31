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

// The waveform view of the audio editor (docs/AudioEditor.md): the whole sound or a zoomed part of it, its peaks as columns, the selected
// range, the playhead, and a horizontal scroll bar along the bottom. Clicking moves the playhead and clears the selection; dragging selects
// a range. Left/Right step the playhead (Ctrl: a second, Shift: selects a range), Home/End go to the start and end. The wheel scrolls along
// the sound (Ctrl: zooms). The peaks are cached per bin and built again when the document changes.
#pragma once
#include "AudioEditor/Document.hpp"
#include "Gui/Control.hpp"
#include "Gui/Controls/ScrollBar.hpp"

namespace gui {

class WaveformView : public Control {
 public:
  static constexpr int32_t kNoRulerHeight = 0;
  // Frames per pixel, from sample level to an hour across.
  static constexpr uint32_t kZooms[] = {1, 2, 4, 8, 16, 32, 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768,
                                        65536, 131072, 262144, 524288, 1048576, 2097152, 4194304, 8388608};
  static constexpr uint32_t kZoomCount = sizeof(kZooms) / sizeof(kZooms[0]);
  static constexpr uint32_t kDefaultZoom = 9;
  static constexpr uint64_t kPeakBin = 256;

  explicit WaveformView(allocators::IAllocator& allocator);

  // The document must outlive the view (nullptr: none).
  void set_document(audioedit::Document* document);
  audioedit::Document* document() const { return document_; }
  // A change in the document (edit, undo, another sound): the peaks are made again and the view redrawn.
  void document_changed();

  // --- The view
  uint32_t zoom_level() const { return zoom_; }
  void set_zoom_level(uint32_t level);
  void zoom_in() { if (zoom_ + 1 < kZoomCount) set_zoom_level(zoom_ + 1); }
  void zoom_out() { if (zoom_ > 0) set_zoom_level(zoom_ - 1); }
  void zoom_to_fit();
  uint64_t scroll_frames() const { return scroll_frames_; }
  void set_scroll_frames(uint64_t frame);
  void ensure_frame_visible(uint64_t frame);
  uint64_t frames_per_pixel() const { return kZooms[zoom_]; }

  // --- The playhead
  uint64_t playhead() const { return playhead_; }
  void set_playhead(uint64_t frame);
  void ensure_playhead_visible() { ensure_frame_visible(playhead_); }
  // While on, the view draws again every 33 ms and fires on_tick() each time (the program moves the playhead from the player).
  void set_playing(bool playing);
  void on_tick(Handler handler) { UiGuard lock(this); tick_ = handler; }

  // --- Geometry (this control's coordinates)
  Rect2D plot_rect() const;
  uint64_t frame_at(int32_t x) const;
  int32_t x_of_frame(uint64_t frame) const;
  ScrollBar& horizontal_scroll_bar() { return hscroll_; }

  // --- Handlers
  void on_selection_changed(Handler handler) { UiGuard lock(this); selection_changed_ = handler; }
  void on_playhead_changed(Handler handler) { UiGuard lock(this); playhead_changed_ = handler; }
  // "HH:MM:SS.mmm" for a time in frames.
  static bool format_time(uint32_t sample_rate, uint64_t frame, String* out);

  bool focusable() const override { return true; }
  void layout() override;
  void paint(Painter& painter) override;
  void on_mouse_down(const MouseArgs& args) override;
  void on_mouse_move(const MouseArgs& args) override;
  void on_mouse_up(const MouseArgs& args) override;
  void on_mouse_wheel(const MouseArgs& args) override;
  bool on_key(const KeyArgs& args) override;
  void describe(ControlDescription* out) const override;

 protected:
  Size default_size() const override { return {640, 300}; }

 private:
  static void scrolled(void* self, Control&);
  void update_scroll_bars();
  void ensure_peaks();
  void clamp_scroll();
  void paint_wave(Painter& painter, const Theme& t, const Rect2D& plot);

  audioedit::Document* document_ = nullptr;
  ScrollBar hscroll_;
  uint32_t zoom_ = kDefaultZoom;
  uint64_t scroll_frames_ = 0;
  uint64_t playhead_ = 0;
  bool pressed_ = false;
  uint64_t drag_anchor_ = 0;
  // Cached peaks per kPeakBin frames.
  List<int16_t> low_, high_;
  const audioedit::Document* cached_doc_ = nullptr;
  uint64_t cached_revision_ = 0;
  uint64_t cached_frames_ = 0;
  uint32_t cached_channels_ = 0;
  bool playing_ = false;
  Handler selection_changed_, playhead_changed_, tick_;
};

}  // namespace gui
