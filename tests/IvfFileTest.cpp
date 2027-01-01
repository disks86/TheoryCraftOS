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

// Host tests for the IVF reader: the VP8, VP9 and AV1 streams in tests/data (the keyframes and times are those
// ffprobe reports), packet reads, truncated files, damaged headers and bit flips.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "Video/IvfFile.hpp"

using namespace media;

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override {
    void* p = malloc(size ? size : 1);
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
#define CHECK(...)                                  \
  do {                                              \
    if (!(__VA_ARGS__)) {                           \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); \
      ++g_failed;                                   \
    }                                               \
  } while (0)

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

static uint32_t le32(const std::vector<uint8_t>& d, size_t at) { return uint32_t{d[at]} | (uint32_t{d[at + 1]} << 8) | (uint32_t{d[at + 2]} << 16) | (uint32_t{d[at + 3]} << 24); }
static uint64_t le64(const std::vector<uint8_t>& d, size_t at) { return uint64_t{le32(d, at)} | (uint64_t{le32(d, at + 4)} << 32); }

static bool opens(TestAllocator& a, ConstByteView data, IvfFile* out) {
  MemoryByteSource source(data);
  return out->open(source);
}

static void test_fixture(const char* name, hardware::VideoCodec codec, uint32_t width, uint32_t height, uint32_t frames, const std::vector<uint32_t>& keys, int64_t last_pts_us,
                         int64_t duration_us) {
  TestAllocator a;
  {
    const std::vector<uint8_t> file = read_file(name);
    CHECK(!file.empty());
    if (file.empty()) return;
    IvfFile ivf(a);
    MemoryByteSource source(ConstByteView(file.data(), file.size()));
    CHECK(ivf.open(source));
    CHECK(ivf.video_codec() == codec && ivf.width() == width && ivf.height() == height);
    CHECK(ivf.video_sample_count() == frames && ivf.video_config().empty() && !ivf.has_audio() && ivf.audio() == nullptr);
    CHECK(ivf.video_sample(frames - 1).pts_us == last_pts_us);
    CHECK(ivf.duration_us() == duration_us);
    for (uint32_t i = 0; i < frames; ++i) {
      bool want_key = false;
      for (uint32_t k : keys) want_key = want_key || k == i;
      CHECK(ivf.video_sample(i).keyframe == want_key);
      CHECK(ivf.video_sample(i).pts_us == ivf.video_sample(i).dts_us);
    }
    // Sample bytes are exactly the packet in the file.
    size_t at = 32;
    for (uint32_t i = 0; i < frames; ++i) {
      const uint32_t size = le32(file, at);
      const uint64_t pts = le64(file, at + 4);
      const ContainerSample& s = ivf.video_sample(i);
      CHECK(s.offset == at + 12 && s.size == size);
      (void)pts;
      if (i == 0 || i == frames / 2 || i == frames - 1) {
        ByteBuffer out(a);
        CHECK(out.put8(0xAA) && out.put8(0xBB));  // read_video_sample appends
        CHECK(ivf.read_video_sample(source, i, &out));
        CHECK(out.size() == 2 + size);
        CHECK(out.view()[0] == 0xAA && out.view()[1] == 0xBB);
        CHECK(memcmp(out.view().data() + 2, file.data() + at + 12, size) == 0);
      }
      at += 12 + size;
    }
    // Out-of-range and a zero-sized sample request leave the buffer alone.
    ByteBuffer out(a);
    CHECK(out.put8(0x55));
    CHECK(!ivf.read_video_sample(source, frames, &out));
    CHECK(out.size() == 1 && out.view()[0] == 0x55);
  }
  CHECK(a.live == 0);
}

