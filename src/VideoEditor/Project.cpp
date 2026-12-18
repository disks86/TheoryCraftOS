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

#include "VideoEditor/Project.hpp"

#include "Presentation/Xml.hpp"

namespace videoedit {

namespace xml = presentation::xml;

namespace {

constexpr int64_t kMaxDurationUs = int64_t{1} << 46;   // about two years: what a media file may say it lasts
constexpr uint32_t kMaxPictureSide = 65535;
constexpr const char* kKindNames[] = {"video", "audio", "picture", "color", "title"};
constexpr const char* kTransitionNames[] = {"dissolve", "wipe-left", "wipe-right", "wipe-up", "wipe-down"};
constexpr const char* kTransitionTitles[] = {"Dissolve", "Wipe from Left", "Wipe from Right", "Wipe from Top", "Wipe from Bottom"};
constexpr const char* kAligns[] = {"left", "center", "right"};
constexpr const char* kPlaces[] = {"top", "middle", "bottom"};

bool title_valid(const TitleStyle& s) {
  return s.size >= 8 && s.size <= 720 && static_cast<uint8_t>(s.align) <= 2 && static_cast<uint8_t>(s.place) <= 2;
}

int64_t mul_div(int64_t a, int64_t b, int64_t c) { return static_cast<int64_t>(static_cast<__int128>(a) * b / c); }

// --- Writing

bool put_attr(String* out, StringView name, StringView value) {
  return out->push_back(' ') && out->append(name) && out->append("=\"") && xml::append_escaped(out, value, true) && out->push_back('"');
}
bool put_int(String* out, StringView name, int64_t value) {
  return out->push_back(' ') && out->append(name) && out->append("=\"") && out->append_int(value) && out->push_back('"');
}
bool put_bool(String* out, StringView name, bool value) { return put_int(out, name, value ? 1 : 0); }
bool put_color(String* out, StringView name, uint32_t color) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  char text[9] = {'#'};
  for (uint32_t i = 0; i < 8; ++i) text[1 + i] = kHex[(color >> (28 - 4 * i)) & 0xF];
  return put_attr(out, name, StringView(text, 9));
}

// --- Reading

bool get_int(const xml::Reader& r, StringView name, int64_t low, int64_t high, int64_t* out) {
  int64_t v = 0;
  if (!r.attribute_int(name, &v) || v < low || v > high) return false;
  *out = v;
  return true;
}
// An attribute that may be missing (then `fallback`), but must be in range when it is there.
bool opt_int(const xml::Reader& r, StringView name, int64_t low, int64_t high, int64_t fallback, int64_t* out) {
  StringView raw;
  if (!r.attribute_local(name, &raw)) {
    *out = fallback;
    return true;
  }
  return get_int(r, name, low, high, out);
}
bool opt_bool(const xml::Reader& r, StringView name, bool* out) {
  int64_t v = 0;
  if (!opt_int(r, name, 0, 1, 0, &v)) return false;
  *out = v != 0;
  return true;
}
bool get_color(const xml::Reader& r, StringView name, uint32_t fallback, uint32_t* out) {
  StringView raw;
  if (!r.attribute_local(name, &raw)) {
    *out = fallback;
    return true;
  }
  if (raw.size() != 9 || raw[0] != '#') return false;
  uint32_t v = 0;
  for (uint64_t i = 1; i < 9; ++i) {
    const char c = raw[i];
    const uint32_t digit = uint32_t(c - '0') < 10 ? uint32_t(c - '0') : uint32_t((c | 0x20) - 'a') < 6 ? uint32_t((c | 0x20) - 'a' + 10) : 16;
    if (digit > 15) return false;
    v = v << 4 | digit;
  }
  *out = v;
  return true;
}
// The index of `raw` among `names`, or `count` if it is none of them.
template <uint32_t N>
uint32_t name_index(StringView raw, const char* const (&names)[N]) {
  for (uint32_t i = 0; i < N; ++i)
    if (raw.equals(names[i])) return i;
  return N;
}
bool get_text(const xml::Reader& r, StringView name, String* out) {
  StringView raw;
  out->clear();
  if (!r.attribute_local(name, &raw)) return true;
  return raw.size() <= Project::kMaxTextBytes && xml::append_decoded(out, raw) && out->size() <= Project::kMaxTextBytes;
}

}  // namespace

const char* status_text(Status status) {
  switch (status) {
    case Status::Ok: return "Done.";
    case Status::OutOfMemory: return "There is not enough memory.";
    case Status::NotFound: return "It is no longer there.";
    case Status::Overlap: return "There is another clip in the way.";
    case Status::Locked: return "The track is locked.";
    case Status::OutOfRange: return "That does not fit: the clip or its media is too short, or it would start before the beginning.";
    case Status::WrongTrack: return "That clip does not belong on that kind of track.";
    case Status::BadFile: return "It is not a video project, or it is damaged.";
  }
  return "";
}

const char* media_kind_name(MediaKind kind) {
  static constexpr const char* kTitles[] = {"Video", "Sound", "Picture", "Color", "Title"};
  return static_cast<uint8_t>(kind) < 5 ? kTitles[static_cast<uint8_t>(kind)] : "";
}

const char* transition_name(TransitionKind kind) {
  return static_cast<uint8_t>(kind) < static_cast<uint8_t>(TransitionKind::kCount) ? kTransitionTitles[static_cast<uint8_t>(kind)] : "";
}

bool effects_valid(const Effects& fx) {
  return fx.opacity <= 100 && fx.brightness >= -100 && fx.brightness <= 100 && fx.contrast >= -100 && fx.contrast <= 100 && fx.saturation <= 200 &&
         fx.scale >= 10 && fx.scale <= 400 && fx.offset_x >= -100 && fx.offset_x <= 100 && fx.offset_y >= -100 && fx.offset_y <= 100 && fx.volume <= 400 &&
         fx.fade_in >= 0 && fx.fade_out >= 0;
}

bool settings_valid(const ProjectSettings& s) {
  if (s.width < 16 || s.height < 16 || s.width > 8192 || s.height > 8192 || (s.width | s.height) & 1) return false;
  if (s.fps_num == 0 || s.fps_den == 0 || s.fps_num > 240000 || s.fps_den > 1001) return false;
  // 1 .. 240 frames a second
  if (s.fps_num < s.fps_den || uint64_t{s.fps_num} > uint64_t{s.fps_den} * 240) return false;
  // (the rates AAC has: what an MP4 export needs)
  static constexpr uint32_t kRates[] = {8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000, 64000, 88200, 96000};
  for (const uint32_t rate : kRates)
    if (s.sample_rate == rate) return true;
  return false;
}

