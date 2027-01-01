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

// Host-side tests of the MPEG transport/program stream and raw MPEG/H.264 video readers
// (tests/data/mpegstream_* made with host ffmpeg), including truncated and bit-flipped files.
#include <stdio.h>
#include <stdlib.h>
#include <vector>
#include "Video/MpegStreamFile.hpp"

using namespace media;

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override { ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct File {
  std::vector<uint8_t> bytes;
  bool ok_ = false;
  explicit File(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    if (n < 0) { fclose(f); return; }
    bytes.resize(static_cast<size_t>(n));
    fseek(f, 0, SEEK_SET);
    ok_ = fread(bytes.data(), 1, bytes.size(), f) == bytes.size();
    fclose(f);
  }
  bool ok() const { return ok_ && !bytes.empty(); }
  ConstByteView view() const { return ConstByteView(bytes.data(), bytes.size()); }
};

struct Opened {
  bool ok = false;
  hardware::VideoCodec codec = hardware::VideoCodec::Mpeg2;
  uint32_t width = 0, height = 0, samples = 0, audio_samples = 0;
  int64_t duration = 0;
  bool audio = false;
  ContainerAudioCodec audio_codec = ContainerAudioCodec::Unknown;
  uint32_t rate = 0;
  uint8_t channels = 0;
  int64_t first_pts[16] = {};
  bool keyframes[16] = {};
  uint64_t sample_sizes[16] = {};
  std::vector<uint8_t> joined;
};

static Opened inspect(const std::vector<uint8_t>& bytes, bool join) {
  Opened o;
  TestAllocator a;
  MemoryByteSource source(ConstByteView(bytes.data(), bytes.size()));
  MpegStreamFile file(a);
  o.ok = file.open(source);
  if (!o.ok) return o;
  o.codec = file.video_codec();
  o.width = file.width();
  o.height = file.height();
  o.samples = file.video_sample_count();
  o.duration = file.duration_us();
  o.audio_samples = 0;
  if (const ContainerAudioTrack* track = file.audio()) {
    o.audio = file.has_audio();
    o.audio_codec = track->codec;
    o.rate = track->sample_rate;
    o.channels = track->channels;
    o.audio_samples = static_cast<uint32_t>(track->samples.count());
  }
  for (uint32_t i = 0; i < o.samples && i < 16; ++i) {
    const ContainerSample& s = file.video_sample(i);
    o.first_pts[i] = s.pts_us;
    o.keyframes[i] = s.keyframe;
    o.sample_sizes[i] = s.size;
  }
  if (join) {
    ByteBuffer out(a);
    for (uint32_t i = 0; i < o.samples; ++i) {
      ByteBuffer packet(a);
      CHECK(file.read_video_sample(source, i, &packet));
      CHECK(packet.size() == file.video_sample(i).size);
      CHECK(out.append(packet.view()));
    }
    o.joined.assign(out.view().data(), out.view().data() + out.view().size());
  }
  if (const ContainerAudioTrack* track = file.audio()) {
    for (uint32_t i = 0; i < o.audio_samples; ++i) {
      ByteBuffer packet(a);
      CHECK(file.read_audio_sample(source, i, &packet));
      CHECK(packet.size() == track->samples[i].size && packet.size() > 0);
      const ConstByteView v = packet.view();
      if (track->codec == ContainerAudioCodec::MpegAudio) CHECK(v.size() >= 2 && v[0] == 0xFF && (v[1] & 0xE0) == 0xE0);
      if (track->codec == ContainerAudioCodec::Aac) CHECK(v.size() >= 7 && v[0] == 0xFF && (v[1] & 0xF6) == 0xF0);
    }
  }
  return o;
}

// The MPEG-2 video timestamps in decoding order for 10 fps with two B pictures (five pictures).
static const int64_t kMpeg2Order[5] = {0, 300000, 100000, 200000, 400000};

static void test_files() {
  {
    const File f("tests/data/mpegstream_mpeg2.ts");
    CHECK(f.ok());
    const Opened o = inspect(f.bytes, false);
    CHECK(o.ok && o.codec == hardware::VideoCodec::Mpeg2 && o.width == 64 && o.height == 48 && o.samples == 5);
    CHECK(o.audio && o.audio_codec == ContainerAudioCodec::MpegAudio && o.rate == 48000 && o.channels == 1 && o.audio_samples > 0);
    for (uint32_t i = 0; i < o.samples && i < 5; ++i) CHECK(o.first_pts[i] == kMpeg2Order[i]);
    CHECK(o.keyframes[0]);
  }
  {
    const File f("tests/data/mpegstream_mpeg2.mpg");
    CHECK(f.ok());
    const Opened o = inspect(f.bytes, false);
    CHECK(o.ok && o.codec == hardware::VideoCodec::Mpeg2 && o.width == 64 && o.height == 48 && o.samples == 5);
    CHECK(o.audio && o.audio_codec == ContainerAudioCodec::MpegAudio && o.rate == 48000 && o.channels == 1 && o.audio_samples > 0);
    for (uint32_t i = 0; i < o.samples && i < 5; ++i) CHECK(o.first_pts[i] == kMpeg2Order[i]);
    CHECK(o.keyframes[0]);
  }
  {
    const File f("tests/data/mpegstream_mpeg2.m2v");
    CHECK(f.ok());
    const Opened o = inspect(f.bytes, true);
    CHECK(o.ok && o.codec == hardware::VideoCodec::Mpeg2 && o.width == 64 && o.height == 48 && o.samples == 5);
    CHECK(!o.audio);
    for (uint32_t i = 0; i < o.samples && i < 5; ++i) CHECK(o.first_pts[i] == kMpeg2Order[i]);
    CHECK(o.joined == f.bytes);   // the packets are the whole elementary stream
  }
  {
    const File f("tests/data/mpegstream_mpeg1.mpg");
    CHECK(f.ok());
    const Opened o = inspect(f.bytes, false);
    CHECK(o.ok && o.codec == hardware::VideoCodec::Mpeg2 && o.width == 64 && o.height == 48 && o.samples > 0);
  }
  {
    const File f("tests/data/mpegstream_h264.ts");
    CHECK(f.ok());
    const Opened o = inspect(f.bytes, false);
    CHECK(o.ok && o.codec == hardware::VideoCodec::H264 && o.width == 64 && o.height == 48 && o.samples == 5);
    CHECK(o.audio && o.audio_codec == ContainerAudioCodec::Aac && o.rate == 44100 && o.channels == 1 && o.audio_samples > 0);
    for (uint32_t i = 0; i < o.samples && i < 5; ++i) CHECK(o.first_pts[i] == static_cast<int64_t>(i) * 100000);
    CHECK(o.keyframes[0]);
  }
  {
    const File f("tests/data/mpegstream_h264.h264");
    CHECK(f.ok());
    const Opened o = inspect(f.bytes, true);
    CHECK(o.ok && o.codec == hardware::VideoCodec::H264 && o.width == 64 && o.height == 48 && o.samples == 5);
    CHECK(!o.audio);
    for (uint32_t i = 0; i < o.samples && i < 5; ++i) CHECK(o.first_pts[i] == static_cast<int64_t>(i) * 100000);
    CHECK(o.joined == f.bytes);
  }
}

static void test_damaged() {
  const char* names[] = {"tests/data/mpegstream_mpeg2.ts", "tests/data/mpegstream_mpeg2.mpg", "tests/data/mpegstream_mpeg2.m2v",
                         "tests/data/mpegstream_h264.ts", "tests/data/mpegstream_h264.h264"};
  for (const char* name : names) {
    const File f(name);
    CHECK(f.ok());
    // Truncations at many places: open may fail or return the frames that are whole; reading must never fail a bound.
    for (size_t cut = 0; cut < f.bytes.size(); cut += (f.bytes.size() / 41) + 1) {
      std::vector<uint8_t> part(f.bytes.begin(), f.bytes.begin() + static_cast<long>(cut));
      inspect(part, false);
    }
    // Bit flips at deterministic positions.
    for (int k = 0; k < 48; ++k) {
      std::vector<uint8_t> bad = f.bytes;
      const size_t at = (static_cast<size_t>(k) * 2654435761ull) % bad.size();
      bad[at] ^= static_cast<uint8_t>(0x5A + k);
      inspect(bad, false);
    }
  }
  {
    std::vector<uint8_t> junk(64, 0);
    CHECK(!inspect(junk, false).ok);
    TestAllocator a;
    std::vector<uint8_t> nothing;
    MemoryByteSource empty;
    MpegStreamFile file(a);
    CHECK(!file.open(empty));
  }
}

int main() {
  test_files();
  test_damaged();
  if (g_failed) {
    printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  printf("mpeg stream tests passed\n");
  return 0;
}