static void test_truncation_and_headers() {
  TestAllocator a;
  const std::vector<uint8_t> whole = read_file("vp8_intra.ivf");
  CHECK(!whole.empty());
  if (whole.empty()) return;
  {
    // Header only and a cut inside the first frame: no complete frame, refused.
    IvfFile ivf(a);
    CHECK(!opens(a, ConstByteView(whole.data(), 32), &ivf));
    CHECK(!opens(a, ConstByteView(whole.data(), 32 + 12 + le32(whole, 32) - 1), &ivf));
    CHECK(!opens(a, ConstByteView(whole.data(), 20), &ivf));
  }
  const size_t first_end = 32 + 12 + le32(whole, 32);
  {
    // Cut inside the second frame header: the first frame is whole.
    IvfFile ivf(a);
    CHECK(opens(a, ConstByteView(whole.data(), first_end + 5), &ivf));
    CHECK(ivf.video_sample_count() == 1 && ivf.video_sample(0).keyframe && ivf.duration_us() > 0);
  }
  {
    // Cut inside the second frame payload: still one frame.
    IvfFile ivf(a);
    CHECK(opens(a, ConstByteView(whole.data(), first_end + 12 + 10), &ivf));
    CHECK(ivf.video_sample_count() == 1);
  }
  {
    // Trailing garbage after all frames does not lose them.
    std::vector<uint8_t> extra(whole);
    extra.insert(extra.end(), 40, 0);
    IvfFile ivf(a);
    CHECK(opens(a, ConstByteView(extra.data(), extra.size()), &ivf));
    CHECK(ivf.video_sample_count() == 4);
  }
  {
    // Damaged headers are refused.
    IvfFile ivf(a);
    auto bad = [&](size_t at, uint8_t value) {
      std::vector<uint8_t> copy(whole);
      copy[at] = value;
      return opens(a, ConstByteView(copy.data(), copy.size()), &ivf);
    };
    CHECK(!bad(0, 'X'));
    CHECK(!bad(4, 2));   // version
    CHECK(!bad(6, 16));  // header size too small
    CHECK(!bad(8, 'Z')); // fourcc
    CHECK(!bad(12, 0));  // width low byte
    CHECK(!bad(14, 0));  // height low byte
    {
      std::vector<uint8_t> copy(whole);
      memset(copy.data() + 16, 0, 4);
      CHECK(!opens(a, ConstByteView(copy.data(), copy.size()), &ivf));  // timebase denominator 0
    }
    CHECK(!bad(20, 0));  // timebase numerator 0
    // The frame count in the header is a hint: 0 is fine while whole frames are there.
    std::vector<uint8_t> zero_count(whole);
    memset(zero_count.data() + 24, 0, 4);
    CHECK(opens(a, ConstByteView(zero_count.data(), zero_count.size()), &ivf) && ivf.video_sample_count() == 4);
  }
  {
    // A file larger than its header size: extra header bytes are skipped.
    std::vector<uint8_t> padded;
    padded.insert(padded.end(), whole.begin(), whole.begin() + 32);
    padded.insert(padded.end(), 8, 0xEE);
    padded.insert(padded.end(), whole.begin() + 32, whole.end());
    padded[6] = 40;
    padded[7] = 0;
    IvfFile ivf(a);
    CHECK(opens(a, ConstByteView(padded.data(), padded.size()), &ivf) && ivf.video_sample_count() == 4);
  }
  CHECK(a.live == 0);
}

static void test_bit_flips() {
  TestAllocator a;
  const std::vector<uint8_t> whole = read_file("vp8_intra.ivf");
  CHECK(!whole.empty());
  if (whole.empty()) return;
  for (size_t i = 0; i < whole.size(); i += (i < 64 ? 1 : 13)) {
    std::vector<uint8_t> damaged(whole);
    damaged[i] ^= 0x80;
    IvfFile ivf(a);
    MemoryByteSource source(ConstByteView(damaged.data(), damaged.size()));
    if (ivf.open(source)) {
      const uint32_t n = ivf.video_sample_count();
      CHECK(n <= 4);
      for (uint32_t k = 0; k < n; ++k) {
        ByteBuffer out(a);
        CHECK(ivf.read_video_sample(source, k, &out));
        CHECK(out.size() == ivf.video_sample(k).size);
      }
    }
  }
  CHECK(a.live == 0);
}

int main() {
  test_fixture("vp8_keys.ivf", hardware::VideoCodec::Vp8, 64, 48, 12, {0, 4, 8}, 733000, 800000);
  test_fixture("vp8_intra.ivf", hardware::VideoCodec::Vp8, 64, 48, 4, {0, 1, 2, 3}, 200000, 267000);
  test_fixture("vp9_inter.ivf", hardware::VideoCodec::Vp9, 95, 63, 14, {0}, 1300000, 1400000);
  test_fixture("vp9_intra.ivf", hardware::VideoCodec::Vp9, 64, 48, 3, {0, 1, 2}, 200000, 300000);
  test_fixture("av1_inter.ivf", hardware::VideoCodec::Av1, 95, 63, 14, {0}, 1300000, 1400000);
  test_fixture("av1_intra.ivf", hardware::VideoCodec::Av1, 64, 48, 3, {0, 1, 2}, 200000, 300000);
  test_fixture("av1_sb128.ivf", hardware::VideoCodec::Av1, 200, 136, 4, {0}, 300000, 400000);
  test_truncation_and_headers();
  test_bit_flips();
  if (g_failed) {
    printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  printf("IVF reader tests passed\n");
  return 0;
}
