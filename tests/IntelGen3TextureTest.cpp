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

// Gen3 textures (docs/Hardware/Intel/Gen3.md 11.8, 11.9, 11.13): the 915 and 945 layouts worked out by hand from the rules for one case
// of each kind, a sweep of every format, kind and size on both chip families proving that no two images overlap and none leaves the
// buffer, the map state and sampler state words with every conversion of 11.9, and the refusals.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Texture.hpp"

using namespace hardware;
using namespace hardware::intel_gen3;
using intel_mem::IntelMemCommandWriter;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Chip chip_of(uint16_t id) {
  Chip c;
  if (!identify(id, &c)) printf("no chip %04x\n", id);
  return c;
}

TextureDesc desc(TextureKind kind, TextureFormat format, uint32_t w, uint32_t h, uint32_t d, uint32_t levels) {
  TextureDesc t;
  t.kind = kind;
  t.format = format;
  t.width = w;
  t.height = h;
  t.depth = d;
  t.levels = levels;
  return t;
}

bool at(const TextureLayout& l, uint32_t level, uint32_t layer, uint32_t x, uint32_t y) {
  ImagePosition p;
  if (!image_position(l, level, layer, &p)) return false;
  if (p.x != x || p.y != y) printf("  level %u layer %u at (%u, %u), expected (%u, %u)\n", level, layer, p.x, p.y, x, y);
  return p.x == x && p.y == y;
}

void test_915_layouts() {
  const Chip c = chip_of(0x2582);
  TextureLayout l;
  // 2D: levels stacked at x = 0, each align(rows, 2).
  CHECK(texture_layout(c, desc(TextureKind::Tex2D, TextureFormat::Argb8888, 64, 64, 1, 7), &l) == Status::Ok);
  CHECK(l.pitch == 256 && l.rows == 128 && l.bytes == 256 * 128);
  CHECK(at(l, 0, 0, 0, 0) && at(l, 1, 0, 0, 64) && at(l, 2, 0, 0, 96) && at(l, 3, 0, 0, 112) && at(l, 4, 0, 0, 120) && at(l, 5, 0, 0, 124) &&
        at(l, 6, 0, 0, 126));
  // Compressed: rows of 4 x 4 blocks, no alignment.
  CHECK(texture_layout(c, desc(TextureKind::Tex2D, TextureFormat::Dxt1, 16, 16, 1, 5), &l) == Status::Ok);
  CHECK(l.pitch == 32 && l.rows == 4 + 2 + 1 + 1 + 1 && at(l, 1, 0, 0, 4) && at(l, 4, 0, 0, 8));
  // Cube: n = 16, faces in units of n, then the step table.
  CHECK(texture_layout(c, desc(TextureKind::Cube, TextureFormat::Argb8888, 16, 16, 1, 5), &l) == Status::Ok);
  CHECK(l.pitch == 128 && l.rows == 64);
  CHECK(at(l, 0, 0, 0, 0) && at(l, 1, 0, 0, 16) && at(l, 2, 0, 0, 24) && at(l, 3, 0, 0, 28) && at(l, 4, 0, 0, 30));     // +X
  CHECK(at(l, 0, 2, 16, 0) && at(l, 1, 2, 8, 16) && at(l, 2, 2, 4, 24));                                                // +Y
  CHECK(at(l, 0, 4, 16, 16) && at(l, 1, 4, 8, 24));                                                                       // +Z
  CHECK(at(l, 0, 1, 0, 32) && at(l, 1, 1, 0, 48));                                                                        // -X
  CHECK(at(l, 0, 3, 16, 32) && at(l, 0, 5, 16, 48) && at(l, 1, 5, 8, 56) && at(l, 4, 5, 1, 63));                         // -Y, -Z
  // A non-power-of-two cube uses the next power of two.
  CHECK(texture_layout(c, desc(TextureKind::Cube, TextureFormat::Argb8888, 12, 12, 1, 1), &l) == Status::Ok && l.pitch == 128 && l.rows == 64);
  // Volume: nine levels laid out, slices S apart.
  CHECK(texture_layout(c, desc(TextureKind::Volume, TextureFormat::Argb8888, 8, 8, 8, 4), &l) == Status::Ok);
  CHECK(l.pitch == 32 && l.rows == 26 * 8);
  CHECK(at(l, 0, 0, 0, 0) && at(l, 0, 7, 0, 7 * 26) && at(l, 1, 0, 0, 8) && at(l, 1, 3, 0, 8 + 3 * 26) && at(l, 3, 0, 0, 14));
  ImagePosition none;
  CHECK(!image_position(l, 1, 4, &none));   // level 1 has 4 slices
  // What 11.13 leaves open on the 915: compressed volumes, compressed cube levels past one block per step.
  CHECK(texture_layout(c, desc(TextureKind::Volume, TextureFormat::Dxt1, 8, 8, 8, 1), &l) == Status::Unsupported);
  CHECK(texture_layout(c, desc(TextureKind::Cube, TextureFormat::Dxt1, 16, 16, 1, 5), &l) == Status::Unsupported);
  CHECK(texture_layout(c, desc(TextureKind::Cube, TextureFormat::Dxt1, 16, 16, 1, 3), &l) == Status::Ok);
}

