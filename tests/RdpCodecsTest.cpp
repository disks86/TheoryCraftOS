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

// RDP bitmap codecs: reference encoders written here from the specifications (interleaved RLE, MS-RDPBCGR 2.2.9.1.1.3.1.2.4 and 3.1.9;
// planar, MS-RDPEGDI 2.2.2.5.1 and 3.1.9) produce streams the decoders must turn back into the pictures, order by order and option by
// option; truncated and bit-flipped streams must fail cleanly (the sanitizers check that nothing is read or written out of bounds).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "Network/RemoteDesktop/Rdp/RdpCodecs.hpp"

using namespace network::remote::rdp;
using Bytes = std::vector<uint8_t>;
using Pixels = std::vector<uint32_t>;

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override { if (!size) return nullptr; ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

static uint32_t g_seed = 0x1234567;
static uint32_t rnd() { g_seed = g_seed * 1664525u + 1013904223u; return g_seed >> 8; }

static ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }
static ArrayView<uint32_t> out_view(Pixels& p) { return ArrayView<uint32_t>(p.data(), p.size()); }

static uint32_t palette[256];
static void make_palette() { for (uint32_t i = 0; i < 256; ++i) palette[i] = 0xFF000000u | (i * 0x010203u & 0xFFFFFF) | (i << 16); }

// A native pixel value as 0xFFRRGGBB, written out from the formats' definitions.
static uint32_t argb(uint32_t v, uint32_t bpp) {
  auto x5 = [](uint32_t c) { return (c << 3) | (c >> 2); };
  auto x6 = [](uint32_t c) { return (c << 2) | (c >> 4); };
  switch (bpp) {
    case 8: return palette[v & 0xFF];
    case 15: return 0xFF000000u | x5((v >> 10) & 31) << 16 | x5((v >> 5) & 31) << 8 | x5(v & 31);
    case 16: return 0xFF000000u | x5((v >> 11) & 31) << 16 | x6((v >> 5) & 63) << 8 | x5(v & 31);
    default: return 0xFF000000u | (v & 0xFFFFFF);
  }
}
static uint32_t mask_of(uint32_t bpp) { return bpp == 8 ? 0xFF : bpp == 15 ? 0x7FFF : bpp == 16 ? 0xFFFF : 0xFFFFFF; }
static uint32_t bytes_of(uint32_t bpp) { return (bpp + 7) / 8; }

// Pictures (native values, top-down) of several kinds: noise, flat areas with text-like strokes (what the fg/bg orders are for), a
// dither, gradients.
static Pixels picture(uint32_t w, uint32_t h, uint32_t bpp, int kind) {
  Pixels p(size_t(w) * h);
  const uint32_t m = mask_of(bpp), bg = rnd() & m, fg = rnd() & m;
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      uint32_t v;
      switch (kind) {
        case 0: v = rnd() & m; break;
        case 1: v = ((x * 7 + y * 3) % 11 < 3) ? fg : bg; break;
        case 2: v = ((x + y) & 1) ? fg : bg; break;
        case 3: v = ((x * 5 + y * 9) * 0x10101u) & m; break;
        case 4: v = (rnd() % 13 == 0) ? (rnd() & m) : (x < w / 2 ? 0 : m); break;   // black and white halves with specks
        default: v = (y % 4 == 0) ? (x & 1 ? fg : bg) : (rnd() % 7 == 0 ? fg : bg); break;
      }
      p[size_t(y) * w + x] = v;
    }
  return p;
}

// --- interleaved RLE reference encoder ---

struct RleEncoder {
  uint32_t w, n, bpp, bytes;
  Pixels px;       // bottom-up, native, as the stream carries them
  Bytes out;
  uint32_t fg;
  bool insert = false;   // the decoder's "a background run just ended" state
  bool first_line = true;
  int form_bias;         // 0: shortest forms; 1: prefer the extended byte; 2: prefer MEGA_MEGA

  RleEncoder(const Pixels& top_down, uint32_t width, uint32_t height, uint32_t depth, int bias) : w(width), n(width * height), bpp(depth), bytes(bytes_of(depth)), form_bias(bias) {
    px.resize(n);
    for (uint32_t y = 0; y < height; ++y)
      for (uint32_t x = 0; x < w; ++x) px[size_t(y) * w + x] = top_down[size_t(height - 1 - y) * w + x];
    fg = mask_of(bpp);
  }
  uint32_t above(uint32_t p) const { return first_line ? 0 : px[p - w]; }
  void pixel(uint32_t v) { for (uint32_t i = 0; i < bytes; ++i) out.push_back(uint8_t(v >> (8 * i))); }
  void le16(uint32_t v) { out.push_back(uint8_t(v)); out.push_back(uint8_t(v >> 8)); }

