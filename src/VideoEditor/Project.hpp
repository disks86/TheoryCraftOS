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

// The project of the video editor (docs/VideoEditor.md): the media it uses (the "bin"), and the timeline those are cut together on.
//
// The timeline is a list of tracks, shown top to bottom. A video track holds clips whose pictures are laid over those of the video
// tracks below it (the topmost track is in front), and whose sound plays as well; an audio track holds clips that only sound. Time is
// counted in frames of the project's frame rate. A clip is a piece of one media item: it starts at `position` on its track, lasts
// `length` frames, and shows the media from frame `in` on, at `speed` percent (200: twice as fast, so it uses 2 * length frames of the
// media). Clips on a track never overlap.
//
// Each clip has its effects (opacity, brightness, contrast, saturation, size and place in the frame, fades in and out, volume) and
// may come in with a transition: over its first frames it is mixed in (dissolved or wiped) over what is under it - the clip before
// it on the same track when that one ends where it starts (its picture and sound go on from where it was cut, as far as its media
// reaches), and otherwise the tracks below.
//
// Media are video files, sound files, still pictures, plain colours and titles (text drawn by the editor). Files are referred to by
// their path; what they hold (length, size, whether they have sound) is found when they are added (Media.hpp) and kept in the project.
//
// Every change goes through the methods here, which check it first (a clip must fit where it goes, its media must reach) and leave the
// project as it was when they fail. Every change can be undone. The project is saved as XML (to_xml / from_xml, a .tcvideo file).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"
#include "Utility/UniquePointer.hpp"

namespace videoedit {

enum class Status : uint8_t {
  Ok,
  OutOfMemory,
  NotFound,      // no such clip, track or media item
  Overlap,       // the clip would cover another one on its track
  Locked,        // the track is locked
  OutOfRange,    // a value outside what it may be (a length of 0, a place before the start, beyond the media's end)
  WrongTrack,    // a clip whose media has no picture on a video track, or no sound on an audio track
  BadFile,       // a project file that is damaged or not one
};
const char* status_text(Status status);

enum class MediaKind : uint8_t { Video, Audio, Picture, Color, Title };
enum class TrackKind : uint8_t { Video, Audio };
enum class TransitionKind : uint8_t { Dissolve, WipeLeft, WipeRight, WipeUp, WipeDown, kCount };
enum class TextAlign : uint8_t { Left, Center, Right };
enum class TextPlace : uint8_t { Top, Middle, Bottom };
const char* media_kind_name(MediaKind kind);
const char* transition_name(TransitionKind kind);

// How a title's text looks. The size is in pixels of a frame 1080 pixels high (it grows and shrinks with the project's height).
struct TitleStyle {
  uint32_t color = 0xFFFFFFFF;   // 0xAARRGGBB
  uint32_t box = 0;              // a box behind the text (alpha 0: none)
  uint16_t size = 96;            // 8 .. 720
  bool bold = true;
  TextAlign align = TextAlign::Center;
  TextPlace place = TextPlace::Bottom;
  bool operator==(const TitleStyle&) const = default;
};

struct MediaItem {
  explicit MediaItem(allocators::IAllocator& allocator) : name(allocator), path(allocator), text(allocator) {}
  uint32_t id = 0;
  MediaKind kind = MediaKind::Video;
  String name;                   // what the bin shows
  String path;                   // the file (Video, Audio, Picture)
  String text;                   // a title's text: lines separated by '\n'
  int64_t duration_us = 0;       // a file's length (Video, Audio); 0 for those that last as long as they are used
  uint32_t width = 0, height = 0;          // the picture's size (Video, Picture)
  bool has_video = false, has_audio = false;
  uint32_t color = 0xFF000000;   // a Color item's colour
  TitleStyle title;
};

// Values a clip is changed by. Ranges are what the checks allow.
struct Effects {
  uint8_t opacity = 100;         // 0 .. 100 percent
  int16_t brightness = 0;        // -100 .. 100
  int16_t contrast = 0;          // -100 .. 100
  uint16_t saturation = 100;     // 0 (grey) .. 200 percent
  uint16_t scale = 100;          // 10 .. 400 percent of the size that fits the frame
  int16_t offset_x = 0, offset_y = 0;   // -100 .. 100 percent of the frame's width and height
  uint16_t volume = 100;         // 0 .. 400 percent
  // Frames (each at most the clip's length) over which the clip comes in from what is under it - black on the lowest track - and
  // from silence, and goes out to them again.
  int64_t fade_in = 0, fade_out = 0;
  bool operator==(const Effects&) const = default;
};
bool effects_valid(const Effects& fx);

struct Clip {
  uint32_t id = 0;
  uint32_t media = 0;
  int64_t position = 0;          // first frame on the timeline
  int64_t in = 0;                // first frame of the media it shows (project frames, at speed 100)
  int64_t length = 1;
  uint16_t speed = 100;          // 10 .. 1000 percent
  bool muted = false;            // its sound is left out
  Effects fx;
  TransitionKind transition = TransitionKind::Dissolve;
  int64_t transition_frames = 0; // 0: none; at most the clip's length
  int64_t end() const { return position + length; }
  // The frames of the media the clip uses, from `in` (at speed 100: its length).
  int64_t source_frames() const { return (length * speed + 99) / 100; }
};

struct Track {
  explicit Track(allocators::IAllocator& allocator) : name(allocator), clips(allocator) {}
  uint32_t id = 0;
  TrackKind kind = TrackKind::Video;
  String name;
  bool muted = false, hidden = false, locked = false;
  List<Clip> clips;              // by position, never overlapping
};

struct Guide {
  explicit Guide(allocators::IAllocator& allocator) : text(allocator) {}
  int64_t frame = 0;
  String text;
};

struct ProjectSettings {
  uint32_t width = 1920, height = 1080;    // even, 16 .. 8192
  uint32_t fps_num = 30, fps_den = 1;      // 1 .. 240 frames a second
  uint32_t sample_rate = 48000;            // one of the AAC rates from 8000 to 96000; two channels
  bool operator==(const ProjectSettings&) const = default;
};
bool settings_valid(const ProjectSettings& s);

class Project {
 public:
  static constexpr uint32_t kMaxTracks = 32;
  static constexpr uint32_t kMaxMedia = 4096;
  static constexpr uint32_t kMaxClipsPerTrack = 16384;
  static constexpr uint32_t kMaxUndo = 100;
  static constexpr int64_t kMaxFrames = int64_t{1} << 31;   // the timeline's end (about 2 years at 30 frames a second)
  static constexpr uint64_t kMaxTextBytes = 4096;

