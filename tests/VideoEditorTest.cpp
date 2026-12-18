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

// Host tests for the video editor's engine (src/VideoEditor, docs/VideoEditor.md): the project model and its undo, the project file
// (round trips, truncation and bit flips), finding out what media files are, drawing frames (effects, transitions, titles), mixing the
// sound, the MP4 writer, exporting MP4 and WAV files that the system's own readers then play back, and Kdenlive projects (written and
// read back, Kdenlive's own layouts, damage).
#include <initializer_list>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "Hardware/Clock/IClock.hpp"
#include "Media/AudioCodecs.hpp"
#include "Media/AudioStreaming.hpp"
#include "Media/ImageCodecs.hpp"
#include "Media/Mp4.hpp"
#include "Media/Mp4Writer.hpp"
#include "Media/VideoFiles.hpp"
#include "Video/VideoPlayer.hpp"
#include "VideoEditor/Export.hpp"
#include "VideoEditor/Kdenlive.hpp"
#include "VideoEditor/Media.hpp"
#include "VideoEditor/Project.hpp"
#include "VideoEditor/Render.hpp"

using namespace videoedit;

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  uint64_t fail_after = UINT64_MAX;   // allocations allowed before they start to fail
  void* allocate(uint64_t size) override {
    if (fail_after == 0) return nullptr;
    if (fail_after != UINT64_MAX) --fail_after;
    ++live;
    return malloc(size ? size : 1);
  }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override {
    if (p) {
      --live;
      free(p);
    }
  }
};

static int g_failed = 0;
#define CHECK(...)                                                \
  do {                                                            \
    if (!(__VA_ARGS__)) {                                         \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);     \
      ++g_failed;                                                 \
    }                                                             \
  } while (0)