  // Header and length for a regular (3-bit code) order: short form 1..31, extended byte 32..287, or MEGA_MEGA.
  void regular(uint32_t code, uint32_t mega, uint32_t length) {
    const bool want_mega = form_bias == 2 || length > 287;
    if (!want_mega && length < 32 && !(form_bias == 1 && length == 0)) out.push_back(uint8_t(code << 5 | length));
    else if (!want_mega && length >= 32) { out.push_back(uint8_t(code << 5)); out.push_back(uint8_t(length - 32)); }
    else { out.push_back(uint8_t(mega)); le16(length); }
  }
  void lite(uint32_t code, uint32_t mega, uint32_t length) {   // short 1..15, extended 16..271
    const bool want_mega = form_bias == 2 || length > 271;
    if (!want_mega && length < 16) out.push_back(uint8_t(code << 4 | length));
    else if (!want_mega) { out.push_back(uint8_t(code << 4)); out.push_back(uint8_t(length - 16)); }
    else { out.push_back(uint8_t(mega)); le16(length); }
  }
  // Foreground/background image lengths: multiples of 8 in the short form, 1..256 in the extended one.
  void fgbg_header(bool set, uint32_t length) {
    const uint32_t short_max = set ? 15 : 31, shift = set ? 4 : 5, code = set ? 0xD : 0x2;
    const bool want_mega = form_bias == 2 || length > 256;
    if (!want_mega && length % 8 == 0 && length / 8 <= short_max && form_bias == 0) out.push_back(uint8_t(code << shift | length / 8));
    else if (!want_mega) { out.push_back(uint8_t(code << shift)); out.push_back(uint8_t(length - 1)); }
    else { out.push_back(set ? 0xF7 : 0xF2); le16(length); }
  }

  void encode() {
    uint32_t p = 0;
    while (p < n) {
      pos_ = p;
      if (first_line && p >= w) { first_line = false; insert = false; }
      const uint32_t limit = first_line ? w : n;   // (an order never crosses out of the first line)
      auto count = [&](auto pred) { uint32_t k = 0; while (p + k < limit && k < 600 && pred(p + k)) ++k; return k; };
      // Background run (with the foreground pixel the decoder inserts after another background run).
      uint32_t bg;
      if (insert) bg = px[p] == (above(p) ^ fg) ? 1 + [&] { uint32_t k = 0; while (p + 1 + k < limit && k < 600 && px[p + 1 + k] == above(p + 1 + k)) ++k; return k; }() : 0;
      else bg = count([&](uint32_t q) { return px[q] == above(q); });
      const uint32_t fgr = count([&](uint32_t q) { return px[q] == (above(q) ^ fg); });
      const uint32_t new_fg = px[p] ^ above(p);
      const uint32_t set_fgr = count([&](uint32_t q) { return px[q] == (above(q) ^ new_fg); });
      const uint32_t color = count([&](uint32_t q) { return px[q] == px[p]; });
      uint32_t dither = 0;
      if (p + 1 < limit && px[p] != px[p + 1])
        while (p + 2 * dither + 1 < limit && dither < 300 && px[p + 2 * dither] == px[p] && px[p + 2 * dither + 1] == px[p + 1]) ++dither;
      const uint32_t fgbg = count([&](uint32_t q) { return px[q] == above(q) || px[q] == (above(q) ^ fg); });
      const uint32_t set_fgbg = count([&](uint32_t q) { return px[q] == above(q) || px[q] == (above(q) ^ new_fg); });
      const bool was_insert = insert;
      insert = false;
      if (bg >= 1 && bg >= color && bg >= fgr) {
        regular(0, 0xF0, bg);
        insert = true;
        p += bg;
      } else if (dither >= 3 && dither * 2 > color && dither * 2 > fgbg) {
        lite(0xE, 0xF8, dither);
        pixel(px[p]);
        pixel(px[p + 1]);
        p += dither * 2;
      } else if (fgbg >= 9 && fgbg > color + 4 && fgbg > fgr + 4) {
        fgbg_image(false, fgbg);
        p += fgbg;
      } else if (set_fgbg >= 9 && new_fg != fg && set_fgbg > color + 4 && set_fgbg > set_fgr + 4) {
        fg = new_fg;
        fgbg_image(true, set_fgbg);
        p += set_fgbg;
      } else if (fgr >= 2 && fgr >= color) {
        regular(1, 0xF1, fgr);
        p += fgr;
      } else if (set_fgr >= 2 && set_fgr >= color && new_fg != fg) {
        fg = new_fg;
        lite(0xC, 0xF6, set_fgr);
        pixel(fg);
        p += set_fgr;
      } else if (color >= 2) {
        regular(3, 0xF3, color);
        pixel(px[p]);
        p += color;
      } else if (px[p] == mask_of(bpp) && !was_insert) {
        out.push_back(0xFD);
        ++p;
      } else if (px[p] == 0 && !was_insert) {
        out.push_back(0xFE);
        ++p;
      } else {   // a colour image up to the next pixel that a run would take better
        uint32_t k = 1;
        while (p + k < limit && k < 400 && !(p + k + 1 < limit && px[p + k] == px[p + k + 1]) && px[p + k] != above(p + k)) ++k;
        regular(4, 0xF4, k);
        for (uint32_t i = 0; i < k; ++i) pixel(px[p + i]);
        p += k;
      }
    }
  }
  void fgbg_image(bool set, uint32_t length) {
    // Masks; a whole 8-pixel image whose mask is 0x03 or 0x05 may take the special one-byte orders.
    Bytes masks;
    for (uint32_t i = 0; i < length; i += 8) {
      uint8_t m = 0;
      for (uint32_t b = 0; b < 8 && i + b < length; ++b) m |= uint8_t((px[pos_ + i + b] != above(pos_ + i + b)) << b);
      masks.push_back(m);
    }
    if (!set && length == 8 && (masks[0] == 0x03 || masks[0] == 0x05)) { out.push_back(masks[0] == 0x03 ? 0xF9 : 0xFA); return; }
    fgbg_header(set, length);
    if (set) pixel(fg);
    out.insert(out.end(), masks.begin(), masks.end());
  }
  uint32_t pos_ = 0;
};