  explicit Project(allocators::IAllocator& allocator);
  Project(const Project&) = delete;
  Project& operator=(const Project&) = delete;

  // An empty project: two video tracks and two audio tracks, nothing in the bin, the given settings. Clears undo and redo.
  [[nodiscard]] Status reset(const ProjectSettings& settings = ProjectSettings());

  const ProjectSettings& settings() const { return settings_; }
  [[nodiscard]] Status set_settings(const ProjectSettings& settings);

  // --- Time
  // Microseconds at the start of a frame, and the frame a time falls in.
  int64_t frame_to_us(int64_t frame) const;
  int64_t us_to_frame(int64_t us) const;
  // A media item's length in frames (rounded down; at least 1), or 0 for one that lasts as long as it is used.
  int64_t media_frames(const MediaItem& item) const;
  // The end of the last clip.
  int64_t duration() const;

  // --- The bin
  uint32_t media_count() const { return static_cast<uint32_t>(media_.count()); }
  const MediaItem& media_at(uint32_t index) const { return media_[index]; }
  const MediaItem* find_media(uint32_t id) const;
  // Adds an item (its id is chosen here and returned in *id). Its name, path and text must fit kMaxTextBytes.
  [[nodiscard]] Status add_media(MediaItem&& item, uint32_t* id);
  // Removes an item and every clip of it.
  [[nodiscard]] Status remove_media(uint32_t id);
  [[nodiscard]] Status rename_media(uint32_t id, StringView name);
  [[nodiscard]] Status set_title(uint32_t id, StringView text, const TitleStyle& style);
  [[nodiscard]] Status set_color(uint32_t id, uint32_t color);
  // How many clips use an item.
  uint32_t uses_of(uint32_t media) const;

  // --- Tracks
  uint32_t track_count() const { return static_cast<uint32_t>(tracks_.count()); }
  const Track& track(uint32_t index) const { return *tracks_[index]; }
  // The index of a track, or UINT32_MAX.
  uint32_t track_index(uint32_t id) const;
  // Inserts a track at `index` (0: at the top) named after its kind and number ("V3", "A2").
  [[nodiscard]] Status insert_track(uint32_t index, TrackKind kind, uint32_t* id = nullptr);
  [[nodiscard]] Status remove_track(uint32_t index);
  [[nodiscard]] Status rename_track(uint32_t index, StringView name);
  [[nodiscard]] Status set_track_flags(uint32_t index, bool muted, bool hidden, bool locked);

  // --- Clips
  // The clip with an id, and where it is. False if there is none.
  bool find_clip(uint32_t id, uint32_t* track, uint32_t* index) const;
  const Clip* clip(uint32_t id) const;
  // The clip of a track that covers a frame (nullptr: none).
  const Clip* clip_at(uint32_t track, int64_t frame) const;
  // Whether `length` frames from `position` on a track are free (the clip `ignore` does not count).
  bool space_free(uint32_t track, int64_t position, int64_t length, uint32_t ignore = 0) const;
  // How many frames of a media item a clip that starts at `in` may use (INT64_MAX: as many as it likes).
  int64_t available_frames(const MediaItem& item, int64_t in) const;