void test_945_layouts() {
  const Chip c = chip_of(0x2772);
  TextureLayout l;
  // 2D: level 1 below level 0, level 2 right of level 1, the rest below each other.
  CHECK(texture_layout(c, desc(TextureKind::Tex2D, TextureFormat::Argb8888, 64, 64, 1, 7), &l) == Status::Ok);
  CHECK(l.pitch == 256 && l.rows == 96);
  CHECK(at(l, 0, 0, 0, 0) && at(l, 1, 0, 0, 64) && at(l, 2, 0, 32, 64) && at(l, 3, 0, 32, 80) && at(l, 4, 0, 32, 88) && at(l, 5, 0, 32, 92) &&
        at(l, 6, 0, 32, 94));
  // The pitch is rounded to 64 bytes.
  CHECK(texture_layout(c, desc(TextureKind::Tex2D, TextureFormat::L8, 10, 3, 1, 1), &l) == Status::Ok && l.pitch == 64 && l.rows == 4);
  CHECK(texture_layout(c, desc(TextureKind::Tex2D, TextureFormat::Dxt1, 64, 64, 1, 7), &l) == Status::Ok);
  CHECK(l.pitch == 128 && l.rows == 25 && at(l, 1, 0, 0, 16) && at(l, 2, 0, 8, 16) && at(l, 3, 0, 8, 20) && at(l, 6, 0, 8, 24));
  // Volume: slots halve in width and double per row.
  CHECK(texture_layout(c, desc(TextureKind::Volume, TextureFormat::Argb8888, 8, 8, 8, 4), &l) == Status::Ok);
  CHECK(l.pitch == 32 && l.rows == 76);
  CHECK(at(l, 0, 0, 0, 0) && at(l, 0, 7, 0, 56) && at(l, 1, 0, 0, 64) && at(l, 1, 1, 4, 64) && at(l, 1, 3, 4, 68) && at(l, 2, 1, 4, 72) &&
        at(l, 3, 0, 0, 74));
  // Uncompressed cube: the cube layout.
  CHECK(texture_layout(c, desc(TextureKind::Cube, TextureFormat::Argb8888, 32, 32, 1, 6), &l) == Status::Ok && l.pitch == 256 && l.rows == 128);
  // Compressed cube, dim 64: n = 16 blocks, pitch 2n blocks, 4n + 1 rows; +X walks down, then the bottom row.
  CHECK(texture_layout(c, desc(TextureKind::Cube, TextureFormat::Dxt1, 64, 64, 1, 7), &l) == Status::Ok);
  CHECK(l.pitch == 256 && l.rows == 65);
  CHECK(at(l, 0, 0, 0, 0) && at(l, 1, 0, 0, 16) && at(l, 2, 0, 0, 24) && at(l, 3, 0, 0, 28) && at(l, 4, 0, 0, 30) && at(l, 5, 0, 4, 64) &&
        at(l, 6, 0, 16, 64));
  // dim 16: pitch 28 blocks, 5 rows.
  CHECK(texture_layout(c, desc(TextureKind::Cube, TextureFormat::Dxt45, 16, 16, 1, 5), &l) == Status::Ok && l.pitch == 28 * 16 && l.rows == 17);
  // dim 2: one row.
  CHECK(texture_layout(c, desc(TextureKind::Cube, TextureFormat::Dxt1, 2, 2, 1, 2), &l) == Status::Ok && l.rows == 1 && l.pitch == 28 * 8);
}