static Bytes rle_encode(const Pixels& top_down, uint32_t w, uint32_t h, uint32_t bpp, int bias);

static void test_interleaved_roundtrip() {
  TestAllocator a;
  const uint32_t sizes[][2] = {{1, 1}, {3, 5}, {64, 64}, {65, 17}, {300, 3}, {7, 1}};
  for (uint32_t bpp : {8u, 15u, 16u, 24u})
    for (auto& s : sizes)
      for (int kind = 0; kind < 6; ++kind)
        for (int bias = 0; bias < 3; ++bias) {
          const Pixels pic = picture(s[0], s[1], bpp, kind);
          const Bytes stream = rle_encode(pic, s[0], s[1], bpp, bias);
          Pixels got(pic.size(), 0xDEADBEEF);
          const bool ok = decode_interleaved(view(stream), s[0], s[1], bpp, palette, out_view(got), a);
          CHECK(ok);
          bool same = ok;
          for (size_t i = 0; i < pic.size() && same; ++i) same = got[i] == argb(pic[i], bpp);
          CHECK(same);
          if (!same) printf("  bpp %u %ux%u kind %d bias %d\n", bpp, s[0], s[1], kind, bias);
        }
  CHECK(a.live == 0);
}

// Each order on its own, written by hand, with the picture it stands for (2 bytes a pixel, 16 bpp; width 4).
static void test_interleaved_orders() {
  TestAllocator a;
  struct Case { const char* name; uint32_t w, h; Bytes stream; Pixels expect_bottom_up; };
  const uint32_t W = 0xFFFF;
  std::vector<Case> cases = {
      {"bg run first line", 4, 1, {0x04}, {0, 0, 0, 0}},
      {"bg run ext", 40, 1, {0x00, 8}, Pixels(40, 0)},
      {"mega bg", 4, 1, {0xF0, 4, 0}, {0, 0, 0, 0}},
      {"fg run (white)", 4, 1, {0x24}, {W, W, W, W}},
      {"fg run ext", 33, 1, {0x20, 1}, Pixels(33, W)},
      {"mega fg", 3, 1, {0xF1, 3, 0}, {W, W, W}},
      {"color run", 4, 1, {0x64, 0x34, 0x12}, {0x1234, 0x1234, 0x1234, 0x1234}},
      {"color run ext", 32, 1, {0x60, 0, 0x34, 0x12}, Pixels(32, 0x1234)},
      {"mega color run", 2, 1, {0xF3, 2, 0, 0x01, 0x80}, {0x8001, 0x8001}},
      {"color image", 2, 1, {0x82, 1, 0, 2, 0}, {1, 2}},
      {"mega color image", 2, 1, {0xF4, 2, 0, 1, 0, 2, 0}, {1, 2}},
      {"white black", 2, 1, {0xFD, 0xFE}, {W, 0}},
      {"set fg run", 3, 1, {0xC3, 0x22, 0x11}, {0x1122, 0x1122, 0x1122}},
      {"set fg run ext", 16, 1, {0xC0, 0, 0x22, 0x11}, Pixels(16, 0x1122)},
      {"mega set fg run", 2, 1, {0xF6, 2, 0, 0x22, 0x11}, {0x1122, 0x1122}},
      {"dithered", 4, 1, {0xE2, 1, 0, 2, 0}, {1, 2, 1, 2}},
      {"dithered ext", 32, 1, {0xE0, 0, 1, 0, 2, 0}, [] { Pixels p; for (int i = 0; i < 16; ++i) { p.push_back(1); p.push_back(2); } return p; }()},
      {"mega dithered", 4, 1, {0xF8, 2, 0, 1, 0, 2, 0}, {1, 2, 1, 2}},
      {"fgbg image", 8, 1, {0x41, 0xA5}, {W, 0, W, 0, 0, W, 0, W}},
      {"fgbg image ext", 3, 1, {0x40, 2, 0x05}, {W, 0, W}},
      {"mega fgbg", 3, 1, {0xF2, 3, 0, 0x06}, {0, W, W}},
      {"set fgbg", 8, 1, {0xD1, 0x02, 0x00, 0x81}, {2, 0, 0, 0, 0, 0, 0, 2}},
      {"set fgbg ext", 2, 1, {0xD0, 1, 0x02, 0x00, 0x02}, {0, 2}},
      {"mega set fgbg", 2, 1, {0xF7, 2, 0, 0x02, 0x00, 0x01}, {2, 0}},
      {"special 1", 8, 1, {0xF9}, {W, W, 0, 0, 0, 0, 0, 0}},
      {"special 2", 8, 1, {0xFA}, {W, 0, W, 0, 0, 0, 0, 0}},
      // Second line: background is the pixel above, foreground XORs it; a background run straight after another starts with a foreground
      // pixel.
      {"bg run second line", 2, 2, {0x82, 5, 0, 6, 0, 0x02}, {5, 6, 5, 6}},
      {"fg second line", 2, 2, {0x82, 5, 0, 6, 0, 0xC2, 0x0F, 0x00}, {5, 6, 5 ^ 0xF, 6 ^ 0xF}},
      {"inserted fg", 3, 2, {0x83, 1, 0, 2, 0, 3, 0, 0x01, 0x02}, {1, 2, 3, 1, 2 ^ W, 3}},
      {"fgbg second line", 4, 2, {0x84, 1, 0, 2, 0, 3, 0, 4, 0, 0x40, 3, 0x09}, {1, 2, 3, 4, 1 ^ W, 2, 3, 4 ^ W}},
      {"no insert across first line", 2, 2, {0x02, 0x02}, {0, 0, 0, 0}},
  };
  for (Case& c : cases) {
    Pixels got(size_t(c.w) * c.h);
    const bool ok = decode_interleaved(view(c.stream), c.w, c.h, 16, nullptr, out_view(got), a);
    bool same = ok;
    for (uint32_t y = 0; y < c.h && same; ++y)
      for (uint32_t x = 0; x < c.w && same; ++x) same = got[size_t(c.h - 1 - y) * c.w + x] == argb(c.expect_bottom_up[size_t(y) * c.w + x], 16);
    CHECK(same);
    if (!same) printf("  order case: %s\n", c.name);
  }
  // Too much data for the picture, an unknown order, and the wrong sizes fail.
  Pixels got(4);
  CHECK(!decode_interleaved(view(Bytes{0x05}), 4, 1, 16, nullptr, out_view(got), a));
  CHECK(!decode_interleaved(view(Bytes{0xF5}), 4, 1, 16, nullptr, out_view(got), a));
  CHECK(!decode_interleaved(view(Bytes{0x03}), 4, 1, 16, nullptr, out_view(got), a));   // (three pixels of four)
  CHECK(!decode_interleaved(view(Bytes{0x04}), 4, 1, 8, nullptr, out_view(got), a));    // 8 bpp needs a palette
  CHECK(!decode_interleaved(view(Bytes{0x04}), 5, 1, 16, nullptr, out_view(got), a));   // output too small
  CHECK(!decode_interleaved(view(Bytes{0x04}), 4, 1, 32, nullptr, out_view(got), a));   // no 32 bpp interleaved
  CHECK(a.live == 0);
}