Project::Project(allocators::IAllocator& allocator) : allocator_(allocator), media_(allocator), tracks_(allocator), guides_(allocator), undo_(allocator), redo_(allocator) {}

Status Project::reset(const ProjectSettings& settings) {
  if (!settings_valid(settings)) [[unlikely]] return Status::OutOfRange;
  media_.clear();
  tracks_.clear();
  guides_.clear();
  clear_history();
  settings_ = settings;
  next_id_ = 1;
  group_depth_ = 0;
  group_open_ = false;
  static constexpr TrackKind kKinds[] = {TrackKind::Video, TrackKind::Video, TrackKind::Audio, TrackKind::Audio};
  static constexpr const char* kNames[] = {"V2", "V1", "A1", "A2"};
  for (uint32_t i = 0; i < 4; ++i) {
    UniquePointer<Track> t = UniquePointer<Track>::make(allocator_, allocator_);
    if (!t) [[unlikely]] return Status::OutOfMemory;
    t->id = next_id();
    t->kind = kKinds[i];
    if (!t->name.assign(kNames[i]) || !tracks_.push_back(static_cast<UniquePointer<Track>&&>(t))) [[unlikely]] return Status::OutOfMemory;
  }
  changed();
  saved_revision_ = revision_;
  return Status::Ok;
}

Status Project::set_settings(const ProjectSettings& settings) {
  if (!settings_valid(settings)) [[unlikely]] return Status::OutOfRange;
  if (settings == settings_) return Status::Ok;
  if (!remember()) [[unlikely]] return Status::OutOfMemory;
  settings_ = settings;
  changed();
  return Status::Ok;
}

int64_t Project::frame_to_us(int64_t frame) const { return mul_div(frame, int64_t{settings_.fps_den} * 1000000, settings_.fps_num); }

int64_t Project::us_to_frame(int64_t us) const {
  const __int128 scaled = static_cast<__int128>(us) * settings_.fps_num;
  const int64_t den = int64_t{settings_.fps_den} * 1000000;
  // (rounded towards minus infinity, so that a time before 0 is in frame -1)
  __int128 q = scaled / den;
  if (scaled % den != 0 && scaled < 0) --q;
  return static_cast<int64_t>(q);
}

int64_t Project::media_frames(const MediaItem& item) const {
  if (item.kind != MediaKind::Video && item.kind != MediaKind::Audio) return 0;
  const int64_t frames = us_to_frame(item.duration_us);
  return frames > 0 ? frames : 1;
}

int64_t Project::available_frames(const MediaItem& item, int64_t in) const {
  const int64_t frames = media_frames(item);
  if (frames == 0) return INT64_MAX;
  return frames > in ? frames - in : 0;
}

int64_t Project::duration() const {
  int64_t end = 0;
  for (const UniquePointer<Track>& owned : tracks_) {
    const Track& t = *owned;
    if (t.clips.count() == 0) continue;
    const int64_t e = t.clips[t.clips.count() - 1].end();
    end = e > end ? e : end;
  }
  return end;
}

const MediaItem* Project::find_media(uint32_t id) const {
  for (const MediaItem& m : media_)
    if (m.id == id) return &m;
  return nullptr;
}

uint32_t Project::uses_of(uint32_t media) const {
  uint32_t n = 0;
  for (const UniquePointer<Track>& t : tracks_)
    for (const Clip& c : t->clips) n += c.media == media;
  return n;
}

Status Project::add_media(MediaItem&& item, uint32_t* id) {
  if (media_.count() >= kMaxMedia) [[unlikely]] return Status::OutOfRange;
  if (static_cast<uint8_t>(item.kind) > static_cast<uint8_t>(MediaKind::Title) || !title_valid(item.title)) [[unlikely]] return Status::OutOfRange;
  if (item.name.size() > kMaxTextBytes || item.path.size() > kMaxTextBytes || item.text.size() > kMaxTextBytes) [[unlikely]] return Status::OutOfRange;
  if (item.duration_us < 0 || item.duration_us > kMaxDurationUs || item.width > kMaxPictureSide || item.height > kMaxPictureSide) [[unlikely]] return Status::OutOfRange;
  if (!remember()) [[unlikely]] return Status::OutOfMemory;
  item.id = next_id();
  if (item.kind == MediaKind::Picture || item.kind == MediaKind::Color || item.kind == MediaKind::Title) item.has_video = true;
  if (item.kind == MediaKind::Audio) {
    item.has_audio = true;
    item.has_video = false;
  }
  const uint32_t new_id = item.id;
  if (!media_.push_back(static_cast<MediaItem&&>(item))) [[unlikely]] {
    forget();
    return Status::OutOfMemory;
  }
  if (id) *id = new_id;
  changed();
  return Status::Ok;
}

Status Project::remove_media(uint32_t id) {
  uint64_t at = media_.count();
  for (uint64_t i = 0; i < media_.count(); ++i)
    if (media_[i].id == id) at = i;
  if (at == media_.count()) [[unlikely]] return Status::NotFound;
  for (const UniquePointer<Track>& t : tracks_)
    for (const Clip& c : t->clips)
      if (c.media == id && t->locked) [[unlikely]] return Status::Locked;
  if (!remember()) [[unlikely]] return Status::OutOfMemory;
  for (UniquePointer<Track>& t : tracks_) {
    for (uint64_t i = t->clips.count(); i-- > 0;)
      if (t->clips[i].media == id) static_cast<void>(t->clips.remove_at(i));
  }
  static_cast<void>(media_.remove_at(at));
  changed();
  return Status::Ok;
}

Status Project::rename_media(uint32_t id, StringView name) {
  MediaItem* m = nullptr;
  for (MediaItem& item : media_)
    if (item.id == id) m = &item;
  if (!m) [[unlikely]] return Status::NotFound;
  if (name.size() > kMaxTextBytes) [[unlikely]] return Status::OutOfRange;
  if (m->name.equals(name)) return Status::Ok;
  if (!remember()) [[unlikely]] return Status::OutOfMemory;
  if (!m->name.assign(name)) [[unlikely]] {
    forget();
    return Status::OutOfMemory;
  }
  changed();
  return Status::Ok;
}