// No image leaves the buffer and no two overlap (rectangles in blocks; slices of a volume and faces of a cube included).
bool disjoint(const TextureLayout& l) {
  struct Box {
    uint32_t x, y, w, h;
  };
  std::vector<Box> boxes;
  const TextureFormatInfo f = texture_format_info(l.desc.format);
  for (uint32_t level = 0; level < l.desc.levels; ++level) {
    uint32_t w = l.desc.width >> level, h = l.desc.height >> level;
    w = w ? w : 1;
    h = h ? h : 1;
    if (f.compressed) w = (w + 3) / 4, h = (h + 3) / 4;
    uint32_t layers = 1;
    if (l.desc.kind == TextureKind::Cube) layers = 6;
    if (l.desc.kind == TextureKind::Volume) layers = (l.desc.depth >> level) ? (l.desc.depth >> level) : 1;
    for (uint32_t layer = 0; layer < layers; ++layer) {
      ImagePosition p;
      if (!image_position(l, level, layer, &p)) return false;
      if (p.x + w > l.pitch / f.bytes_per_block || p.y + h > l.rows) return false;
      boxes.push_back({p.x, p.y, w, h});
    }
  }
  for (size_t i = 0; i < boxes.size(); ++i)
    for (size_t j = i + 1; j < boxes.size(); ++j) {
      const Box& a = boxes[i];
      const Box& b = boxes[j];
      if (a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h) return false;
    }
  return true;
}

void test_sweep() {
  const Chip chips[2] = {chip_of(0x2582), chip_of(0x29c2)};
  const uint32_t sizes[] = {1, 2, 3, 4, 5, 7, 8, 13, 16, 31, 64, 100, 128, 256};
  uint32_t laid = 0, open = 0, overlapping = 0;
  for (const Chip& c : chips)
    for (uint32_t fi = 0; fi < static_cast<uint32_t>(TextureFormat::Count); ++fi) {
      const TextureFormat format = static_cast<TextureFormat>(fi);
      const bool yuv = texture_format_info(format).yuv422;
      for (uint32_t w : sizes)
        for (uint32_t h : sizes) {
          for (TextureKind kind : {TextureKind::Tex2D, TextureKind::Cube, TextureKind::Volume}) {
            if (kind == TextureKind::Cube && w != h) continue;
            if (yuv && kind != TextureKind::Tex2D) continue;
            const uint32_t d = kind == TextureKind::Volume ? (h > 16 ? 16 : h) : 1;
            if (kind == TextureKind::Volume && w > 64) continue;
            TextureLayout l;
            const Status s = texture_layout(c, desc(kind, format, w, h, d, texture_full_levels(w, h, d)), &l);
            if (s == Status::Unsupported) {
              ++open;
              continue;
            }
            if (s != Status::Ok) {
              printf("  layout failed: chip %04x format %u kind %u %ux%ux%u: %d\n", c.id.device_id, fi, static_cast<unsigned>(kind), w, h, d,
                     static_cast<int>(s));
              ++overlapping;
              continue;
            }
            ++laid;
            if (!disjoint(l)) {
              printf("  overlap: chip %04x format %u kind %u %ux%ux%u\n", c.id.device_id, fi, static_cast<unsigned>(kind), w, h, d);
              ++overlapping;
            }
          }
        }
    }
  CHECK(overlapping == 0);
  CHECK(laid > 1000);
  printf("  sweep: %u layouts checked, %u left open by 11.13\n", laid, open);
}