static void test_interleaved_damage() {
  TestAllocator a;
  for (uint32_t bpp : {8u, 15u, 16u, 24u}) {
    const Pixels pic = picture(65, 17, bpp, 5);
    const Bytes stream = rle_encode(pic, 65, 17, bpp, int(bpp % 3));
    Pixels got(pic.size());
    for (size_t cut = 0; cut < stream.size(); ++cut) CHECK(!decode_interleaved(ConstByteView(stream.data(), cut), 65, 17, bpp, palette, out_view(got), a));
    for (int round = 0; round < 2000; ++round) {
      Bytes d = stream;
      for (int k = 0; k <= round % 3; ++k) d[rnd() % d.size()] ^= uint8_t(1u << (rnd() & 7));
      (void)decode_interleaved(view(d), 65, 17, bpp, palette, out_view(got), a);
    }
  }
  CHECK(a.live == 0);
}

// --- planar reference encoder ---

static void rle_plane(Bytes& out, const Bytes& plane, uint32_t w, uint32_t h) {
  std::vector<uint8_t> enc(w);
  for (uint32_t y = 0; y < h; ++y) {
    for (uint32_t x = 0; x < w; ++x) {
      if (y == 0) { enc[x] = plane[x]; continue; }
      const int8_t d = int8_t(uint8_t(plane[size_t(y) * w + x] - plane[size_t(y - 1) * w + x]));
      enc[x] = d >= 0 ? uint8_t(d << 1) : uint8_t(((-int(d) - 1) << 1) | 1);
    }
    uint32_t x = 0;
    uint8_t last = 0;   // what a run repeats: the last value written in the line (0 at its start)
    while (x < w) {
      uint32_t run = 0;
      while (x + run < w && enc[x + run] == last) ++run;
      if (run >= 16) {
        const uint32_t take = run > 47 ? 47 : run;
        out.push_back(take >= 32 ? uint8_t((take - 32) << 4 | 2) : uint8_t((take - 16) << 4 | 1));
        x += take;
        continue;
      }
      if (run >= 3) { out.push_back(uint8_t(run)); x += run; continue; }
      // Raw bytes until a run of three or more of the last one follows (at most 15), then that run (at most 15).
      uint32_t raw = 0;
      while (x + raw < w && raw < 15) {
        ++raw;
        uint32_t k = 0;
        while (x + raw + k < w && enc[x + raw + k] == enc[x + raw - 1]) ++k;
        if (k >= 3) break;
      }
      last = enc[x + raw - 1];
      uint32_t follow = 0;
      while (x + raw + follow < w && follow < 15 && enc[x + raw + follow] == last) ++follow;
      if (follow < 3) follow = 0;
      out.push_back(uint8_t(raw << 4 | follow));
      for (uint32_t i = 0; i < raw; ++i) out.push_back(enc[x + i]);
      x += raw + follow;
    }
  }
}