  // Puts a piece of a media item on a track: `length` 0 takes all of the item from `in` (5 seconds for a picture, a colour or a
  // title). The new clip's id goes to *id.
  [[nodiscard]] Status add_clip(uint32_t track, uint32_t media, int64_t position, int64_t in = 0, int64_t length = 0, uint32_t* id = nullptr);
  // Moves a clip to another place, on its track or another one of the same kind.
  [[nodiscard]] Status move_clip(uint32_t id, uint32_t track, int64_t position);
  // Moves a clip's start (the media under it stays where it is: the start shows more or less of it) / its end.
  [[nodiscard]] Status trim_start(uint32_t id, int64_t position);
  [[nodiscard]] Status trim_end(uint32_t id, int64_t end);
  // Cuts a clip in two at a frame inside it; the second piece's id goes to *id.
  [[nodiscard]] Status split_clip(uint32_t id, int64_t frame, uint32_t* second = nullptr);
  // Removes a clip. With `ripple`, the clips after it on its track move left to close the gap.
  [[nodiscard]] Status remove_clip(uint32_t id, bool ripple = false);
  // Removes the empty space at `frame` on a track: the clips after it move left to the end of the clip before it.
  [[nodiscard]] Status close_gap(uint32_t track, int64_t frame);
  [[nodiscard]] Status set_effects(uint32_t id, const Effects& fx);
  // Changes the speed; the clip keeps its length if the media reaches, and is shortened to what it has if not.
  [[nodiscard]] Status set_speed(uint32_t id, uint16_t speed);
  [[nodiscard]] Status set_muted(uint32_t id, bool muted);
  [[nodiscard]] Status set_transition(uint32_t id, TransitionKind kind, int64_t frames);
  // Puts a copy of a video track's clip on the first audio track with room for it (or a new one at the bottom) and mutes the
  // original: its sound can then be cut on its own. The copy's id goes to *id.
  [[nodiscard]] Status detach_audio(uint32_t id, uint32_t* audio_id = nullptr);

  // The clip before `clip` on its track that ends where it starts (the one a transition mixes it from), or nullptr.
  const Clip* adjoining_before(uint32_t track, const Clip& clip) const;

  // --- Guides (markers on the ruler), by frame.
  uint32_t guide_count() const { return static_cast<uint32_t>(guides_.count()); }
  const Guide& guide(uint32_t index) const { return guides_[index]; }
  [[nodiscard]] Status add_guide(int64_t frame, StringView text);
  [[nodiscard]] Status remove_guide(uint32_t index);

  // --- Undo
  bool can_undo() const { return undo_.count() != 0; }
  bool can_redo() const { return redo_.count() != 0; }
  [[nodiscard]] Status undo();
  [[nodiscard]] Status redo();
  // Several changes that are undone as one: between begin_group() and end_group() only the first takes a snapshot.
  void begin_group() { ++group_depth_; }
  void end_group() {
    if (group_depth_ && --group_depth_ == 0) group_open_ = false;
  }
  void clear_history() {
    undo_.clear();
    redo_.clear();
  }

  // Changed since the last mark_saved() (or reset() / from_xml()).
  bool modified() const { return revision_ != saved_revision_; }
  void mark_saved() { saved_revision_ = revision_; }
  // Goes up at every change (and undo and redo): the views redraw when it moves.
  uint64_t revision() const { return revision_; }

  // --- The file
  [[nodiscard]] bool to_xml(String* out) const;
  // Reads a project. Everything is checked; a file that is damaged leaves the project as it was (BadFile). Clears undo and redo.
  [[nodiscard]] Status from_xml(StringView xml);

  allocators::IAllocator& allocator() const { return allocator_; }

 private:
  // A snapshot of the project before a change (when not inside a group that has one already).
  [[nodiscard]] bool remember();
  // The change failed: the snapshot that remember() took goes.
  void forget();
  void changed() { ++revision_; }
  [[nodiscard]] Status restore(StringView xml);
  Track* track_of(uint32_t clip_id, uint32_t* index);
  uint32_t next_id() { return next_id_++; }
  // Puts a clip in its place on a track (sorted by position). False if memory ran out.
  [[nodiscard]] static bool place(Track& track, const Clip& clip);
  [[nodiscard]] Status parse(StringView xml);
  bool media_fits(const MediaItem& item, TrackKind kind) const;

  allocators::IAllocator& allocator_;
  ProjectSettings settings_;
  List<MediaItem> media_;
  List<UniquePointer<Track>> tracks_;   // (a track holds a list, which does not move: each has its own place)
  List<Guide> guides_;
  List<String> undo_, redo_;
  uint32_t next_id_ = 1;
  uint32_t group_depth_ = 0;
  bool group_open_ = false;
  uint64_t revision_ = 1, saved_revision_ = 1;
};

}  // namespace videoedit
