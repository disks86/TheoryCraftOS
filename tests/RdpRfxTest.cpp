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

// RemoteFX (Rdp/RdpRfx.hpp) and NSCodec (Rdp/RdpNsc.hpp) against the reference encoders of tests/RdpRfxReference.hpp:
//  - RLGR1 and RLGR3 round trips of coefficient sets (sparse, dense, large values, runs), exact;
//  - the inverse transform after the forward one, and whole tiles through colour conversion, quantization and back, within a tolerance;
//  - message streams (image mode, video mode with the header once, several rectangles that clip the tiles, a picture not a multiple of
//    64), checked pixel by pixel, the pixels outside the region left as they were;
//  - NSCodec's run-length coding exactly, and pictures with each colour loss level, with and without chroma subsampling;
//  - every stream cut short and with bits flipped: an error or some picture, never a read or write out of bounds (ASan, UBSan).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "RdpRfxReference.hpp"
#include "Network/RemoteDesktop/Rdp/RdpNsc.hpp"
#include "Network/RemoteDesktop/Rdp/RdpRfx.hpp"

using namespace network::remote::rdp;
using rfxref::Bytes;

namespace {

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override {
    if (!size) return nullptr;
    ++live;
    return malloc(size);
  }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (!size) return nullptr;
    ++live;
    return aligned_alloc(alignment < 16 ? 16 : alignment, (size + alignment - 1) / alignment * alignment);
  }
  void deallocate(void* p) override {
    if (p) {
      --live;
      free(p);
    }
  }
};

int g_failed = 0;
#define CHECK(...)                                            \
  do {                                                        \
    if (!(__VA_ARGS__)) {                                     \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); \
      ++g_failed;                                             \
    }                                                         \
  } while (0)

uint64_t g_rng = 0x2545F4914F6CDD1Dull;
uint32_t rnd() {
  g_rng ^= g_rng << 13, g_rng ^= g_rng >> 7, g_rng ^= g_rng << 17;
  return uint32_t(g_rng >> 11);
}

ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }

int channel_difference(uint32_t a, uint32_t b) {
  int worst = 0;
  for (int s = 0; s < 24; s += 8) {
    const int d = abs(int((a >> s) & 0xFF) - int((b >> s) & 0xFF));
    worst = d > worst ? d : worst;
  }
  return worst;
}

// A picture with smooth gradients, edges and some noise: like a desktop.
std::vector<uint32_t> make_picture(uint32_t width, uint32_t height, uint32_t seed) {
  std::vector<uint32_t> v(size_t(width) * height);
  for (uint32_t y = 0; y < height; ++y)
    for (uint32_t x = 0; x < width; ++x) {
      uint32_t r = (x * 255) / (width ? width : 1), g = (y * 255) / (height ? height : 1), b = ((x + y + seed) * 3) & 0xFF;
      if (((x / 24) + (y / 24) + seed) % 5 == 0) r = 240, g = 240, b = 240;   // (flat window-like areas)
      v[size_t(y) * width + x] = 0xFF000000u | r << 16 | g << 8 | b;
    }
  return v;
}

void test_rlgr() {
  for (int mode = 0; mode < 2; ++mode)
    for (int trial = 0; trial < 60; ++trial) {
      std::vector<int16_t> c(4096, 0);
      const uint32_t density = trial % 6;   // 0: all zero ... 5: dense
      for (auto& v : c) {
        if (density == 0 || rnd() % 6 >= density) continue;
        const uint32_t kind = rnd() % 10;
        v = int16_t(kind < 7 ? int(rnd() % 7) - 3 : (kind < 9 ? int(rnd() % 400) - 200 : int(rnd() % 60000) - 30000));
      }
      if (trial == 7) c[4095] = 5;            // (a value at the very end)
      if (trial == 8) c[0] = -32768 + 1;      // (the largest magnitudes)
      const Bytes coded = rfxref::rlgr_encode(mode == 1, c);
      int16_t out[4096];
      const bool ok = rfx::rlgr_decode(mode ? rfx::Entropy::Rlgr3 : rfx::Entropy::Rlgr1, view(coded), ArrayView<int16_t>(out));
      CHECK(ok);
      CHECK(memcmp(out, c.data(), sizeof out) == 0);
      if (memcmp(out, c.data(), sizeof out) != 0) {
        for (int i = 0; i < 4096; ++i)
          if (out[i] != c[i]) {
            printf("  mode %d trial %d: first difference at %d: %d, wanted %d\n", mode, trial, i, out[i], c[i]);
            break;
          }
      }
    }
}