void test_layout_refusals() {
  const Chip c = chip_of(0x2772);
  TextureLayout l;
  CHECK(texture_layout(chip_of(0x3582), desc(TextureKind::Tex2D, TextureFormat::Argb8888, 4, 4, 1, 1), &l) == Status::Unsupported);
  CHECK(texture_layout(c, desc(TextureKind::Tex2D, TextureFormat::Argb8888, 2049, 4, 1, 1), &l) == Status::BadArgument);
  CHECK(texture_layout(c, desc(TextureKind::Tex2D, TextureFormat::Argb8888, 0, 4, 1, 1), &l) == Status::BadArgument);
  CHECK(texture_layout(c, desc(TextureKind::Tex2D, TextureFormat::Argb8888, 4, 4, 2, 1), &l) == Status::BadArgument);
  CHECK(texture_layout(c, desc(TextureKind::Tex2D, TextureFormat::Argb8888, 4, 4, 1, 4), &l) == Status::BadArgument);   // 3 levels exist
  CHECK(texture_layout(c, desc(TextureKind::Tex2D, TextureFormat::Argb8888, 4, 4, 1, 0), &l) == Status::BadArgument);
  CHECK(texture_layout(c, desc(TextureKind::Cube, TextureFormat::Argb8888, 4, 8, 1, 1), &l) == Status::BadArgument);
  CHECK(texture_layout(c, desc(TextureKind::Tex1D, TextureFormat::Argb8888, 4, 2, 1, 1), &l) == Status::BadArgument);
  CHECK(texture_layout(c, desc(TextureKind::Rect, TextureFormat::Argb8888, 4, 4, 1, 2), &l) == Status::BadArgument);
  CHECK(texture_layout(c, desc(TextureKind::Volume, TextureFormat::Argb8888, 4, 4, 257, 1), &l) == Status::BadArgument);
  CHECK(texture_layout(c, desc(TextureKind::Cube, TextureFormat::YcrcbNormal, 4, 4, 1, 1), &l) == Status::BadArgument);
  CHECK(texture_layout(c, desc(TextureKind::Tex2D, TextureFormat::Count, 4, 4, 1, 1), &l) == Status::BadArgument);
  CHECK(texture_full_levels(2048, 1, 1) == 12 && texture_full_levels(1, 1, 1) == 1 && texture_full_levels(5, 3, 1) == 3);
  CHECK(texture_layout(c, desc(TextureKind::Tex2D, TextureFormat::Argb8888, 2048, 2048, 1, 12), &l) == Status::Ok);
  uint64_t offset = 0;
  CHECK(image_offset(l, l.pitch, 1, 0, &offset) && offset == uint64_t{2048} * l.pitch);
  CHECK(image_offset(l, l.pitch * 2, 2, 0, &offset) && offset == uint64_t{2048} * l.pitch * 2 + 1024 * 4);
  CHECK(!image_offset(l, l.pitch - 4, 1, 0, &offset));
  CHECK(!image_offset(l, l.pitch, 12, 0, &offset));
}

void test_special_and_tiling() {
  Special2d s;
  CHECK(special_2d_layout(1024, 768, 4, 1, true, false, &s) && s.pitch == 4096 && s.height == 768 && s.force_x);
  CHECK(special_2d_layout(250, 5, 4, 1, false, true, &s) && s.pitch == 1024 && s.height == 8 && s.force_x);
  CHECK(special_2d_layout(64, 64, 4, 1, true, false, &s) && s.pitch == 256 && s.height == 64 && !s.force_x);
  CHECK(!special_2d_layout(200, 64, 4, 1, true, false, &s));   // narrower than 240
  CHECK(!special_2d_layout(1024, 768, 2, 1, true, false, &s)); // 4-byte texels only
  CHECK(!special_2d_layout(1024, 768, 4, 2, true, false, &s)); // single level only
  CHECK(!special_2d_layout(1024, 768, 4, 1, false, false, &s));
  const TextureDesc d2 = desc(TextureKind::Tex2D, TextureFormat::Argb8888, 64, 64, 1, 1);
  CHECK(choose_texture_tiling(d2, false, false, false, false) == Tiling::Y);
  CHECK(choose_texture_tiling(d2, false, false, false, true) == Tiling::X);
  CHECK(choose_texture_tiling(d2, false, false, true, false) == Tiling::X);
  CHECK(choose_texture_tiling(d2, true, false, false, false) == Tiling::None);
  CHECK(choose_texture_tiling(d2, false, true, false, false) == Tiling::None);
  CHECK(choose_texture_tiling(desc(TextureKind::Tex1D, TextureFormat::Argb8888, 64, 1, 1, 1), false, false, false, false) == Tiling::None);
  CHECK(choose_texture_tiling(desc(TextureKind::Tex2D, TextureFormat::Dxt1, 64, 64, 1, 1), false, false, false, false) == Tiling::X);
}

