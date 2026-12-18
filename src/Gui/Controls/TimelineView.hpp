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

// The timeline of the video editor (VideoEditor/Project.hpp, docs/VideoEditor.md): the tracks of a project one under the other, each
// with its name and its Mute, Hide and Lock switches on the left, the clips on them as boxes along a ruler of time, the guides and the
// zone (the part between the in and out points) on the ruler, and the playhead, the frame the monitor shows.
//
// The keyboard has a place on the timeline: a track (the current one) and a frame (the playhead). The clip there is the selected one.
//   Left, Right          a frame back / on (with Shift: a second)         Up, Down        the track above / below
//   Ctrl+Left, Right     the cut before / after (a clip's start or end)     Home, End       the start / the end of the project
//   Page Up, Page Down   the guide before / after
//   Alt+Left, Right      moves the selected clip a frame (with Shift: a second)
//   Alt+Up, Down         moves it to the track of its kind above / below
//   Delete               removes it (Shift+Delete: and closes the gap)     Enter           its properties (on_activated)
//   Escape               gives up a drag; otherwise selects nothing
// The mouse: a click in the ruler moves the playhead (dragging scrubs); a click on a clip selects it, dragging it moves it (on its track
// or to another of its kind; Escape gives up), dragging its start or end trims it; a double click is Enter; a click on a switch in a
// track's header turns it on or off. Moves and trims snap to the cuts, the guides, the zone and the playhead when snapping is on. The
// wheel scrolls along the time (over the headers: up and down the tracks). Media dragged from the bin (media_drag_text) are dropped
// onto a track as new clips.
//
// The timeline changes the project through its methods (so every change is checked and can be undone) and says so with on_changed();
// a change the project refused fires on_failed() with last_status().
#pragma once
#include "Gui/Control.hpp"
#include "Gui/Controls/ScrollBar.hpp"
#include "VideoEditor/Project.hpp"

namespace gui {

class TimelineView : public Control {
 public:
  static constexpr int32_t kHeaderWidth = 120, kRulerHeight = 28, kTrackHeight = 44;
  static constexpr int32_t kEdgeGrab = 5, kSnapPixels = 8, kDragSlack = 4, kSwitchSize = 14;
  static constexpr uint64_t kDoubleClickUs = 500000;
  // Zoom levels: thousandths of a pixel for each frame, from 1/50 of a pixel (an hour in about two thousand pixels at 30 frames a second)
  // to 16 pixels.
  static constexpr uint32_t kZooms[] = {20, 50, 100, 200, 500, 1000, 2000, 4000, 8000, 16000};
  static constexpr uint32_t kZoomCount = sizeof(kZooms) / sizeof(kZooms[0]);
  static constexpr uint32_t kDefaultZoom = 5;
  // The switches of a track's header, left to right.
  enum class Switch : uint8_t { Mute, Hide, Lock };
  enum class Drag : uint8_t { None, Scrub, Move, TrimStart, TrimEnd, Media };

  // The project must outlive the view.
  TimelineView(allocators::IAllocator& allocator, videoedit::Project& project);

  // --- The place of the keyboard
  int64_t playhead() const { return playhead_; }
  // Moves the playhead (not before 0) and brings it into view. Fires nothing.
  void set_playhead(int64_t frame);
  uint32_t current_track() const { return current_track_; }
  void set_current_track(uint32_t index);
  // The selected clip's id (0: none).
  uint32_t selected_clip() const { return selected_; }
  // Selects a clip (0: none) and makes its track the current one. Fires nothing.
  void select_clip(uint32_t id);
  // The project was changed by somebody else (undo, a new file, the properties): the selection and the current track are checked.
  void project_changed();

  // --- The zone: the frames [zone_in, zone_out) that export and playback can be limited to. -1: not set.
  int64_t zone_in() const { return zone_in_; }
  int64_t zone_out() const { return zone_out_; }
  bool has_zone() const { return zone_in_ >= 0 && zone_out_ > zone_in_; }
  void set_zone_in(int64_t frame);
  void set_zone_out(int64_t frame);
  void clear_zone();

  // --- The view
  uint32_t zoom_level() const { return zoom_; }
  void set_zoom_level(uint32_t level);
  bool can_zoom_in() const { return zoom_ + 1 < kZoomCount; }
  bool can_zoom_out() const { return zoom_ > 0; }
  void zoom_in() { set_zoom_level(zoom_ + 1); }
  void zoom_out() { set_zoom_level(zoom_ ? zoom_ - 1 : 0); }
  // The zoom at which the whole project fits the width of the view.
  void zoom_to_fit();
  bool snapping() const { return snapping_; }
  void set_snapping(bool on) { snapping_ = on; }
  void set_clock(const uint64_t* now_us) { UiGuard lock(this); clock_ = now_us; }

  // --- Commands the keys and the program share
  // Moves the selected clip by `frames` / to the next track of its kind above (direction -1) or below (1).
  bool nudge_selected(int64_t frames);
  bool move_selected_to_track(int32_t direction);
  // Removes the selected clip (`ripple`: the clips after it close up).
  bool remove_selected(bool ripple);
  // The cut (a clip's start or end on any track, or 0) before / after a frame; the frame itself if there is none.
  int64_t previous_cut(int64_t frame) const;
  int64_t next_cut(int64_t frame) const;
  int64_t previous_guide(int64_t frame) const;
  int64_t next_guide(int64_t frame) const;

  // --- Handlers
  void on_changed(Handler handler) { UiGuard lock(this); changed_ = handler; }
  void on_failed(Handler handler) { UiGuard lock(this); failed_ = handler; }
  void on_playhead_changed(Handler handler) { UiGuard lock(this); playhead_changed_ = handler; }
  void on_selection_changed(Handler handler) { UiGuard lock(this); selection_changed_ = handler; }
  void on_activated(Handler handler) { UiGuard lock(this); activated_ = handler; }
  videoedit::Status last_status() const { return last_status_; }