void test_transform() {
  int worst = 0;
  for (int trial = 0; trial < 20; ++trial) {
    int16_t c[4096], original[4096], temp[4096];
    for (int i = 0; i < 4096; ++i) {
      const int x = i % 64, y = i / 64;
      c[i] = int16_t(trial % 2 ? int(rnd() % 4000) - 2000 : (x * 40 + y * 20 - 2000 + int(rnd() % 30)));
    }
    memcpy(original, c, sizeof c);
    rfxref::dwt_2d(c);
    rfx::idwt_2d(ArrayView<int16_t>(c), ArrayView<int16_t>(temp));
    for (int i = 0; i < 4096; ++i) worst = abs(c[i] - original[i]) > worst ? abs(c[i] - original[i]) : worst;
  }
  printf("  transform: largest difference %d\n", worst);
  CHECK(worst <= 12);   // (noise of +-2000: the lifting's rounding at three levels)
}

void test_tile() {
  TestAllocator a;
  for (int mode = 0; mode < 2; ++mode) {
    const std::vector<uint32_t> picture = make_picture(64, 64, uint32_t(mode * 7));
    Bytes parts[3];
    rfxref::Quant q;
    rfxref::encode_tile(picture.data(), 64, mode == 1, q, parts);
    rfx::Quant dq;
    CHECK(rfx::parse_quant(view(q.bytes()), &dq));
    CHECK(dq.ll3 == 6 && dq.hh1 == 9 && dq.lh2 == 7 && dq.hh2 == 8);
    rfx::TileBuffers* b = static_cast<rfx::TileBuffers*>(a.allocate_aligned(sizeof(rfx::TileBuffers), alignof(rfx::TileBuffers)));
    uint32_t out[4096];
    CHECK(rfx::decode_tile(mode ? rfx::Entropy::Rlgr3 : rfx::Entropy::Rlgr1, view(parts[0]), view(parts[1]), view(parts[2]), dq, dq, dq, *b,
                           ArrayView<uint32_t>(out)));
    int worst = 0;
    double total = 0;
    for (int i = 0; i < 4096; ++i) {
      const int d = channel_difference(out[i], picture[i]);
      worst = d > worst ? d : worst;
      total += d;
      CHECK((out[i] >> 24) == 0xFF);
    }
    printf("  tile (RLGR%d): %zu + %zu + %zu bytes, largest difference %d, mean %.2f\n", mode ? 3 : 1, parts[0].size(), parts[1].size(), parts[2].size(),
           worst, total / 4096);
    CHECK(worst <= 40 && total / 4096 < 4);
    a.deallocate(b);
  }
  // A quantization value of 0 is not valid.
  rfx::Quant q;
  const uint8_t bad[5] = {0x60, 0x66, 0x66, 0x66, 0x66};
  CHECK(!rfx::parse_quant(ConstByteView(bad, 5), &q));
}

struct Picture {
  std::vector<uint32_t> pixels;
  uint32_t width, height;
  RfxDecoder::Target target() { return RfxDecoder::Target{ArrayView<uint32_t>(pixels.data(), pixels.size()), width, height}; }
};