void test_map_state() {
  const Chip c = chip_of(0x2772);
  TextureLayout l;
  CHECK(texture_layout(c, desc(TextureKind::Tex2D, TextureFormat::Argb8888, 256, 128, 1, 9), &l) == Status::Ok);
  CHECK(map_max_lod(false, 0, 2, 5) == 8 && map_max_lod(true, 16 * 3, 1, 5) == 16 && map_max_lod(true, 16 * 10, 1, 5) == 20);
  CHECK(map_max_lod(false, 0, 0, 0) == 1 && map_max_lod(true, 0, 0, 0) == 1);
  MapState m;
  m.slot = 2;
  m.address = 0x100000;
  m.bytes = l.bytes;
  m.layout = &l;
  m.pitch = 1024;
  m.tiling = Tiling::Y;
  m.max_lod = map_max_lod(true, 176, 0, 8);
  uint32_t words[3];
  CHECK(map_words(c, m, words) == Status::Ok);
  CHECK(words[0] == 0x100000);
  CHECK(words[1] == ((127u << 21) | (255u << 10) | (3u << 7) | (0u << 3) | 0x2 | 0x1));
  CHECK(words[2] == ((255u << 21) | 0x1f8000u | (32u << 9) | 0));
  MapState m2 = m;
  m2.slot = 0;
  m2.tiling = Tiling::None;
  intel_mem::IntelMemCommandWriter none;
  uint32_t space[64];
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  const MapState two[2] = {m2, m};
  CHECK(emit_map_state(c, w, ArrayView<const MapState>(two)) == Status::Ok);
  CHECK(w.count() == 8 && space[0] == 0x7d000006 && space[1] == 0x5 && space[2] == 0x100000 && space[5] == 0x100000);
  // Volume depth and a DXT texel format.
  TextureLayout v;
  CHECK(texture_layout(c, desc(TextureKind::Volume, TextureFormat::Abgr8888, 16, 16, 8, 1), &v) == Status::Ok);
  MapState mv;
  mv.layout = &v;
  mv.address = 0x200000;
  mv.bytes = v.bytes;
  mv.pitch = v.pitch;
  CHECK(map_words(c, mv, words) == Status::Ok && (words[2] & 0xff) == 7 && ((words[1] >> 3) & 0xf) == 1);
  TextureLayout dx;
  CHECK(texture_layout(c, desc(TextureKind::Tex2D, TextureFormat::Dxt45, 64, 64, 1, 1), &dx) == Status::Ok);
  MapState md;
  md.layout = &dx;
  md.bytes = dx.bytes;
  md.pitch = dx.pitch;
  CHECK(map_words(c, md, words) == Status::Ok && ((words[1] >> 7) & 7) == 6 && ((words[1] >> 3) & 0xf) == 2 && (words[1] >> 21) == 63);

  // Refusals, nothing written.
  w = IntelMemCommandWriter(ArrayView<uint32_t>(space));
  MapState bad = m;
  bad.address = 0x20000000 - 0x1000;   // 9.6 / MS2 28:2: the texture must end below 512 MiB
  CHECK(map_words(c, bad, words) == Status::BadArgument);
  bad = m;
  bad.address = 0x100002;
  CHECK(map_words(c, bad, words) == Status::BadArgument);
  bad = m;
  bad.pitch = 512;   // below the layout's pitch
  CHECK(map_words(c, bad, words) == Status::BadArgument);
  bad = m;
  bad.pitch = 1536;  // tiled pitch not a power of two
  bad.bytes = uint64_t{1536} * l.rows;
  CHECK(map_words(c, bad, words) == Status::BadArgument);
  bad = m;
  bad.bytes = l.bytes - 4;
  CHECK(map_words(c, bad, words) == Status::BadArgument);
  bad = m;
  bad.max_lod = 64;
  CHECK(map_words(c, bad, words) == Status::BadArgument);
  bad = m;
  bad.max_lod = 4 * 9;   // past level 8
  CHECK(map_words(c, bad, words) == Status::BadArgument);
  bad = m;
  bad.slot = 16;
  CHECK(map_words(c, bad, words) == Status::BadArgument);
  bad = m;
  bad.layout = nullptr;
  CHECK(map_words(c, bad, words) == Status::BadArgument);
  bad = m;
  bad.tiling = Tiling::None;
  bad.use_fence = true;
  CHECK(map_words(c, bad, words) == Status::BadArgument);
  const MapState out_of_order[2] = {m, m2};
  CHECK(emit_map_state(c, w, ArrayView<const MapState>(out_of_order)) == Status::BadArgument);
  const MapState twice[2] = {m, m};
  CHECK(emit_map_state(c, w, ArrayView<const MapState>(twice)) == Status::BadArgument);
  CHECK(emit_map_state(c, w, ArrayView<const MapState>()) == Status::BadArgument);
  CHECK(w.count() == 0);
  (void)none;
}