Status Project::set_title(uint32_t id, StringView text, const TitleStyle& style) {
  MediaItem* m = nullptr;
  for (MediaItem& item : media_)
    if (item.id == id) m = &item;
  if (!m) [[unlikely]] return Status::NotFound;
  if (m->kind != MediaKind::Title || text.size() > kMaxTextBytes || !title_valid(style)) [[unlikely]] return Status::OutOfRange;
  if (m->text.equals(text) && m->title == style) return Status::Ok;
  if (!remember()) [[unlikely]] return Status::OutOfMemory;
  if (!m->text.assign(text)) [[unlikely]] {
    forget();
    return Status::OutOfMemory;
  }
  m->title = style;
  changed();
  return Status::Ok;
}

Status Project::set_color(uint32_t id, uint32_t color) {
  MediaItem* m = nullptr;
  for (MediaItem& item : media_)
    if (item.id == id) m = &item;
  if (!m) [[unlikely]] return Status::NotFound;
  if (m->kind != MediaKind::Color) [[unlikely]] return Status::OutOfRange;
  if (m->color == color) return Status::Ok;
  if (!remember()) [[unlikely]] return Status::OutOfMemory;
  m->color = color;
  changed();
  return Status::Ok;
}

// --- Tracks

uint32_t Project::track_index(uint32_t id) const {
  for (uint32_t i = 0; i < tracks_.count(); ++i)
    if ((*tracks_[i]).id == id) return i;
  return UINT32_MAX;
}

Status Project::insert_track(uint32_t index, TrackKind kind, uint32_t* id) {
  if (tracks_.count() >= kMaxTracks || index > tracks_.count() || static_cast<uint8_t>(kind) > 1) [[unlikely]] return Status::OutOfRange;
  if (!remember()) [[unlikely]] return Status::OutOfMemory;
  UniquePointer<Track> t = UniquePointer<Track>::make(allocator_, allocator_);
  if (!t) [[unlikely]] {
    forget();
    return Status::OutOfMemory;
  }
  t->id = next_id();
  t->kind = kind;
  uint32_t same = 1;
  for (const UniquePointer<Track>& other : tracks_) same += other->kind == kind;
  if (!t->name.push_back(kind == TrackKind::Video ? 'V' : 'A') || !t->name.append_uint(same) || !tracks_.insert(index, static_cast<UniquePointer<Track>&&>(t))) [[unlikely]] {
    forget();
    return Status::OutOfMemory;
  }
  if (id) *id = (*tracks_[index]).id;
  changed();
  return Status::Ok;
}

Status Project::remove_track(uint32_t index) {
  if (index >= tracks_.count()) [[unlikely]] return Status::NotFound;
  if (tracks_.count() == 1) [[unlikely]] return Status::OutOfRange;
  if ((*tracks_[index]).locked) [[unlikely]] return Status::Locked;
  if (!remember()) [[unlikely]] return Status::OutOfMemory;
  static_cast<void>(tracks_.remove_at(index));
  changed();
  return Status::Ok;
}

Status Project::rename_track(uint32_t index, StringView name) {
  if (index >= tracks_.count()) [[unlikely]] return Status::NotFound;
  if (name.size() > kMaxTextBytes || name.empty()) [[unlikely]] return Status::OutOfRange;
  if ((*tracks_[index]).name.equals(name)) return Status::Ok;
  if (!remember()) [[unlikely]] return Status::OutOfMemory;
  if (!(*tracks_[index]).name.assign(name)) [[unlikely]] {
    forget();
    return Status::OutOfMemory;
  }
  changed();
  return Status::Ok;
}

Status Project::set_track_flags(uint32_t index, bool muted, bool hidden, bool locked) {
  if (index >= tracks_.count()) [[unlikely]] return Status::NotFound;
  Track& t = (*tracks_[index]);
  if (t.muted == muted && t.hidden == hidden && t.locked == locked) return Status::Ok;
  if (!remember()) [[unlikely]] return Status::OutOfMemory;
  t.muted = muted;
  t.hidden = hidden;
  t.locked = locked;
  changed();
  return Status::Ok;
}

// --- Clips

bool Project::find_clip(uint32_t id, uint32_t* track, uint32_t* index) const {
  for (uint32_t t = 0; t < tracks_.count(); ++t) {
    const List<Clip>& clips = (*tracks_[t]).clips;
    for (uint32_t i = 0; i < clips.count(); ++i) {
      if (clips[i].id == id) {
        if (track) *track = t;
        if (index) *index = i;
        return true;
      }
    }
  }
  return false;
}

const Clip* Project::clip(uint32_t id) const {
  uint32_t t = 0, i = 0;
  return find_clip(id, &t, &i) ? &(*tracks_[t]).clips[i] : nullptr;
}

Track* Project::track_of(uint32_t clip_id, uint32_t* index) {
  uint32_t t = 0;
  return find_clip(clip_id, &t, index) ? &(*tracks_[t]) : nullptr;
}

const Clip* Project::clip_at(uint32_t track, int64_t frame) const {
  if (track >= tracks_.count()) return nullptr;
  const List<Clip>& clips = (*tracks_[track]).clips;
  // (binary search: the clips are sorted and do not overlap)
  uint64_t low = 0, high = clips.count();
  while (low < high) {
    const uint64_t mid = (low + high) / 2;
    if (clips[mid].end() <= frame) low = mid + 1;
    else high = mid;
  }
  return low < clips.count() && clips[low].position <= frame ? &clips[low] : nullptr;
}

bool Project::space_free(uint32_t track, int64_t position, int64_t length, uint32_t ignore) const {
  if (track >= tracks_.count() || position < 0 || length <= 0 || position > kMaxFrames - length) return false;
  for (const Clip& c : (*tracks_[track]).clips) {
    if (c.id == ignore) continue;
    if (c.position < position + length && position < c.end()) return false;
    if (c.position >= position + length) break;
  }
  return true;
}

bool Project::media_fits(const MediaItem& item, TrackKind kind) const {
  return kind == TrackKind::Video ? item.has_video : item.has_audio;
}