// Encodes an 0xAARRGGBB top-down picture. cll 0: RGB; 1..7: YCoCg with that colour loss (and chroma subsampling with cs).
static Bytes planar_encode(const Pixels& pic, uint32_t w, uint32_t h, bool rle, bool alpha, uint32_t cll, bool cs) {
  const uint32_t cw = cs ? (w + 1) / 2 : w, ch = cs ? (h + 1) / 2 : h;
  Bytes A(size_t(w) * h), P1(size_t(w) * h), P2(size_t(cw) * ch), P3(size_t(cw) * ch);
  std::vector<int> co_full(size_t(w) * h), cg_full(size_t(w) * h);
  for (uint32_t py = 0; py < h; ++py)
    for (uint32_t x = 0; x < w; ++x) {
      const uint32_t v = pic[size_t(h - 1 - py) * w + x];   // plane line 0 is the bottom line
      const int r = (v >> 16) & 255, g = (v >> 8) & 255, b = v & 255;
      const size_t i = size_t(py) * w + x;
      A[i] = uint8_t(v >> 24);
      if (cll == 0) { P1[i] = uint8_t(r); co_full[i] = g; cg_full[i] = b; continue; }
      const int co = r - b, t = b + (co >> 1), cg = g - t, y = t + (cg >> 1);
      P1[i] = uint8_t(y);
      co_full[i] = co;
      cg_full[i] = cg;
    }
  for (uint32_t py = 0; py < ch; ++py)
    for (uint32_t x = 0; x < cw; ++x) {
      const size_t from = cs ? size_t(py * 2) * w + x * 2 : size_t(py) * w + x;
      const size_t to = size_t(py) * cw + x;
      if (cll == 0) { P2[to] = uint8_t(co_full[from]); P3[to] = uint8_t(cg_full[from]); continue; }
      P2[to] = uint8_t(co_full[from] >> cll);
      P3[to] = uint8_t(cg_full[from] >> cll);
    }
  Bytes out = {uint8_t(cll | (cs ? 0x08 : 0) | (rle ? 0x10 : 0) | (alpha ? 0 : 0x20))};
  auto plane = [&](const Bytes& p, uint32_t pw, uint32_t ph) {
    if (rle) rle_plane(out, p, pw, ph);
    else out.insert(out.end(), p.begin(), p.end());
  };
  if (alpha) plane(A, w, h);
  plane(P1, w, h);
  plane(P2, cw, ch);
  plane(P3, cw, ch);
  if (!rle) out.push_back(0);
  return out;
}

