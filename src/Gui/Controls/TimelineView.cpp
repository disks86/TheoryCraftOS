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

#include "Gui/Controls/TimelineView.hpp"

#include "Hardware/Keyboard/KeyCodes.hpp"

namespace gui {

using videoedit::Clip;
using videoedit::MediaItem;
using videoedit::Project;
using videoedit::Status;
using videoedit::Track;
using videoedit::TrackKind;

namespace {

constexpr int32_t kWheelStep = 60;            // pixels the wheel scrolls by a notch
constexpr int64_t kMaxContentPixels = int64_t{1} << 30;
constexpr StringView kDragPrefix = "tcvideo-media:";
constexpr int32_t absolute(int32_t v) { return v < 0 ? -v : v; }
constexpr int64_t absolute64(int64_t v) { return v < 0 ? -v : v; }

// Frames in (about) a second of the project: what Shift moves by.
int64_t frames_per_second(const Project& project) {
  const auto& s = project.settings();
  const int64_t fps = (int64_t{s.fps_num} + s.fps_den / 2) / (s.fps_den ? s.fps_den : 1);
  return fps > 0 ? fps : 1;
}

int32_t clamp32(int64_t v) {
  return static_cast<int32_t>(v < -(int64_t{1} << 30) ? -(int64_t{1} << 30) : v > (int64_t{1} << 30) ? (int64_t{1} << 30) : v);
}

}  // namespace

TimelineView::TimelineView(allocators::IAllocator& allocator, Project& project)
    : Control(allocator), project_(project), hscroll_(allocator, Orientation::Horizontal), vscroll_(allocator, Orientation::Vertical) {
  hscroll_.on_value_changed(Handler::immediate(&TimelineView::scrolled, this));
  vscroll_.on_value_changed(Handler::immediate(&TimelineView::scrolled, this));
  hscroll_.set_step(kWheelStep);
  vscroll_.set_step(kTrackHeight);
  add(&hscroll_);
  add(&vscroll_);
}

// --- Time as text -----------------------------------------------------------------------------------------------------------------------

bool TimelineView::format_timecode(const Project& project, int64_t frame, String* out) {
  out->clear();
  if (frame < 0) frame = 0;
  const int64_t us = project.frame_to_us(frame);
  const int64_t seconds = us / 1000000;
  const int64_t within = frame - project.us_to_frame(seconds * 1000000);
  const int64_t parts[] = {seconds / 3600, seconds / 60 % 60, seconds % 60, within < 0 ? 0 : within};
  for (uint32_t i = 0; i < 4; ++i) {
    if (i && !out->push_back(':')) [[unlikely]] return false;
    if (parts[i] < 10 && !out->push_back('0')) [[unlikely]] return false;
    if (!out->append_uint(static_cast<uint64_t>(parts[i]))) [[unlikely]] return false;
  }
  return true;
}

bool TimelineView::media_drag_text(uint32_t media, String* out) { return out->assign(kDragPrefix) && out->append_uint(media); }

bool TimelineView::parse_media_drag(StringView text, uint32_t* media) {
  if (text.size() <= kDragPrefix.size() || !text.first(kDragPrefix.size()).equals(kDragPrefix)) return false;
  uint64_t value = 0;
  for (const char c : text.without_prefix(kDragPrefix.size())) {
    if (uint32_t(c - '0') >= 10 || value > 0xFFFFFFFFull / 10) return false;
    value = value * 10 + uint32_t(c - '0');
  }
  if (value == 0 || value > 0xFFFFFFFFull) return false;
  *media = static_cast<uint32_t>(value);
  return true;
}

// --- Geometry ---------------------------------------------------------------------------------------------------------------------------

Rect2D TimelineView::body_rect() const {
  const int32_t w = static_cast<int32_t>(bounds_.width) - kHeaderWidth - ScrollBar::kThickness;
  const int32_t h = static_cast<int32_t>(bounds_.height) - kRulerHeight - ScrollBar::kThickness;
  return {kHeaderWidth, kRulerHeight, static_cast<uint32_t>(w > 0 ? w : 0), static_cast<uint32_t>(h > 0 ? h : 0)};
}

int64_t TimelineView::content_frames() const {
  int64_t end = project_.duration();
  end = playhead_ > end ? playhead_ : end;
  end = zone_out_ > end ? zone_out_ : end;
  const int64_t fps = frames_per_second(project_);
  end += 10 * fps;   // (room to put something after the end)
  return end < 60 * fps ? 60 * fps : end;
}

int32_t TimelineView::frame_x(int64_t frame) const { return clamp32(kHeaderWidth + frame * units_per_frame() / 1000 - scroll_x_); }

int64_t TimelineView::frame_at(int32_t x) const {
  const int64_t pixels = int64_t{x} - kHeaderWidth + scroll_x_;
  if (pixels <= 0) return 0;
  return pixels * 1000 / units_per_frame();
}

int32_t TimelineView::track_at(int32_t y) const {
  const Rect2D body = body_rect();
  if (y < body.y || y >= body.y + static_cast<int32_t>(body.height)) return -1;
  const int32_t index = (y - body.y + scroll_y_) / kTrackHeight;
  return index < static_cast<int32_t>(project_.track_count()) ? index : -1;
}

Rect2D TimelineView::track_rect(uint32_t index) const {
  const int32_t w = static_cast<int32_t>(bounds_.width) - ScrollBar::kThickness;
  return {0, kRulerHeight + static_cast<int32_t>(index) * kTrackHeight - scroll_y_, static_cast<uint32_t>(w > 0 ? w : 0), static_cast<uint32_t>(kTrackHeight)};
}

Rect2D TimelineView::clip_rect(uint32_t track, const Clip& clip) const {
  const Rect2D row = track_rect(track);
  const int32_t x0 = frame_x(clip.position), x1 = frame_x(clip.end());
  return {x0, row.y + 2, static_cast<uint32_t>(x1 - x0 > 1 ? x1 - x0 : 1), static_cast<uint32_t>(kTrackHeight - 4)};
}

Rect2D TimelineView::switch_rect(uint32_t track, Switch which) const {
  const Rect2D row = track_rect(track);
  const int32_t x = kHeaderWidth - 4 - (3 - static_cast<int32_t>(which)) * (kSwitchSize + 3);
  return {x, row.y + kTrackHeight - kSwitchSize - 5, static_cast<uint32_t>(kSwitchSize), static_cast<uint32_t>(kSwitchSize)};
}

void TimelineView::update_scroll_bars() {
  const Rect2D body = body_rect();
  int64_t total = content_frames() * units_per_frame() / 1000;
  total = total > kMaxContentPixels ? kMaxContentPixels : total;
  const int64_t page = body.width;
  const int64_t max_x = total > page ? total - page : 0;
  scroll_x_ = scroll_x_ < 0 ? 0 : scroll_x_ > max_x ? max_x : scroll_x_;
  const int32_t tracks_height = static_cast<int32_t>(project_.track_count()) * kTrackHeight;
  const int32_t max_y = tracks_height > static_cast<int32_t>(body.height) ? tracks_height - static_cast<int32_t>(body.height) : 0;
  scroll_y_ = scroll_y_ < 0 ? 0 : scroll_y_ > max_y ? max_y : scroll_y_;
  syncing_ = true;
  hscroll_.set_metrics(static_cast<int32_t>(total), static_cast<int32_t>(page));
  hscroll_.set_value(static_cast<int32_t>(scroll_x_));
  vscroll_.set_metrics(tracks_height, static_cast<int32_t>(body.height));
  vscroll_.set_value(scroll_y_);
  hscroll_.set_enabled(total > page);
  vscroll_.set_enabled(tracks_height > static_cast<int32_t>(body.height));
  syncing_ = false;
}

void TimelineView::scrolled(void* self, Control&) {
  auto* v = static_cast<TimelineView*>(self);
  if (v->syncing_) return;
  v->scroll_x_ = v->hscroll_.value();
  v->scroll_y_ = v->vscroll_.value();
  v->invalidate();
}

void TimelineView::layout() {
  const int32_t w = static_cast<int32_t>(bounds_.width), h = static_cast<int32_t>(bounds_.height);
  const Rect2D body = body_rect();
  place(hscroll_, {kHeaderWidth, h - ScrollBar::kThickness, body.width, static_cast<uint32_t>(ScrollBar::kThickness)});
  place(vscroll_, {w - ScrollBar::kThickness, kRulerHeight, static_cast<uint32_t>(ScrollBar::kThickness), body.height});
  update_scroll_bars();
  Control::layout();
}

void TimelineView::ensure_frame_visible(int64_t frame) {
  update_scroll_bars();
  const int64_t page = body_rect().width;
  if (page <= 0) return;
  const int64_t px = frame * units_per_frame() / 1000;
  if (px < scroll_x_) scroll_x_ = px - page / 8;
  else if (px >= scroll_x_ + page) scroll_x_ = px - page * 7 / 8;
  update_scroll_bars();
}

void TimelineView::ensure_track_visible(uint32_t index) {
  update_scroll_bars();
  const int32_t top = static_cast<int32_t>(index) * kTrackHeight, page = static_cast<int32_t>(body_rect().height);
  if (top < scroll_y_) scroll_y_ = top;
  else if (top + kTrackHeight > scroll_y_ + page) scroll_y_ = top + kTrackHeight - page;
  update_scroll_bars();
}

// --- State ------------------------------------------------------------------------------------------------------------------------------

void TimelineView::set_playhead(int64_t frame) {
  UiGuard lock(this);
  frame = frame < 0 ? 0 : frame >= Project::kMaxFrames ? Project::kMaxFrames - 1 : frame;
  if (frame == playhead_) return;
  playhead_ = frame;
  ensure_frame_visible(frame);
  invalidate();
}

void TimelineView::set_current_track(uint32_t index) {
  UiGuard lock(this);
  const uint32_t count = project_.track_count();
  current_track_ = count == 0 ? 0 : index < count ? index : count - 1;
  ensure_track_visible(current_track_);
  invalidate();
}

void TimelineView::select_clip(uint32_t id) {
  UiGuard lock(this);
  uint32_t track = 0, index = 0;
  if (id != 0 && project_.find_clip(id, &track, &index)) {
    selected_ = id;
    current_track_ = track;
    ensure_track_visible(track);
  } else {
    selected_ = 0;
  }
  invalidate();
}

void TimelineView::project_changed() {
  UiGuard lock(this);
  uint32_t track = 0, index = 0;
  if (selected_ != 0 && !project_.find_clip(selected_, &track, &index)) selected_ = 0;
  const uint32_t count = project_.track_count();
  if (current_track_ >= count) current_track_ = count ? count - 1 : 0;
  if (drag_ != Drag::None && drag_ != Drag::Scrub && drag_ != Drag::Media && !project_.find_clip(drag_clip_, &track, &index)) cancel_drag();
  update_scroll_bars();
  invalidate();
}

void TimelineView::set_zone_in(int64_t frame) {
  UiGuard lock(this);
  zone_in_ = frame < 0 ? 0 : frame;
  if (zone_out_ >= 0 && zone_out_ <= zone_in_) zone_out_ = -1;
  invalidate();
}

void TimelineView::set_zone_out(int64_t frame) {
  UiGuard lock(this);
  zone_out_ = frame < 1 ? 1 : frame;
  if (zone_in_ >= zone_out_) zone_in_ = -1;
  if (zone_in_ < 0) zone_in_ = 0;
  invalidate();
}

void TimelineView::clear_zone() {
  UiGuard lock(this);
  zone_in_ = zone_out_ = -1;
  invalidate();
}

void TimelineView::set_zoom_level(uint32_t level) {
  UiGuard lock(this);
  level = level < kZoomCount ? level : kZoomCount - 1;
  if (level == zoom_) return;
  // The playhead stays where it is on the screen if it is in view; otherwise the left edge keeps its frame.
  const Rect2D body = body_rect();
  const int32_t px = frame_x(playhead_);
  const bool anchored = px >= body.x && px < body.x + static_cast<int32_t>(body.width);
  const int64_t anchor_frame = anchored ? playhead_ : frame_at(body.x);
  const int64_t anchor_x = anchored ? px - body.x : 0;
  zoom_ = level;
  scroll_x_ = anchor_frame * units_per_frame() / 1000 - anchor_x;
  update_scroll_bars();
  invalidate();
}

void TimelineView::zoom_to_fit() {
  UiGuard lock(this);
  const int64_t width = body_rect().width;
  int64_t frames = project_.duration();
  frames = frames < frames_per_second(project_) ? frames_per_second(project_) : frames;
  uint32_t level = 0;
  for (uint32_t i = 0; i < kZoomCount; ++i)
    if (frames * kZooms[i] / 1000 <= width) level = i;
  zoom_ = level;
  scroll_x_ = 0;
  update_scroll_bars();
  invalidate();
}

// --- Cuts, guides and snapping ----------------------------------------------------------------------------------------------------------

int64_t TimelineView::previous_cut(int64_t frame) const {
  int64_t best = 0;
  for (uint32_t t = 0; t < project_.track_count(); ++t)
    for (const Clip& c : project_.track(t).clips) {
      if (c.position < frame && c.position > best) best = c.position;
      if (c.end() < frame && c.end() > best) best = c.end();
    }
  return best < frame ? best : frame;
}

int64_t TimelineView::next_cut(int64_t frame) const {
  int64_t best = INT64_MAX;
  for (uint32_t t = 0; t < project_.track_count(); ++t)
    for (const Clip& c : project_.track(t).clips) {
      if (c.position > frame && c.position < best) best = c.position;
      if (c.end() > frame && c.end() < best) best = c.end();
    }
  return best == INT64_MAX ? frame : best;
}

int64_t TimelineView::previous_guide(int64_t frame) const {
  int64_t best = -1;
  for (uint32_t i = 0; i < project_.guide_count(); ++i) {
    const int64_t g = project_.guide(i).frame;
    if (g < frame && g > best) best = g;
  }
  return best < 0 ? frame : best;
}

int64_t TimelineView::next_guide(int64_t frame) const {
  int64_t best = INT64_MAX;
  for (uint32_t i = 0; i < project_.guide_count(); ++i) {
    const int64_t g = project_.guide(i).frame;
    if (g > frame && g < best) best = g;
  }
  return best == INT64_MAX ? frame : best;
}

int64_t TimelineView::snap(int64_t frame, uint32_t ignore) const {
  if (!snapping_) return frame;
  const int64_t reach = int64_t{kSnapPixels} * 1000 / units_per_frame();
  int64_t best = frame, distance = reach + 1;
  const auto consider = [&](int64_t point) {
    const int64_t d = absolute64(point - frame);
    if (point >= 0 && d < distance) {
      distance = d;
      best = point;
    }
  };
  consider(0);
  consider(playhead_);
  if (zone_in_ >= 0) consider(zone_in_);
  if (zone_out_ >= 0) consider(zone_out_);
  for (uint32_t i = 0; i < project_.guide_count(); ++i) consider(project_.guide(i).frame);
  for (uint32_t t = 0; t < project_.track_count(); ++t)
    for (const Clip& c : project_.track(t).clips) {
      if (c.id == ignore) continue;
      consider(c.position);
      consider(c.end());
    }
  return best;
}

// --- Changes ----------------------------------------------------------------------------------------------------------------------------

void TimelineView::report(Status status) {
  last_status_ = status;
  if (status == Status::Ok) {
    project_changed();
    fire(changed_);
  } else {
    invalidate();
    fire(failed_);
  }
}

bool TimelineView::nudge_selected(int64_t frames) {
  UiGuard lock(this);
  const Clip* c = selected_ ? project_.clip(selected_) : nullptr;
  if (!c) return false;
  uint32_t track = 0, index = 0;
  project_.find_clip(selected_, &track, &index);
  int64_t position = c->position + frames;
  position = position < 0 ? 0 : position;
  if (position == c->position) return false;
  const Status status = project_.move_clip(selected_, track, position);
  report(status);
  if (status == Status::Ok) {
    ensure_frame_visible(position);
    invalidate();
  }
  return status == Status::Ok;
}

bool TimelineView::move_selected_to_track(int32_t direction) {
  UiGuard lock(this);
  const Clip* c = selected_ ? project_.clip(selected_) : nullptr;
  if (!c) return false;
  uint32_t track = 0, index = 0;
  project_.find_clip(selected_, &track, &index);
  const TrackKind kind = project_.track(track).kind;
  for (int64_t t = int64_t{track} + direction; t >= 0 && t < project_.track_count(); t += direction) {
    if (project_.track(static_cast<uint32_t>(t)).kind != kind) continue;
    const Status status = project_.move_clip(selected_, static_cast<uint32_t>(t), c->position);
    report(status);
    if (status == Status::Ok) set_current_track(static_cast<uint32_t>(t));
    return status == Status::Ok;
  }
  return false;
}

bool TimelineView::remove_selected(bool ripple) {
  UiGuard lock(this);
  if (!selected_) return false;
  const Status status = project_.remove_clip(selected_, ripple);
  if (status == Status::Ok) selected_ = 0;
  report(status);
  if (status == Status::Ok) fire(selection_changed_);
  return status == Status::Ok;
}

void TimelineView::user_moved(int64_t frame, uint32_t track) {
  frame = frame < 0 ? 0 : frame >= Project::kMaxFrames ? Project::kMaxFrames - 1 : frame;
  const uint32_t count = project_.track_count();
  track = count == 0 ? 0 : track < count ? track : count - 1;
  const bool moved = frame != playhead_;
  playhead_ = frame;
  ensure_frame_visible(frame);
  const Clip* under = project_.clip_at(track, frame);
  const uint32_t chosen = under ? under->id : 0;
  const bool other = chosen != selected_ || track != current_track_;
  selected_ = chosen;
  current_track_ = track;
  ensure_track_visible(track);
  invalidate();
  if (moved) fire(playhead_changed_);
  if (other) fire(selection_changed_);
}

void TimelineView::user_select(uint32_t clip, uint32_t track) {
  const bool other = clip != selected_ || track != current_track_;
  selected_ = clip;
  current_track_ = track;
  invalidate();
  if (other) fire(selection_changed_);
}

// --- Dragging ---------------------------------------------------------------------------------------------------------------------------

const Clip* TimelineView::clip_at_point(int32_t x, int32_t y, uint32_t* track, Grab* grab) const {
  const Rect2D body = body_rect();
  if (!contains(body, x, y)) return nullptr;
  const int32_t t = track_at(y);
  if (t < 0) return nullptr;
  // (a clip a pixel wide is still found: the frame under the pointer, then its neighbours within the grab distance)
  const int64_t frame = frame_at(x);
  const Clip* c = project_.clip_at(static_cast<uint32_t>(t), frame);
  if (!c) {
    const int64_t reach = int64_t{kEdgeGrab} * 1000 / units_per_frame();
    const Clip* before = project_.clip_at(static_cast<uint32_t>(t), frame - reach > 0 ? frame - reach : 0);
    const Clip* after = project_.clip_at(static_cast<uint32_t>(t), frame + reach);
    c = before && absolute(frame_x(before->end()) - x) <= kEdgeGrab ? before : after && absolute(frame_x(after->position) - x) <= kEdgeGrab ? after : nullptr;
  }
  if (!c) return nullptr;
  *track = static_cast<uint32_t>(t);
  const Rect2D r = clip_rect(*track, *c);
  const bool wide = r.width > 3 * kEdgeGrab;   // (a narrow clip is moved, not trimmed, from its middle)
  *grab = wide && x - r.x < kEdgeGrab ? Grab::Start : wide && r.x + static_cast<int32_t>(r.width) - x <= kEdgeGrab ? Grab::End : Grab::Body;
  if (!wide && absolute(x - r.x) <= 1) *grab = Grab::Start;
  else if (!wide && absolute(x - (r.x + static_cast<int32_t>(r.width))) <= 1) *grab = Grab::End;
  return c;
}

void TimelineView::drag_target(int32_t x, int32_t y, uint32_t* track, int64_t* position, int64_t* length) const {
  *track = drag_track_;
  *position = 0;
  *length = 1;
  if (drag_ == Drag::Media) {
    const MediaItem* item = project_.find_media(drag_clip_);
    const int64_t frames = item ? project_.media_frames(*item) : 0;
    *length = frames > 0 ? frames : 5 * frames_per_second(project_);
    const int32_t t = track_at(y);
    *track = t >= 0 ? static_cast<uint32_t>(t) : current_track_;
    int64_t at = frame_at(x);
    const int64_t start = snap(at, 0);
    at = start != at ? start : snap(at + *length, 0) - *length;
    *position = at < 0 ? 0 : at;
    return;
  }
  const Clip* c = project_.clip(drag_clip_);
  if (!c) return;
  const int64_t delta = frame_at(x) - drag_frame_;
  if (drag_ == Drag::Move) {
    int64_t at = c->position + delta;
    const int64_t start = snap(at, c->id);
    at = start != at ? start : snap(at + c->length, c->id) - c->length;
    *position = at < 0 ? 0 : at;
    *length = c->length;
    const int32_t t = track_at(y);
    if (t >= 0 && project_.track(static_cast<uint32_t>(t)).kind == project_.track(drag_track_).kind) *track = static_cast<uint32_t>(t);
  } else if (drag_ == Drag::TrimStart) {
    int64_t start = snap(c->position + delta, c->id);
    start = start < 0 ? 0 : start >= c->end() ? c->end() - 1 : start;
    *position = start;
    *length = c->end() - start;
  } else {
    int64_t end = snap(c->end() + delta, c->id);
    end = end <= c->position ? c->position + 1 : end;
    *position = c->position;
    *length = end - c->position;
  }
}

bool TimelineView::drag_fits(uint32_t track, int64_t position, int64_t length) const {
  if (track >= project_.track_count() || project_.track(track).locked) return false;
  if (drag_ == Drag::Media) {
    const MediaItem* item = project_.find_media(drag_clip_);
    if (!item) return false;
    const bool picture = item->has_video || item->kind == videoedit::MediaKind::Picture || item->kind == videoedit::MediaKind::Color ||
                         item->kind == videoedit::MediaKind::Title;
    const bool fits_kind = project_.track(track).kind == TrackKind::Video ? picture : item->has_audio;
    return fits_kind && project_.space_free(track, position, length);
  }
  return project_.space_free(track, position, length, drag_clip_);
}

void TimelineView::cancel_drag() {
  pressed_ = false;
  drag_ = Drag::None;
  invalidate();
}

void TimelineView::finish_drag() {
  const Drag drag = drag_;
  pressed_ = false;
  drag_ = Drag::None;
  invalidate();
  if (drag != Drag::Move && drag != Drag::TrimStart && drag != Drag::TrimEnd) return;
  const Clip* c = project_.clip(drag_clip_);
  if (!c) return;
  uint32_t track = 0;
  int64_t position = 0, length = 0;
  drag_target(at_x_, at_y_, &track, &position, &length);
  Status status = Status::Ok;
  if (drag == Drag::Move) {
    if (track == drag_track_ && position == c->position) return;
    status = project_.move_clip(drag_clip_, track, position);
    if (status == Status::Ok) current_track_ = track;
  } else if (drag == Drag::TrimStart) {
    if (position == c->position) return;
    status = project_.trim_start(drag_clip_, position);
  } else {
    if (position + length == c->end()) return;
    status = project_.trim_end(drag_clip_, position + length);
  }
  report(status);
}

// --- Painting ---------------------------------------------------------------------------------------------------------------------------

void TimelineView::paint_ruler(Painter& painter, const Theme& t) {
  const Rect2D body = body_rect();
  const Rect2D ruler{body.x, 0, body.width, static_cast<uint32_t>(kRulerHeight)};
  painter.fill(ruler, t.face);
  painter.push_frame(ruler);
  if (!painter.clip_empty()) {
    // The ticks: a step in frames whose labels are at least 90 pixels apart, in whole seconds (or frames, close up).
    const int64_t fps = frames_per_second(project_);
    static constexpr int64_t kSeconds[] = {1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 900, 1800, 3600, 7200, 18000, 36000};
    static constexpr int64_t kFrames[] = {1, 2, 5, 10};
    int64_t step = 0;
    for (const int64_t f : kFrames)
      if (!step && f < fps && f * units_per_frame() / 1000 >= 90) step = f;
    for (const int64_t s : kSeconds)
      if (!step && s * fps * units_per_frame() / 1000 >= 90) step = s * fps;
    if (!step) step = 36000 * fps;
    const int64_t first = frame_at(body.x) / step * step, last = frame_at(body.x + static_cast<int32_t>(body.width)) + step;
    String label(allocator());
    for (int64_t f = first; f <= last; f += step) {
      const int32_t x = frame_x(f) - body.x;
      painter.line(x, kRulerHeight - 8, x, kRulerHeight - 1, t.text);
      for (int32_t minor = 1; minor < 4; ++minor) {
        const int32_t mx = frame_x(f + step * minor / 4) - body.x;
        painter.line(mx, kRulerHeight - 4, mx, kRulerHeight - 1, t.shadow);
      }
      if (format_timecode(project_, f, &label)) painter.text(x + 3, 2, label.view(), t.text);
    }
    // The zone: a bar along the bottom.
    if (zone_in_ >= 0) {
      const int32_t x0 = frame_x(zone_in_) - body.x;
      const int32_t x1 = zone_out_ > zone_in_ ? frame_x(zone_out_) - body.x : x0 + 2;
      painter.fill({x0, kRulerHeight - 5, static_cast<uint32_t>(x1 - x0 > 1 ? x1 - x0 : 1), 4}, t.selection);
    }
    // The guides: a flag at the top.
    for (uint32_t i = 0; i < project_.guide_count(); ++i) {
      const int32_t x = frame_x(project_.guide(i).frame) - body.x;
      painter.fill({x, 0, 7, 6}, t.warning);
      painter.outline({x, 0, 7, 6}, t.warning_text);
      painter.line(x, 0, x, kRulerHeight - 1, t.warning_text);
    }
    // The playhead: a pointer down from the top.
    const int32_t x = frame_x(playhead_) - body.x;
    for (int32_t i = 0; i < 6; ++i) painter.fill({x - 5 + i, kRulerHeight - 7 + i, static_cast<uint32_t>(11 - 2 * i), 1}, t.error);
  }
  painter.pop_frame();
  painter.line(0, kRulerHeight - 1, static_cast<int32_t>(bounds_.width), kRulerHeight - 1, t.dark);
}

void TimelineView::paint_header(Painter& painter, const Theme& t, uint32_t index, const Rect2D& row) {
  const Track& track = project_.track(index);
  const Rect2D head{0, row.y, static_cast<uint32_t>(kHeaderWidth), row.height};
  const bool current = index == current_track_;
  painter.fill(head, current ? (focused() ? t.selection : t.shadow) : t.face);
  painter.bevel(head, false);
  const uint32_t ink = current ? t.selection_text : t.text;
  painter.text(6, row.y + 4, track.name.view(), ink);
  painter.text(6 + Painter::text_width(track.name.view()) + 6, row.y + 4, track.kind == TrackKind::Video ? "video" : "audio", current ? t.selection_text : t.disabled_text);
  static constexpr StringView kLetters[] = {"M", "H", "L"};
  for (uint32_t s = 0; s < 3; ++s) {
    const Switch which = static_cast<Switch>(s);
    const Rect2D r = switch_rect(index, which);
    const bool applies = which != Switch::Hide || track.kind == TrackKind::Video;
    const bool on = which == Switch::Mute ? track.muted : which == Switch::Hide ? track.hidden : track.locked;
    painter.fill(r, on ? t.light : t.face);
    painter.bevel(r, on);
    painter.text_centered({r.x + (on ? 1 : 0), r.y + (on ? 1 : 0), r.width, r.height}, kLetters[s], applies ? t.text : t.disabled_text);
  }
  if (current && focused()) painter.focus_frame({2, row.y + 2, static_cast<uint32_t>(kHeaderWidth - 4), row.height > 4 ? row.height - 4 : 0});
}

void TimelineView::paint_clip(Painter& painter, const Theme& t, const Track& track, uint32_t index, const Clip& clip) {
  const Rect2D r = clip_rect(index, clip);
  const bool chosen = clip.id == selected_;
  painter.fill(r, chosen ? t.selection : t.face);
  painter.bevel(r, false);
  const uint32_t ink = chosen ? t.selection_text : track.locked || track.hidden ? t.disabled_text : t.text;
  // A transition: a line across the frames it takes. Fades: a line from the corner.
  if (clip.transition_frames > 0) {
    const int32_t x1 = frame_x(clip.position + clip.transition_frames);
    painter.line(r.x, r.y + static_cast<int32_t>(r.height) - 1, x1, r.y, ink);
    painter.line(r.x, r.y, x1, r.y + static_cast<int32_t>(r.height) - 1, ink);
  }
  if (clip.fx.fade_in > 0) painter.line(r.x, r.y + static_cast<int32_t>(r.height) - 1, frame_x(clip.position + clip.fx.fade_in), r.y + 1, ink);
  if (clip.fx.fade_out > 0) painter.line(frame_x(clip.end() - clip.fx.fade_out), r.y + 1, r.x + static_cast<int32_t>(r.width) - 1, r.y + static_cast<int32_t>(r.height) - 1, ink);
  painter.push_frame({r.x + 2, r.y + 1, r.width > 4 ? r.width - 4 : 0, r.height > 2 ? r.height - 2 : 0});
  if (!painter.clip_empty()) {
    const MediaItem* item = project_.find_media(clip.media);
    const int32_t left = r.x < 0 ? -r.x : 0;   // (a clip that starts left of the view keeps its name in sight)
    painter.text(left + 2, 2, item ? item->name.view() : StringView("(missing)"), ink);
    String line(allocator());
    bool ok = true;
    if (clip.speed != 100) ok = ok && line.append_uint(clip.speed) && line.append("% ");
    if (clip.muted) ok = ok && line.append("muted ");
    if (clip.transition_frames > 0) ok = ok && line.append(videoedit::transition_name(clip.transition));
    if (ok && !line.empty()) painter.text(left + 2, 2 + Painter::kGlyphHeight, line.view(), ink);
  }
  painter.pop_frame();
}

void TimelineView::paint(Painter& painter) {
  const Theme& t = painter.theme();
  const Rect2D all{0, 0, bounds_.width, bounds_.height};
  painter.fill(all, t.face);
  // The corner above the headers: the playhead's time.
  String time(allocator());
  if (format_timecode(project_, playhead_, &time)) painter.text(6, (kRulerHeight - Painter::kGlyphHeight) / 2, time.view(), t.text);
  paint_ruler(painter, t);
  const Rect2D body = body_rect();
  // The tracks: their headers and rows, clipped to the space under the ruler (drawn in the control's coordinates).
  painter.push_frame({0, body.y, static_cast<uint32_t>(body.x) + body.width, body.height});
  painter.push_frame({0, -body.y, bounds_.width, bounds_.height});
  if (!painter.clip_empty()) {
    for (uint32_t i = 0; i < project_.track_count(); ++i) {
      const Rect2D row = track_rect(i);
      if (row.y + kTrackHeight <= body.y || row.y >= body.y + static_cast<int32_t>(body.height)) continue;
      const Track& track = project_.track(i);
      painter.fill({body.x, row.y, body.width, row.height}, track.kind == TrackKind::Video ? t.field : t.light);
      painter.line(body.x, row.y + kTrackHeight - 1, body.x + static_cast<int32_t>(body.width), row.y + kTrackHeight - 1, t.shadow);
      paint_header(painter, t, i, row);
    }
  }
  painter.pop_frame();
  painter.pop_frame();
  painter.push_frame(body);
  painter.push_frame({-body.x, -body.y, bounds_.width, bounds_.height});
  if (!painter.clip_empty()) {
    const int64_t first = frame_at(body.x), last = frame_at(body.x + static_cast<int32_t>(body.width)) + 1;
    for (uint32_t i = 0; i < project_.track_count(); ++i) {
      const Rect2D row = track_rect(i);
      if (row.y + kTrackHeight <= body.y || row.y >= body.y + static_cast<int32_t>(body.height)) continue;
      const Track& track = project_.track(i);
      for (const Clip& clip : track.clips) {
        if (clip.end() < first) continue;
        if (clip.position > last) break;
        paint_clip(painter, t, track, i, clip);
      }
    }
    // Guides and the zone's edges go down through the tracks.
    for (uint32_t i = 0; i < project_.guide_count(); ++i) {
      const int32_t x = frame_x(project_.guide(i).frame);
      painter.line(x, body.y, x, body.y + static_cast<int32_t>(body.height), t.shadow);
    }
    // The place a drag would put its clip: a solid frame where it fits, a dotted one where it does not.
    if (drag_ == Drag::Move || drag_ == Drag::TrimStart || drag_ == Drag::TrimEnd || drag_ == Drag::Media) {
      uint32_t track = 0;
      int64_t position = 0, length = 0;
      drag_target(at_x_, at_y_, &track, &position, &length);
      if (track < project_.track_count()) {
        const Rect2D row = track_rect(track);
        const int32_t x0 = frame_x(position), x1 = frame_x(position + length);
        const Rect2D ghost{x0, row.y + 1, static_cast<uint32_t>(x1 - x0 > 2 ? x1 - x0 : 2), static_cast<uint32_t>(kTrackHeight - 2)};
        if (drag_fits(track, position, length)) {
          painter.outline(ghost, t.text);
          painter.outline({ghost.x + 1, ghost.y + 1, ghost.width > 2 ? ghost.width - 2 : 0, ghost.height - 2}, t.text);
        } else {
          painter.focus_frame(ghost);
        }
      }
    }
    // The playhead.
    const int32_t x = frame_x(playhead_);
    painter.line(x, body.y, x, body.y + static_cast<int32_t>(body.height), t.error);
    // The keyboard's place when no clip is there: a mark at the playhead on the current track.
    if (focused() && selected_ == 0 && current_track_ < project_.track_count()) {
      const Rect2D row = track_rect(current_track_);
      painter.focus_frame({x - 3, row.y + 3, 7, static_cast<uint32_t>(kTrackHeight - 6)});
    }
  }
  painter.pop_frame();
  painter.pop_frame();
  // The corner between the scroll bars.
  painter.fill({static_cast<int32_t>(bounds_.width) - ScrollBar::kThickness, static_cast<int32_t>(bounds_.height) - ScrollBar::kThickness,
                static_cast<uint32_t>(ScrollBar::kThickness), static_cast<uint32_t>(ScrollBar::kThickness)},
               t.face);
}

// --- Mouse ------------------------------------------------------------------------------------------------------------------------------

void TimelineView::on_mouse_down(const MouseArgs& args) {
  if (args.button != MouseButton::Left) return;
  const Rect2D body = body_rect();
  // The ruler: the playhead goes there, and follows the pointer while the button is down.
  if (args.y < kRulerHeight && args.x >= body.x) {
    pressed_ = true;
    drag_ = Drag::Scrub;
    user_moved(frame_at(args.x), current_track_);
    return;
  }
  const int32_t t = track_at(args.y);
  if (t < 0) return;
  const uint32_t index = static_cast<uint32_t>(t);
  // A track's header: a switch, or the track becomes the current one.
  if (args.x < kHeaderWidth) {
    const Track& track = project_.track(index);
    for (uint32_t s = 0; s < 3; ++s) {
      const Switch which = static_cast<Switch>(s);
      if (!contains(switch_rect(index, which), args.x, args.y)) continue;
      if (which == Switch::Hide && track.kind != TrackKind::Video) return;
      report(project_.set_track_flags(index, which == Switch::Mute ? !track.muted : track.muted, which == Switch::Hide ? !track.hidden : track.hidden,
                                      which == Switch::Lock ? !track.locked : track.locked));
      return;
    }
    user_select(project_.clip_at(index, playhead_) ? project_.clip_at(index, playhead_)->id : 0, index);
    return;
  }
  uint32_t track = 0;
  Grab grab = Grab::Body;
  const Clip* c = clip_at_point(args.x, args.y, &track, &grab);
  if (!c) {   // empty space: nothing is selected, the playhead goes there
    user_moved(frame_at(args.x), index);
    return;
  }
  const uint64_t now = clock_ ? *clock_ : 0;
  const bool twice = clock_ && last_click_clip_ == c->id && now - last_click_us_ <= kDoubleClickUs;
  last_click_clip_ = twice ? 0 : c->id;
  last_click_us_ = now;
  user_select(c->id, track);
  if (twice) {
    fire(activated_);
    return;
  }
  pressed_ = true;
  drag_ = Drag::None;
  press_x_ = at_x_ = args.x;
  press_y_ = at_y_ = args.y;
  drag_clip_ = c->id;
  drag_track_ = track;
  drag_frame_ = frame_at(args.x);
  grab_ = grab;   // (what the press becomes once the pointer has moved far enough)
}

void TimelineView::on_mouse_move(const MouseArgs& args) {
  if (!pressed_) return;
  if (drag_ == Drag::Scrub) {
    const int64_t frame = frame_at(args.x);
    if (frame != playhead_) user_moved(frame, current_track_);
    return;
  }
  at_x_ = args.x;
  at_y_ = args.y;
  if (drag_ == Drag::None) {
    if (absolute(args.x - press_x_) <= kDragSlack && absolute(args.y - press_y_) <= kDragSlack) return;
    drag_ = grab_ == Grab::Start ? Drag::TrimStart : grab_ == Grab::End ? Drag::TrimEnd : Drag::Move;
  }
  invalidate();
}

void TimelineView::on_mouse_up(const MouseArgs& args) {
  if (!pressed_) return;
  if (drag_ == Drag::Scrub || drag_ == Drag::None) {
    pressed_ = false;
    drag_ = Drag::None;
    return;
  }
  at_x_ = args.x;
  at_y_ = args.y;
  finish_drag();
}

void TimelineView::on_mouse_wheel(const MouseArgs& args) {
  const int32_t step = args.wheel > 0 ? -kWheelStep : args.wheel < 0 ? kWheelStep : 0;
  if (args.x < kHeaderWidth) scroll_y_ += step > 0 ? kTrackHeight : step < 0 ? -kTrackHeight : 0;
  else scroll_x_ += step;
  update_scroll_bars();
  invalidate();
}

void TimelineView::on_mouse_wheel_x(const MouseArgs& args) {
  scroll_x_ += args.wheel_x > 0 ? kWheelStep : args.wheel_x < 0 ? -kWheelStep : 0;
  update_scroll_bars();
  invalidate();
}

CursorShape TimelineView::cursor_shape(int32_t x, int32_t y) const {
  if (drag_ == Drag::TrimStart || drag_ == Drag::TrimEnd) return CursorShape::ResizeHorizontal;
  if (drag_ == Drag::Move) return CursorShape::Move;
  uint32_t track = 0;
  Grab grab = Grab::Body;
  if (clip_at_point(x, y, &track, &grab) && grab != Grab::Body) return CursorShape::ResizeHorizontal;
  return CursorShape::Arrow;
}

void TimelineView::prepare_context_menu(int32_t x, int32_t y) {
  if (x < 0 || y < 0) return;   // (from the keyboard: the selection stays)
  uint32_t track = 0;
  Grab grab = Grab::Body;
  if (const Clip* c = clip_at_point(x, y, &track, &grab)) {
    user_select(c->id, track);
    return;
  }
  const int32_t t = track_at(y);
  if (t >= 0) user_select(0, static_cast<uint32_t>(t));
}

// --- Media from the bin -----------------------------------------------------------------------------------------------------------------

bool TimelineView::accepts_drop(StringView text, int32_t, int32_t, const Control* source) const {
  uint32_t media = 0;
  return source != nullptr && parse_media_drag(text, &media) && project_.find_media(media) != nullptr;
}

void TimelineView::on_drag_over(StringView text, int32_t x, int32_t y, const Control* source) {
  uint32_t media = 0;
  if (!accepts_drop(text, x, y, source) || !parse_media_drag(text, &media)) {
    on_drag_leave();
    return;
  }
  drag_ = Drag::Media;
  drag_clip_ = media;
  at_x_ = x;
  at_y_ = y;
  invalidate();
}

void TimelineView::on_drag_leave() {
  if (drag_ != Drag::Media) return;
  drag_ = Drag::None;
  invalidate();
}

void TimelineView::on_drop(StringView text, int32_t x, int32_t y, const Control*) {
  uint32_t media = 0;
  drag_ = Drag::None;
  invalidate();
  if (!parse_media_drag(text, &media)) return;
  drag_ = Drag::Media;
  drag_clip_ = media;
  uint32_t track = 0;
  int64_t position = 0, length = 0;
  drag_target(x, y, &track, &position, &length);
  drag_ = Drag::None;
  uint32_t id = 0;
  const Status status = project_.add_clip(track, media, position, 0, 0, &id);
  if (status == Status::Ok) {
    selected_ = id;
    current_track_ = track;
  }
  report(status);
  if (status == Status::Ok) fire(selection_changed_);
}

// --- Keyboard ---------------------------------------------------------------------------------------------------------------------------

bool TimelineView::on_key(const KeyArgs& args) {
  using namespace hardware;
  const bool shift = (args.modifiers & modifier::kShift) != 0;
  const bool ctrl = (args.modifiers & modifier::kControl) != 0;
  const bool alt = (args.modifiers & (modifier::kLeftAlt | modifier::kRightAlt)) != 0;
  const int64_t second = frames_per_second(project_);
  if (args.usage == key::kEscape) {
    if (drag_ != Drag::None) {
      cancel_drag();
      return true;
    }
    if (selected_ != 0) {
      user_select(0, current_track_);
      return true;
    }
    return false;
  }
  if (alt) {
    switch (args.usage) {
      case key::kLeft: nudge_selected(shift ? -second : -1); return true;
      case key::kRight: nudge_selected(shift ? second : 1); return true;
      case key::kUp: move_selected_to_track(-1); return true;
      case key::kDown: move_selected_to_track(1); return true;
      default: return false;
    }
  }
  switch (args.usage) {
    case key::kLeft: user_moved(ctrl ? previous_cut(playhead_) : playhead_ - (shift ? second : 1), current_track_); return true;
    case key::kRight: user_moved(ctrl ? next_cut(playhead_) : playhead_ + (shift ? second : 1), current_track_); return true;
    case key::kUp:
      if (current_track_ > 0) user_moved(playhead_, current_track_ - 1);
      return true;
    case key::kDown:
      if (current_track_ + 1 < project_.track_count()) user_moved(playhead_, current_track_ + 1);
      return true;
    case 0x4A: user_moved(0, current_track_); return true;                                  // Home
    case 0x4D: user_moved(project_.duration(), current_track_); return true;                // End
    case key::kPageUp: user_moved(previous_guide(playhead_), current_track_); return true;
    case key::kPageDown: user_moved(next_guide(playhead_), current_track_); return true;
    case key::kEnter:
      if (selected_ == 0) return false;
      fire(activated_);
      return true;
    case key::kDelete:
      if (selected_ == 0) return false;
      remove_selected(shift);
      return true;
    default: return false;
  }
}

// --- What the assistant and the tests see -----------------------------------------------------------------------------------------------

void TimelineView::describe(ControlDescription* out) const {
  String says(allocator()), time(allocator());
  const Track* track = current_track_ < project_.track_count() ? &project_.track(current_track_) : nullptr;
  if (format_timecode(project_, playhead_, &time)) {
    static_cast<void>(says.append("playhead ") && says.append(time.view()));
    if (track) static_cast<void>(says.append(", track ") && says.append(track->name.view()));
  }
  out->is("timeline", says.view());
  String name(allocator()), after(allocator());
  const Rect2D body = body_rect();
  for (uint32_t i = 0; i < project_.track_count() && out->wants_more(); ++i) {
    const Track& t = project_.track(i);
    after.clear();
    if (t.muted) static_cast<void>(after.append(", muted"));
    if (t.hidden) static_cast<void>(after.append(", hidden"));
    if (t.locked) static_cast<void>(after.append(", locked"));
    if (ControlDescription::Part* p = out->add(t.name.view(), intersect(Rect2D{0, track_rect(i).y, static_cast<uint32_t>(kHeaderWidth), static_cast<uint32_t>(kTrackHeight)},
                                                                         {0, body.y, static_cast<uint32_t>(kHeaderWidth), body.height}),
                                               kTrackPart | i, after.view()))
      p->selected = i == current_track_;
    for (const Clip& c : t.clips) {
      if (!out->wants_more()) break;
      const MediaItem* item = project_.find_media(c.media);
      if (!name.assign(item ? item->name.view() : StringView("(missing)"))) continue;
      after.clear();
      String from(allocator()), to(allocator());
      if (format_timecode(project_, c.position, &from) && format_timecode(project_, c.end(), &to))
        static_cast<void>(after.append(" ") && after.append(from.view()) && after.append(" to ") && after.append(to.view()));
      if (ControlDescription::Part* p = out->add(name.view(), intersect(clip_rect(i, c), body), c.id, after.view(), t.name.view())) p->selected = c.id == selected_;
    }
  }
}

void TimelineView::reveal_part(uint32_t key) {
  if (key & kTrackPart) {
    ensure_track_visible(key & ~kTrackPart);
    invalidate();
    return;
  }
  uint32_t track = 0, index = 0;
  if (!project_.find_clip(key, &track, &index)) return;
  ensure_track_visible(track);
  ensure_frame_visible(project_.track(track).clips[index].position);
  invalidate();
}

}  // namespace gui