bool Project::place(Track& track, const Clip& clip) {
  uint64_t at = 0;
  while (at < track.clips.count() && track.clips[at].position < clip.position) ++at;
  return track.clips.insert(at, clip);
}

const Clip* Project::adjoining_before(uint32_t track, const Clip& clip) const {
  if (track >= tracks_.count() || clip.position == 0) return nullptr;
  const Clip* before = clip_at(track, clip.position - 1);
  return before && before->end() == clip.position ? before : nullptr;
}

Status Project::add_clip(uint32_t track, uint32_t media, int64_t position, int64_t in, int64_t length, uint32_t* id) {
  if (track >= tracks_.count()) [[unlikely]] return Status::NotFound;
  const MediaItem* item = find_media(media);
  if (!item) [[unlikely]] return Status::NotFound;
  Track& t = (*tracks_[track]);
  if (t.locked) [[unlikely]] return Status::Locked;
  if (!media_fits(*item, t.kind)) [[unlikely]] return Status::WrongTrack;
  if (t.clips.count() >= kMaxClipsPerTrack || in < 0 || position < 0 || length < 0) [[unlikely]] return Status::OutOfRange;
  const int64_t available = available_frames(*item, in);
  if (length == 0) length = available == INT64_MAX ? us_to_frame(5000000) : available;
  if (length <= 0 || length > available || length > kMaxFrames) [[unlikely]] return Status::OutOfRange;
  if (!space_free(track, position, length)) [[unlikely]] return position > kMaxFrames - length ? Status::OutOfRange : Status::Overlap;
  if (!remember()) [[unlikely]] return Status::OutOfMemory;
  Clip c;
  c.id = next_id();
  c.media = media;
  c.position = position;
  c.in = in;
  c.length = length;
  if (!place(t, c)) [[unlikely]] {
    forget();
    return Status::OutOfMemory;
  }
  if (id) *id = c.id;
  changed();
  return Status::Ok;
}

Status Project::move_clip(uint32_t id, uint32_t track, int64_t position) {
  uint32_t from = 0, index = 0;
  if (!find_clip(id, &from, &index) || track >= tracks_.count()) [[unlikely]] return Status::NotFound;
  const Clip c = (*tracks_[from]).clips[index];
  if (from == track && c.position == position) return Status::Ok;
  if ((*tracks_[from]).locked || (*tracks_[track]).locked) [[unlikely]] return Status::Locked;
  const MediaItem* item = find_media(c.media);
  if (!item || !media_fits(*item, (*tracks_[track]).kind)) [[unlikely]] return Status::WrongTrack;
  if (position < 0 || position > kMaxFrames - c.length) [[unlikely]] return Status::OutOfRange;
  if (!space_free(track, position, c.length, id)) [[unlikely]] return Status::Overlap;
  if (!remember()) [[unlikely]] return Status::OutOfMemory;
  static_cast<void>((*tracks_[from]).clips.remove_at(index));
  Clip moved = c;
  moved.position = position;
  if (!place((*tracks_[track]), moved)) [[unlikely]] {
    static_cast<void>(restore(undo_[undo_.count() - 1].view()));
    forget();
    return Status::OutOfMemory;
  }
  changed();
  return Status::Ok;
}

namespace {
// Fades and the transition may be no longer than the clip.
void fit_to_length(Clip* c) {
  c->fx.fade_in = c->fx.fade_in < c->length ? c->fx.fade_in : c->length;
  c->fx.fade_out = c->fx.fade_out < c->length ? c->fx.fade_out : c->length;
  c->transition_frames = c->transition_frames < c->length ? c->transition_frames : c->length;
}
}  // namespace

Status Project::trim_start(uint32_t id, int64_t position) {
  uint32_t t = 0, index = 0;
  if (!find_clip(id, &t, &index)) [[unlikely]] return Status::NotFound;
  Clip c = (*tracks_[t]).clips[index];
  if (c.position == position) return Status::Ok;
  if ((*tracks_[t]).locked) [[unlikely]] return Status::Locked;
  if (position < 0 || position >= c.end()) [[unlikely]] return Status::OutOfRange;
  const int64_t moved = position - c.position;   // (negative: the clip grows to the left)
  const int64_t in = c.in + moved * c.speed / 100;
  if (in < 0) [[unlikely]] return Status::OutOfRange;
  c.in = in;
  c.position = position;
  c.length -= moved;
  const MediaItem* item = find_media(c.media);
  if (!item || c.source_frames() > available_frames(*item, c.in)) [[unlikely]] return Status::OutOfRange;
  if (!space_free(t, c.position, c.length, id)) [[unlikely]] return Status::Overlap;
  if (!remember()) [[unlikely]] return Status::OutOfMemory;
  fit_to_length(&c);
  (*tracks_[t]).clips[index] = c;   // (its order among the others stays: it did not pass any)
  changed();
  return Status::Ok;
}

Status Project::trim_end(uint32_t id, int64_t end) {
  uint32_t t = 0, index = 0;
  if (!find_clip(id, &t, &index)) [[unlikely]] return Status::NotFound;
  Clip c = (*tracks_[t]).clips[index];
  if (c.end() == end) return Status::Ok;
  if ((*tracks_[t]).locked) [[unlikely]] return Status::Locked;
  if (end <= c.position || end > kMaxFrames) [[unlikely]] return Status::OutOfRange;
  c.length = end - c.position;
  const MediaItem* item = find_media(c.media);
  if (!item || c.source_frames() > available_frames(*item, c.in)) [[unlikely]] return Status::OutOfRange;
  if (!space_free(t, c.position, c.length, id)) [[unlikely]] return Status::Overlap;
  if (!remember()) [[unlikely]] return Status::OutOfMemory;
  fit_to_length(&c);
  (*tracks_[t]).clips[index] = c;
  changed();
  return Status::Ok;
}