static Pixels argb_picture(uint32_t w, uint32_t h, int kind, bool block_chroma) {
  Pixels p(size_t(w) * h);
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      const uint32_t bx = block_chroma ? x / 2 : x, by = block_chroma ? y / 2 : y;
      uint32_t v;
      switch (kind) {
        case 0: v = rnd(); break;
        case 1: v = 0x80000000u | ((bx * 4) & 255) << 16 | ((by * 4) & 255) << 8 | ((bx + by) & 255); break;
        case 2: v = ((x / 5 + y / 3) & 1) ? 0xFF2040E0u : 0x40F0F010u; break;
        default: v = (rnd() % 9 == 0) ? rnd() : 0xFF808080u; break;
      }
      p[size_t(y) * w + x] = v;
    }
  if (block_chroma)   // the same colour in each 2x2 block of the planes (whose rows run bottom-up), so subsampling loses nothing
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w; ++x) p[size_t(y) * w + x] = p[size_t(h - 1 - ((h - 1 - y) & ~1u)) * w + (x & ~1u)];
  return p;
}

static void test_planar() {
  TestAllocator a;
  const uint32_t sizes[][2] = {{1, 1}, {3, 5}, {64, 64}, {65, 17}};
  for (auto& s : sizes)
    for (int kind = 0; kind < 4; ++kind)
      for (bool rle : {false, true})
        for (bool alpha : {false, true})
          for (uint32_t cll = 0; cll <= 7; ++cll)
            for (bool cs : {false, true}) {
              if (cs && cll == 0) continue;
              const uint32_t w = s[0], h = s[1];
              const Pixels pic = argb_picture(w, h, kind, cs);
              const Bytes stream = planar_encode(pic, w, h, rle, alpha, cll, cs);
              Pixels got(pic.size());
              const bool ok = decode_planar(view(stream), w, h, out_view(got), a);
              CHECK(ok);
              // Lossless without colour loss; with it, each channel within the error the dropped bits allow (two halved differences of
              // 2^cll each, plus the rounding of the halving).
              const int tolerance = cll == 0 ? 0 : (1 << cll) + 2;
              bool close = ok;
              for (size_t i = 0; i < pic.size() && close; ++i) {
                const uint32_t want = pic[i], have = got[i];
                close = (have >> 24) == (alpha ? want >> 24 : 255u);
                for (int sh = 0; sh < 24 && close; sh += 8) close = abs(int((want >> sh) & 255) - int((have >> sh) & 255)) <= tolerance;
              }
              CHECK(close);
              if (!close) printf("  planar %ux%u kind %d rle %d alpha %d cll %u cs %d\n", w, h, kind, rle, alpha, cll, cs);
              if (w == 65 && kind == 0) {   // truncation everywhere, and bit flips
                for (size_t cut = 0; cut + (rle ? 0 : 1) < stream.size(); ++cut)
                  CHECK(!decode_planar(ConstByteView(stream.data(), cut), w, h, out_view(got), a));
                for (int round = 0; round < 300; ++round) {
                  Bytes d = stream;
                  d[rnd() % d.size()] ^= uint8_t(1u << (rnd() & 7));
                  (void)decode_planar(view(d), w, h, out_view(got), a);
                }
              }
            }
  // A run straight off the start of a line repeats 0 (first line) or no change (the others); a run longer than the line is refused.
  Pixels got(4);
  // RLE, no alpha, RGB, 4x1: R plane run of 4 zeros (control 0x04), G raw 4 bytes, B one raw then a run of 3.
  const Bytes s1 = {0x30, 0x04, 0x40, 1, 2, 3, 4, 0x13, 9};
  CHECK(decode_planar(view(s1), 4, 1, out_view(got), a));
  CHECK(got[0] == 0xFF000109u && got[1] == 0xFF000209u && got[2] == 0xFF000309u && got[3] == 0xFF000409u);
  CHECK(!decode_planar(view(Bytes{0x30, 0x05, 0x04, 0x04}), 4, 1, out_view(got), a));
  CHECK(!decode_planar(view(Bytes{0x48}), 4, 1, out_view(got), a));   // reserved bit
  CHECK(!decode_planar(view(Bytes{0x38}), 4, 1, out_view(got), a));   // subsampling without colour loss
  CHECK(a.live == 0);
}

