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
// sound, the MP4 writer, and exporting MP4 and WAV files that the system's own readers then play back.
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
    CHECK(r.render_frame(p, 13, c.surface) && near(red_of(c.at(32, 24)), 20 + 8 * 11, 4));   // (the middle of frame 3 is 3.5 frames in: 7 of the media)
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
    fx.fade_in = 4;
    CHECK(p.set_effects(clip, fx) == Status::Ok);
    CHECK(r.render_frame(p, 10, c.surface) && c.at(32, 24) == 0xFF000000);
    CHECK(r.render_frame(p, 12, c.surface) && near(red_of(c.at(32, 24)), (20 + 8 * 6) / 2, 4));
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
    CHECK(p.set_transition(top, TransitionKind::Dissolve, 3) == Status::Ok);   // progress (o + 1) / 4: 1/4, 2/4, 3/4
    CHECK(r.render_frame(p, 13, c.surface));
    const uint32_t mid = c.at(32, 24);
    CHECK(near(green_of(mid), (255 + 64) / 2, 4) && near(red_of(mid), (20 + 8 * 7) / 2, 4));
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
    // A fade in over 2 frames starts from silence.
    fx = Effects();
    fx.fade_in = 2;
    CHECK(p.set_effects(clip, fx) == Status::Ok);
    CHECK(r.render_sound(p, 3840, ArrayView<int16_t>(out, 2 * 3840)) && out[0] == 0 && near(static_cast<uint32_t>(out[2 * 1920]), (1920 + 1920) / 2, 2));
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
    CHECK(x.add_clip(2, s2, 0, 0, 10) == Status::Ok && x.add_clip(2, s2, 10, 0, 10, &second) == Status::Ok);
    CHECK(x.set_transition(second, TransitionKind::Dissolve, 10) == Status::Ok);
    const int64_t start = sample_of_frame(x, 10);
    CHECK(r.render_sound(x, start, ArrayView<int16_t>(out, 2 * 4000)));
    // Sample j of the transition: the first clip (at its sample start + j) going out, the second (at its sample j) coming in.
    const int64_t samples = sample_of_frame(x, 20) - start;
    for (const int64_t j : {int64_t{0}, int64_t{1999}, int64_t{3999}}) {
      const int64_t p = (j + 1) * 65536 / (samples + 1);
      const int64_t want = ((((start + j) % 20000) * (65536 - p)) >> 16) + ((j * p) >> 16);
      CHECK(near(static_cast<uint32_t>(out[2 * j]), static_cast<uint32_t>(want), 2));
    }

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

int main() {
  test_model();
  test_file();
  test_out_of_memory();
  test_probe();
  test_frames();
  test_sound();
  test_mp4_helpers();
  test_export();
  if (g_failed) {
    printf("VideoEditorTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("VideoEditorTest: all passed\n");
  return 0;
}
