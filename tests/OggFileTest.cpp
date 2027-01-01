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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "Video/OggFile.hpp"

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override { ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

static std::vector<uint8_t> read_data(const char* name) {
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

int main() {
  const std::vector<uint8_t> file = read_data("ogv_theora.ogv");
  CHECK(file.size() > 100);
  if (file.empty()) return 1;
  TestAllocator a;
  {
    media::MemoryByteSource source(ConstByteView(file.data(), file.size()));
    media::OggFile ogg(a);
    CHECK(ogg.open(source));
    CHECK(ogg.video_codec() == hardware::VideoCodec::Theora);
    CHECK(ogg.width() == 64 && ogg.height() == 48);
    CHECK(ogg.video_sample_count() == 13);
    CHECK(ogg.duration_us() == 800000);
    CHECK(ogg.video_config().size() > 100);
    // The configuration is three length-prefixed header packets.
    uint64_t at = 0;
    for (int h = 0; h < 3; ++h) {
      CHECK(at + 4 <= ogg.video_config().size());
      if (at + 4 > ogg.video_config().size()) break;
      const uint8_t* p = ogg.video_config().data() + at;
      const uint32_t n = p[0] | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24);
      CHECK(n > 0 && at + 4 + n <= ogg.video_config().size());
      at += 4 + n;
    }
    CHECK(at == ogg.video_config().size());
    bool key = false, inter = false;
    uint64_t total = 0;
    for (uint32_t i = 0; i < ogg.video_sample_count(); ++i) {
      ByteBuffer packet(a);
      CHECK(ogg.read_video_sample(source, i, &packet));
      CHECK(packet.size() > 0);
      CHECK(ogg.video_sample(i).size == packet.size());
      CHECK(ogg.video_sample(i).keyframe == ((packet.view()[0] & 0x40) == 0));
      key = key || ogg.video_sample(i).keyframe;
      inter = inter || !ogg.video_sample(i).keyframe;
      total += packet.size();
    }
    CHECK(key && inter && total > 1000);
    // Truncated files: headers alone give a clean refusal, and a cut after them never reads out of bounds.
    for (uint64_t cut = 0; cut < file.size(); cut += file.size() / 31 + 1) {
      media::MemoryByteSource part(ConstByteView(file.data(), cut));
      media::OggFile o(a);
      if (o.open(part)) {
        for (uint32_t i = 0; i < o.video_sample_count(); ++i) {
          ByteBuffer packet(a);
          if (o.read_video_sample(part, i, &packet)) CHECK(packet.size() == o.video_sample(i).size);
        }
      }
    }
    // Bit flips in the headers and the page framing never crash or read beyond the input.
    for (uint64_t bit = 0; bit < file.size(); bit += 37) {
      std::vector<uint8_t> damaged = file;
      damaged[bit] ^= 0x80;
      media::MemoryByteSource part(ConstByteView(damaged.data(), damaged.size()));
      media::OggFile o(a);
      if (o.open(part)) {
        CHECK(o.video_sample_count() <= 13);
        for (uint32_t i = 0; i < o.video_sample_count() && i < 4; ++i) {
          ByteBuffer packet(a);
          (void)o.read_video_sample(part, i, &packet);
        }
      }
    }
  }
  // Sound-only Ogg is not a Theora video file.
  const std::vector<uint8_t> sound = read_data("mono.ogg");
  if (!sound.empty()) {
    TestAllocator b;
    {
      media::MemoryByteSource source(ConstByteView(sound.data(), sound.size()));
      media::OggFile ogg(b);
      CHECK(!ogg.open(source));
    }
    CHECK(b.live == 0);
  }
  CHECK(a.live == 0);
  if (g_failed) { printf("%d check(s) failed\n", g_failed); return 1; }
  printf("ogg file tests passed\n");
  return 0;
}