  // --- Media dragged from the bin: the text of the drag for an item, and the item a text names.
  static bool media_drag_text(uint32_t media, String* out);
  static bool parse_media_drag(StringView text, uint32_t* media);

  // "hh:mm:ss:ff": the time of a frame, with the frame within its second.
  static bool format_timecode(const videoedit::Project& project, int64_t frame, String* out);

  // --- Geometry (in the control's coordinates)
  int32_t frame_x(int64_t frame) const;
  int64_t frame_at(int32_t x) const;
  // The track whose row a point is in (-1: none), and where its row is.
  int32_t track_at(int32_t y) const;
  Rect2D track_rect(uint32_t index) const;
  Rect2D clip_rect(uint32_t track, const videoedit::Clip& clip) const;
  Rect2D switch_rect(uint32_t track, Switch which) const;
  Drag dragging() const { return drag_; }
  ScrollBar& horizontal_scroll_bar() { return hscroll_; }
  ScrollBar& vertical_scroll_bar() { return vscroll_; }

  bool focusable() const override { return true; }
  void layout() override;
  void paint(Painter& painter) override;
  void on_mouse_down(const MouseArgs& args) override;
  void on_mouse_move(const MouseArgs& args) override;
  void on_mouse_up(const MouseArgs& args) override;
  void on_mouse_wheel(const MouseArgs& args) override;
  void on_mouse_wheel_x(const MouseArgs& args) override;
  bool scrolls_sideways() const override { return true; }
  bool on_key(const KeyArgs& args) override;
  void on_focus_changed(bool) override { invalidate(); }
  void prepare_context_menu(int32_t x, int32_t y) override;
  CursorShape cursor_shape(int32_t x, int32_t y) const override;
  bool accepts_drop(StringView text, int32_t x, int32_t y, const Control* source) const override;
  void on_drop(StringView text, int32_t x, int32_t y, const Control* source) override;
  bool tracks_drag() const override { return true; }
  void on_drag_over(StringView text, int32_t x, int32_t y, const Control* source) override;
  void on_drag_leave() override;
  void describe(ControlDescription* out) const override;
  void reveal_part(uint32_t key) override;

 protected:
  Size default_size() const override { return {640, kRulerHeight + 4 * kTrackHeight + ScrollBar::kThickness}; }

 private:
  static constexpr uint32_t kTrackPart = 0x80000000u;   // describe(): parts for tracks have this bit, clips are their ids

  // What a press on a clip may become.
  enum class Grab : uint8_t { Body, Start, End };
  Rect2D body_rect() const;                 // the tracks' area, right of the headers and under the ruler
  int64_t content_frames() const;           // how far the view scrolls
  int64_t units_per_frame() const { return kZooms[zoom_]; }
  void update_scroll_bars();
  void ensure_frame_visible(int64_t frame);
  void ensure_track_visible(uint32_t index);
  // The clip under a point, and which part of it.
  const videoedit::Clip* clip_at_point(int32_t x, int32_t y, uint32_t* track, Grab* grab) const;
  // The nearest snapping point to `frame` within kSnapPixels (or `frame`). `ignore`: a clip whose own edges do not count.
  int64_t snap(int64_t frame, uint32_t ignore) const;
  // The user moved the playhead / the current track: the clip there becomes the selected one.
  void user_moved(int64_t frame, uint32_t track);
  void user_select(uint32_t clip, uint32_t track);
  void report(videoedit::Status status);
  // The place of a drag that is under way (the clip's new track, start and length), and whether the project would take it.
  void drag_target(int32_t x, int32_t y, uint32_t* track, int64_t* position, int64_t* length) const;
  bool drag_fits(uint32_t track, int64_t position, int64_t length) const;
  void finish_drag();
  void cancel_drag();
  void paint_ruler(Painter& painter, const Theme& t);
  void paint_header(Painter& painter, const Theme& t, uint32_t index, const Rect2D& row);
  void paint_clip(Painter& painter, const Theme& t, const videoedit::Track& track, uint32_t index, const videoedit::Clip& clip);
  static void scrolled(void* self, Control&);

  videoedit::Project& project_;
  ScrollBar hscroll_, vscroll_;
  int64_t playhead_ = 0;
  uint32_t current_track_ = 0;
  uint32_t selected_ = 0;
  int64_t zone_in_ = -1, zone_out_ = -1;
  uint32_t zoom_ = kDefaultZoom;
  int64_t scroll_x_ = 0;        // pixels of time scrolled off the left
  int32_t scroll_y_ = 0;        // pixels of tracks scrolled off the top
  bool snapping_ = true, syncing_ = false;
  const uint64_t* clock_ = nullptr;
  uint64_t last_click_us_ = 0;
  uint32_t last_click_clip_ = 0;
  // A press that may become a drag.
  bool pressed_ = false;
  Grab grab_ = Grab::Body;
  Drag drag_ = Drag::None;
  int32_t press_x_ = 0, press_y_ = 0, at_x_ = 0, at_y_ = 0;
  uint32_t drag_clip_ = 0;      // the clip that is dragged (Move, TrimStart, TrimEnd) / the media item (Media)
  uint32_t drag_track_ = 0;     // where it was
  int64_t drag_frame_ = 0;      // the frame under the pointer when the drag began
  Handler changed_, failed_, playhead_changed_, selection_changed_, activated_;
  videoedit::Status last_status_ = videoedit::Status::Ok;
};

}  // namespace gui