void test_sampler_state() {
  SamplerWords s;
  SamplerDesc d;
  d.unit = 3;
  d.min = d.mag = TexFilter::Linear;
  d.mip = MipFilter::Linear;
  d.lod_bias = -1.5f;
  d.min_lod = 0.5f;
  d.max_lod = 4.0f;
  d.first_level = 1;
  d.last_level = 6;
  d.wrap_u = AddressMode::Mirror;
  d.wrap_v = AddressMode::ClampBorder;
  d.wrap_w = AddressMode::MirrorOnce;
  d.border_argb = 0xff00ff00;
  CHECK(sampler_words(d, TextureFormat::Argb8888, &s) == Status::Ok);
  CHECK(s.ss2 == ((3u << 20) | (1u << 17) | (1u << 14) | ((static_cast<uint32_t>(-24) & 0x1ff) << 5)));
  CHECK(s.ss3 == (((8u + 16u) << 24) | (1u << 12) | (4u << 9) | (5u << 6) | 0x20 | (3u << 1)));
  CHECK(s.ss4 == 0xff00ff00 && s.maxlod16 == 64 && s.unit == 3);
  // The SS3 minimum is capped at the last level, the LOD bias clamped, max raised to min.
  d.min_lod = 20.0f;
  d.max_lod = 0.0f;
  d.lod_bias = 100.0f;
  CHECK(sampler_words(d, TextureFormat::Argb8888, &s) == Status::Ok);
  CHECK((s.ss3 >> 24) == 6 * 16 && ((s.ss2 >> 5) & 0x1ff) == 255 && s.maxlod16 == 176);
  d.lod_bias = -100.0f;
  CHECK(sampler_words(d, TextureFormat::Argb8888, &s) == Status::Ok && ((s.ss2 >> 5) & 0x1ff) == 0x100);
  // No mip filter: the minimum is the first level.
  d.mip = MipFilter::None;
  CHECK(sampler_words(d, TextureFormat::Argb8888, &s) == Status::Ok && (s.ss3 >> 24) == 16 && ((s.ss2 >> 20) & 3) == 0);
  // Anisotropy: both filters anisotropic, bit 3 above 2.
  SamplerDesc a;
  a.max_anisotropy = 2;
  CHECK(sampler_words(a, TextureFormat::Argb8888, &s) == Status::Ok && ((s.ss2 >> 14) & 7) == 2 && ((s.ss2 >> 17) & 7) == 2 && (s.ss2 & 8) == 0);
  a.max_anisotropy = 16;
  CHECK(sampler_words(a, TextureFormat::Argb8888, &s) == Status::Ok && (s.ss2 & 8) != 0);
  // Shadow: the 4x4 flat filter and the inverted function.
  SamplerDesc sh;
  sh.shadow = true;
  sh.shadow_func = CompareFunc::Less;
  CHECK(sampler_words(sh, TextureFormat::X8L24, &s) == Status::Ok);
  CHECK((s.ss2 & 0x10) && ((s.ss2 >> 14) & 7) == 5 && ((s.ss2 >> 17) & 7) == 5 && (s.ss2 & 7) == static_cast<uint32_t>(CompareFunc::LessEqual));
  CHECK(shadow_hardware_func(CompareFunc::Never) == CompareFunc::Always && shadow_hardware_func(CompareFunc::Always) == CompareFunc::Never);
  CHECK(shadow_hardware_func(CompareFunc::LessEqual) == CompareFunc::Less && shadow_hardware_func(CompareFunc::Greater) == CompareFunc::GreaterEqual);
  CHECK(shadow_hardware_func(CompareFunc::GreaterEqual) == CompareFunc::Greater && shadow_hardware_func(CompareFunc::Equal) == CompareFunc::NotEqual);
  CHECK(shadow_hardware_func(CompareFunc::NotEqual) == CompareFunc::Equal);
  // Cube: clamp to edge everywhere; 1D: V mode 0; rectangle: texel coordinates; sRGB and 4:2:2 bits.
  SamplerDesc cube;
  cube.kind = TextureKind::Cube;
  cube.wrap_u = cube.wrap_v = cube.wrap_w = AddressMode::Wrap;
  CHECK(sampler_words(cube, TextureFormat::Argb8888, &s) == Status::Ok && ((s.ss3 >> 12) & 7) == 2 && ((s.ss3 >> 9) & 7) == 2 && ((s.ss3 >> 6) & 7) == 2);
  SamplerDesc one;
  one.kind = TextureKind::Tex1D;
  one.wrap_v = AddressMode::ClampEdge;
  CHECK(sampler_words(one, TextureFormat::Argb8888, &s) == Status::Ok && ((s.ss3 >> 9) & 7) == 0);
  SamplerDesc rect;
  rect.normalized = false;
  rect.srgb = true;
  CHECK(sampler_words(rect, TextureFormat::Argb8888, &s) == Status::Ok && (s.ss3 & 0x20) == 0 && (s.ss2 & 0x80000000u));
  CHECK(sampler_words(SamplerDesc{}, TextureFormat::YcrcbNormal, &s) == Status::Ok && (s.ss2 & 0x20000000u));
  // Refusals.
  SamplerDesc bad;
  bad.min = TexFilter::Kernel4x4_1;
  CHECK(sampler_words(bad, TextureFormat::Argb8888, &s) == Status::BadArgument);
  bad = SamplerDesc{};
  bad.mag = TexFilter::Mono6x5;
  CHECK(sampler_words(bad, TextureFormat::Argb8888, &s) == Status::BadArgument);
  bad = SamplerDesc{};
  bad.wrap_u = AddressMode::Cube;
  CHECK(sampler_words(bad, TextureFormat::Argb8888, &s) == Status::BadArgument);
  bad = SamplerDesc{};
  bad.unit = 16;
  CHECK(sampler_words(bad, TextureFormat::Argb8888, &s) == Status::BadArgument);
  bad = SamplerDesc{};
  bad.lod_bias = 0.0f / 0.0f;
  CHECK(sampler_words(bad, TextureFormat::Argb8888, &s) == Status::BadArgument);
  bad = SamplerDesc{};
  bad.first_level = 3;
  bad.last_level = 2;
  CHECK(sampler_words(bad, TextureFormat::Argb8888, &s) == Status::BadArgument);
  bad = SamplerDesc{};
  bad.mip = static_cast<MipFilter>(2);
  CHECK(sampler_words(bad, TextureFormat::Argb8888, &s) == Status::BadArgument);

  // The packet: mask and three dwords per sampler, ascending units.
  uint32_t space[64];
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  SamplerWords list[2];
  list[0].unit = 1;
  list[0].ss2 = 0x11;
  list[1].unit = 4;
  list[1].ss4 = 0x44;
  CHECK(emit_sampler_state(w, ArrayView<const SamplerWords>(list)) == Status::Ok);
  CHECK(w.count() == 8 && space[0] == 0x7d010006 && space[1] == 0x12 && space[2] == 0x11 && space[7] == 0x44);
  w = IntelMemCommandWriter(ArrayView<uint32_t>(space));
  list[1].unit = 1;
  CHECK(emit_sampler_state(w, ArrayView<const SamplerWords>(list)) == Status::BadArgument && w.count() == 0);
  uint32_t tiny[4];
  IntelMemCommandWriter small{ArrayView<uint32_t>(tiny)};
  list[1].unit = 4;
  CHECK(emit_sampler_state(small, ArrayView<const SamplerWords>(list)) == Status::NoSpace && small.count() == 0);
}