void test_messages() {
  TestAllocator a;
  {
    RfxDecoder d(a);
    for (int mode = 0; mode < 2; ++mode) {
      // 150 x 100 at (20, 10) of a 200 x 140 picture; two rectangles of it.
      const uint16_t w = 150, h = 100;
      const std::vector<uint32_t> source = make_picture(w, h, 3);
      const std::vector<rfxref::Rect> rects = {{0, 0, 70, 50}, {80, 30, 70, 70}};
      const Bytes stream = rfxref::encode_picture(source, w, h, rects, mode == 1, true);
      Picture p{std::vector<uint32_t>(200 * 140, 0x12345678), 200, 140};
      RfxDecoder::Target t = p.target();
      RfxDecoder::Rect drawn;
      CHECK(d.decode(view(stream), t, 20, 10, RfxDecoder::Rect{20, 10, 20 + w, 10 + h}, &drawn) == RfxDecoder::Status::Ok);
      CHECK(drawn.left == 20 && drawn.top == 10 && drawn.right == 20 + 150 && drawn.bottom == 10 + 100);
      int worst = 0, outside_changed = 0;
      for (uint32_t y = 0; y < 140; ++y)
        for (uint32_t x = 0; x < 200; ++x) {
          const int sx = int(x) - 20, sy = int(y) - 10;
          bool inside = false;
          for (const auto& r : rects) inside |= sx >= r.x && sx < r.x + r.w && sy >= r.y && sy < r.y + r.h;
          const uint32_t got = p.pixels[y * 200 + x];
          if (!inside) outside_changed += got != 0x12345678;
          else {
            const int dd = channel_difference(got, source[size_t(sy) * w + size_t(sx)]);
            worst = dd > worst ? dd : worst;
          }
        }
      printf("  message stream (RLGR%d): %zu bytes, largest difference %d\n", mode ? 3 : 1, stream.size(), worst);
      CHECK(outside_changed == 0);
      CHECK(worst <= 40);
      // Video mode: a frame alone, the header kept from before; clipped by the command's rectangle and the picture's edge.
      const Bytes frame = rfxref::encode_picture(source, w, h, {{0, 0, 150, 100}}, mode == 1, false, 1);
      Picture q{std::vector<uint32_t>(100 * 60, 0), 100, 60};
      RfxDecoder::Target qt = q.target();
      CHECK(d.decode(view(frame), qt, 10, 5, RfxDecoder::Rect{10, 5, 160, 30}, &drawn) == RfxDecoder::Status::Ok);
      CHECK(drawn.left == 10 && drawn.top == 5 && drawn.right == 100 && drawn.bottom == 30);
      CHECK(q.pixels[29 * 100 + 50] != 0 && q.pixels[30 * 100 + 50] == 0 && q.pixels[4 * 100 + 50] == 0 && q.pixels[10 * 100 + 9] == 0);
    }
    // After reset() a frame without the header is refused.
    d.reset();
    const Bytes frame = rfxref::encode_picture(make_picture(64, 64, 1), 64, 64, {{0, 0, 64, 64}}, false, false);
    Picture p{std::vector<uint32_t>(64 * 64), 64, 64};
    RfxDecoder::Target t = p.target();
    RfxDecoder::Rect drawn;
    CHECK(d.decode(view(frame), t, 0, 0, RfxDecoder::Rect{0, 0, 64, 64}, &drawn) == RfxDecoder::Status::Corrupt);
  }
  CHECK(a.live == 0);
}

void test_rfx_damage() {
  TestAllocator a;
  const std::vector<uint32_t> source = make_picture(130, 70, 9);
  const Bytes stream = rfxref::encode_picture(source, 130, 70, {{0, 0, 130, 70}}, true, true);
  int refused = 0;
  {
    RfxDecoder d(a);
    Picture p{std::vector<uint32_t>(140 * 80), 140, 80};
    for (int trial = 0; trial < 600; ++trial) {
      Bytes damaged = stream;
      if (trial < 200) damaged.resize(damaged.size() * size_t(trial) / 200);
      else
        for (int f = 0; f < 1 + trial % 4; ++f) damaged[rnd() % damaged.size()] ^= uint8_t(1u << (rnd() % 8));
      d.reset();
      RfxDecoder::Target t = p.target();
      RfxDecoder::Rect drawn;
      refused += d.decode(view(damaged), t, int32_t(rnd() % 20) - 10, int32_t(rnd() % 20) - 10, RfxDecoder::Rect{-5, -5, 200, 200}, &drawn) != RfxDecoder::Status::Ok;
    }
    // And RLGR alone on random bytes.
    for (int trial = 0; trial < 300; ++trial) {
      Bytes junk(rnd() % 600);
      for (auto& c : junk) c = uint8_t(rnd());
      int16_t out[4096];
      (void)rfx::rlgr_decode(trial % 2 ? rfx::Entropy::Rlgr3 : rfx::Entropy::Rlgr1, view(junk), ArrayView<int16_t>(out));
    }
  }
  printf("  RemoteFX damage: %d of 600 refused\n", refused);
  CHECK(refused > 200);
  CHECK(a.live == 0);
}