struct FakeClock final : hardware::IClock {
  const char* name() const override { return "fake clock"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint64_t now_us() const override { return 0; }
};

struct NoPci final : hardware::IPciBus {
  const char* name() const override { return "no pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 0; }
  bool pci_device(uint32_t, hardware::PciDeviceInfo*) const override { return false; }
  uint32_t read32(hardware::PciAddress, uint16_t) const override { return 0; }
  void write32(hardware::PciAddress, uint16_t, uint32_t) const override {}
  uint64_t memory_bar(hardware::PciAddress, uint8_t) const override { return 0; }
  uint16_t find_capability(hardware::PciAddress, uint8_t) const override { return 0; }
};

// Files in memory, by path.
struct MemoryFiles final : IMediaFiles {
  explicit MemoryFiles(allocators::IAllocator& a) : allocator(a) {}
  struct Entry {
    const char* path;
    ConstByteView data;
  };
  allocators::IAllocator& allocator;
  Entry entries[8] = {};
  uint32_t count = 0;
  uint32_t opened = 0;
  void add(const char* path, ConstByteView data) { entries[count++] = {path, data}; }
  UniquePointer<media::IByteSource> open(StringView path) override {
    for (uint32_t i = 0; i < count; ++i) {
      if (path.equals(entries[i].path)) {
        ++opened;
        return UniquePointer<media::IByteSource>::make_as<media::MemoryByteSource>(allocator, entries[i].data);
      }
    }
    return UniquePointer<media::IByteSource>();
  }
};

static uint32_t red_of(uint32_t p) { return (p >> 16) & 0xFF; }
static uint32_t green_of(uint32_t p) { return (p >> 8) & 0xFF; }
static uint32_t blue_of(uint32_t p) { return p & 0xFF; }
static bool near(uint32_t a, uint32_t b, uint32_t tolerance) { return (a > b ? a - b : b - a) <= tolerance; }

constexpr uint32_t kW = 64, kH = 48;
static ProjectSettings small_settings() {
  ProjectSettings s;
  s.width = kW;
  s.height = kH;
  s.fps_num = 25;
  s.fps_den = 1;
  s.sample_rate = 48000;
  return s;
}

// A 30-frame video at 25 frames a second, each frame flat: red 20 + 8 * frame, green 64, blue 32.
static bool make_y4m(allocators::IAllocator& a, ByteBuffer* out) {
  media::Image clip(a);
  if (!clip.create(kW, kH, 30)) return false;
  for (uint32_t f = 0; f < 30; ++f) {
    for (uint32_t& p : clip.frame(f)) p = 0xFF000000u | (20 + 8 * f) << 16 | 64 << 8 | 32;
    clip.set_delay_ms(f, 40);
  }
  return media::encode_y4m(clip, out);
}

// Two seconds of stereo sound at `rate`: left = the frame number (mod 20000), right = -left.
static bool make_wav(allocators::IAllocator& a, uint32_t rate, ByteBuffer* out) {
  media::AudioData sound(a);
  audio::StreamFormat f;
  f.sample_rate = rate;
  f.channels = 2;
  if (!sound.create(f, rate * 2)) return false;
  ArrayView<int16_t> s = sound.samples();
  for (uint64_t i = 0; i < rate * 2; ++i) {
    s[2 * i] = static_cast<int16_t>(i % 20000);
    s[2 * i + 1] = static_cast<int16_t>(-static_cast<int32_t>(i % 20000));
  }
  return media::encode_wav(sound, out);
}

// A flat sound of one value, for the export (AAC is lossy: a level is easy to check).
static bool make_level_wav(allocators::IAllocator& a, int16_t level, ByteBuffer* out) {
  media::AudioData sound(a);
  audio::StreamFormat f;
  f.sample_rate = 48000;
  f.channels = 2;
  if (!sound.create(f, 48000)) return false;
  for (int16_t& v : sound.samples()) v = level;
  return media::encode_wav(sound, out);
}

static bool make_png(allocators::IAllocator& a, ByteBuffer* out) {
  media::Image picture(a);
  if (!picture.create(32, 32)) return false;
  for (uint32_t& p : picture.frame(0)) p = 0xFF0000FFu;   // blue
  return media::encode_image(picture, media::ImageFormat::Png, 90, out);
}

static MediaItem color_item(allocators::IAllocator& a, uint32_t color) {
  MediaItem m(a);
  m.kind = MediaKind::Color;
  m.color = color;
  static_cast<void>(m.name.assign("Color"));
  return m;
}

// --- The model

static void test_model() {
  TestAllocator a;
  {
    Project p(a);
    CHECK(p.reset(small_settings()) == Status::Ok);
    CHECK(p.track_count() == 4);
    CHECK(p.track(0).kind == TrackKind::Video && p.track(0).name.equals("V2"));
    CHECK(p.track(2).kind == TrackKind::Audio && p.track(2).name.equals("A1"));
    CHECK(!p.modified() && !p.can_undo());

    uint32_t red = 0, sound = 0;
    CHECK(p.add_media(color_item(a, 0xFFFF0000), &red) == Status::Ok);
    MediaItem wav(a);
    wav.kind = MediaKind::Audio;
    wav.duration_us = 2000000;
    static_cast<void>(wav.path.assign("/a.wav"));
    CHECK(p.add_media(static_cast<MediaItem&&>(wav), &sound) == Status::Ok);
    CHECK(p.media_frames(*p.find_media(sound)) == 50);
    CHECK(p.media_frames(*p.find_media(red)) == 0);
    CHECK(p.modified() && p.can_undo());

    // A colour lasts 5 seconds by default; it cannot go on an audio track, nor sound on a video track.
    uint32_t c1 = 0, c2 = 0, s1 = 0;
    CHECK(p.add_clip(1, red, 0, 0, 0, &c1) == Status::Ok);
    CHECK(p.clip(c1)->length == 125);
    CHECK(p.add_clip(2, red, 0) == Status::WrongTrack);
    CHECK(p.add_clip(1, sound, 0) == Status::WrongTrack);
    CHECK(p.add_clip(1, red, 100, 0, 10) == Status::Overlap);
    CHECK(p.add_clip(1, red, 125, 0, 25, &c2) == Status::Ok);
    CHECK(p.duration() == 150);
    CHECK(p.add_clip(2, sound, 10, 0, 0, &s1) == Status::Ok);
    CHECK(p.clip(s1)->length == 50);
    CHECK(p.add_clip(2, sound, 100, 10, 41) == Status::OutOfRange);   // (the sound has 50 frames: 10 + 41 is past its end)
    CHECK(p.clip_at(1, 124)->id == c1 && p.clip_at(1, 125)->id == c2 && p.clip_at(1, 150) == nullptr);
    CHECK(p.adjoining_before(1, *p.clip(c2))->id == c1);

    // Moves, trims, splits.
    CHECK(p.move_clip(s1, 3, 20) == Status::Ok);
    CHECK(p.clip(s1)->position == 20 && p.track_index(p.track(3).id) == 3);
    uint32_t t = 0, i = 0;
    CHECK(p.find_clip(s1, &t, &i) && t == 3);
    CHECK(p.move_clip(s1, 0, 0) == Status::WrongTrack);
    CHECK(p.move_clip(c2, 1, 100) == Status::Overlap);
    CHECK(p.trim_start(s1, 25) == Status::Ok);
    CHECK(p.clip(s1)->in == 5 && p.clip(s1)->length == 45 && p.clip(s1)->position == 25);
    CHECK(p.trim_start(s1, 10) == Status::OutOfRange);   // (before the start of the sound)
    CHECK(p.trim_end(s1, 71) == Status::OutOfRange);     // (past its end)
    CHECK(p.trim_end(s1, 60) == Status::Ok && p.clip(s1)->length == 35);
    uint32_t s2 = 0;
    CHECK(p.split_clip(s1, 40, &s2) == Status::Ok);
    CHECK(p.clip(s1)->length == 15 && p.clip(s2)->position == 40 && p.clip(s2)->in == 20 && p.clip(s2)->length == 20);
    CHECK(p.split_clip(s2, 40) == Status::OutOfRange);

    // Speed: twice as fast uses twice the media; the clip is shortened to what the media has.
    CHECK(p.set_speed(s2, 200) == Status::Ok);
    CHECK(p.clip(s2)->length == 15 && p.clip(s2)->speed == 200);   // (30 frames of media left from frame 20: 15 at double speed)
    CHECK(p.set_speed(s2, 5) == Status::OutOfRange);

    // Effects and transitions are checked.
    Effects fx;
    fx.opacity = 50;
    fx.fade_in = 200;
    CHECK(p.set_effects(c1, fx) == Status::OutOfRange);
    fx.fade_in = 10;
    CHECK(p.set_effects(c1, fx) == Status::Ok && p.clip(c1)->fx.opacity == 50);
    fx.scale = 5;
    CHECK(p.set_effects(c1, fx) == Status::OutOfRange);
    CHECK(p.set_transition(c2, TransitionKind::WipeLeft, 26) == Status::OutOfRange);
    CHECK(p.set_transition(c2, TransitionKind::WipeLeft, 10) == Status::Ok);

    // Locked tracks refuse changes.
    CHECK(p.set_track_flags(1, false, false, true) == Status::Ok);
    CHECK(p.move_clip(c2, 1, 200) == Status::Locked);
    CHECK(p.remove_clip(c2) == Status::Locked);
    CHECK(p.set_track_flags(1, false, false, false) == Status::Ok);

    // Ripple delete and closing a gap.
    CHECK(p.remove_clip(c1, true) == Status::Ok);
    CHECK(p.clip(c2)->position == 0);
    CHECK(p.move_clip(c2, 1, 30) == Status::Ok);
    CHECK(p.close_gap(1, 10) == Status::Ok && p.clip(c2)->position == 0);
    CHECK(p.close_gap(1, 100) == Status::NotFound);

    // Undo goes back step by step, redo forward again.
    CHECK(p.undo() == Status::Ok && p.clip(c2)->position == 30);
    CHECK(p.undo() == Status::Ok && p.clip(c2)->position == 0);
    CHECK(p.undo() == Status::Ok && p.clip(c1) != nullptr && p.clip(c2)->position == 125);
    CHECK(p.redo() == Status::Ok && p.clip(c1) == nullptr);
    CHECK(p.can_redo());
    CHECK(p.add_guide(12, "Chorus") == Status::Ok && !p.can_redo());   // (a new change: redo is gone)
    CHECK(p.add_guide(5, "Intro") == Status::Ok && p.guide(0).frame == 5 && p.guide(1).text.equals("Chorus"));

    // Groups undo as one.
    const uint64_t before = p.revision();
    p.begin_group();
    CHECK(p.insert_track(0, TrackKind::Video) == Status::Ok);
    CHECK(p.insert_track(0, TrackKind::Video) == Status::Ok);
    p.end_group();
    CHECK(p.track_count() == 6 && p.revision() > before);
    CHECK(p.undo() == Status::Ok && p.track_count() == 4);

    // Removing media removes its clips.
    CHECK(p.uses_of(sound) == 2);
    CHECK(p.remove_media(sound) == Status::Ok);
    CHECK(p.clip(s2) == nullptr && p.uses_of(sound) == 0);
    CHECK(p.undo() == Status::Ok && p.clip(s2) != nullptr);

    // Saving clears "modified".
    p.mark_saved();
    CHECK(!p.modified());
    CHECK(p.rename_track(0, "Overlay") == Status::Ok && p.modified());
    CHECK(p.remove_track(0) == Status::Ok && p.track_count() == 3);
  }
  {
    // Detaching the sound of a video clip.
    Project p(a);
    CHECK(p.reset(small_settings()) == Status::Ok);
    MediaItem v(a);
    v.kind = MediaKind::Video;
    v.has_video = v.has_audio = true;
    v.duration_us = 4000000;
    static_cast<void>(v.path.assign("/v.mp4"));
    uint32_t vid = 0, clip = 0, sound = 0;
    CHECK(p.add_media(static_cast<MediaItem&&>(v), &vid) == Status::Ok);
    CHECK(p.add_clip(1, vid, 0, 0, 0, &clip) == Status::Ok);
    CHECK(p.detach_audio(clip, &sound) == Status::Ok);
    uint32_t t = 0, i = 0;
    CHECK(p.find_clip(sound, &t, &i) && p.track(t).kind == TrackKind::Audio && p.clip(clip)->muted);
    CHECK(p.detach_audio(clip) == Status::WrongTrack);   // (already muted)
    CHECK(p.undo() == Status::Ok && p.clip(sound) == nullptr && !p.clip(clip)->muted);
  }
  CHECK(a.live == 0);
}

// --- The file

static void test_file() {
  TestAllocator a;
  {
    Project p(a);
    CHECK(p.reset(small_settings()) == Status::Ok);
    uint32_t red = 0, title = 0, c = 0;
    CHECK(p.add_media(color_item(a, 0xFFFF0000), &red) == Status::Ok);
    MediaItem t(a);
    t.kind = MediaKind::Title;
    static_cast<void>(t.text.assign("Line one & <two>\n\"Quoted\""));
    static_cast<void>(t.name.assign("Title"));
    t.title.box = 0x80000000;
    t.title.align = TextAlign::Right;
    CHECK(p.add_media(static_cast<MediaItem&&>(t), &title) == Status::Ok);
    CHECK(p.add_clip(0, title, 3, 0, 20, &c) == Status::Ok);
    CHECK(p.add_clip(1, red, 0) == Status::Ok);
    Effects fx;
    fx.brightness = -20;
    fx.offset_x = 10;
    fx.fade_out = 5;
    CHECK(p.set_effects(c, fx) == Status::Ok);
    CHECK(p.set_transition(c, TransitionKind::WipeDown, 4) == Status::Ok);
    CHECK(p.add_guide(7, "Here") == Status::Ok);
    String xml(a), again(a);
    CHECK(p.to_xml(&xml));

    Project q(a);
    CHECK(q.from_xml(xml.view()) == Status::Ok);
    CHECK(q.to_xml(&again) && again.equals(xml.view()));
    CHECK(!q.modified() && !q.can_undo());
    CHECK(q.find_media(title)->text.equals("Line one & <two>\n\"Quoted\""));
    CHECK(q.find_media(title)->title.align == TextAlign::Right && q.clip(c)->fx == fx && q.clip(c)->transition == TransitionKind::WipeDown);
    // New things get ids that are not taken.
    uint32_t fresh = 0;
    CHECK(q.add_guide(1, "") == Status::Ok && q.add_media(color_item(a, 0xFF00FF00), &fresh) == Status::Ok && fresh > c);

    // Damaged files: cut short anywhere, or with bits flipped, the reader says so (or reads a project that is still good) and never
    // reads outside the text; a failed read leaves the project as it was.
    Project r(a);
    CHECK(r.reset(small_settings()) == Status::Ok);
    String before(a);
    CHECK(r.to_xml(&before));
    uint32_t refused = 0;
    for (uint64_t cut = 0; cut < xml.size(); cut += 7) {
      const Status s = r.from_xml(xml.view().first(cut));
      if (s != Status::Ok) {
        ++refused;
        String now(a);
        CHECK(r.to_xml(&now) && now.equals(before.view()));
      } else {
        CHECK(r.to_xml(&before));
      }
    }
    CHECK(refused > 0);
    srand(7);
    ByteBuffer flipped(a);
    for (uint32_t round = 0; round < 400; ++round) {
      flipped.clear();
      CHECK(flipped.append(xml.view().bytes()));
      ByteView bytes = flipped.writable_view();
      for (uint32_t k = 0; k < 3; ++k) bytes[static_cast<uint64_t>(rand()) % bytes.size()] ^= static_cast<uint8_t>(1u << (rand() % 8));
      Project x(a);
      CHECK(x.reset(small_settings()) == Status::Ok);
      const Status s = x.from_xml(StringView(flipped.view()));
      CHECK(s == Status::Ok || s == Status::BadFile);
      if (s == Status::Ok) {   // what was read is a consistent project: it writes and reads back the same
        String w1(a), w2(a);
        Project y(a);
        CHECK(x.to_xml(&w1) && y.from_xml(w1.view()) == Status::Ok && y.to_xml(&w2) && w1.equals(w2.view()));
      }
    }
    // Things that look right but are not.
    CHECK(r.from_xml("<videoproject version=\"2\"/>") == Status::BadFile);
    CHECK(r.from_xml("<other/>") == Status::BadFile);
    CHECK(r.from_xml("") == Status::BadFile);
    CHECK(r.from_xml("<videoproject version=\"1\" width=\"64\" height=\"48\" fpsnum=\"25\" fpsden=\"1\" samplerate=\"48000\" nextid=\"5\">"
                     "<track id=\"1\" kind=\"video\" name=\"V\"><clip id=\"2\" media=\"9\" position=\"0\" in=\"0\" length=\"5\"/></track></videoproject>") == Status::BadFile);
    CHECK(r.from_xml("<videoproject version=\"1\" width=\"64\" height=\"48\" fpsnum=\"25\" fpsden=\"1\" samplerate=\"48000\" nextid=\"5\">"
                     "<media id=\"3\" kind=\"color\" color=\"#FFFF0000\"/>"
                     "<track id=\"1\" kind=\"video\" name=\"V\"><clip id=\"2\" media=\"3\" position=\"0\" in=\"0\" length=\"5\"/>"
                     "<clip id=\"4\" media=\"3\" position=\"4\" in=\"0\" length=\"5\"/></track></videoproject>") == Status::BadFile);   // (overlap)
    CHECK(r.from_xml("<videoproject version=\"1\" width=\"63\" height=\"48\" fpsnum=\"25\" fpsden=\"1\" samplerate=\"48000\" nextid=\"5\"><track id=\"1\" kind=\"video\"/></videoproject>") ==
          Status::BadFile);   // (odd width)
    CHECK(r.from_xml("<videoproject version=\"1\" width=\"64\" height=\"48\" fpsnum=\"25\" fpsden=\"1\" samplerate=\"48000\" nextid=\"5\"><track id=\"1\" kind=\"video\"/></videoproject>") ==
          Status::Ok);
    CHECK(r.track_count() == 1);
  }
  CHECK(a.live == 0);
}

// Every allocation failing in turn: nothing leaks, and a change that fails leaves the project as it was.
static void test_out_of_memory() {
  TestAllocator a;
  for (uint64_t limit = 0; limit < 400; ++limit) {
    {
      Project p(a);
      a.fail_after = limit;
      if (p.reset(small_settings()) != Status::Ok) {
        a.fail_after = UINT64_MAX;
        continue;
      }
      uint32_t red = 0, c = 0;
      if (p.add_media(color_item(a, 0xFFFF0000), &red) != Status::Ok) {
        a.fail_after = UINT64_MAX;
        continue;
      }
      String before(a);
      a.fail_after = UINT64_MAX;
      CHECK(p.to_xml(&before));
      a.fail_after = limit;
      const Status s = p.add_clip(1, red, 0, 0, 10, &c);
      if (s == Status::OutOfMemory) {
        a.fail_after = UINT64_MAX;
        String now(a);
        CHECK(p.to_xml(&now) && now.equals(before.view()));
      }
      a.fail_after = limit;
      static_cast<void>(p.split_clip(c, 5));
      static_cast<void>(p.undo());
      a.fail_after = UINT64_MAX;
    }
    CHECK(a.live == 0);
  }
}

// --- Media

struct Rig {
  explicit Rig(TestAllocator& a) : codecs(pci, a), files(a) {
    codecs.initialize();
    services.files = &files;
    services.codecs = &codecs;
    services.clock = &clock;
  }
  ~Rig() { codecs.shutdown(); }
  NoPci pci;
  hardware::SystemVideoCodecs codecs;
  FakeClock clock;
  MemoryFiles files;
  MediaServices services;
};

static void test_probe() {
  TestAllocator a;
  {
    ByteBuffer y4m(a), wav(a), png(a), junk(a);
    CHECK(make_y4m(a, &y4m) && make_wav(a, 48000, &wav) && make_png(a, &png));
    for (uint32_t i = 0; i < 500; ++i) CHECK(junk.put8(static_cast<uint8_t>(i * 37)));
    Rig rig(a);
    rig.files.add("/v.y4m", y4m.view());
    rig.files.add("/s.wav", wav.view());
    rig.files.add("/p.png", png.view());
    rig.files.add("/junk.bin", junk.view());
    MediaItem m(a);
    CHECK(probe_media(rig.services, "/v.y4m", a, &m) == ProbeResult::Ok);
    CHECK(m.kind == MediaKind::Video && m.width == kW && m.height == kH && m.has_video && !m.has_audio && m.duration_us == 1200000 && m.name.equals("v.y4m"));
    CHECK(probe_media(rig.services, "/s.wav", a, &m) == ProbeResult::Ok);
    CHECK(m.kind == MediaKind::Audio && m.has_audio && !m.has_video && m.duration_us == 2000000);
    CHECK(probe_media(rig.services, "/p.png", a, &m) == ProbeResult::Ok);
    CHECK(m.kind == MediaKind::Picture && m.width == 32 && m.height == 32);
    CHECK(probe_media(rig.services, "/junk.bin", a, &m) == ProbeResult::Unsupported);
    CHECK(probe_media(rig.services, "/missing", a, &m) == ProbeResult::NotFound);
    MediaServices no_video = rig.services;
    no_video.codecs = nullptr;
    CHECK(probe_media(no_video, "/v.y4m", a, &m) == ProbeResult::NoVideoDecoder);
    CHECK(probe_media(no_video, "/p.png", a, &m) == ProbeResult::Ok);
  }
  CHECK(a.live == 0);
}

// --- Frames

struct Canvas {
  explicit Canvas(TestAllocator& a, uint32_t w = kW, uint32_t h = kH) : pixels(a) {
    if (!pixels.resize(uint64_t{w} * h)) return;
    surface.pixels = pixels.view();
    surface.width = surface.pitch = w;
    surface.height = h;
  }
  uint32_t at(uint32_t x, uint32_t y) const { return surface.pixels[uint64_t{y} * surface.pitch + x]; }
  List<uint32_t> pixels;
  graphics::Surface surface;
};

static uint32_t add_file(Project& p, Rig& rig, TestAllocator& a, const char* path) {
  MediaItem m(a);
  uint32_t id = 0;
  if (probe_media(rig.services, path, a, &m) != ProbeResult::Ok) return 0;
  return p.add_media(static_cast<MediaItem&&>(m), &id) == Status::Ok ? id : 0;
}

static void test_frames() {
  TestAllocator a;
  {
    ByteBuffer y4m(a), png(a);
    CHECK(make_y4m(a, &y4m) && make_png(a, &png));
    Rig rig(a);
    rig.files.add("/v.y4m", y4m.view());
    rig.files.add("/p.png", png.view());
    Project p(a);
    CHECK(p.reset(small_settings()) == Status::Ok);
    Renderer r(a, rig.services);
    Canvas c(a);

    // Nothing: black.
    CHECK(r.render_frame(p, 0, c.surface) && c.at(10, 10) == 0xFF000000);

    // The video's frames at the project's rate (both 25 a second): frame n shows frame n, from where the clip starts in it.
    const uint32_t video = add_file(p, rig, a, "/v.y4m");
    CHECK(video != 0);
    uint32_t clip = 0;
    CHECK(p.add_clip(1, video, 10, 4, 20, &clip) == Status::Ok);
    CHECK(r.render_frame(p, 9, c.surface) && c.at(5, 5) == 0xFF000000);
    CHECK(r.render_frame(p, 10, c.surface) && near(red_of(c.at(32, 24)), 20 + 8 * 4, 4) && near(green_of(c.at(32, 24)), 64, 4));
    CHECK(r.render_frame(p, 15, c.surface) && near(red_of(c.at(1, 1)), 20 + 8 * 9, 4));
    CHECK(r.missing() == 0);
    // At double speed it goes two frames a step.
    CHECK(p.set_speed(clip, 200) == Status::Ok);
    CHECK(r.render_frame(p, 13, c.surface) && near(red_of(c.at(32, 24)), 20 + 8 * 10, 4));   // (frame 3 shows 6 frames in, as in MLT)
    CHECK(p.set_speed(clip, 100) == Status::Ok);

    // Effects: half the size leaves black around it; moved right, the left edge is black too.
    Effects fx;
    fx.scale = 50;
    CHECK(p.set_effects(clip, fx) == Status::Ok);
    CHECK(r.render_frame(p, 10, c.surface) && c.at(2, 2) == 0xFF000000 && near(red_of(c.at(32, 24)), 52, 4));
    fx.scale = 100;
    fx.offset_x = 50;
    CHECK(p.set_effects(clip, fx) == Status::Ok);
    CHECK(r.render_frame(p, 10, c.surface) && c.at(10, 24) == 0xFF000000 && near(red_of(c.at(50, 24)), 52, 4));
    // Brightness up, saturation to grey.
    fx = Effects();
    fx.brightness = 50;
    CHECK(p.set_effects(clip, fx) == Status::Ok);
    CHECK(r.render_frame(p, 10, c.surface) && near(red_of(c.at(32, 24)), 52 + 127, 5) && near(green_of(c.at(32, 24)), 64 + 127, 5));
    fx = Effects();
    fx.saturation = 0;
    CHECK(p.set_effects(clip, fx) == Status::Ok);
    CHECK(r.render_frame(p, 10, c.surface) && red_of(c.at(32, 24)) == green_of(c.at(32, 24)) && green_of(c.at(32, 24)) == blue_of(c.at(32, 24)));
    // Opacity over black, and a fade in from black.
    fx = Effects();
    fx.opacity = 50;
    CHECK(p.set_effects(clip, fx) == Status::Ok);
    CHECK(r.render_frame(p, 10, c.surface) && near(red_of(c.at(32, 24)), 26, 3));
    fx = Effects();
    fx.fade_in = 5;   // (as in Kdenlive: frame o of it shows o / 4, all of the clip on its last frame)
    CHECK(p.set_effects(clip, fx) == Status::Ok);
    CHECK(r.render_frame(p, 10, c.surface) && c.at(32, 24) == 0xFF000000);
    CHECK(r.render_frame(p, 12, c.surface) && near(red_of(c.at(32, 24)), (20 + 8 * 6) / 2, 4));
    CHECK(r.render_frame(p, 14, c.surface) && near(red_of(c.at(32, 24)), 20 + 8 * 8, 4));
    CHECK(p.set_effects(clip, Effects()) == Status::Ok);

    // A green colour on the track above covers it; a picture (blue, square) is fitted into the frame's middle.
    uint32_t green = 0, top = 0;
    CHECK(p.add_media(color_item(a, 0xFF00FF00), &green) == Status::Ok);
    CHECK(p.add_clip(0, green, 12, 0, 10, &top) == Status::Ok);
    CHECK(r.render_frame(p, 12, c.surface) && c.at(32, 24) == 0xFF00FF00);
    // Hidden: the video shows again.
    CHECK(p.set_track_flags(0, false, true, false) == Status::Ok);
    CHECK(r.render_frame(p, 12, c.surface) && near(red_of(c.at(32, 24)), 20 + 8 * 6, 4));
    CHECK(p.set_track_flags(0, false, false, false) == Status::Ok);
    // A dissolve over the video: at its middle, half of each.
    CHECK(p.set_transition(top, TransitionKind::Dissolve, 3) == Status::Ok);   // progress o / 4 as Kdenlive's mixes: 0, 1/4, 2/4
    CHECK(r.render_frame(p, 12, c.surface) && near(red_of(c.at(32, 24)), 20 + 8 * 6, 4));
    CHECK(r.render_frame(p, 14, c.surface));
    const uint32_t mid = c.at(32, 24);
    CHECK(near(green_of(mid), (255 + 64) / 2, 4) && near(red_of(mid), (20 + 8 * 8) / 2, 4));
    // A wipe from the left: the left of the frame is new, the right still old.
    CHECK(p.set_transition(top, TransitionKind::WipeLeft, 3) == Status::Ok);
    CHECK(r.render_frame(p, 13, c.surface) && c.at(5, 24) == 0xFF00FF00 && near(red_of(c.at(60, 24)), 20 + 8 * 7, 4));
    CHECK(p.set_transition(top, TransitionKind::WipeDown, 3) == Status::Ok);   // (from the bottom up)
    CHECK(r.render_frame(p, 13, c.surface) && c.at(32, 45) == 0xFF00FF00 && near(red_of(c.at(32, 2)), 20 + 8 * 7, 4));

    // A transition between two clips on one track: the first plays on past its end under the second.
    Project q(a);
    CHECK(q.reset(small_settings()) == Status::Ok);
    const uint32_t v2 = add_file(q, rig, a, "/v.y4m");
    uint32_t blue = 0, second = 0;
    CHECK(q.add_media(color_item(a, 0xFF0000FF), &blue) == Status::Ok);
    CHECK(q.add_clip(1, v2, 0, 0, 10) == Status::Ok);
    CHECK(q.add_clip(1, blue, 10, 0, 10, &second) == Status::Ok);
    CHECK(q.set_transition(second, TransitionKind::WipeRight, 3) == Status::Ok);
    CHECK(r.render_frame(q, 11, c.surface));
    CHECK(c.at(63, 24) == 0xFF0000FF && near(red_of(c.at(2, 24)), 20 + 8 * 11, 4));   // (the video at its frame 11, past the clip's end)

    // The picture, fitted (32 x 32 into 64 x 48: 48 x 48 in the middle).
    const uint32_t picture = add_file(q, rig, a, "/p.png");
    CHECK(q.add_clip(0, picture, 0, 0, 5) == Status::Ok);
    CHECK(r.render_frame(q, 0, c.surface) && c.at(32, 24) == 0xFF0000FF && near(red_of(c.at(3, 24)), 20, 4));

    // A title: white text near the bottom, nothing at the top; a box behind it.
    Project t(a);
    CHECK(t.reset(small_settings()) == Status::Ok);
    MediaItem title(a);
    title.kind = MediaKind::Title;
    title.title.size = 400;   // (large: the frame is small)
    static_cast<void>(title.text.assign("HI"));
    uint32_t title_id = 0;
    CHECK(t.add_media(static_cast<MediaItem&&>(title), &title_id) == Status::Ok);
    CHECK(t.add_clip(0, title_id, 0, 0, 5) == Status::Ok);
    Canvas big(a, 320, 180);
    CHECK(r.render_frame(t, 0, big.surface) && r.missing() == 0);
    uint32_t white_bottom = 0, lit_top = 0;
    for (uint32_t y = 0; y < 180; ++y)
      for (uint32_t x = 0; x < 320; ++x) {
        const uint32_t px = big.at(x, y);
        if (y >= 90 && red_of(px) > 200 && blue_of(px) > 200) ++white_bottom;
        if (y < 40 && px != 0xFF000000) ++lit_top;
      }
    CHECK(white_bottom > 200 && lit_top == 0);
    TitleStyle style;
    style.size = 400;
    style.box = 0xFFFF0000;
    style.place = TextPlace::Top;
    CHECK(t.set_title(title_id, "HI", style) == Status::Ok);
    r.forget(title_id);
    CHECK(r.render_frame(t, 0, big.surface));
    uint32_t red_box = 0;
    for (uint32_t y = 0; y < 90; ++y)
      for (uint32_t x = 0; x < 320; ++x) red_box += big.at(x, y) == 0xFFFF0000;
    CHECK(red_box > 100);

    // A file that is gone is left out, and counted.
    Project m(a);
    CHECK(m.reset(small_settings()) == Status::Ok);
    MediaItem gone(a);
    gone.kind = MediaKind::Picture;
    static_cast<void>(gone.path.assign("/gone.png"));
    uint32_t gone_id = 0;
    CHECK(m.add_media(static_cast<MediaItem&&>(gone), &gone_id) == Status::Ok && m.add_clip(0, gone_id, 0, 0, 5) == Status::Ok);
    CHECK(r.render_frame(m, 0, c.surface) && r.missing() == 1 && c.at(32, 24) == 0xFF000000);
  }
  CHECK(a.live == 0);
}

// --- Sound

static void test_sound() {
  TestAllocator a;
  {
    ByteBuffer wav(a), slow(a), y4m(a);
    CHECK(make_wav(a, 48000, &wav) && make_wav(a, 24000, &slow) && make_y4m(a, &y4m));
    Rig rig(a);
    rig.files.add("/s.wav", wav.view());
    rig.files.add("/slow.wav", slow.view());
    rig.files.add("/v.y4m", y4m.view());
    Project p(a);
    CHECK(p.reset(small_settings()) == Status::Ok);
    Renderer r(a, rig.services);
    const uint32_t sound = add_file(p, rig, a, "/s.wav");
    CHECK(sound != 0);
    uint32_t clip = 0;
    // From frame 2 of the timeline (sample 3840), starting 1 frame (1920 samples) into the sound.
    CHECK(p.add_clip(2, sound, 2, 1, 40, &clip) == Status::Ok);
    int16_t out[2 * 4000];
    CHECK(r.render_sound(p, 0, ArrayView<int16_t>(out, 2 * 4000)));
    CHECK(out[0] == 0 && out[2 * 3839] == 0);
    CHECK(out[2 * 3840] == 1920 && out[2 * 3840 + 1] == -1920 && out[2 * 3999] == 1920 + 159);
    // Volume.
    Effects fx;
    fx.volume = 50;
    CHECK(p.set_effects(clip, fx) == Status::Ok);
    CHECK(r.render_sound(p, 3840, ArrayView<int16_t>(out, 200)) && out[0] == 960 && out[198] == (1920 + 99) / 2);
    // A fade in over 2 frames, as MLT does it: silent through the first frame, then up over the second (half way in its middle).
    fx = Effects();
    fx.fade_in = 2;
    CHECK(p.set_effects(clip, fx) == Status::Ok);
    CHECK(r.render_sound(p, 3840, ArrayView<int16_t>(out, 2 * 3840)) && out[0] == 0 && out[2 * 1919] == 0 && out[2 * 1920] == 0);
    CHECK(near(static_cast<uint32_t>(out[2 * 2880]), (1920 + 2880) / 2, 2) && near(static_cast<uint32_t>(out[2 * 3839]), (1920 + 3839) * 1919 / 1920, 2));
    CHECK(p.set_effects(clip, Effects()) == Status::Ok);
    // Double speed: every other sample.
    CHECK(p.set_speed(clip, 200) == Status::Ok);
    CHECK(r.render_sound(p, 3840, ArrayView<int16_t>(out, 200)) && out[0] == 1920 && out[2] == 1922 && out[198] == 1920 + 198);
    CHECK(p.set_speed(clip, 100) == Status::Ok);
    // Muted clip, muted track.
    CHECK(p.set_muted(clip, true) == Status::Ok);
    CHECK(r.render_sound(p, 3840, ArrayView<int16_t>(out, 200)) && out[0] == 0 && out[198] == 0);
    CHECK(p.set_muted(clip, false) == Status::Ok && p.set_track_flags(2, true, false, false) == Status::Ok);
    CHECK(r.render_sound(p, 3840, ArrayView<int16_t>(out, 200)) && out[0] == 0);
    CHECK(p.set_track_flags(2, false, false, false) == Status::Ok);
    // Two clips add up.
    CHECK(p.add_clip(3, sound, 2, 1, 40) == Status::Ok);
    CHECK(r.render_sound(p, 3840, ArrayView<int16_t>(out, 200)) && out[0] == 3840 && out[1] == -3840);

    // A sound at half the rate is brought to the project's: every second sample is between two of the file's.
    Project q(a);
    CHECK(q.reset(small_settings()) == Status::Ok);
    const uint32_t half = add_file(q, rig, a, "/slow.wav");
    CHECK(q.add_clip(2, half, 0, 0, 25) == Status::Ok);
    CHECK(r.render_sound(q, 0, ArrayView<int16_t>(out, 200)));
    CHECK(out[0] == 0 && out[2] == 0 && out[4] == 1 && out[6] == 1 && out[8] == 2 && out[198] == 49);

    // A transition between two sounds on one track: the first fades out over it while the second comes in.
    Project x(a);
    CHECK(x.reset(small_settings()) == Status::Ok);
    const uint32_t s2 = add_file(x, rig, a, "/s.wav");
    uint32_t second = 0;
    CHECK(x.add_clip(2, s2, 0, 0, 10) == Status::Ok && x.add_clip(2, s2, 10, 0, 20, &second) == Status::Ok);
    CHECK(x.set_transition(second, TransitionKind::Dissolve, 10) == Status::Ok);
    const int64_t start = sample_of_frame(x, 10);
    // Sample j of the transition: the first clip (at its sample start + j) going out, the second (at its sample j) coming in, as MLT's
    // mix goes over Kdenlive's 11 frames: nothing of the second through the first frame, then (j - f) / 11 f (f: a frame's samples).
    const int64_t samples = sample_of_frame(x, 20) - start, f = samples / 10;
    List<int16_t> mixed(a);
    CHECK(mixed.resize(static_cast<uint64_t>(samples + 2 * f) * 2) && r.render_sound(x, start, mixed.view()));
    for (const int64_t j : {int64_t{0}, f - 1, f + 960, int64_t{3999}, samples - 1}) {
      const int64_t p = j > f ? (j - f) * 65536 / (samples + f) : 0;
      const int64_t want = ((((start + j) % 20000) * (65536 - p)) >> 16) + ((j * p) >> 16);
      CHECK(near(static_cast<uint32_t>(mixed[static_cast<uint64_t>(2 * j)]), static_cast<uint32_t>(want), 2));
    }
    // The frame after it: the first clip has ended, the second is still coming in (at 9/11 to 10/11); then all of it.
    CHECK(near(static_cast<uint32_t>(mixed[static_cast<uint64_t>(2 * samples)]), static_cast<uint32_t>(samples * 9 / 11), 2) &&
          near(static_cast<uint32_t>(mixed[static_cast<uint64_t>(2 * (samples + f))]), static_cast<uint32_t>((samples + f) % 20000), 1));

    // A sound mixed into silence: the clip going out reads on from where it stopped, inside the 16384-frame window the WAV stream
    // holds, and its reads cross the window's end. Each read must get all it asked for (a stream may hand over less, at the edge of
    // what it holds), or the sound drops out there.
    ByteBuffer quiet(a);
    CHECK(make_level_wav(a, 0, &quiet));
    rig.files.add("/quiet.wav", quiet.view());
    Project y(a);
    CHECK(y.reset(small_settings()) == Status::Ok);
    const uint32_t loud = add_file(y, rig, a, "/s.wav"), none = add_file(y, rig, a, "/quiet.wav");
    uint32_t into = 0;
    CHECK(y.add_clip(2, loud, 0, 0, 35) == Status::Ok && y.add_clip(2, none, 35, 0, 20, &into) == Status::Ok);
    CHECK(y.set_transition(into, TransitionKind::Dissolve, 10) == Status::Ok);
    List<int16_t> out_mix(a);
    const int64_t mix_start = sample_of_frame(y, 35), mix_samples = sample_of_frame(y, 45) - mix_start, frame_samples = mix_samples / 10;
    CHECK(out_mix.resize(static_cast<uint64_t>(sample_of_frame(y, 45)) * 2) && r.render_sound(y, 0, out_mix.view()));
    uint32_t wrong = 0;
    for (int64_t n = mix_start; n < mix_start + mix_samples; ++n) {
      const int64_t t = n - mix_start, p = t > frame_samples ? (t - frame_samples) * 65536 / (mix_samples + frame_samples) : 0;
      const int64_t want = ((n % 20000) * (65536 - p)) >> 16;
      wrong += !near(static_cast<uint32_t>(out_mix[static_cast<uint64_t>(n) * 2]), static_cast<uint32_t>(want), 2);
    }
    CHECK(wrong == 0);

    // A video file without sound adds nothing; with its track muted, neither does a sound.
    const uint32_t video = add_file(x, rig, a, "/v.y4m");
    CHECK(x.add_clip(1, video, 0, 0, 10) == Status::Ok);
    CHECK(r.render_sound(x, 0, ArrayView<int16_t>(out, 200)) && out[100] == 50 && r.missing() == 0);
  }
  CHECK(a.live == 0);
}

// --- The MP4 writer's helpers

static void test_mp4_helpers() {
  TestAllocator a;
  {
    // Two NAL units behind four- and three-byte start codes, a parameter set, a delimiter and trailing zeros.
    const uint8_t annexb[] = {0, 0, 0, 1, 0x09, 0xF0, 0, 0, 0, 1, 0x67, 0x42, 0xC0, 0x1E, 0xAB, 0, 0, 1, 0x68, 0xCE, 0x3C, 0x80,
                              0, 0, 1, 0x65, 0x88, 0x84, 0x00, 0x00, 0x03, 0x01, 0, 0};
    ByteBuffer out(a), sps(a), pps(a);
    CHECK(media::annexb_to_avcc(ConstByteView(annexb, sizeof(annexb)), &out, &sps, &pps));
    const uint8_t want[] = {0, 0, 0, 7, 0x65, 0x88, 0x84, 0x00, 0x00, 0x03, 0x01};
    CHECK(out.size() == sizeof(want) && memcmp(out.view().data(), want, sizeof(want)) == 0);
    CHECK(sps.size() == 5 && sps.view()[0] == 0x67 && pps.size() == 4 && pps.view()[0] == 0x68);
    ByteBuffer avcc(a);
    CHECK(media::make_avcc(sps.view(), pps.view(), &avcc));
    CHECK(avcc.size() == 6 + 2 + 5 + 1 + 2 + 4 && avcc.view()[1] == 0x42 && avcc.view()[4] == 0xFF && avcc.view()[5] == 0xE1);
    CHECK(!media::annexb_to_avcc(ConstByteView(annexb, 3), &out, &sps, &pps));
    // A High profile SPS (profile 100): seq_parameter_set_id 0, chroma_format_idc 1, bit depths 0, read from its bits.
    // ue(0)=1, ue(1)=010, ue(0)=1, ue(0)=1 -> 1010 11.. = 0xAC
    const uint8_t high[] = {0x67, 100, 0, 40, 0xAC, 0x00};
    avcc.clear();
    CHECK(media::make_avcc(ConstByteView(high, sizeof(high)), pps.view(), &avcc));
    CHECK(avcc.size() == 6 + 2 + 6 + 1 + 2 + 4 + 4);
    CHECK(avcc.view()[avcc.size() - 4] == (0xFC | 1) && avcc.view()[avcc.size() - 3] == 0xF8 && avcc.view()[avcc.size() - 2] == 0xF8);
    // Cut short in its bits: refused.
    const uint8_t cut[] = {0x67, 100, 0, 40};
    CHECK(!media::make_avcc(ConstByteView(cut, sizeof(cut)), pps.view(), &avcc));
    // The writer refuses what it cannot write.
    media::MemoryByteSink sink(a);
    media::Mp4Writer w(sink, a);
    CHECK(!w.begin());
    CHECK(w.add_video_track(0, 10, 25, 1, avcc.view()) == media::Mp4Writer::kNoTrack);
    CHECK(w.add_video_track(64, 48, 25, 1, avcc.view()) == 0);
    CHECK(w.add_video_track(64, 48, 25, 1, avcc.view()) == media::Mp4Writer::kNoTrack);
    CHECK(!w.add_sample(0, avcc.view(), true));   // (before begin())
    CHECK(w.begin() && w.add_sample(0, out.view(), true) && !w.add_sample(1, out.view(), true) && w.finish());
    media::Mp4File file(a);
    CHECK(file.open(sink.data()) && file.track_count() == 1 && file.track(0).sample_count == 1 && file.track(0).timescale == 1000);
    CHECK(file.sample(file.track(0), 0).size() == out.size());
  }
  CHECK(a.live == 0);
}

// --- Export

static void test_export() {
  TestAllocator a;
  {
    ByteBuffer level(a), y4m(a);
    CHECK(make_level_wav(a, 8000, &level) && make_y4m(a, &y4m));
    Rig rig(a);
    rig.files.add("/level.wav", level.view());
    rig.files.add("/v.y4m", y4m.view());
    Project p(a);
    CHECK(p.reset(small_settings()) == Status::Ok);
    uint32_t red = 0;
    CHECK(p.add_media(color_item(a, 0xFFC02010), &red) == Status::Ok);
    const uint32_t sound = add_file(p, rig, a, "/level.wav");
    const uint32_t video = add_file(p, rig, a, "/v.y4m");
    CHECK(p.add_clip(1, red, 0, 0, 10) == Status::Ok);
    CHECK(p.add_clip(1, video, 10, 0, 10) == Status::Ok);
    CHECK(p.add_clip(2, sound, 0, 0, 20) == Status::Ok);

    media::MemoryByteSink sink(a);
    {
      Exporter e(a, rig.services, sink);
      ExportSettings settings;
      settings.quality = 90;
      CHECK(e.begin(p, settings) == ExportStatus::Ok);
      CHECK(e.frame_count() == 20);
      // The project can change meanwhile: the export has its own copy.
      CHECK(p.remove_clip(p.track(1).clips[0].id) == Status::Ok);
      uint32_t steps = 0;
      while (!e.done() && steps < 100) {
        CHECK(e.step() == ExportStatus::Ok);
        ++steps;
      }
      CHECK(e.done() && e.frames_done() == 20 && e.missing() == 0);
    }
    // The file reads back: an H.264 track of 20 pictures and an AAC track.
    media::Mp4File file(a);
    CHECK(file.open(sink.data()));
    const media::Mp4Track* v = file.find(media::Mp4TrackKind::Video);
    const media::Mp4Track* s = file.find(media::Mp4TrackKind::Audio);
    CHECK(v && v->sample_count == 20 && v->width == kW && v->height == kH && v->sync[0] == 1);
    CHECK(s && s->sample_rate == 48000 && s->channels == 2 && s->skip == 1024);
    // The system's player shows it: frame 5 is the red colour, frame 15 the video's frame 5.
    {
      video::VideoPlayer player(rig.clock, rig.codecs, a);
      media::MemoryByteSource source(sink.data());
      CHECK(player.open_media(source) == video::OpenResult::Ok);
      CHECK(player.frame_count() == 20 && player.duration_us() == 800000);
      player.seek(5 * 40000 + 20000);
      const graphics::Surface* pic = player.picture();
      CHECK(pic && near(red_of(pic->row(24)[32]), 0xC0, 8) && near(green_of(pic->row(24)[32]), 0x20, 8) && near(blue_of(pic->row(24)[32]), 0x10, 8));
      player.seek(15 * 40000 + 20000);
      pic = player.picture();
      CHECK(pic && near(red_of(pic->row(24)[32]), 20 + 8 * 5, 8));
    }
    // ... and its sound is the level that went in (AAC is lossy: within a few percent), as long as the timeline.
    {
      media::MemoryByteSource source(sink.data());
      UniquePointer<audio::IPcmSource> pcm = media::open_audio_stream(source, a);
      CHECK(pcm != nullptr);
      if (pcm) {
        CHECK(pcm->frame_count() >= 20 * 1920);
        int16_t buffer[2 * 256];
        CHECK(pcm->read(9000, ByteView(reinterpret_cast<uint8_t*>(buffer), sizeof(buffer))) == sizeof(buffer));
        CHECK(buffer[0] > 7000 && buffer[0] < 9000 && buffer[511] > 7000 && buffer[511] < 9000);
      }
    }

    // WAV: the sound alone, sample for sample.
    media::MemoryByteSink wav(a);
    {
      Exporter e(a, rig.services, wav);
      ExportSettings settings;
      settings.format = ExportFormat::Wav;
      settings.first = 2;
      settings.end = 4;
      CHECK(e.begin(p, settings) == ExportStatus::Ok);
      while (!e.done()) CHECK(e.step() == ExportStatus::Ok);
    }
    media::AudioData back(a);
    CHECK(media::decode_audio(wav.data(), &back) && back.frame_count() == 2 * 1920 && back.format().sample_rate == 48000);
    CHECK(back.samples()[0] == 8000 && back.samples()[2 * 3839 + 1] == 8000);

    // Nothing to export; settings out of range.
    Project empty(a);
    CHECK(empty.reset(small_settings()) == Status::Ok);
    media::MemoryByteSink none(a);
    Exporter e(a, rig.services, none);
    CHECK(e.begin(empty, ExportSettings()) == ExportStatus::Empty);
    ExportSettings bad;
    bad.quality = 0;
    CHECK(e.begin(p, bad) == ExportStatus::BadSettings);
    MediaServices no_codecs = rig.services;
    no_codecs.codecs = nullptr;
    Exporter e2(a, no_codecs, none);
    CHECK(e2.begin(p, ExportSettings()) == ExportStatus::NoEncoder);
  }
  CHECK(a.live == 0);
}

// --- Kdenlive projects (VideoEditor/Kdenlive.hpp)

static MediaItem file_item(allocators::IAllocator& a, MediaKind kind, const char* path, int64_t us, bool video, bool audio) {
  MediaItem m(a);
  m.kind = kind;
  static_cast<void>(m.path.assign(path));
  const char* slash = strrchr(path, '/');
  static_cast<void>(m.name.assign(slash ? slash + 1 : path));
  m.duration_us = us;
  m.has_video = video;
  m.has_audio = audio;
  m.width = video ? 1920 : 0;
  m.height = video ? 1080 : 0;
  return m;
}

static bool same_media(const MediaItem& x, const MediaItem& y) {
  return x.kind == y.kind && x.name.equals(y.name.view()) && x.path.equals(y.path.view()) && x.text.equals(y.text.view()) &&
         x.duration_us == y.duration_us && x.has_video == y.has_video && x.has_audio == y.has_audio && (x.kind != MediaKind::Color || x.color == y.color) &&
         (x.kind != MediaKind::Title || x.title == y.title);
}

static bool same_clip(const Project& p, const Clip& x, const Project& q, const Clip& y) {
  const MediaItem* mx = p.find_media(x.media);
  const MediaItem* my = q.find_media(y.media);
  return mx && my && mx->name.equals(my->name.view()) && x.position == y.position && x.in == y.in && x.length == y.length && x.speed == y.speed &&
         x.muted == y.muted && x.fx == y.fx && x.transition_frames == y.transition_frames && (x.transition_frames == 0 || x.transition == y.transition);
}

// A project with something of everything the editor holds, its video clips' sound off (that goes to tracks of its own: see below).
static void build_kdenlive_project(TestAllocator& a, Project& p) {
  ProjectSettings s;
  s.fps_num = 25;
  CHECK(p.reset(s) == Status::Ok);
  uint32_t video = 0, sound = 0, picture = 0, color = 0, title = 0;
  CHECK(p.add_media(file_item(a, MediaKind::Video, "/Desktop/Video/clip one.mp4", 4000000, true, true), &video) == Status::Ok);
  CHECK(p.add_media(file_item(a, MediaKind::Audio, "/Desktop/Audio/music.wav", 4000000, false, true), &sound) == Status::Ok);
  MediaItem pic = file_item(a, MediaKind::Picture, "/Desktop/Pictures/still.png", 0, true, false);
  CHECK(p.add_media(static_cast<MediaItem&&>(pic), &picture) == Status::Ok);
  MediaItem c = color_item(a, 0xFF336699);
  static_cast<void>(c.name.assign("Blue"));
  CHECK(p.add_media(static_cast<MediaItem&&>(c), &color) == Status::Ok);
  MediaItem t(a);
  t.kind = MediaKind::Title;
  static_cast<void>(t.name.assign("Opening & <title>"));
  static_cast<void>(t.text.assign("First line & <more>\n\"Second\" line"));
  t.title.color = 0xFFFFCC00;
  t.title.box = 0x80102030;
  t.title.size = 120;
  t.title.bold = false;
  t.title.align = TextAlign::Right;
  t.title.place = TextPlace::Top;
  CHECK(p.add_media(static_cast<MediaItem&&>(t), &title) == Status::Ok);

  // Tracks: V2, V1, A1, A2.
  CHECK(p.rename_track(1, "Main & <video>") == Status::Ok);
  uint32_t a1 = 0, b1 = 0, c1 = 0, t1 = 0, k1 = 0, s1 = 0, s2 = 0, p1 = 0;
  CHECK(p.add_clip(1, video, 0, 0, 40, &a1) == Status::Ok);
  CHECK(p.add_clip(1, video, 40, 20, 30, &b1) == Status::Ok);
  CHECK(p.add_clip(1, video, 70, 5, 20, &c1) == Status::Ok);
  CHECK(p.add_clip(1, picture, 100, 0, 30, &p1) == Status::Ok);
  for (uint32_t id : {a1, b1, c1}) CHECK(p.set_muted(id, true) == Status::Ok);
  CHECK(p.set_transition(b1, TransitionKind::WipeLeft, 10) == Status::Ok);
  CHECK(p.set_transition(c1, TransitionKind::WipeRight, 5) == Status::Ok);
  Effects fx;
  fx.opacity = 80;
  fx.scale = 50;
  fx.offset_x = 10;
  fx.offset_y = -20;
  fx.brightness = 30;
  fx.contrast = 40;
  fx.saturation = 150;
  fx.fade_in = 6;
  fx.fade_out = 8;
  CHECK(p.set_effects(a1, fx) == Status::Ok);
  fx = Effects();
  fx.contrast = -30;
  fx.saturation = 0;
  CHECK(p.set_effects(c1, fx) == Status::Ok);
  CHECK(p.add_clip(0, title, 10, 0, 50, &t1) == Status::Ok);
  CHECK(p.add_clip(0, color, 62, 0, 25, &k1) == Status::Ok);
  CHECK(p.set_transition(k1, TransitionKind::Dissolve, 5) == Status::Ok);
  CHECK(p.add_clip(2, sound, 5, 10, 1, &s1) == Status::Ok);
  CHECK(p.set_speed(s1, 200) == Status::Ok);
  CHECK(p.trim_end(s1, 45) == Status::Ok);
  fx = Effects();
  fx.volume = 150;
  fx.fade_in = 10;
  fx.fade_out = 4;
  CHECK(p.set_effects(s1, fx) == Status::Ok);
  CHECK(p.add_clip(3, sound, 0, 0, 20, &s2) == Status::Ok);
  CHECK(p.set_muted(s2, true) == Status::Ok);
  fx = Effects();
  fx.volume = 0;
  CHECK(p.set_effects(s2, fx) == Status::Ok);
  CHECK(p.set_track_flags(0, false, true, false) == Status::Ok);
  CHECK(p.set_track_flags(2, false, false, true) == Status::Ok);
  CHECK(p.set_track_flags(3, true, false, false) == Status::Ok);
  CHECK(p.add_guide(12, "Start \"here\" & <now>\\") == Status::Ok);
  CHECK(p.add_guide(80, "Ünïcødé ✓") == Status::Ok);
}

static void test_kdenlive_round_trip() {
  TestAllocator a;
  {
    Project p(a);
    build_kdenlive_project(a, p);
    String doc(a);
    kdenlive::Report wrote(a);
    CHECK(kdenlive::write(p, "/Desktop/Video", &doc, &wrote) == Status::Ok);
    // What Kdenlive needs to find in it.
    const StringView d = doc.view();
    CHECK(d.starts_with("<?xml") && d.contains("<mlt LC_NUMERIC=\"C\" producer=\"main_bin\""));
    CHECK(d.contains("frame_rate_num=\"25\"") && d.contains("width=\"1920\""));
    CHECK(d.contains("kdenlive:docproperties.version\">1.1<") && d.contains("kdenlive:projectTractor"));
    CHECK(d.contains("<property name=\"resource\">clip one.mp4</property>"));          // inside the document's folder: relative
    CHECK(d.contains("<property name=\"resource\">/Desktop/Audio/music.wav</property>"));
    CHECK(d.contains("<property name=\"resource\">0x336699ff</property>"));
    CHECK(d.contains("mlt_service\">timewarp<") && d.contains("<property name=\"resource\">2:/Desktop/Audio/music.wav</property>"));
    CHECK(d.contains("<property name=\"resource\">luma01.pgm</property>") && d.contains("kdenlive_id\">fade_from_black<") && d.contains("avfilter.eq"));
    // Fades are Kdenlive's fades to transparent (its default): the level stays, the alpha goes.
    CHECK(d.contains("<property name=\"level\">1</property>\n    <property name=\"alpha\">0=0;-1=1</property>") && !d.contains("\"level\">0=0;-1=1<"));
    CHECK(d.contains("{\"comment\":\"Start \\\"here\\\" &amp; &lt;now&gt;\\\\\",\"pos\":12,\"type\":0}"));
    // (KDENLIVE_DUMP=<file> keeps the document, to open it in Kdenlive or check it with MLT's melt)
    if (const char* dump = getenv("KDENLIVE_DUMP")) {
      if (FILE* f = fopen(dump, "wb")) {
        fwrite(d.data(), 1, d.size(), f);
        fclose(f);
      }
    }
    String report(a);
    CHECK(wrote.text(&report) && !report.view().contains("Video Equalizer") && report.view().contains("show as dissolves") == false);

    Project q(a);
    kdenlive::Report read(a);
    CHECK(kdenlive::read(doc.view(), "/Desktop/Video", nullptr, &q, &read) == Status::Ok);
    for (uint32_t i = 0; i < read.count(); ++i) {
      String l(a);
      CHECK(read.line(i, &l));
      printf("  import note: %.*s\n", static_cast<int>(l.size()), l.view().data());
    }
    CHECK(read.count() == 0);
    CHECK(q.settings() == p.settings());
    CHECK(q.media_count() == p.media_count());
    for (uint32_t i = 0; i < p.media_count() && i < q.media_count(); ++i) {
      const bool same = same_media(p.media_at(i), q.media_at(i));
      CHECK(same);
      if (!same) printf("  media %u differs: %.*s\n", i, static_cast<int>(q.media_at(i).name.size()), q.media_at(i).name.view().data());
    }
    CHECK(q.track_count() == p.track_count());
    for (uint32_t t = 0; t < p.track_count() && t < q.track_count(); ++t) {
      const Track& x = p.track(t);
      const Track& y = q.track(t);
      CHECK(x.kind == y.kind && x.name.equals(y.name.view()) && x.muted == y.muted && x.hidden == y.hidden && x.locked == y.locked);
      CHECK(x.clips.count() == y.clips.count());
      for (uint64_t k = 0; k < x.clips.count() && k < y.clips.count(); ++k) {
        const bool same = same_clip(p, x.clips[k], q, y.clips[k]);
        CHECK(same);
        if (!same)
          printf("  track %u clip %u: pos %lld/%lld in %lld/%lld len %lld/%lld speed %u/%u muted %d/%d tr %lld/%lld kind %d/%d\n", t, static_cast<unsigned>(k),
                 (long long)x.clips[k].position, (long long)y.clips[k].position, (long long)x.clips[k].in, (long long)y.clips[k].in,
                 (long long)x.clips[k].length, (long long)y.clips[k].length, x.clips[k].speed, y.clips[k].speed, x.clips[k].muted, y.clips[k].muted,
                 (long long)x.clips[k].transition_frames, (long long)y.clips[k].transition_frames, (int)x.clips[k].transition, (int)y.clips[k].transition);
      }
    }
    CHECK(q.guide_count() == 2 && q.guide(0).frame == 12 && q.guide(0).text.equals("Start \"here\" & <now>\\") && q.guide(1).text.equals("Ünïcødé ✓"));
    CHECK(!q.modified() && !q.can_undo());
    // And again: what was read is written the same way.
    String again(a);
    kdenlive::Report r2(a);
    CHECK(kdenlive::write(q, "/Desktop/Video", &again, &r2) == Status::Ok && again.equals(doc.view()));
  }
  CHECK(a.live == 0);
}

// The sound of a video track's clip goes on an audio track of its own, as Kdenlive keeps it, and comes back as a clip there.
static void test_kdenlive_sound_tracks() {
  TestAllocator a;
  {
    Project p(a);
    ProjectSettings s;
    s.fps_num = 25;
    CHECK(p.reset(s) == Status::Ok);
    uint32_t video = 0, a1 = 0, b1 = 0;
    CHECK(p.add_media(file_item(a, MediaKind::Video, "/v.mp4", 4000000, true, true), &video) == Status::Ok);
    CHECK(p.add_clip(1, video, 0, 0, 40, &a1) == Status::Ok);
    CHECK(p.add_clip(1, video, 40, 50, 30, &b1) == Status::Ok);
    CHECK(p.set_transition(b1, TransitionKind::Dissolve, 10) == Status::Ok);
    Effects fx;
    fx.volume = 50;
    fx.fade_in = 5;
    CHECK(p.set_effects(a1, fx) == Status::Ok);
    String doc(a);
    kdenlive::Report wrote(a);
    CHECK(kdenlive::write(p, "", &doc, &wrote) == Status::Ok);
    CHECK(wrote.count() == 1);
    CHECK(doc.view().contains("mlt_service\">mix<") && doc.view().contains("<property name=\"kdenlive:track_name\">V1 sound</property>"));
    Project q(a);
    kdenlive::Report read(a);
    CHECK(kdenlive::read(doc.view(), "", nullptr, &q, &read) == Status::Ok);
    CHECK(q.track_count() == 5);
    // V2, V1, V1 sound, A1, A2
    CHECK(q.track(1).clips.count() == 2 && q.track(1).clips[0].muted && q.track(1).clips[1].transition_frames == 10);
    CHECK(q.track(2).kind == TrackKind::Audio && q.track(2).name.equals("V1 sound") && q.track(2).clips.count() == 2);
    if (q.track(2).clips.count() == 2) {
      const Clip& x = q.track(2).clips[0];
      const Clip& y = q.track(2).clips[1];
      CHECK(x.position == 0 && x.length == 40 && x.fx.volume == 50 && x.fx.fade_in == 5 && !x.muted);
      CHECK(y.position == 40 && y.in == 50 && y.length == 30 && y.transition_frames == 10);
    }
    CHECK(q.track(1).clips.count() == 2 && q.track(1).clips[0].fx.fade_in == 5 && q.track(1).clips[0].fx.volume == 100);
  }
  CHECK(a.live == 0);
}

// A project written the way Kdenlive 22 writes them (the timeline's tracks straight in the last tractor, clock times, chains, a mix
// with its cut in the middle, effects the editor has and some it has not).
static const char kKdenlive22[] = R"(<?xml version='1.0' encoding='utf-8'?>
<mlt LC_NUMERIC="C" producer="main_bin" version="7.8.0" root="/home/someone/Videos">
 <profile frame_rate_num="30000" sample_aspect_num="1" display_aspect_den="9" colorspace="709" progressive="1" description="HD 1080p 29.97 fps" display_aspect_num="16" frame_rate_den="1001" width="1920" height="1080" sample_aspect_den="1"/>
 <chain id="chain0" out="00:00:09.977">
  <property name="length">300</property>
  <property name="eof">pause</property>
  <property name="resource">footage/beach.mov</property>
  <property name="mlt_service">avformat-novalidate</property>
  <property name="audio_index">1</property>
  <property name="video_index">0</property>
  <property name="meta.media.width">1920</property>
  <property name="meta.media.height">1080</property>
  <property name="kdenlive:clipname">Beach</property>
  <property name="kdenlive:clip_type">0</property>
  <property name="kdenlive:id">3</property>
  <property name="set.test_audio">1</property>
 </chain>
 <producer id="producer0" in="00:00:00.000" out="00:00:04.972">
  <property name="length">150</property>
  <property name="resource">0xff0000ff</property>
  <property name="mlt_service">color</property>
  <property name="kdenlive:clipname">Red</property>
  <property name="kdenlive:id">4</property>
 </producer>
 <playlist id="main_bin">
  <property name="kdenlive:docproperties.version">1.04</property>
  <property name="kdenlive:docproperties.guides">[{"comment":"Cut here","pos":45,"type":0},{"comment":"x","pos":"bad","type":0}]</property>
  <property name="xml_retain">1</property>
  <entry producer="chain0" in="00:00:00.000" out="00:00:09.977"/>
  <entry producer="producer0" in="00:00:00.000" out="00:00:04.972"/>
 </playlist>
 <producer id="black_track" in="00:00:00.000" out="00:00:20.000">
  <property name="length">2147483647</property>
  <property name="resource">black</property>
  <property name="mlt_service">color</property>
 </producer>
 <playlist id="playlist0">
  <property name="kdenlive:audio_track">1</property>
 </playlist>
 <playlist id="playlist1">
  <property name="kdenlive:audio_track">1</property>
 </playlist>
 <tractor id="tractor0" in="00:00:00.000">
  <property name="kdenlive:audio_track">1</property>
  <property name="kdenlive:track_name">Music</property>
  <track hide="video" producer="playlist0"/>
  <track hide="video" producer="playlist1"/>
 </tractor>
 <playlist id="playlist2">
  <blank length="00:00:01.001"/>
  <entry producer="chain0" in="00:00:02.002" out="00:00:03.970">
   <property name="kdenlive:id">3</property>
   <filter id="filter0">
    <property name="mlt_service">qtblend</property>
    <property name="kdenlive_id">qtblend</property>
    <property name="rect">00:00:00.000=480 270 960 540 0.5</property>
    <property name="rotation">15</property>
   </filter>
   <filter id="filter1">
    <property name="mlt_service">frei0r.cartoon</property>
    <property name="kdenlive_id">frei0r.cartoon</property>
   </filter>
   <filter id="filter2" in="00:00:02.002" out="00:00:02.135">
    <property name="mlt_service">brightness</property>
    <property name="kdenlive_id">fade_from_black</property>
    <property name="alpha">00:00:00.000=0;00:00:00.133=1</property>
   </filter>
  </entry>
  <blank length="58"/>
  <entry producer="producer0" in="0" out="29">
   <property name="kdenlive:id">4</property>
  </entry>
 </playlist>
 <playlist id="playlist3">
  <blank length="88"/>
  <entry producer="chain0" in="100" out="159">
   <property name="kdenlive:id">3</property>
   <filter>
    <property name="mlt_service">avfilter.eq</property>
    <property name="av.brightness">-0.2</property>
    <property name="av.contrast">1</property>
    <property name="av.saturation">0.5</property>
   </filter>
  </entry>
 </playlist>
 <tractor id="tractor1" in="00:00:00.000">
  <property name="kdenlive:track_name">Shots</property>
  <property name="kdenlive:locked_track">1</property>
  <track hide="audio" producer="playlist2"/>
  <track hide="audio" producer="playlist3"/>
  <transition id="transition0" in="88" out="97">
   <property name="a_track">0</property>
   <property name="b_track">1</property>
   <property name="mlt_service">luma</property>
   <property name="kdenlive_id">luma</property>
   <property name="kdenlive:mixcut">5</property>
   <property name="resource"/>
   <property name="reverse">0</property>
  </transition>
 </tractor>
 <tractor id="tractor2" global_feed="1" in="00:00:00.000" out="00:00:20.000">
  <track producer="black_track"/>
  <track hide="video" producer="tractor0"/>
  <track hide="audio" producer="tractor1"/>
  <transition id="transition1">
   <property name="a_track">0</property>
   <property name="b_track">1</property>
   <property name="mlt_service">mix</property>
   <property name="internal_added">237</property>
  </transition>
  <transition id="transition2" in="10" out="40">
   <property name="a_track">0</property>
   <property name="b_track">2</property>
   <property name="mlt_service">composite</property>
   <property name="kdenlive_id">wipe</property>
  </transition>
 </tractor>
</mlt>
)";

static void test_kdenlive_reading() {
  TestAllocator a;
  {
    Project q(a);
    kdenlive::Report report(a);
    CHECK(kdenlive::read(kKdenlive22, "/Desktop/Video/Holiday", nullptr, &q, &report) == Status::Ok);
    CHECK(q.settings().width == 1920 && q.settings().height == 1080 && q.settings().fps_num == 30000 && q.settings().fps_den == 1001);
    CHECK(q.media_count() == 2);
    if (q.media_count() == 2) {
      const MediaItem& beach = q.media_at(0);
      CHECK(beach.kind == MediaKind::Video && beach.name.equals("Beach") && beach.path.equals("/Desktop/Video/Holiday/footage/beach.mov"));
      CHECK(beach.has_video && beach.has_audio && q.media_frames(beach) == 300 && beach.width == 1920);
      CHECK(q.media_at(1).kind == MediaKind::Color && q.media_at(1).color == 0xFFFF0000 && q.media_at(1).name.equals("Red"));
    }
    CHECK(q.track_count() == 2);
    if (q.track_count() == 2) {
      const Track& v = q.track(0);
      const Track& m = q.track(1);
      CHECK(v.kind == TrackKind::Video && v.name.equals("Shots") && v.locked && m.kind == TrackKind::Audio && m.name.equals("Music") && m.clips.count() == 0);
      CHECK(v.clips.count() == 3);
      if (v.clips.count() == 3) {
        // 1.001 s at 29.97 = 30 frames; in 2.002 s = 60, out 3.970 s = 119: 60 frames from 30 -> 90; the mix at 88 makes it end there.
        const Clip& x = v.clips[0];
        CHECK(x.position == 30 && x.in == 60 && x.length == 58 && x.muted);
        CHECK(x.fx.scale == 50 && x.fx.offset_x == 0 && x.fx.offset_y == 0 && x.fx.opacity == 50 && x.fx.fade_in == 5);
        const Clip& y = v.clips[1];
        CHECK(y.position == 88 && y.in == 100 && y.length == 60 && y.transition_frames == 2 && y.transition == TransitionKind::Dissolve);
        // (eq's brightness is a step of the studio-range Y, 16 to 235: -0.2 of it is 23% of the full range)
        CHECK(y.fx.brightness == -23 && y.fx.contrast == 0 && y.fx.saturation == 50);
        const Clip& z = v.clips[2];
        CHECK(z.position == 148 && z.length == 30 && q.media_at(1).id == z.media);
      }
    }
    // (the mix in the file says 88..97, but the clip before ends at 89: the overlap is what counts)
    CHECK(q.guide_count() == 1 && q.guide(0).frame == 45 && q.guide(0).text.equals("Cut here"));
    String text(a);
    CHECK(report.text(&text));
    printf("  notes for the Kdenlive 22 project:\n%.*s", static_cast<int>(text.size()), text.view().data());
    CHECK(text.view().contains("Rotation") && text.view().contains("frei0r.cartoon") && text.view().contains("Composition \"wipe\""));
    // (one keyframe, as Kdenlive saves a transform that does not move, is no animation)
    CHECK(!text.view().contains("Keyframed"));
  }
  {
    // A transform that moves is read at its first keyframe, and said so.
    Rig rig(a);
    const char* doc =
        "<mlt><profile width='64' height='48' frame_rate_num='25' frame_rate_den='1'/>"
        "<producer id='c'><property name='resource'>0xff0000ff</property><property name='mlt_service'>color</property></producer>"
        "<playlist id='pl'><entry producer='c' in='0' out='9'><filter><property name='mlt_service'>qtblend</property>"
        "<property name='rect'>00:00:00.000=16 12 32 24 1;00:00:00.200=0 0 64 48 1</property></filter></entry></playlist>"
        "<tractor id='t'><track producer='pl'/></tractor></mlt>";
    Project q(a);
    kdenlive::Report report(a);
    CHECK(kdenlive::read(doc, "/", &rig.services, &q, &report) == Status::Ok);
    CHECK(q.track_count() == 1 && q.track(0).clips.count() == 1 && q.track(0).clips[0].fx.scale == 50);
    String text(a);
    CHECK(report.text(&text) && text.view().contains("Keyframed transforms"));
  }
  CHECK(a.live == 0);
}

// Times as MLT reads them, media found on disk, and files that are not projects.
// Brightness, contrast and saturation are written as Kdenlive's Video Equalizer and read back to the same settings across their range
// (where the equalizer can hold them), and vertical wipes use MLT's vertical bar.
static void test_kdenlive_colours() {
  TestAllocator a;
  {
    Rig rig(a);
    Project p(a);
    CHECK(p.reset(small_settings()) == Status::Ok);
    MediaItem m = color_item(a, 0xFF336699);
    uint32_t media = 0;
    CHECK(p.add_media(static_cast<MediaItem&&>(m), &media) == Status::Ok);
    struct Want {
      int16_t b, c;
      uint16_t s;
    };
    List<Want> wanted(a);
    int64_t at = 0;
    for (int b = -100; b <= 100; b += 25)
      for (int c = -100; c <= 100; c += 25)
        for (int s = 0; s <= 200; s += 50) {
          // (a steep contrast with much saturation, or a strong brightness with it, is more than the equalizer holds)
          const double f = c >= 0 ? 100.0 / (100 - c * 0.9) : (100.0 + c) / 100;
          if (f * s / 100 > 3 || c == -100) continue;
          const double eb = ((219.0 / 255) * (128 * (1 - f) + b * 255 / 100) + 111.5 * f - 112) / 256;
          if (eb < -1 || eb > 1) continue;
          uint32_t id = 0;
          CHECK(p.add_clip(0, media, at, 0, 2, &id) == Status::Ok);
          Effects fx;
          fx.brightness = static_cast<int16_t>(b);
          fx.contrast = static_cast<int16_t>(c);
          fx.saturation = static_cast<uint16_t>(s);
          CHECK(p.set_effects(id, fx) == Status::Ok);
          CHECK(wanted.push_back(Want{fx.brightness, fx.contrast, fx.saturation}));
          at += 2;
        }
    uint32_t wipe = 0;
    CHECK(p.add_clip(0, media, at, 0, 10, &wipe) == Status::Ok && p.set_transition(wipe, TransitionKind::WipeDown, 1) == Status::Ok);
    String d(a);
    kdenlive::Report wrote(a);
    CHECK(kdenlive::write(p, "/", &d, &wrote) == Status::Ok);
    CHECK(wrote.count() == 0);
    CHECK(d.view().contains("<property name=\"resource\">luma02.pgm</property>") && !d.view().contains("linear_"));
    Project q(a);
    kdenlive::Report read(a);
    CHECK(kdenlive::read(d.view(), "/", &rig.services, &q, &read) == Status::Ok);
    CHECK(q.track_count() >= 1 && q.track(0).clips.count() == wanted.count() + 1);
    if (q.track_count() >= 1 && q.track(0).clips.count() == wanted.count() + 1) {
      uint32_t wrong = 0;
      for (uint64_t i = 0; i < wanted.count(); ++i) {
        const Effects& fx = q.track(0).clips[i].fx;
        const bool same = fx.brightness == wanted[i].b && fx.contrast == wanted[i].c && fx.saturation == wanted[i].s;
        if (!same && wrong++ < 5)
          printf("  colours %d %d %u came back as %d %d %u\n", wanted[i].b, wanted[i].c, wanted[i].s, fx.brightness, fx.contrast, fx.saturation);
      }
      CHECK(wrong == 0);
      CHECK(q.track(0).clips[wanted.count()].transition == TransitionKind::WipeDown);
    }
  }
  CHECK(a.live == 0);
}

static void test_kdenlive_details() {
  TestAllocator a;
  {
    ByteBuffer y4m(a);
    CHECK(make_y4m(a, &y4m));
    Rig rig(a);
    rig.files.add("/Work/v.y4m", y4m.view());
    const char* doc =
        "<mlt><profile width='64' height='48' frame_rate_num='25' frame_rate_den='1'/>"
        "<producer id='p'><property name='resource'>v.y4m</property><property name='mlt_service'>avformat</property>"
        "<property name='length'>999</property></producer>"
        "<playlist id='pl'><entry producer='p' in='00:00:00:05' out='00:00:01.000'/><blank length='0:0:1.0'/><entry producer='p' in='3' out='4'/></playlist>"
        "<tractor id='t'><track producer='pl'/></tractor></mlt>";
    Project q(a);
    kdenlive::Report report(a);
    CHECK(kdenlive::read(doc, "/Work", &rig.services, &q, &report) == Status::Ok);
    CHECK(q.track_count() == 1 && q.media_count() == 1);
    if (q.track_count() == 1 && q.media_count() == 1) {
      // Probed: 30 frames (not the 999 the file says), 64 x 48, no sound.
      CHECK(q.media_at(0).duration_us == 1200000 && !q.media_at(0).has_audio && q.media_at(0).width == 64);
      CHECK(q.track(0).clips.count() == 2);
      if (q.track(0).clips.count() == 2) {
        CHECK(q.track(0).clips[0].in == 5 && q.track(0).clips[0].length == 21 && !q.track(0).clips[0].muted);
        CHECK(q.track(0).clips[1].position == 46 && q.track(0).clips[1].in == 3 && q.track(0).clips[1].length == 2);
      }
    }
    // A file named where it was on another machine is found next to the project.
    {
      const char* moved =
          "<mlt><profile width='64' height='48' frame_rate_num='25' frame_rate_den='1'/>"
          "<producer id='p'><property name='resource'>/home/someone/Videos/v.y4m</property><property name='mlt_service'>avformat</property></producer>"
          "<playlist id='pl'><entry producer='p' in='0' out='9'/></playlist><tractor id='t'><track producer='pl'/></tractor></mlt>";
      Project r(a);
      kdenlive::Report n(a);
      CHECK(kdenlive::read(moved, "/Work", &rig.services, &r, &n) == Status::Ok);
      CHECK(r.media_count() == 1 && r.media_at(0).path.equals("/Work/v.y4m") && n.count() == 1);
      CHECK(r.track_count() == 1 && r.track(0).clips.count() == 1);
    }
    CHECK(!kdenlive::is_project_name("a.tcvideo") && kdenlive::is_project_name("A.KDENLIVE") && kdenlive::is_project_name("x.mlt"));
    for (const char* bad : {"", "<html/>", "<mlt/>", "<mlt><tractor id='t'/></mlt>", "not xml at all", "<mlt><tractor id='t'><track producer='x'/></tractor></mlt>"}) {
      Project r(a);
      kdenlive::Report n(a);
      CHECK(kdenlive::read(bad, "", nullptr, &r, &n) == Status::BadFile);
    }
    // The report counts what happens again.
    kdenlive::Report n(a);
    n.note("one");
    n.note("two");
    n.note("one");
    String l(a);
    CHECK(n.count() == 2 && n.line(0, &l) && l.equals("one (2 times)") && n.line(1, &l) && l.equals("two"));
  }
  CHECK(a.live == 0);
}

// A document cut short anywhere, or with any bit flipped, is read or refused, never more; and running out of memory anywhere fails
// cleanly.
static void test_kdenlive_damage() {
  TestAllocator a;
  {
    Project p(a);
    build_kdenlive_project(a, p);
    String doc(a);
    kdenlive::Report wrote(a);
    CHECK(kdenlive::write(p, "/Desktop/Video", &doc, &wrote) == Status::Ok);
    const StringView d = doc.view();
    uint32_t ok = 0, bad = 0;
    String copy(a), xml(a);
    for (uint64_t cut = 0; cut < d.size(); cut += 61) {
      Project q(a);
      kdenlive::Report r(a);
      const Status s = kdenlive::read(d.first(cut), "/x", nullptr, &q, &r);
      CHECK(s == Status::Ok || s == Status::BadFile);
      (s == Status::Ok ? ok : bad)++;
      // Whatever was read is a project the editor's own file takes.
      Project z(a);
      CHECK(q.to_xml(&xml) && z.from_xml(xml.view()) == Status::Ok);
    }
    for (uint64_t at = 0; at < d.size(); at += 37) {
      const uint8_t bit = static_cast<uint8_t>(1u << (at % 8));
      copy.clear();
      CHECK(copy.append(d.first(at)) && copy.push_back(static_cast<char>(static_cast<uint8_t>(d[at]) ^ bit)) && copy.append(d.substr(at + 1)));
      Project q(a);
      kdenlive::Report r(a);
      const Status s = kdenlive::read(copy.view(), "/x", nullptr, &q, &r);
      CHECK(s == Status::Ok || s == Status::BadFile);
      Project z(a);
      CHECK(q.to_xml(&xml) && z.from_xml(xml.view()) == Status::Ok);
    }
    CHECK(ok > 0 && bad > 0);
    // Out of memory at every allocation of a read and of a write.
    for (uint64_t fail = 0; fail < 4000; fail += 7) {
      Project q(a);
      kdenlive::Report r(a);
      a.fail_after = fail;
      const Status s = kdenlive::read(d, "/x", nullptr, &q, &r);
      String out(a);
      kdenlive::Report w(a);
      const Status t = kdenlive::write(p, "/x", &out, &w);
      a.fail_after = UINT64_MAX;
      CHECK(s == Status::Ok || s == Status::OutOfMemory || s == Status::BadFile);
      CHECK(t == Status::Ok || t == Status::OutOfMemory);
    }
  }
  CHECK(a.live == 0);
}

// A large document is read in reasonable time (lookups are indexed) and within the editor's limits, which are said.
static void test_kdenlive_large() {
  TestAllocator a;
  {
    String doc(a);
    bool ok = doc.append("<mlt><profile width='64' height='48' frame_rate_num='25' frame_rate_den='1'/>");
    constexpr uint32_t kProducers = 30000;
    for (uint32_t i = 0; ok && i < kProducers; ++i)
      ok = doc.append("<producer id='p") && doc.append_uint(i) && doc.append("'><property name='resource'>0xff0000ff</property><property name='mlt_service'>color</property>") &&
           doc.append("<property name='kdenlive:id'>") && doc.append_uint(i + 2) && doc.append("</property></producer>");
    ok = ok && doc.append("<playlist id='pl'>");
    for (uint32_t i = 0; ok && i < kProducers; ++i) ok = doc.append("<entry producer='p") && doc.append_uint(kProducers - 1 - i) && doc.append("' in='0' out='0'/>");
    ok = ok && doc.append("</playlist><tractor id='t'><track producer='pl'/></tractor></mlt>");
    CHECK(ok);
    Project q(a);
    kdenlive::Report report(a);
    CHECK(kdenlive::read(doc.view(), "", nullptr, &q, &report) == Status::Ok);
    CHECK(q.media_count() == Project::kMaxMedia && q.track_count() == 1);
    // (clips of the producers past the bin's 4096 are left out, as is what is past 20000)
    CHECK(q.track_count() == 1 && q.track(0).clips.count() == Project::kMaxMedia);
    String text(a);
    CHECK(report.text(&text) && text.view().contains("4096"));
  }
  CHECK(a.live == 0);
}

// Projects of colour clips and titles (no media files needed) that were written, opened in Kdenlive 26.12, saved there and kept in
// tests/data/kdenlive: mixes (every kind of wipe and a dissolve), effects (transforms, opacity, colours, fades, a dissolve over the
// track below) and titles (three places, two lines, a box).
enum class Scenario { Mixes, Effects, Titles, Media };
constexpr const char* kScenarioNames[] = {"mixes", "effects", "titles", "media"};

// The media files of the media scenario: the test video (30 frames, red 20 + 8 x frame), a blue square picture, and three seconds of
// stereo sound at one level (the level shows the volume and the fades plainly). They are put in `folder` of the rig, under the names in
// `paths` (which the rig's files refer to: the caller keeps them).
using ScenarioPaths = char[4][512];
static bool add_scenario_media(TestAllocator& a, Rig& rig, const char* folder, ScenarioPaths& paths, ByteBuffer* y4m, ByteBuffer* png, ByteBuffer* wav,
                               ByteBuffer* wav2) {
  if (!make_y4m(a, y4m) || !make_png(a, png)) return false;
  media::AudioData sound(a);
  audio::StreamFormat f;
  f.sample_rate = 48000;
  f.channels = 2;
  if (!sound.create(f, 48000 * 3)) return false;
  for (int16_t& v : sound.samples()) v = 8000;
  if (!media::encode_wav(sound, wav)) return false;
  for (int16_t& v : sound.samples()) v = -4000;   // (a second sound, for a crossfade that shows)
  if (!media::encode_wav(sound, wav2)) return false;
  snprintf(paths[0], sizeof(paths[0]), "%s/v.y4m", folder);
  rig.files.add(paths[0], y4m->view());
  snprintf(paths[1], sizeof(paths[1]), "%s/p.png", folder);
  rig.files.add(paths[1], png->view());
  snprintf(paths[2], sizeof(paths[2]), "%s/s.wav", folder);
  rig.files.add(paths[2], wav->view());
  snprintf(paths[3], sizeof(paths[3]), "%s/s2.wav", folder);
  rig.files.add(paths[3], wav2->view());
  return true;
}

static void build_scenario(TestAllocator& a, Scenario which, Project& p, Rig& rig, const char* folder) {
  ProjectSettings s;
  s.width = 320;
  s.height = 180;
  s.fps_num = 25;
  s.sample_rate = 48000;
  CHECK(p.reset(s) == Status::Ok);
  auto colour = [&](uint32_t argb, const char* name) {
    MediaItem m = color_item(a, argb);
    static_cast<void>(m.name.assign(name));
    uint32_t id = 0;
    CHECK(p.add_media(static_cast<MediaItem&&>(m), &id) == Status::Ok);
    return id;
  };
  auto clip = [&](uint32_t track, uint32_t media, int64_t at, int64_t length) {
    uint32_t id = 0;
    CHECK(p.add_clip(track, media, at, 0, length, &id) == Status::Ok);
    return id;
  };
  if (which == Scenario::Mixes) {
    const uint32_t red = colour(0xFFFF0000, "red"), blue = colour(0xFF0000FF, "blue"), green = colour(0xFF00FF00, "green"),
                   yellow = colour(0xFFFFFF00, "yellow"), magenta = colour(0xFFFF00FF, "magenta");
    clip(1, red, 0, 50);
    CHECK(p.set_transition(clip(1, blue, 50, 50), TransitionKind::WipeLeft, 20) == Status::Ok);
    CHECK(p.set_transition(clip(1, green, 100, 50), TransitionKind::WipeRight, 20) == Status::Ok);
    CHECK(p.set_transition(clip(1, yellow, 150, 50), TransitionKind::WipeUp, 20) == Status::Ok);
    CHECK(p.set_transition(clip(1, magenta, 200, 50), TransitionKind::WipeDown, 20) == Status::Ok);
    CHECK(p.set_transition(clip(1, red, 250, 50), TransitionKind::Dissolve, 20) == Status::Ok);
  } else if (which == Scenario::Effects) {
    const uint32_t grey = colour(0xFF808080, "grey"), white = colour(0xFFFFFFFF, "white"), teal = colour(0xFF336699, "teal"),
                   red = colour(0xFFFF0000, "red"), blue = colour(0xFF0000FF, "blue");
    clip(1, grey, 0, 100);
    Effects fx;
    fx.scale = 50;
    fx.offset_x = 25;
    fx.offset_y = -10;
    CHECK(p.set_effects(clip(0, white, 0, 50), fx) == Status::Ok);
    fx = Effects();
    fx.opacity = 50;
    CHECK(p.set_effects(clip(0, white, 50, 50), fx) == Status::Ok);
    fx = Effects();
    fx.brightness = 20;
    fx.contrast = 40;
    fx.saturation = 150;
    CHECK(p.set_effects(clip(1, teal, 100, 25), fx) == Status::Ok);
    fx = Effects();
    fx.brightness = -30;
    fx.contrast = -40;
    fx.saturation = 50;
    CHECK(p.set_effects(clip(1, teal, 125, 25), fx) == Status::Ok);
    clip(1, teal, 150, 25);
    fx = Effects();
    fx.fade_in = 10;
    fx.fade_out = 10;
    CHECK(p.set_effects(clip(1, red, 175, 50), fx) == Status::Ok);
    CHECK(p.set_transition(clip(0, blue, 190, 30), TransitionKind::Dissolve, 10) == Status::Ok);
  } else if (which == Scenario::Media) {
    // The video whole, then at double speed, the picture, and the sound on an audio track at half volume with fades.
    char path[512];
    snprintf(path, sizeof(path), "%s/v.y4m", folder);
    const uint32_t video = add_file(p, rig, a, path);
    snprintf(path, sizeof(path), "%s/p.png", folder);
    const uint32_t picture = add_file(p, rig, a, path);
    snprintf(path, sizeof(path), "%s/s.wav", folder);
    const uint32_t sound = add_file(p, rig, a, path);
    CHECK(video != 0 && picture != 0 && sound != 0);
    clip(1, video, 0, 30);
    CHECK(p.set_speed(clip(1, video, 30, 15), 200) == Status::Ok);
    clip(1, picture, 45, 15);
    Effects fx;
    fx.volume = 50;
    fx.fade_in = 10;
    fx.fade_out = 10;
    CHECK(p.set_effects(clip(2, sound, 0, 60), fx) == Status::Ok);
    // A crossfade from one sound to the other on the second audio track.
    snprintf(path, sizeof(path), "%s/s2.wav", folder);
    const uint32_t other = add_file(p, rig, a, path);
    CHECK(other != 0);
    clip(3, sound, 0, 30);
    CHECK(p.set_transition(clip(3, other, 30, 30), TransitionKind::Dissolve, 10) == Status::Ok);
  } else {
    const uint32_t grey = colour(0xFF404040, "grey");
    clip(1, grey, 0, 75);
    const TextAlign aligns[] = {TextAlign::Right, TextAlign::Center, TextAlign::Left};
    const TextPlace places[] = {TextPlace::Top, TextPlace::Middle, TextPlace::Bottom};
    for (uint32_t i = 0; i < 3; ++i) {
      MediaItem t(a);
      t.kind = MediaKind::Title;
      static_cast<void>(t.name.assign("title"));
      static_cast<void>(t.text.assign(i == 1 ? "Two lines\nof text" : "Hello there"));
      t.title.align = aligns[i];
      t.title.place = places[i];
      t.title.bold = i != 2;
      t.title.color = i == 0 ? 0xFFFFCC00 : 0xFFFFFFFF;
      t.title.box = i == 2 ? 0xC0000080 : 0;
      uint32_t id = 0;
      CHECK(p.add_media(static_cast<MediaItem&&>(t), &id) == Status::Ok);
      clip(0, id, i * 25, 25);
    }
  }
}

static bool read_text_file(const char* path, String* out) {
  FILE* f = fopen(path, "rb");
  if (!f) return false;
  char chunk[4096];
  bool ok = true;
  for (size_t got; ok && (got = fread(chunk, 1, sizeof(chunk), f)) > 0;) ok = out->append(StringView(chunk, got));
  fclose(f);
  return ok;
}

// The project read from what Kdenlive saved has the same clips on its video tracks as the one written (Kdenlive adds its two audio
// tracks; these projects have no sound), with nothing to report.
static void check_saved_by_kdenlive(TestAllocator& a, Rig& rig, const Project& p, const char* name, StringView saved) {
  Project q(a);
  kdenlive::Report read(a);
  CHECK(kdenlive::read(saved, "/home/user/Videos/Projects", &rig.services, &q, &read) == Status::Ok);
  String text(a);
  CHECK(read.text(&text));
  if (read.count() != 0) printf("  %s as Kdenlive saved it:\n%.*s", name, static_cast<int>(text.size()), text.view().data());
  CHECK(read.count() == 0);
  uint32_t qi = 0;
  for (uint32_t i = 0; i < p.track_count(); ++i) {
    const Track& t = p.track(i);
    if (t.kind != TrackKind::Video) continue;
    while (qi < q.track_count() && q.track(qi).kind != TrackKind::Video) ++qi;
    CHECK(qi < q.track_count());
    if (qi >= q.track_count()) return;
    const Track& u = q.track(qi++);
    CHECK(t.clips.count() == u.clips.count());
    for (uint64_t k = 0; k < t.clips.count() && k < u.clips.count(); ++k) {
      const Clip& x = t.clips[k];
      const Clip& y = u.clips[k];
      const MediaItem* mx = p.find_media(x.media);
      const MediaItem* my = q.find_media(y.media);
      const bool same_item = mx && my && mx->kind == my->kind && mx->text.equals(my->text.view()) &&
                             (mx->kind != MediaKind::Color || mx->color == my->color) && (mx->kind != MediaKind::Title || mx->title == my->title);
      const bool same = same_clip(p, x, q, y) && same_item;
      if (!same)
        printf("  %s track %u clip %llu differs: at %lld+%lld transition %d/%d, read %lld+%lld transition %d/%d\n", name, i,
               static_cast<unsigned long long>(k), static_cast<long long>(x.position), static_cast<long long>(x.length), static_cast<int>(x.transition),
               static_cast<int>(x.transition_frames), static_cast<long long>(y.position), static_cast<long long>(y.length),
               static_cast<int>(y.transition), static_cast<int>(y.transition_frames));
      CHECK(same);
    }
  }
}

static void test_kdenlive_saved_by_kdenlive() {
  TestAllocator a;
  {
    Rig rig(a);
    ByteBuffer y4m(a), png(a), wav(a), wav2(a);
    ScenarioPaths paths;
    CHECK(add_scenario_media(a, rig, "/home/user/Videos/Projects", paths, &y4m, &png, &wav, &wav2));
    for (uint32_t i = 0; i < 4; ++i) {
      Project p(a);
      build_scenario(a, static_cast<Scenario>(i), p, rig, "/home/user/Videos/Projects");
      // What the editor writes for it now is what Kdenlive opened (its saved copy keeps these as they were written).
      String wrote(a);
      kdenlive::Report report(a);
      CHECK(kdenlive::write(p, "/home/user/Videos/Projects", &wrote, &report) == Status::Ok && report.count() == 0);
      char path[256];
      snprintf(path, sizeof(path), "tests/data/kdenlive/%s.kdenlive", kScenarioNames[i]);
      String saved(a);
      CHECK(read_text_file(path, &saved));
      CHECK(saved.view().contains("kdenliveversion\">26.12.0<"));
      check_saved_by_kdenlive(a, rig, p, kScenarioNames[i], saved.view());
      // Cut short or with a byte changed anywhere, it is read or refused, never anything worse (the sanitizers watch).
      const StringView whole = saved.view();
      for (uint64_t at = 0; at < whole.size(); at += 211) {
        Project q(a);
        kdenlive::Report r(a);
        static_cast<void>(kdenlive::read(whole.first(at), "/", &rig.services, &q, &r));
        String flipped(a);
        CHECK(flipped.append(whole));
        if (flipped.size() == whole.size()) {
          flipped.set(at, static_cast<char>(flipped[at] ^ (1u << (at % 7))));
          Project z(a);
          kdenlive::Report rz(a);
          static_cast<void>(kdenlive::read(flipped.view(), "/", &rig.services, &z, &rz));
        }
      }
    }
  }
  CHECK(a.live == 0);
}

// KDENLIVE_SCENARIOS=<folder>: writes the scenarios there as .kdenlive files, with the editor's own pictures of chosen frames beside
// them (<name>-<frame>.ppm; KDENLIVE_SCENARIOS_ALL=1 for every frame), to play with MLT's melt or render with Kdenlive and compare.
static void write_ppm(const char* path, const Canvas& c) {
  FILE* f = fopen(path, "wb");
  if (!f) return;
  fprintf(f, "P6\n%u %u\n255\n", c.surface.width, c.surface.height);
  for (uint32_t y = 0; y < c.surface.height; ++y)
    for (uint32_t x = 0; x < c.surface.width; ++x) {
      const uint32_t p = c.at(x, y);
      const unsigned char rgb[3] = {static_cast<unsigned char>(red_of(p)), static_cast<unsigned char>(green_of(p)), static_cast<unsigned char>(blue_of(p))};
      fwrite(rgb, 1, 3, f);
    }
  fclose(f);
}

static void kdenlive_scenarios() {
  const char* folder = getenv("KDENLIVE_SCENARIOS");
  if (!folder) return;
  const std::initializer_list<int64_t> chosen[] = {
      {40, 60, 110, 160, 210, 260, 290}, {10, 60, 110, 135, 160, 179, 194, 215, 222}, {10, 35, 60}, {5, 29, 30, 31, 44, 50}};
  TestAllocator a;
  {
    Rig rig(a);
    ByteBuffer y4m(a), png(a), wav(a), wav2(a);
    ScenarioPaths paths;
    CHECK(add_scenario_media(a, rig, folder, paths, &y4m, &png, &wav, &wav2));
    const ConstByteView media_files[] = {y4m.view(), png.view(), wav.view(), wav2.view()};
    const char* media_names[] = {"v.y4m", "p.png", "s.wav", "s2.wav"};
    for (uint32_t i = 0; i < 4; ++i) {
      char path[512];
      snprintf(path, sizeof(path), "%s/%s", folder, media_names[i]);
      if (FILE* f = fopen(path, "wb")) {
        fwrite(media_files[i].data(), 1, media_files[i].size(), f);
        fclose(f);
      }
    }
    for (uint32_t i = 0; i < 4; ++i) {
      Project p(a);
      build_scenario(a, static_cast<Scenario>(i), p, rig, folder);
      String doc(a);
      kdenlive::Report report(a);
      CHECK(kdenlive::write(p, folder, &doc, &report) == Status::Ok);
      char path[512];
      snprintf(path, sizeof(path), "%s/%s.kdenlive", folder, kScenarioNames[i]);
      if (FILE* f = fopen(path, "wb")) {
        fwrite(doc.view().data(), 1, doc.size(), f);
        fclose(f);
      }
      Renderer r(a, rig.services);
      Canvas c(a, p.settings().width, p.settings().height);
      List<int64_t> frames(a);
      if (getenv("KDENLIVE_SCENARIOS_ALL"))
        for (int64_t f = 0; f < p.duration(); ++f) CHECK(frames.push_back(f));
      else
        for (const int64_t f : chosen[i]) CHECK(frames.push_back(f));
      for (const int64_t frame : frames) {
        CHECK(r.render_frame(p, frame, c.surface));
        snprintf(path, sizeof(path), "%s/%s-%lld.ppm", folder, kScenarioNames[i], static_cast<long long>(frame));
        write_ppm(path, c);
      }
      // The sound of the whole project, as 16-bit stereo samples (<name>.s16).
      List<int16_t> sound(a);
      const int64_t samples = sample_of_frame(p, p.duration());
      CHECK(sound.resize(static_cast<uint64_t>(samples) * 2) && r.render_sound(p, 0, sound.view()));
      snprintf(path, sizeof(path), "%s/%s.s16", folder, kScenarioNames[i]);
      if (FILE* f = fopen(path, "wb")) {
        fwrite(sound.view().data(), 2, sound.count(), f);
        fclose(f);
      }
    }
  }
}

int main() {
  test_model();
  test_file();
  test_out_of_memory();
  test_probe();
  test_frames();
  test_sound();
  test_mp4_helpers();
  test_export();
  test_kdenlive_round_trip();
  test_kdenlive_sound_tracks();
  test_kdenlive_reading();
  test_kdenlive_details();
  test_kdenlive_damage();
  test_kdenlive_large();
  test_kdenlive_colours();
  test_kdenlive_saved_by_kdenlive();
  kdenlive_scenarios();
  if (g_failed) {
    printf("VideoEditorTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("VideoEditorTest: all passed\n");
  return 0;
}