void test_formats() {
  CHECK(texture_format_info(TextureFormat::Dxt1).bytes_per_block == 8 && texture_format_info(TextureFormat::Dxt23).bytes_per_block == 16);
  CHECK(texture_format_info(TextureFormat::Dxt1Rgb).texel == 4 && texture_format_info(TextureFormat::Dxt1Rgb).surface_class == 6);
  CHECK(texture_format_info(TextureFormat::A8).texel == 4 && texture_format_info(TextureFormat::L16).texel == 8);
  CHECK(texture_format_info(TextureFormat::X8A24).texel == 0xf && texture_format_info(TextureFormat::Gr1616).texel == 0xb);
  CHECK(texture_format_info(TextureFormat::YcrcbSwapUvY).surface_class == 5 && texture_format_info(TextureFormat::YcrcbSwapUvY).texel == 3);
  CHECK(texture_format_info(TextureFormat::Count).bytes_per_block == 0);
}

}  // namespace

int main() {
  test_formats();
  test_915_layouts();
  test_945_layouts();
  test_sweep();
  test_layout_refusals();
  test_special_and_tiling();
  test_map_state();
  test_sampler_state();
  if (g_failed) {
    printf("IntelGen3TextureTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("IntelGen3TextureTest: all checks passed\n");
  return 0;
}