Status Project::split_clip(uint32_t id, int64_t frame, uint32_t* second) {
  uint32_t t = 0, index = 0;
  if (!find_clip(id, &t, &index)) [[unlikely]] return Status::NotFound;
  if ((*tracks_[t]).locked) [[unlikely]] return Status::Locked;
  const Clip c = (*tracks_[t]).clips[index];
  if (frame <= c.position || frame >= c.end()) [[unlikely]] return Status::OutOfRange;
  if ((*tracks_[t]).clips.count() >= kMaxClipsPerTrack) [[unlikely]] return Status::OutOfRange;
  if (!remember()) [[unlikely]] return Status::OutOfMemory;
  Clip first = c, rest = c;
  first.length = frame - c.position;
  first.fx.fade_out = 0;
  rest.id = next_id();
  rest.position = frame;
  rest.in = c.in + first.length * c.speed / 100;
  rest.length = c.end() - frame;
  rest.fx.fade_in = 0;
  rest.transition_frames = 0;
  fit_to_length(&first);
  fit_to_length(&rest);
  (*tracks_[t]).clips[index] = first;
  if (!(*tracks_[t]).clips.insert(index + 1, rest)) [[unlikely]] {
    static_cast<void>(restore(undo_[undo_.count() - 1].view()));
    forget();
    return Status::OutOfMemory;
  }
  if (second) *second = rest.id;
  changed();
  return Status::Ok;
}

Status Project::remove_clip(uint32_t id, bool ripple) {
  uint32_t t = 0, index = 0;
  if (!find_clip(id, &t, &index)) [[unlikely]] return Status::NotFound;
  if ((*tracks_[t]).locked) [[unlikely]] return Status::Locked;
  if (!remember()) [[unlikely]] return Status::OutOfMemory;
  List<Clip>& clips = (*tracks_[t]).clips;
  const int64_t length = clips[index].length;
  static_cast<void>(clips.remove_at(index));
  if (ripple)
    for (uint64_t i = index; i < clips.count(); ++i) clips[i].position -= length;
  changed();
  return Status::Ok;
}

Status Project::close_gap(uint32_t track, int64_t frame) {
  if (track >= tracks_.count()) [[unlikely]] return Status::NotFound;
  if ((*tracks_[track]).locked) [[unlikely]] return Status::Locked;
  if (frame < 0 || clip_at(track, frame)) [[unlikely]] return Status::OutOfRange;
  List<Clip>& clips = (*tracks_[track]).clips;
  uint64_t next = 0;
  while (next < clips.count() && clips[next].position <= frame) ++next;
  if (next == clips.count()) [[unlikely]] return Status::NotFound;   // (nothing after the gap: it is the end, not a gap)
  const int64_t start = next > 0 ? clips[next - 1].end() : 0;
  const int64_t shift = clips[next].position - start;
  if (!remember()) [[unlikely]] return Status::OutOfMemory;
  for (uint64_t i = next; i < clips.count(); ++i) clips[i].position -= shift;
  changed();
  return Status::Ok;
}

Status Project::set_effects(uint32_t id, const Effects& fx) {
  uint32_t t = 0, index = 0;
  if (!find_clip(id, &t, &index)) [[unlikely]] return Status::NotFound;
  Clip& c = (*tracks_[t]).clips[index];
  if (!effects_valid(fx) || fx.fade_in > c.length || fx.fade_out > c.length) [[unlikely]] return Status::OutOfRange;
  if (c.fx == fx) return Status::Ok;
  if ((*tracks_[t]).locked) [[unlikely]] return Status::Locked;
  if (!remember()) [[unlikely]] return Status::OutOfMemory;
  c.fx = fx;
  changed();
  return Status::Ok;
}

Status Project::set_speed(uint32_t id, uint16_t speed) {
  uint32_t t = 0, index = 0;
  if (!find_clip(id, &t, &index)) [[unlikely]] return Status::NotFound;
  Clip c = (*tracks_[t]).clips[index];
  if (speed < 10 || speed > 1000) [[unlikely]] return Status::OutOfRange;
  if (c.speed == speed) return Status::Ok;
  if ((*tracks_[t]).locked) [[unlikely]] return Status::Locked;
  const MediaItem* item = find_media(c.media);
  if (!item) [[unlikely]] return Status::NotFound;
  c.speed = speed;
  const int64_t available = available_frames(*item, c.in);
  if (available != INT64_MAX) {
    const int64_t longest = available * 100 / speed;
    if (longest < 1) [[unlikely]] return Status::OutOfRange;
    c.length = c.length < longest ? c.length : longest;
  }
  if (!remember()) [[unlikely]] return Status::OutOfMemory;
  fit_to_length(&c);
  (*tracks_[t]).clips[index] = c;
  changed();
  return Status::Ok;
}

Status Project::set_muted(uint32_t id, bool muted) {
  uint32_t t = 0, index = 0;
  if (!find_clip(id, &t, &index)) [[unlikely]] return Status::NotFound;
  Clip& c = (*tracks_[t]).clips[index];
  if (c.muted == muted) return Status::Ok;
  if ((*tracks_[t]).locked) [[unlikely]] return Status::Locked;
  if (!remember()) [[unlikely]] return Status::OutOfMemory;
  c.muted = muted;
  changed();
  return Status::Ok;
}

Status Project::set_transition(uint32_t id, TransitionKind kind, int64_t frames) {
  uint32_t t = 0, index = 0;
  if (!find_clip(id, &t, &index)) [[unlikely]] return Status::NotFound;
  Clip& c = (*tracks_[t]).clips[index];
  if (static_cast<uint8_t>(kind) >= static_cast<uint8_t>(TransitionKind::kCount) || frames < 0 || frames > c.length) [[unlikely]] return Status::OutOfRange;
  if (c.transition == kind && c.transition_frames == frames) return Status::Ok;
  if ((*tracks_[t]).locked) [[unlikely]] return Status::Locked;
  if (!remember()) [[unlikely]] return Status::OutOfMemory;
  c.transition = kind;
  c.transition_frames = frames;
  changed();
  return Status::Ok;
}

