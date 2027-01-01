// Host test of the Theora decoder: fixtures made with ffmpeg (tests/data/theora_*.ogv) and the yuv420p pictures
// ffmpeg's reference decoder makes of them.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "Hardware/VideoCodec/Software/Theora.hpp"

using namespace hardware;

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override { ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

static std::vector<uint8_t> read_file(const char* name) {
  char path[256];
  snprintf(path, sizeof path, "tests/data/%s", name);
  FILE* f = fopen(path, "rb");
  if (!f) return {};
  std::vector<uint8_t> bytes;
  uint8_t chunk[4096];
  size_t n;
  while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) bytes.insert(bytes.end(), chunk, chunk + n);
  fclose(f);
  return bytes;
}

// Splits an Ogg file into the packets of its Theora stream (the serial whose first packet is 0x80 "theora").
static std::vector<std::vector<uint8_t>> theora_packets(const std::vector<uint8_t>& file) {
  std::vector<std::vector<uint8_t>> packets;
  std::vector<uint8_t> current;
  bool have_serial = false;
  uint32_t serial = 0;
  uint64_t at = 0;
  while (at + 27 <= file.size() && memcmp(&file[at], "OggS", 4) == 0) {
    const uint32_t page_serial = uint32_t(file[at + 14]) | (uint32_t(file[at + 15]) << 8) | (uint32_t(file[at + 16]) << 16) | (uint32_t(file[at + 17]) << 24);
    const uint8_t segments = file[at + 26];
    if (at + 27 + segments > file.size()) break;
    uint64_t body = at + 27 + segments;
    uint64_t total = 0;
    for (uint8_t i = 0; i < segments; ++i) total += file[at + 27 + i];
    if (body + total > file.size()) break;
    if (!have_serial && segments > 0) {
      const uint64_t first = file[at + 27];
      if (first >= 7 && body + 7 <= file.size() && file[body] == 0x80 && memcmp(&file[body + 1], "theora", 6) == 0) {
        serial = page_serial;
        have_serial = true;
      }
    }
    if (have_serial && page_serial == serial) {
      uint64_t pos = body;
      for (uint8_t i = 0; i < segments; ++i) {
        const uint8_t len = file[at + 27 + i];
        current.insert(current.end(), file.begin() + pos, file.begin() + pos + len);
        pos += len;
        if (len < 255) {
          packets.push_back(current);
          current.clear();
        }
      }
    }
    at = body + total;
  }
  return packets;
}

static int run_case(const char* name, int frames, bool compare_chroma) {
  TestAllocator a;
  const std::vector<uint8_t> file = read_file(name);
  CHECK(!file.empty());
  std::vector<std::vector<uint8_t>> packets = theora_packets(file);
  CHECK(packets.size() >= 3 + static_cast<size_t>(frames));
  if (packets.size() < 3 + static_cast<size_t>(frames)) return 1;
  std::vector<uint8_t> config;
  for (int i = 0; i < 3; ++i) {
    const uint32_t n = static_cast<uint32_t>(packets[i].size());
    config.push_back(static_cast<uint8_t>(n));
    config.push_back(static_cast<uint8_t>(n >> 8));
    config.push_back(static_cast<uint8_t>(n >> 16));
    config.push_back(static_cast<uint8_t>(n >> 24));
    config.insert(config.end(), packets[i].begin(), packets[i].end());
  }
  char ref_name[256];
  snprintf(ref_name, sizeof ref_name, "%s", name);
  char* dot = strrchr(ref_name, '.');
  if (dot) strcpy(dot, ".yuv");
  const std::vector<uint8_t> reference = read_file(ref_name);
  {
    TheoraDecoder decoder(a);
    CHECK(decoder.configure(ConstByteView(config.data(), config.size())));
    if (!decoder.configure(ConstByteView(config.data(), config.size()))) return 1;
    const uint32_t w = decoder.output_format().width, h = decoder.output_format().height;
    const uint32_t cw = (w + 1) / 2, ch = (h + 1) / 2;
    CHECK(reference.size() >= static_cast<size_t>(frames) * (w * h + 2 * cw * ch));
    int decoded = 0;
    for (size_t i = 3; i < packets.size() && decoded < frames; ++i) {
      const bool ok = decoder.decode(ConstByteView(packets[i].data(), packets[i].size()), int64_t{decoded} * 100000);
      CHECK(ok);
      if (!ok) continue;
      VideoFrame frame;
      if (!decoder.receive(&frame)) continue;  // duplicate frame
      CHECK(frame.format.width == w && frame.format.height == h && frame.format.pixel_format == PixelFormat::I420);
      const uint8_t* want = reference.data() + static_cast<size_t>(decoded) * (w * h + 2 * cw * ch);
      int worst_y = 0, worst_c = 0;
      for (uint32_t r = 0; r < h; ++r)
        for (uint32_t x = 0; x < w; ++x) {
          const int d = abs(int(frame.plane[0][r * frame.stride[0] + x]) - int(want[r * w + x]));
          if (d > worst_y) worst_y = d;
        }
      for (uint32_t p = 1; p < 3; ++p)
        for (uint32_t r = 0; r < ch; ++r)
          for (uint32_t x = 0; x < cw; ++x) {
            const uint8_t* src = p == 1 ? frame.plane[1] : frame.plane[2];
            const uint32_t stride = p == 1 ? frame.stride[1] : frame.stride[2];
            const int d = abs(int(src[r * stride + x]) - int(want[w * h + (p - 1) * cw * ch + r * cw + x]));
            if (d > worst_c) worst_c = d;
          }
      if (worst_y > 2) printf("  %s frame %d: luma difference %d\n", name, decoded, worst_y);
      CHECK(worst_y <= 2);
      if (compare_chroma) {
        if (worst_c > 2) printf("  %s frame %d: chroma difference %d\n", name, decoded, worst_c);
        CHECK(worst_c <= 2);
      } else {
        CHECK(worst_c <= 24);   // 4:2:2/4:4:4 downsampled here, not by libswscale
      }
      ++decoded;
    }
    CHECK(decoded == frames);
    // Seeking: reset and decode from a keyframe again.
    decoder.reset();
    CHECK(decoder.decode(ConstByteView(packets[3].data(), packets[3].size()), 0));
    VideoFrame again;
    CHECK(decoder.receive(&again));
    // Truncated and bit-flipped packets do not crash.
    for (size_t i = 3; i < packets.size() && i < 7; ++i) {
      for (size_t cut = 0; cut < packets[i].size(); cut += 17) {
        decoder.decode(ConstByteView(packets[i].data(), cut), 0);
        VideoFrame f;
        decoder.receive(&f);
      }
      std::vector<uint8_t> bad = packets[i];
      for (size_t k = 0; k < bad.size(); k += 13) bad[k] ^= 0x5A;
      decoder.reset();
      decoder.decode(ConstByteView(bad.data(), bad.size()), 0);
      VideoFrame f;
      decoder.receive(&f);
    }
  }
  CHECK(a.live == 0);
  return 0;
}

int main() {
  run_case("theora_420.ogv", 8, true);
  run_case("theora_422.ogv", 4, false);
  run_case("theora_444.ogv", 4, false);
  run_case("theora_crop.ogv", 2, true);
  if (g_failed) { printf("%d check(s) failed\n", g_failed); return 1; }
  printf("theora tests passed\n");
  return 0;
}
