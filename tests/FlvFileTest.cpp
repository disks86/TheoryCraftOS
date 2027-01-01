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

// Host tests for the FLV container reader (tests/data/flv_h264_aac.flv and flv_h264_mp3.flv, made with ffmpeg).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "Video/FlvFile.hpp"

using namespace media;

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override {
    if (size == 0) size = 1;
    void* p = malloc(size);
    if (p) ++live;
    return p;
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
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

static std::vector<uint8_t> read_file(const char* name) {
  char path[256];
  snprintf(path, sizeof path, "tests/data/%s", name);
  std::vector<uint8_t> bytes;
  FILE* f = fopen(path, "rb");
  if (!f) return bytes;
  uint8_t chunk[4096];
  size_t n;
  while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) bytes.insert(bytes.end(), chunk, chunk + n);
  fclose(f);
  return bytes;
}

static uint32_t be32(const uint8_t* p) { return (uint32_t{p[0]} << 24) | (uint32_t{p[1]} << 16) | (uint32_t{p[2]} << 8) | p[3]; }

static void test_h264_aac() {
  const std::vector<uint8_t> file = read_file("flv_h264_aac.flv");
  CHECK(!file.empty());
  TestAllocator a;
  {
    MemoryByteSource source(ConstByteView(file.data(), file.size()));
    FlvFile flv(a);
    CHECK(flv.open(source));
    CHECK(flv.video_codec() == hardware::VideoCodec::H264);
    CHECK(flv.width() == 64 && flv.height() == 48);
    CHECK(flv.video_config().size() >= 7 && flv.video_config()[0] == 1);
    CHECK(flv.video_sample_count() == 5);
    CHECK(flv.duration_us() >= 540000 && flv.duration_us() <= 570000);
    const uint32_t sizes[] = {1569, 53, 65, 40, 26};
    const int64_t times[] = {46000, 146000, 246000, 346000, 446000};
    ByteBuffer packet(a);
    for (uint32_t i = 0; i < 5; ++i) {
      const ContainerSample& s = flv.video_sample(i);
      CHECK(s.size == sizes[i]);
      CHECK(s.pts_us == times[i] && s.dts_us == times[i]);
      CHECK(s.keyframe == (i == 0));
      CHECK(flv.read_video_sample(source, i, &packet) && packet.size() == sizes[i]);
      // Length-prefixed AVC NAL units: the first four bytes are the first NAL length.
      CHECK(packet.size() >= 5 && be32(packet.view().data()) + 4 <= packet.size());
      const uint8_t nal_type = packet.view()[4] & 0x1F;
      CHECK(nal_type >= 1 && nal_type <= 31);
      if (i > 0) CHECK(nal_type == 1);
    }
    CHECK(!flv.read_video_sample(source, 5, &packet));

    CHECK(flv.has_audio() && flv.audio());
    const ContainerAudioTrack* sound = flv.audio();
    CHECK(sound->codec == ContainerAudioCodec::Aac && sound->sample_rate == 22050 && sound->channels == 1);
    CHECK(sound->config.size() == 5 && sound->samples.count() == 12);
    CHECK(sound->samples[0].pts_us == 0 && sound->samples[0].size == 282);
    CHECK(sound->samples[1].pts_us == 46000 && sound->samples[1].size == 248);
    CHECK(flv.read_audio_sample(source, 0, &packet) && packet.size() == 282);
  }
  CHECK(a.live == 0);
}

static void test_h264_mp3() {
  const std::vector<uint8_t> file = read_file("flv_h264_mp3.flv");
  CHECK(!file.empty());
  TestAllocator a;
  {
    MemoryByteSource source(ConstByteView(file.data(), file.size()));
    FlvFile flv(a);
    CHECK(flv.open(source));
    CHECK(flv.video_codec() == hardware::VideoCodec::H264);
    CHECK(flv.width() == 64 && flv.height() == 48);
    CHECK(flv.video_sample_count() == 5);
    const uint32_t sizes[] = {1631, 56, 43, 27, 26};
    const int64_t pts[] = {200000, 500000, 300000, 400000, 600000};
    const int64_t dts[] = {0, 100000, 200000, 300000, 400000};
    ByteBuffer packet(a);
    for (uint32_t i = 0; i < 5; ++i) {
      const ContainerSample& s = flv.video_sample(i);
      CHECK(s.size == sizes[i]);
      CHECK(s.pts_us == pts[i] && s.dts_us == dts[i]);
      CHECK(s.keyframe == (i == 0));
      CHECK(flv.read_video_sample(source, i, &packet) && packet.size() == sizes[i]);
    }
    CHECK(flv.has_audio() && flv.audio());
    const ContainerAudioTrack* sound = flv.audio();
    CHECK(sound->codec == ContainerAudioCodec::MpegAudio && sound->sample_rate == 44100 && sound->channels == 1);
    CHECK(sound->samples.count() == 21);
    CHECK(sound->samples[0].pts_us == 175000 && sound->samples[0].size == 208);
    CHECK(sound->samples[1].pts_us == 201000 && sound->samples[1].size == 209);
    CHECK(flv.read_audio_sample(source, 0, &packet) && packet.size() == 208);
    CHECK((packet.view()[0] & 0xFF) == 0xFF);
  }
  CHECK(a.live == 0);
}

static void test_damaged() {
  const std::vector<uint8_t> file = read_file("flv_h264_aac.flv");
  CHECK(!file.empty());
  TestAllocator a;
  {
    // Truncated at every step up to the first few tags and at a spread through the file.
    for (size_t cut = 0; cut < file.size(); cut += (cut < 1200 ? 1 : 97)) {
      MemoryByteSource source(ConstByteView(file.data(), cut));
      FlvFile flv(a);
      if (flv.open(source)) {
        ByteBuffer packet(a);
        for (uint32_t i = 0; i < flv.video_sample_count(); ++i) CHECK(flv.read_video_sample(source, i, &packet));
        for (uint32_t i = 0; i < (flv.audio() ? flv.audio()->samples.count() : 0); ++i)
          if (flv.audio()) CHECK(flv.read_audio_sample(source, i, &packet));
        CHECK(flv.video_sample_count() <= 5);
      }
    }
    // Wrong header and random bit flips must not crash or read out of bounds.
    uint8_t junk[64] = {1, 2, 3};
    MemoryByteSource bad(ConstByteView(junk, sizeof junk));
    FlvFile none(a);
    CHECK(!none.open(bad));
    std::vector<uint8_t> copy(file);
    uint32_t seed = 12345;
    auto next = [&]() { seed = seed * 1103515245u + 12345u; return seed; };
    for (int round = 0; round < 300; ++round) {
      copy = file;
      const int flips = 1 + next() % 8;
      for (int k = 0; k < flips; ++k) {
        const size_t at = next() % copy.size();
        copy[at] ^= static_cast<uint8_t>(1u << (next() % 8));
      }
      MemoryByteSource source(ConstByteView(copy.data(), copy.size()));
      FlvFile flv(a);
      if (flv.open(source)) {
        ByteBuffer packet(a);
        for (uint32_t i = 0; i < flv.video_sample_count(); ++i) CHECK(flv.read_video_sample(source, i, &packet));
        if (flv.audio())
          for (uint32_t i = 0; i < flv.audio()->samples.count(); ++i) CHECK(flv.read_audio_sample(source, i, &packet));
      }
    }
  }
  CHECK(a.live == 0);
}

int main() {
  test_h264_aac();
  test_h264_mp3();
  test_damaged();
  if (g_failed) {
    printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  printf("flv reader tests passed\n");
  return 0;
}