Status Project::detach_audio(uint32_t id, uint32_t* audio_id) {
  uint32_t t = 0, index = 0;
  if (!find_clip(id, &t, &index)) [[unlikely]] return Status::NotFound;
  const Clip c = (*tracks_[t]).clips[index];
  const MediaItem* item = find_media(c.media);
  if (!item) [[unlikely]] return Status::NotFound;
  if ((*tracks_[t]).kind != TrackKind::Video || !item->has_audio || c.muted) [[unlikely]] return Status::WrongTrack;
  if ((*tracks_[t]).locked) [[unlikely]] return Status::Locked;
  uint32_t target = UINT32_MAX;
  for (uint32_t i = 0; i < tracks_.count() && target == UINT32_MAX; ++i)
    if ((*tracks_[i]).kind == TrackKind::Audio && !(*tracks_[i]).locked && space_free(i, c.position, c.length)) target = i;
  if (target == UINT32_MAX && tracks_.count() >= kMaxTracks) [[unlikely]] return Status::Overlap;
  begin_group();   // (a new track and the copy are one change)
  if (!remember()) [[unlikely]] {
    end_group();
    return Status::OutOfMemory;
  }
  Status s = Status::Ok;
  if (target == UINT32_MAX) {
    s = insert_track(track_count(), TrackKind::Audio);
    target = track_count() - 1;
  }
  Clip sound = c;
  sound.id = next_id();
  sound.transition_frames = 0;
  if (s == Status::Ok && !place((*tracks_[target]), sound)) [[unlikely]] s = Status::OutOfMemory;
  end_group();
  if (s != Status::Ok) [[unlikely]] {
    static_cast<void>(restore(undo_[undo_.count() - 1].view()));
    forget();
    return s;
  }
  // (the original is found again: a new track may have been put before it)
  uint32_t t2 = 0, index2 = 0;
  if (find_clip(id, &t2, &index2)) (*tracks_[t2]).clips[index2].muted = true;
  if (audio_id) *audio_id = sound.id;
  changed();
  return Status::Ok;
}

// --- Guides

Status Project::add_guide(int64_t frame, StringView text) {
  if (frame < 0 || frame > kMaxFrames || text.size() > kMaxTextBytes || guides_.count() >= kMaxClipsPerTrack) [[unlikely]] return Status::OutOfRange;
  if (!remember()) [[unlikely]] return Status::OutOfMemory;
  Guide g(allocator_);
  g.frame = frame;
  uint64_t at = 0;
  while (at < guides_.count() && guides_[at].frame <= frame) ++at;
  if (!g.text.assign(text) || !guides_.insert(at, static_cast<Guide&&>(g))) [[unlikely]] {
    forget();
    return Status::OutOfMemory;
  }
  changed();
  return Status::Ok;
}

Status Project::remove_guide(uint32_t index) {
  if (index >= guides_.count()) [[unlikely]] return Status::NotFound;
  if (!remember()) [[unlikely]] return Status::OutOfMemory;
  static_cast<void>(guides_.remove_at(index));
  changed();
  return Status::Ok;
}

// --- Undo

bool Project::remember() {
  if (group_open_) return true;
  String snapshot(allocator_);
  if (!to_xml(&snapshot)) [[unlikely]] return false;
  if (undo_.count() >= kMaxUndo) static_cast<void>(undo_.remove_at(0));
  if (!undo_.push_back(static_cast<String&&>(snapshot))) [[unlikely]] return false;
  redo_.clear();   // (a new change: what was undone cannot come back)
  if (group_depth_) group_open_ = true;
  return true;
}

void Project::forget() {
  if (group_depth_ || undo_.count() == 0) return;   // (inside a group, the snapshot is the group's)
  static_cast<void>(undo_.remove_at(undo_.count() - 1));
}

Status Project::restore(StringView xml) {
  const uint64_t revision = revision_, saved = saved_revision_;
  const Status s = parse(xml);
  revision_ = revision;
  saved_revision_ = saved;
  return s;
}

Status Project::undo() {
  if (undo_.count() == 0) [[unlikely]] return Status::NotFound;
  String now(allocator_);
  if (!to_xml(&now) || !redo_.push_back(static_cast<String&&>(now))) [[unlikely]] return Status::OutOfMemory;
  const Status s = restore(undo_[undo_.count() - 1].view());
  if (s != Status::Ok) [[unlikely]] {
    static_cast<void>(redo_.remove_at(redo_.count() - 1));
    return s;
  }
  static_cast<void>(undo_.remove_at(undo_.count() - 1));
  changed();
  return Status::Ok;
}

Status Project::redo() {
  if (redo_.count() == 0) [[unlikely]] return Status::NotFound;
  String now(allocator_);
  if (!to_xml(&now) || !undo_.push_back(static_cast<String&&>(now))) [[unlikely]] return Status::OutOfMemory;
  const Status s = restore(redo_[redo_.count() - 1].view());
  if (s != Status::Ok) [[unlikely]] {
    static_cast<void>(undo_.remove_at(undo_.count() - 1));
    return s;
  }
  static_cast<void>(redo_.remove_at(redo_.count() - 1));
  changed();
  return Status::Ok;
}

// --- The file

bool Project::to_xml(String* out) const {
  out->clear();
  bool ok = out->append("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<videoproject version=\"1\"") && put_int(out, "width", settings_.width) &&
            put_int(out, "height", settings_.height) && put_int(out, "fpsnum", settings_.fps_num) && put_int(out, "fpsden", settings_.fps_den) &&
            put_int(out, "samplerate", settings_.sample_rate) && put_int(out, "nextid", next_id_) && out->append(">\n");
  for (const MediaItem& m : media_) {
    ok = ok && out->append("  <media") && put_int(out, "id", m.id) && put_attr(out, "kind", kKindNames[static_cast<uint8_t>(m.kind)]) &&
         put_attr(out, "name", m.name.view());
    switch (m.kind) {
      case MediaKind::Video:
      case MediaKind::Audio:
      case MediaKind::Picture:
        ok = ok && put_attr(out, "path", m.path.view()) && put_int(out, "duration", m.duration_us) && put_int(out, "width", m.width) &&
             put_int(out, "height", m.height) && put_bool(out, "video", m.has_video) && put_bool(out, "audio", m.has_audio);
        break;
      case MediaKind::Color: ok = ok && put_color(out, "color", m.color); break;
      case MediaKind::Title:
        ok = ok && put_attr(out, "text", m.text.view()) && put_color(out, "color", m.title.color) && put_color(out, "box", m.title.box) &&
             put_int(out, "size", m.title.size) && put_bool(out, "bold", m.title.bold) && put_attr(out, "align", kAligns[static_cast<uint8_t>(m.title.align)]) &&
             put_attr(out, "place", kPlaces[static_cast<uint8_t>(m.title.place)]);
        break;
    }
    ok = ok && out->append("/>\n");
  }
  for (const UniquePointer<Track>& owned : tracks_) {
    const Track& t = *owned;
    ok = ok && out->append("  <track") && put_int(out, "id", t.id) && put_attr(out, "kind", t.kind == TrackKind::Video ? "video" : "audio") &&
         put_attr(out, "name", t.name.view()) && put_bool(out, "muted", t.muted) && put_bool(out, "hidden", t.hidden) && put_bool(out, "locked", t.locked) &&
         out->append(">\n");
    for (const Clip& c : t.clips) {
      ok = ok && out->append("    <clip") && put_int(out, "id", c.id) && put_int(out, "media", c.media) && put_int(out, "position", c.position) &&
           put_int(out, "in", c.in) && put_int(out, "length", c.length) && put_int(out, "speed", c.speed) && put_bool(out, "muted", c.muted) &&
           put_int(out, "opacity", c.fx.opacity) && put_int(out, "brightness", c.fx.brightness) && put_int(out, "contrast", c.fx.contrast) &&
           put_int(out, "saturation", c.fx.saturation) && put_int(out, "scale", c.fx.scale) && put_int(out, "x", c.fx.offset_x) &&
           put_int(out, "y", c.fx.offset_y) && put_int(out, "volume", c.fx.volume) && put_int(out, "fadein", c.fx.fade_in) &&
           put_int(out, "fadeout", c.fx.fade_out) && put_attr(out, "transition", kTransitionNames[static_cast<uint8_t>(c.transition)]) &&
           put_int(out, "transitionlength", c.transition_frames) && out->append("/>\n");
    }
    ok = ok && out->append("  </track>\n");
  }
  for (const Guide& g : guides_) ok = ok && out->append("  <guide") && put_int(out, "frame", g.frame) && put_attr(out, "text", g.text.view()) && out->append("/>\n");
  return ok && out->append("</videoproject>\n");
}