// --- uncompressed ---

static void test_uncompressed() {
  for (uint32_t bpp : {8u, 15u, 16u, 24u, 32u})
    for (auto s : {std::pair<uint32_t, uint32_t>{1, 1}, {3, 5}, {65, 17}}) {
      const uint32_t w = s.first, h = s.second, bytes = bytes_of(bpp), stride = (w * bytes + 3) & ~3u;
      Pixels pic = picture(w, h, bpp == 32 ? 24 : bpp, 0);
      Bytes data(size_t(stride) * h, 0xCC);
      for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x)
          for (uint32_t i = 0; i < bytes; ++i) data[size_t(h - 1 - y) * stride + x * bytes + i] = i < 3 ? uint8_t(pic[size_t(y) * w + x] >> (8 * i)) : 0x00;
      Pixels got(pic.size());
      CHECK(decode_uncompressed(view(data), w, h, bpp, palette, out_view(got)));
      bool same = true;
      for (size_t i = 0; i < pic.size() && same; ++i) same = got[i] == argb(pic[i], bpp == 32 ? 24 : bpp);
      CHECK(same);
      CHECK(!decode_uncompressed(ConstByteView(data.data(), data.size() - 1), w, h, bpp, palette, out_view(got)));
    }
  Pixels got(1);
  CHECK(!decode_uncompressed(view(Bytes{0, 0, 0, 0}), 1, 1, 8, nullptr, out_view(got)));
  CHECK(!decode_uncompressed(view(Bytes{0, 0, 0, 0}), 1, 1, 12, nullptr, out_view(got)));
}

// --- pointers ---