void test_nsc() {
  TestAllocator a;
  {
    // The run-length coding.
    for (int trial = 0; trial < 200; ++trial) {
      Bytes plane(5 + rnd() % 3000);
      uint8_t value = 0;
      for (size_t i = 0; i < plane.size(); ++i) {
        if (rnd() % (trial % 3 == 0 ? 2 : 40) == 0) value = uint8_t(rnd() % 4);
        plane[i] = value;
      }
      if (trial == 5) plane.assign(70000, 7);   // (a run longer than 256: the 32-bit length)
      const Bytes coded = rfxref::nsc_rle(plane);
      Bytes out(plane.size());
      CHECK(nsc_rle_decode(view(coded), ByteView(out.data(), out.size())));
      CHECK(out == plane);
      if (coded.size() > 4) {   // cut short
        Bytes cut(coded.begin(), coded.end() - 1);
        CHECK(!nsc_rle_decode(view(cut), ByteView(out.data(), out.size())));
      }
    }
    // Pictures.
    List<uint8_t> scratch(a);
    for (uint32_t loss = 1; loss <= 7; ++loss)
      for (int sub = 0; sub < 2; ++sub) {
        const uint32_t w = 37 + loss * 3, h = 21 + loss;
        const std::vector<uint32_t> source = make_picture(w, h, loss);
        const Bytes stream = rfxref::nsc_encode(source, w, h, uint8_t(loss), sub == 1, loss % 2 == 1, loss != 3);
        std::vector<uint32_t> out(size_t(w) * h);
        CHECK(nsc_decode(view(stream), w, h, scratch, ArrayView<uint32_t>(out.data(), out.size())) == NscStatus::Ok);
        int worst = 0;
        for (size_t i = 0; i < out.size(); ++i) worst = channel_difference(out[i], source[i]) > worst ? channel_difference(out[i], source[i]) : worst;
        const int limit = (sub ? 60 : 4) + (1 << loss);
        if (worst > limit) printf("  NSCodec loss %u subsampling %d: largest difference %d\n", loss, sub, worst);
        CHECK(worst <= limit);
        // Damage.
        for (int trial = 0; trial < 60; ++trial) {
          Bytes damaged = stream;
          if (trial < 20) damaged.resize(damaged.size() * size_t(trial) / 20);
          else damaged[rnd() % damaged.size()] ^= uint8_t(1u << (rnd() % 8));
          (void)nsc_decode(view(damaged), w, h, scratch, ArrayView<uint32_t>(out.data(), out.size()));
        }
      }
    // Lossless at level 1 without subsampling for grey pictures (Co = Cg = 0).
    std::vector<uint32_t> grey(16 * 4);
    for (size_t i = 0; i < grey.size(); ++i) grey[i] = 0xFF000000u | uint32_t(i * 4) * 0x010101u;
    const Bytes stream = rfxref::nsc_encode(grey, 16, 4, 1, false);
    std::vector<uint32_t> out(grey.size());
    CHECK(nsc_decode(view(stream), 16, 4, scratch, ArrayView<uint32_t>(out.data(), out.size())) == NscStatus::Ok);
    CHECK(out == grey);
    // A loss level of 0 or 8 is not valid.
    Bytes bad = stream;
    bad[16] = 0;
    CHECK(nsc_decode(view(bad), 16, 4, scratch, ArrayView<uint32_t>(out.data(), out.size())) == NscStatus::Corrupt);
    bad[16] = 8;
    CHECK(nsc_decode(view(bad), 16, 4, scratch, ArrayView<uint32_t>(out.data(), out.size())) == NscStatus::Corrupt);
  }
  CHECK(a.live == 0);
}

}  // namespace

int main() {
  printf("RLGR\n");
  test_rlgr();
  printf("transform\n");
  test_transform();
  printf("tiles\n");
  test_tile();
  printf("message streams\n");
  test_messages();
  printf("damage\n");
  test_rfx_damage();
  printf("NSCodec\n");
  test_nsc();
  if (g_failed) {
    printf("RdpRfxTest: %d checks FAILED\n", g_failed);
    return 1;
  }
  printf("RdpRfxTest: all passed\n");
  return 0;
}