Status Project::from_xml(StringView xml) {
  const Status s = parse(xml);
  if (s != Status::Ok) return s;
  clear_history();
  group_depth_ = 0;
  group_open_ = false;
  changed();
  saved_revision_ = revision_;
  return Status::Ok;
}

Status Project::parse(StringView text) {
  xml::Reader r(text);
  while (r.next() != xml::Event::Start) {
    if (r.event() == xml::Event::Eof) return Status::BadFile;
  }
  if (!r.is("videoproject")) return Status::BadFile;
  int64_t v = 0;
  if (!get_int(r, "version", 1, 1, &v)) return Status::BadFile;
  ProjectSettings settings;
  int64_t width = 0, height = 0, num = 0, den = 0, rate = 0, next = 0;
  if (!get_int(r, "width", 0, 8192, &width) || !get_int(r, "height", 0, 8192, &height) || !get_int(r, "fpsnum", 0, 240000, &num) ||
      !get_int(r, "fpsden", 0, 1001, &den) || !get_int(r, "samplerate", 0, 96000, &rate) || !get_int(r, "nextid", 1, UINT32_MAX - 1, &next))
    return Status::BadFile;
  settings.width = static_cast<uint32_t>(width);
  settings.height = static_cast<uint32_t>(height);
  settings.fps_num = static_cast<uint32_t>(num);
  settings.fps_den = static_cast<uint32_t>(den);
  settings.sample_rate = static_cast<uint32_t>(rate);
  if (!settings_valid(settings)) return Status::BadFile;

  // Read into new lists; the project takes them only when all of the file is good.
  List<MediaItem> media(allocator_);
  List<UniquePointer<Track>> tracks(allocator_);
  List<Guide> guides(allocator_);
  uint32_t highest = 0;
  // (every id is used once, by one thing)
  auto id_taken = [&](uint32_t id) {
    for (const MediaItem& m : media)
      if (m.id == id) return true;
    for (const UniquePointer<Track>& t : tracks) {
      if (t->id == id) return true;
      for (const Clip& c : t->clips)
        if (c.id == id) return true;
    }
    return false;
  };
  auto find = [&](uint32_t id) -> const MediaItem* {
    for (const MediaItem& m : media)
      if (m.id == id) return &m;
    return nullptr;
  };
  const ProjectSettings saved = settings_;
  settings_ = settings;   // (media_frames() and us_to_frame() below need the file's rate; put back on failure)
  auto fail = [&]() {
    settings_ = saved;
    return Status::BadFile;
  };

  const uint32_t root = r.depth();
  while (r.next_child(root)) {
    if (r.is("media")) {
      if (media.count() >= kMaxMedia) return fail();
      MediaItem m(allocator_);
      StringView raw;
      if (!get_int(r, "id", 1, UINT32_MAX - 1, &v) || id_taken(static_cast<uint32_t>(v))) return fail();
      m.id = static_cast<uint32_t>(v);
      if (!r.attribute_local("kind", &raw)) return fail();
      const uint32_t kind = name_index(raw, kKindNames);
      if (kind > 4) return fail();
      m.kind = static_cast<MediaKind>(kind);
      if (!get_text(r, "name", &m.name)) return fail();
      switch (m.kind) {
        case MediaKind::Video:
        case MediaKind::Audio:
        case MediaKind::Picture: {
          int64_t duration = 0, w = 0, h = 0;
          if (!get_text(r, "path", &m.path) || m.path.empty() || !opt_int(r, "duration", 0, kMaxDurationUs, 0, &duration) || !opt_int(r, "width", 0, kMaxPictureSide, 0, &w) ||
              !opt_int(r, "height", 0, kMaxPictureSide, 0, &h) || !opt_bool(r, "video", &m.has_video) || !opt_bool(r, "audio", &m.has_audio))
            return fail();
          m.duration_us = duration;
          m.width = static_cast<uint32_t>(w);
          m.height = static_cast<uint32_t>(h);
          if (m.kind == MediaKind::Picture) m.has_video = true, m.has_audio = false;
          if (m.kind == MediaKind::Audio) m.has_audio = true, m.has_video = false;
          if (m.kind != MediaKind::Picture && duration == 0) return fail();
          break;
        }
        case MediaKind::Color:
          if (!get_color(r, "color", 0xFF000000, &m.color)) return fail();
          m.has_video = true;
          break;
        case MediaKind::Title: {
          int64_t size = 0;
          bool bold = false;
          if (!get_text(r, "text", &m.text) || !get_color(r, "color", 0xFFFFFFFF, &m.title.color) || !get_color(r, "box", 0, &m.title.box) ||
              !opt_int(r, "size", 8, 720, 96, &size) || !opt_bool(r, "bold", &bold))
            return fail();
          m.title.size = static_cast<uint16_t>(size);
          m.title.bold = bold;
          uint32_t align = 1, place_at = 2;
          if (r.attribute_local("align", &raw) && (align = name_index(raw, kAligns)) > 2) return fail();
          if (r.attribute_local("place", &raw) && (place_at = name_index(raw, kPlaces)) > 2) return fail();
          m.title.align = static_cast<TextAlign>(align);
          m.title.place = static_cast<TextPlace>(place_at);
          m.has_video = true;
          break;
        }
      }
      highest = m.id > highest ? m.id : highest;
      if (!media.push_back(static_cast<MediaItem&&>(m))) return settings_ = saved, Status::OutOfMemory;
    } else if (r.is("track")) {
      if (tracks.count() >= kMaxTracks) return fail();
      UniquePointer<Track> owned = UniquePointer<Track>::make(allocator_, allocator_);
      if (!owned) return settings_ = saved, Status::OutOfMemory;
      Track& t = *owned;
      StringView raw;
      if (!get_int(r, "id", 1, UINT32_MAX - 1, &v) || id_taken(static_cast<uint32_t>(v))) return fail();
      t.id = static_cast<uint32_t>(v);
      highest = t.id > highest ? t.id : highest;
      if (!r.attribute_local("kind", &raw) || !(raw.equals("video") || raw.equals("audio"))) return fail();
      t.kind = raw.equals("video") ? TrackKind::Video : TrackKind::Audio;
      if (!get_text(r, "name", &t.name) || !opt_bool(r, "muted", &t.muted) || !opt_bool(r, "hidden", &t.hidden) || !opt_bool(r, "locked", &t.locked)) return fail();
      const uint32_t depth = r.depth();
      while (r.next_child(depth)) {
        if (!r.is("clip")) continue;
        if (t.clips.count() >= kMaxClipsPerTrack) return fail();
        Clip c;
        int64_t media_id = 0, position = 0, in = 0, length = 0, speed = 0, n[11] = {};
        bool muted = false;
        if (!get_int(r, "id", 1, UINT32_MAX - 1, &v) || !get_int(r, "media", 1, UINT32_MAX - 1, &media_id) || !get_int(r, "position", 0, kMaxFrames, &position) ||
            !get_int(r, "in", 0, kMaxFrames, &in) || !get_int(r, "length", 1, kMaxFrames, &length) || !opt_int(r, "speed", 10, 1000, 100, &speed) || !opt_bool(r, "muted", &muted))
          return fail();
        c.id = static_cast<uint32_t>(v);
        if (c.id == t.id || id_taken(c.id)) return fail();
        for (const Clip& other : t.clips)
          if (other.id == c.id) return fail();
        if (!opt_int(r, "opacity", 0, 100, 100, &n[0]) || !opt_int(r, "brightness", -100, 100, 0, &n[1]) || !opt_int(r, "contrast", -100, 100, 0, &n[2]) ||
            !opt_int(r, "saturation", 0, 200, 100, &n[3]) || !opt_int(r, "scale", 10, 400, 100, &n[4]) || !opt_int(r, "x", -100, 100, 0, &n[5]) ||
            !opt_int(r, "y", -100, 100, 0, &n[6]) || !opt_int(r, "volume", 0, 400, 100, &n[7]) || !opt_int(r, "fadein", 0, length, 0, &n[8]) ||
            !opt_int(r, "fadeout", 0, length, 0, &n[9]) || !opt_int(r, "transitionlength", 0, length, 0, &n[10]))
          return fail();
        uint32_t transition = 0;
        if (r.attribute_local("transition", &raw) && (transition = name_index(raw, kTransitionNames)) >= static_cast<uint32_t>(TransitionKind::kCount)) return fail();
        c.media = static_cast<uint32_t>(media_id);
        c.position = position;
        c.in = in;
        c.length = length;
        c.speed = static_cast<uint16_t>(speed);
        c.muted = muted;
        c.fx.opacity = static_cast<uint8_t>(n[0]);
        c.fx.brightness = static_cast<int16_t>(n[1]);
        c.fx.contrast = static_cast<int16_t>(n[2]);
        c.fx.saturation = static_cast<uint16_t>(n[3]);
        c.fx.scale = static_cast<uint16_t>(n[4]);
        c.fx.offset_x = static_cast<int16_t>(n[5]);
        c.fx.offset_y = static_cast<int16_t>(n[6]);
        c.fx.volume = static_cast<uint16_t>(n[7]);
        c.fx.fade_in = n[8];
        c.fx.fade_out = n[9];
        c.transition = static_cast<TransitionKind>(transition);
        c.transition_frames = n[10];
        if (c.position > kMaxFrames - c.length) return fail();
        const MediaItem* item = find(c.media);
        if (!item || !(t.kind == TrackKind::Video ? item->has_video : item->has_audio) || c.source_frames() > available_frames(*item, c.in)) return fail();
        // (no overlap with what is on the track already)
        for (const Clip& other : t.clips)
          if (other.position < c.end() && c.position < other.end()) return fail();
        highest = c.id > highest ? c.id : highest;
        if (!place(t, c)) return settings_ = saved, Status::OutOfMemory;
      }
      if (!tracks.push_back(static_cast<UniquePointer<Track>&&>(owned))) return settings_ = saved, Status::OutOfMemory;
    } else if (r.is("guide")) {
      if (guides.count() >= kMaxClipsPerTrack) return fail();
      Guide g(allocator_);
      if (!get_int(r, "frame", 0, kMaxFrames, &g.frame) || !get_text(r, "text", &g.text)) return fail();
      uint64_t at = 0;
      while (at < guides.count() && guides[at].frame <= g.frame) ++at;
      if (!guides.insert(at, static_cast<Guide&&>(g))) return settings_ = saved, Status::OutOfMemory;
    }
  }
  if (tracks.count() == 0 || r.too_deep()) return fail();
  // (clips refer to media read before them: a file with the media after the tracks was refused above)
  if (!media_.swap(media) || !tracks_.swap(tracks) || !guides_.swap(guides)) return settings_ = saved, Status::OutOfMemory;
  next_id_ = static_cast<uint32_t>(next) > highest ? static_cast<uint32_t>(next) : highest + 1;
  return Status::Ok;
}

}  // namespace videoedit