static void test_pointers() {
  // 1 bpp, 3x2, top-down: AND 0 XOR 0 black, AND 0 XOR 1 white, AND 1 XOR 0 transparent, AND 1 XOR 1 inverted (black, outlined white).
  {
    const Bytes xor_mask = {0b01010000, 0, 0b10000000, 0};   // rows padded to 2 bytes
    const Bytes and_mask = {0b00110000, 0, 0b10000000, 0};
    // row 0: x0 and0 xor0 black, x1 and0 xor1 white, x2 and1 xor0 transparent; row 1: x0 and1 xor1 inverted, x1, x2 and0 xor0 black
    Pixels got(6);
    CHECK(decode_pointer(1, 3, 2, view(xor_mask), view(and_mask), nullptr, out_view(got)));
    CHECK(got[0] == 0xFF000000u && got[1] == 0xFFFFFFFFu);
    CHECK(got[2] == 0x00000000u);   // transparent: not next to the inverted pixel at (0,1)
    CHECK(got[3] == 0xFF000000u);   // inverted: black
    CHECK(got[4] == 0xFF000000u && got[5] == 0xFF000000u);
  }
  {   // the white outline round an inverting pixel: 3x3, everything transparent but the middle
    const Bytes xor_mask = {0, 0, 0b01000000, 0, 0, 0};
    const Bytes and_mask = {0xE0, 0, 0xE0, 0, 0xE0, 0};
    Pixels got(9);
    CHECK(decode_pointer(1, 3, 3, view(xor_mask), view(and_mask), nullptr, out_view(got)));
    for (int i = 0; i < 9; ++i) CHECK(got[i] == (i == 4 ? 0xFF000000u : 0xFFFFFFFFu));
  }
  // Colour depths: bottom-up XOR mask; AND set over black is transparent.
  for (uint32_t bpp : {4u, 8u, 15u, 16u, 24u, 32u}) {
    const uint32_t w = 5, h = 3;
    const uint32_t xor_stride = ((w * bpp + 7) / 8 + 1) & ~1u, and_stride = 2;
    Bytes xm(size_t(xor_stride) * h), am(size_t(and_stride) * h);
    Pixels expect(size_t(w) * h);
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w; ++x) {
        const uint32_t row = h - 1 - y;   // the mask's row for picture row y
        const bool transparent = (x + y) % 4 == 0;
        uint32_t value = transparent ? 0 : (1 + x + y * 5);
        uint32_t color;
        switch (bpp) {
          case 4: xm[row * xor_stride + x / 2] |= uint8_t((x & 1) ? value & 15 : (value & 15) << 4); color = palette[value & 15]; break;
          case 8: xm[row * xor_stride + x] = uint8_t(value); color = palette[value]; break;
          case 15: case 16: value *= 0x0421; xm[row * xor_stride + x * 2] = uint8_t(value); xm[row * xor_stride + x * 2 + 1] = uint8_t(value >> 8); color = argb(value, bpp); break;
          default:
            value *= 0x0A0B0C;
            for (uint32_t i = 0; i < 3; ++i) xm[row * xor_stride + x * (bpp / 8) + i] = uint8_t(value >> (8 * i));
            color = 0xFF000000u | (value & 0xFFFFFF);
        }
        if (transparent) {
          am[row * and_stride + x / 8] |= uint8_t(0x80 >> (x % 8));
          color = 0;
        }
        expect[size_t(y) * w + x] = color;
      }
    // (palette entry 0 must be black for "transparent" to hold at 4 and 8 bpp)
    const uint32_t saved = palette[0];
    palette[0] = 0xFF000000u;
    for (uint32_t y = 0; y < h; ++y) for (uint32_t x = 0; x < w; ++x) if ((x + y) % 4) expect[size_t(y) * w + x] = expect[size_t(y) * w + x] | 0xFF000000u;
    Pixels got(expect.size());
    CHECK(decode_pointer(bpp, w, h, view(xm), view(am), palette, out_view(got)));
    bool same = true;
    for (size_t i = 0; i < got.size() && same; ++i) same = got[i] == expect[i];
    CHECK(same);
    if (!same) printf("  pointer bpp %u\n", bpp);
    CHECK(!decode_pointer(bpp, w, h, ConstByteView(xm.data(), xm.size() - 1), view(am), palette, out_view(got)));
    CHECK(!decode_pointer(bpp, w, h, view(xm), ConstByteView(am.data(), am.size() - 1), palette, out_view(got)));
    palette[0] = saved;
  }
  {   // 32 bpp with alpha: the alpha channel is the picture's
    const Bytes xm = {0x10, 0x20, 0x30, 0x80, 0x01, 0x02, 0x03, 0x00};
    const Bytes am = {0x40, 0};
    Pixels got(2);
    CHECK(decode_pointer(32, 2, 1, view(xm), view(am), nullptr, out_view(got)));
    CHECK(got[0] == 0x80302010u && got[1] == 0u);
  }
  {   // a colour pointer pixel that inverts the screen
    const Bytes xm = {0xFF, 0xFF, 0xFF, 0, 0, 0, 0, 0};
    const Bytes am = {0x80, 0};
    Pixels got(2);
    CHECK(decode_pointer(24, 2, 1, view(xm), view(am), nullptr, out_view(got)));
    CHECK(got[0] == 0xFF000000u && got[1] == 0xFF000000u);   // (the second pixel is opaque black: AND clear, XOR black)
  }
  Pixels got(4);
  CHECK(!decode_pointer(8, 2, 2, view(Bytes(8)), {}, nullptr, out_view(got)));   // no palette
  CHECK(!decode_pointer(2, 2, 2, view(Bytes(8)), {}, palette, out_view(got)));   // no 2 bpp pointers
  CHECK(!decode_pointer(1, 0, 2, view(Bytes(8)), {}, nullptr, out_view(got)));
}

static Bytes rle_encode(const Pixels& top_down, uint32_t w, uint32_t h, uint32_t bpp, int bias) {
  RleEncoder e(top_down, w, h, bpp, bias);
  e.encode();
  return e.out;
}

int main() {
  make_palette();
  test_uncompressed();
  test_interleaved_orders();
  test_interleaved_roundtrip();
  test_interleaved_damage();
  test_planar();
  test_pointers();
  if (g_failed) {
    printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  printf("rdp codec tests passed\n");
  return 0;
}
