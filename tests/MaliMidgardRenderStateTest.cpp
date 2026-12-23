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

// Host test: the render-pass state of docs/Hardware/Arm/MaliMidgard.md 9.7, 10.6, 11.7, 11.9 and 11.11 (MaliMidgardTiler,
// MaliMidgardLocalStorage, MaliMidgardBlend, MaliMidgardSurface): hierarchical and flat polygon-list sizing worked by hand for 1080p and
// smaller frames, the disabled form and the CPU-initialised empty list, the tiler context words; TLS and WLS sizes and the descriptor
// words; every row of the blend translation table checked against the formula by evaluating the produced operands on sample values, the
// blender's limits, the destination-alpha substitution and the constant rule; linear, u-interleaved (pixels and 4x4 blocks), CRC and AFBC
// layouts with element addresses, and the refusals of each.
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardBlend.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardIdentity.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardLocalStorage.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardSurface.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardTiler.hpp"

using namespace hardware::mali_midgard;

static int g_failed = 0;
#define CHECK(condition)                                              \
  do {                                                                \
    if (!(condition)) {                                               \
      printf("FAILED line %d: %s\n", __LINE__, #condition);           \
      ++g_failed;                                                     \
    }                                                                 \
  } while (0)

static void test_tiler() {
  // Hierarchical, 1920 x 1080, 3000 vertices: min = ceil_log2(2764) / 2 = 6, max = 11 -> mask 0xFC (levels 2 to 7, 702 bins).
  CHECK(tiler::hierarchical_mask(1920, 1080, 3000) == 0xFC);
  tiler::Plan p = tiler::plan(true, 1920, 1080, true, 3000).value();
  CHECK(!p.disabled && p.hierarchy_mask == 0xFC && p.header_bytes == 6144 && p.body_bytes == 359936);
  CHECK(p.polygon_list_size == 359936 && p.allocation_bytes == 6144 + 359936);
  // One huge primitive: only the largest levels; a tiny frame: level 0 only.
  CHECK(tiler::hierarchical_mask(1920, 1080, 1) == 0x80);   // min = ceil_log2(8294400) / 2 = 11 -> levels 7 only
  CHECK(tiler::hierarchical_mask(16, 16, 1000) == 0x01);
  CHECK(tiler::hierarchical_mask(4096, 4096, 1u << 30) == 0xFF);   // min clamps to 4: levels 0..7 (eight levels)
  // Draws without vertices: mask 0, 0x200 each.
  p = tiler::plan(true, 800, 600, true, 0).value();
  CHECK(p.hierarchy_mask == 0 && p.header_bytes == 0x200 && p.body_bytes == 0x200);
  // Flat, 1920 x 1080: bins 32 x 32 -> mask 0x41; decoded as 16 x 16 for sizing.
  CHECK(tiler::flat_mask(1920, 1080) == 0x41);
  p = tiler::plan(false, 1920, 1080, true, 3000).value();
  CHECK(p.hierarchy_mask == 0x41 && p.header_bytes == 65536 && p.body_bytes == 4178432 && p.polygon_list_size == 4178432);
  p = tiler::plan(false, 640, 480, true, 6).value();
  CHECK(p.hierarchy_mask == 0 && p.header_bytes == 38912);
  // Disabled forms.
  p = tiler::plan(true, 1920, 1080, false, 0).value();
  CHECK(p.disabled && p.hierarchy_mask == 0x1000 && p.polygon_list_size == 512 && p.header_bytes == 512 && p.allocation_bytes == 516);
  tiler::Plan flat_off = tiler::plan(false, 1920, 1080, false, 0).value();
  CHECK(flat_off.hierarchy_mask == 0xFFF && flat_off.polygon_list_size == 516 && flat_off.allocation_bytes == 516);
  CHECK(!tiler::plan(true, 0, 10, true, 3).has_value() && !tiler::plan(true, 70000, 10, true, 3).has_value());

  // The context words.
  uint32_t w[10];
  memset(w, 0xFF, sizeof(w));
  CHECK(tiler::encode_context(Words(w, 10), p, 0x0800'0000, 0, 0));
  CHECK(w[0] == 512 && w[1] == 0x1000 && w[2] == 0x0800'0000 && w[3] == 0 && w[4] == 0x0800'0200 && w[6] == 0x0800'0000 &&
        w[8] == 0x0800'0000 && w[9] == 0);
  const tiler::Plan drawn = tiler::plan(true, 1920, 1080, true, 3000).value();
  CHECK(tiler::encode_context(Words(w, 10), drawn, 0x0800'0000, 0x2000'0000, 0x2800'0000));
  CHECK(w[0] == 359936 && w[1] == 0xFC && w[4] == 0x0800'0000 + 6144 && w[6] == 0x2000'0000 && w[8] == 0x2800'0000);
  uint32_t before[10];
  memcpy(before, w, sizeof(w));
  CHECK(!tiler::encode_context(Words(w, 10), drawn, 0x0800'0020, 0x2000'0000, 0x2800'0000));   // list not 64-byte aligned
  CHECK(!tiler::encode_context(Words(w, 10), drawn, 0x0800'0000, 0x2000'0000, 0x2000'0000));   // empty heap
  CHECK(!tiler::encode_context(Words(w, 10), drawn, 0x0800'0000, 0, 0x2000'0000));
  CHECK(!tiler::encode_context(Words(w, 9), drawn, 0x0800'0000, 0x2000'0000, 0x2800'0000));
  CHECK(memcmp(before, w, sizeof(w)) == 0);
  uint32_t weights[8];
  memset(weights, 0xFF, sizeof(weights));
  CHECK(tiler::encode_weights(Words(weights, 8)));
  for (uint32_t x : weights) CHECK(x == 0);
  CHECK(!tiler::encode_weights(Words(weights, 7)));

  // The empty polygon list.
  uint8_t list[520];
  memset(list, 0xFF, sizeof(list));
  CHECK(tiler::initialize_empty_list(ArrayView<uint8_t>(list, 520), false));
  bool zero = true;
  for (uint32_t i = 0; i < 512; ++i) zero &= list[i] == 0;
  CHECK(zero && list[512] == 0 && list[513] == 0 && list[514] == 0 && list[515] == 0xA0 && list[516] == 0xFF);
  memset(list, 0xFF, sizeof(list));
  CHECK(tiler::initialize_empty_list(ArrayView<uint8_t>(list, 516), true));
  zero = true;
  for (uint32_t i = 0; i < 516; ++i) zero &= list[i] == 0;
  CHECK(zero && list[516] == 0xFF);
  CHECK(!tiler::initialize_empty_list(ArrayView<uint8_t>(list, 515), true));
}

static void test_local_storage() {
  CHECK(local_storage::tls_size_field(0) == 0 && local_storage::tls_size_field(16) == 0 && local_storage::tls_size_field(17) == 1);
  CHECK(local_storage::tls_size_field(100) == 3 && local_storage::tls_size_field(256) == 4);
  Features f;
  f.max_threads = 256;
  f.max_tasks_per_core = 4;
  f.core_id_range = 4;
  CHECK(local_storage::tls_buffer_bytes(100, f).value() == 128ull * 256 * 4);
  CHECK(local_storage::tls_buffer_bytes(0, f).value() == 0);
  Features none;
  none.core_id_range = 0;
  CHECK(!local_storage::tls_buffer_bytes(16, none).has_value());
  // WLS instances: 256 threads / 4 tasks = 64 per task.
  CHECK(local_storage::wls_instances(f, 64, 3, 1, 1, false).value() == 4);
  CHECK(local_storage::wls_instances(f, 64, 1, 1, 1, false).value() == 1);
  CHECK(local_storage::wls_instances(f, 64, 0, 0, 0, true).value() == 4);
  CHECK(local_storage::wls_instances(f, 10, 5, 3, 1, false).value() == 32);   // 7 groups per task x 4 -> 32; 8 x 4 = 32
  CHECK(local_storage::wls_instances(f, 10, 0xFFFF'FFFFu, 0xFFFF'FFFFu, 0xFFFF'FFFFu, false).value() == 32);
  CHECK(!local_storage::wls_instances(f, 0, 1, 1, 1, false).has_value());
  CHECK(!local_storage::wls_instances(f, 64, 0, 1, 1, false).has_value());
  CHECK(local_storage::wls_size_scale(0) == 8 && local_storage::wls_size_scale(128) == 8 && local_storage::wls_size_scale(200) == 9);
  CHECK(local_storage::wls_buffer_bytes(200, 4, f).value() == 4096 && local_storage::wls_buffer_bytes(0, 4, f).value() == 0);
  CHECK(!local_storage::wls_buffer_bytes(200, 3, f).has_value());

  uint32_t w[8];
  memset(w, 0xFF, sizeof(w));
  local_storage::LocalStorage s;
  CHECK(local_storage::encode(Words(w, 8), s));
  CHECK(w[0] == 0 && w[1] == 31 && w[2] == 0 && w[4] == 0 && w[7] == 0);
  s.stack_bytes_per_thread = 100;
  s.tls_base = 0x0A00'0000;
  s.shared_bytes = 200;
  s.wls_instances = 4;
  s.wls_base = 0x0B00'0000;
  s.wls_bytes = 4096;
  CHECK(local_storage::encode(Words(w, 8), s));
  CHECK(w[0] == 3 && w[1] == (2u | 9u << 8) && w[2] == 0x0A00'0000 && w[4] == 0x0B00'0000);
  uint32_t before[8];
  memcpy(before, w, sizeof(w));
  local_storage::LocalStorage bad = s;
  bad.wls_base = 0x0B00'0800;   // not 4 KiB aligned
  CHECK(!local_storage::encode(Words(w, 8), bad));
  bad = s;
  bad.wls_base = 0xFFFF'F000;
  bad.wls_bytes = 0x2000;   // crosses 4 GiB
  CHECK(!local_storage::encode(Words(w, 8), bad));
  bad = s;
  bad.tls_base = 0;   // a stack without a buffer
  CHECK(!local_storage::encode(Words(w, 8), bad));
  bad = s;
  bad.wls_instances = 3;
  CHECK(!local_storage::encode(Words(w, 8), bad));
  bad = s;
  bad.shared_bytes = 0;   // a WLS pointer without shared memory
  CHECK(!local_storage::encode(Words(w, 8), bad));
  CHECK(!local_storage::encode(Words(w, 7), s));
  CHECK(memcmp(before, w, sizeof(w)) == 0);
}

// Evaluates a Blend Function on scalar operands (in 1/256 units) to check translations against the API formula.
static int64_t evaluate(uint32_t function, int64_t src, int64_t dst, int64_t src_alpha, int64_t dst_alpha, int64_t constant) {
  const uint32_t a = function & 3, b = (function >> 4) & 3, c = (function >> 8) & 7;
  const bool na = (function >> 3) & 1, nb = (function >> 7) & 1, ic = (function >> 11) & 1;
  int64_t av = a == 1 ? 0 : a == 2 ? src : dst;
  int64_t bv = b == 0 ? src - dst : b == 1 ? src + dst : b == 2 ? src : dst;
  int64_t cv = c == 1 ? 0 : c == 2 ? src : c == 3 ? dst : c == 4 ? 2 * src : c == 5 ? src_alpha : c == 6 ? dst_alpha : constant;
  if (ic) cv = 256 - cv;
  if (na) av = -av;
  if (nb) bv = -bv;
  return av * 256 + bv * cv;   // in 1/65536 units
}

static int64_t factor_value(blend::Factor f, int64_t src, int64_t dst, int64_t sa, int64_t da, int64_t k) {
  using blend::Factor;
  switch (f) {
    case Factor::kZero: return 0;
    case Factor::kOne: return 256;
    case Factor::kSrcColor: return src;
    case Factor::kOneMinusSrcColor: return 256 - src;
    case Factor::kDstColor: return dst;
    case Factor::kOneMinusDstColor: return 256 - dst;
    case Factor::kSrcAlpha: return sa;
    case Factor::kOneMinusSrcAlpha: return 256 - sa;
    case Factor::kDstAlpha: return da;
    case Factor::kOneMinusDstAlpha: return 256 - da;
    case Factor::kConstantColor: case Factor::kConstantAlpha: return k;
    case Factor::kOneMinusConstantColor: case Factor::kOneMinusConstantAlpha: return 256 - k;
    default: return -1;
  }
}

static void test_blend_table() {
  using blend::Factor;
  using blend::Op;
  // Every pair of the 14 fixed factors with add, subtract and reverse subtract: either the translation evaluates to the API formula on
  // sample values, or it is refused (and then the pair is one the document says needs a blend shader).
  const int64_t samples[4][5] = {{200, 50, 128, 64, 77}, {10, 240, 3, 250, 128}, {256, 0, 256, 0, 255}, {90, 91, 92, 93, 94}};
  uint32_t translated = 0;
  for (uint32_t s = 0; s <= static_cast<uint32_t>(Factor::kOneMinusConstantAlpha); ++s) {
    for (uint32_t d = 0; d <= static_cast<uint32_t>(Factor::kOneMinusConstantAlpha); ++d) {
      for (uint32_t o = 0; o < 3; ++o) {
        blend::Equation e{static_cast<Op>(o), static_cast<Factor>(s), static_cast<Factor>(d)};
        blend::Function f;
        if (!blend::translate(e, &f)) {
          // Refused: a source factor of destination alpha, or two different factors other than 0 and 1 that are not inverses.
          const bool dst_alpha_src = e.src == Factor::kDstAlpha || e.src == Factor::kOneMinusDstAlpha;
          const bool simple = e.src == Factor::kZero || e.src == Factor::kOne || e.dst == Factor::kZero || e.dst == Factor::kOne || e.src == e.dst;
          CHECK(dst_alpha_src || !simple);
          continue;
        }
        ++translated;
        for (const auto& v : samples) {
          const int64_t fs = factor_value(e.src, v[0], v[1], v[2], v[3], v[4]);
          const int64_t fd = factor_value(e.dst, v[0], v[1], v[2], v[3], v[4]);
          int64_t expected = 0;
          if (e.op == Op::kAdd) expected = v[0] * fs + v[1] * fd;
          else if (e.op == Op::kSubtract) expected = v[0] * fs - v[1] * fd;
          else expected = v[1] * fd - v[0] * fs;
          // Factors that read the same colour channel (source or destination colour) as the blended value: the evaluator uses the
          // operands themselves, as the hardware does per channel.
          CHECK(evaluate(f.word(), v[0], v[1], v[2], v[3], v[4]) == expected);
        }
      }
    }
  }
  CHECK(translated > 200);
  // Golden words.
  blend::Function f;
  CHECK(blend::translate({Op::kAdd, Factor::kSrcAlpha, Factor::kOneMinusSrcAlpha}, &f) && f.word() == 0x503);
  CHECK(blend::translate({Op::kAdd, Factor::kOne, Factor::kOneMinusSrcAlpha}, &f) && f.word() == 0xD32);
  CHECK(blend::translate({Op::kAdd, Factor::kOne, Factor::kOne}, &f) && f.word() == 0x932);
  CHECK(blend::translate({Op::kSubtract, Factor::kOne, Factor::kOne}, &f) && f.word() == 0x9B2);
  CHECK(blend::translate({Op::kReverseSubtract, Factor::kSrcAlpha, Factor::kOneMinusSrcAlpha}, &f) && f.word() == 0x593);
  CHECK(blend::translate({Op::kSubtract, Factor::kSrcAlpha, Factor::kOneMinusSrcAlpha}, &f) && f.word() == 0x51B);
  CHECK(blend::translate({Op::kAdd, Factor::kDstColor, Factor::kDstColor}, &f) && f.word() == 0x311);
  CHECK(blend::translate({Op::kAdd, Factor::kOne, Factor::kZero}, &f) && f.word() == 0x921);
  // The blender's limits.
  CHECK(!blend::translate({Op::kMin, Factor::kOne, Factor::kOne}, &f));
  CHECK(!blend::translate({Op::kMax, Factor::kOne, Factor::kOne}, &f));
  CHECK(!blend::translate({Op::kAdd, Factor::kSrcAlphaSaturate, Factor::kOne}, &f));
  CHECK(!blend::translate({Op::kAdd, Factor::kSrc1Color, Factor::kZero}, &f));
  CHECK(!blend::translate({Op::kAdd, Factor::kSrcAlpha, Factor::kDstColor}, &f));
  CHECK(!blend::translate({Op::kAdd, Factor::kDstAlpha, Factor::kZero}, &f));
  CHECK(!blend::translate({Op::kAdd, Factor::kConstantColor, Factor::kOneMinusConstantAlpha}, &f));
}

static void test_blend_target() {
  using blend::Factor;
  using blend::Op;
  blend::TargetState state;
  blend::TargetFormat format;
  // Disabled: opaque, no destination read.
  blend::Result r = blend::translate_target(state, format);
  CHECK(!r.needs_shader && r.opaque && !r.reads_destination && r.equation == 0xF0921921u && !r.uses_constant);
  // Alpha blending.
  state.enable = true;
  state.rgb = {Op::kAdd, Factor::kSrcAlpha, Factor::kOneMinusSrcAlpha};
  state.alpha = {Op::kAdd, Factor::kOne, Factor::kOneMinusSrcAlpha};
  r = blend::translate_target(state, format);
  CHECK(!r.needs_shader && !r.opaque && r.reads_destination && r.equation == 0xF0D32503u);
  // A partial mask needs the destination even for an opaque equation.
  state.rgb = {};
  state.alpha = {};
  state.write_mask = 0x7;
  r = blend::translate_target(state, format);
  CHECK(!r.opaque && r.reads_destination && (r.equation >> 28) == 0x7);
  format.has_alpha = false;   // ... but not on a target without alpha
  r = blend::translate_target(state, format);
  CHECK(r.opaque && !r.reads_destination);
  // Destination alpha on a target without alpha: one; one minus: zero. (dst alpha, 1 - dst alpha) becomes the opaque write.
  state.write_mask = 0xF;
  state.rgb = {Op::kAdd, Factor::kDstAlpha, Factor::kOneMinusDstAlpha};
  state.alpha = {Op::kAdd, Factor::kDstAlpha, Factor::kOneMinusDstAlpha};
  r = blend::translate_target(state, format);
  CHECK(!r.needs_shader && r.opaque && r.equation == 0xF0921921u);
  format.has_alpha = true;
  r = blend::translate_target(state, format);
  CHECK(r.needs_shader);   // destination alpha as the source factor
  // The constant: one value in every channel that reads it.
  state.rgb = {Op::kAdd, Factor::kConstantColor, Factor::kOneMinusConstantColor};
  state.alpha = {Op::kAdd, Factor::kOne, Factor::kZero};
  const uint32_t half = 0x3F000000;
  state.constant[0] = state.constant[1] = state.constant[2] = half;
  state.constant[3] = 0x3F800000;
  r = blend::translate_target(state, format);
  CHECK(!r.needs_shader && r.uses_constant && r.constant_bits == half);
  state.constant[1] = 0x3E800000;
  CHECK(blend::translate_target(state, format).needs_shader);
  state.constant[1] = half;
  state.alpha = {Op::kAdd, Factor::kConstantAlpha, Factor::kZero};   // alpha reads constant[3] = 1.0, RGB reads 0.5
  CHECK(blend::translate_target(state, format).needs_shader);
  state.constant[3] = half;
  CHECK(!blend::translate_target(state, format).needs_shader);
  // Float targets: 0, 1, source alpha and its inverse, plus the two special forms.
  format.is_float = true;
  state.constant[0] = state.constant[1] = state.constant[2] = state.constant[3] = 0;
  state.rgb = {Op::kAdd, Factor::kSrcAlpha, Factor::kOneMinusSrcAlpha};
  state.alpha = {Op::kAdd, Factor::kOne, Factor::kZero};
  CHECK(!blend::translate_target(state, format).needs_shader);
  state.rgb = {Op::kAdd, Factor::kZero, Factor::kOneMinusSrcColor};
  CHECK(!blend::translate_target(state, format).needs_shader);
  state.rgb = {Op::kAdd, Factor::kZero, Factor::kDstAlpha};
  CHECK(!blend::translate_target(state, format).needs_shader);
  state.rgb = {Op::kAdd, Factor::kSrcColor, Factor::kZero};
  CHECK(blend::translate_target(state, format).needs_shader);
  state.rgb = {Op::kSubtract, Factor::kZero, Factor::kOneMinusSrcColor};
  CHECK(blend::translate_target(state, format).needs_shader);
  format.is_float = false;
  // Formats outside the blendable table and logic ops always take a shader.
  state.enable = false;
  format.blendable = false;
  CHECK(blend::translate_target(state, format).needs_shader);
  format.blendable = true;
  state.logic_op = true;
  CHECK(blend::translate_target(state, format).needs_shader);
}

static void test_surface() {
  using surface::Layout;
  surface::ImageDesc image;
  image.element.bytes = 4;
  image.width = 100;
  image.height = 10;
  surface::Plan p = surface::plan(image).value();
  CHECK(p.levels[0].row_stride == 448 && p.levels[0].surface_stride == 4480 && p.levels[0].bytes == 4480 && p.total_bytes == 8192);
  CHECK(surface::element_offset(image, p, 0, 0, 0, 99, 9).value() == 9 * 448 + 99 * 4);
  CHECK(!surface::element_offset(image, p, 0, 0, 0, 100, 0).has_value());
  // Mip levels and layers.
  image.width = image.height = 64;
  image.levels = 3;
  image.layers = 2;
  p = surface::plan(image).value();
  CHECK(p.levels[0].bytes == 16384 && p.levels[1].offset == 16384 && p.levels[1].row_stride == 128 && p.levels[1].bytes == 4096);
  CHECK(p.levels[2].offset == 20480 && p.levels[2].row_stride == 64 && p.array_stride == 21504 && p.total_bytes == 45056);
  CHECK(surface::element_offset(image, p, 2, 1, 0, 1, 1).value() == 21504 + 20480 + 64 + 4);
  // U-interleaved RGBA8 100 x 40: 7 tiles per row of 1 KiB.
  image = surface::ImageDesc{};
  image.layout = Layout::kUInterleaved;
  image.element.bytes = 4;
  image.width = 100;
  image.height = 40;
  p = surface::plan(image).value();
  CHECK(p.levels[0].row_stride == 7168 && p.levels[0].surface_stride == 21504);
  CHECK(surface::element_offset(image, p, 0, 0, 0, 17, 18).value() == 7168 + 1024 + 13 * 4);
  // The index is a permutation of a tile.
  bool seen[256] = {};
  for (uint32_t y = 0; y < 16; ++y)
    for (uint32_t x = 0; x < 16; ++x) seen[surface::u_interleaved_index(x, y)] = true;
  bool all = true;
  for (bool b : seen) all &= b;
  CHECK(all);
  // Every element of a tiled surface lands inside it, at a distinct offset.
  static bool used[21504 / 4];
  memset(used, 0, sizeof(used));
  bool distinct = true;
  for (uint32_t y = 0; y < 40; ++y)
    for (uint32_t x = 0; x < 100; ++x) {
      const uint64_t o = surface::element_offset(image, p, 0, 0, 0, x, y).value();
      distinct &= o < 21504 && !used[o / 4];
      if (o < 21504) used[o / 4] = true;
    }
  CHECK(distinct);
  // Compressed (ETC, 4 x 4 blocks of 8 bytes) 64 x 64: tiles of 4 x 4 blocks.
  image.element.block_width = image.element.block_height = 4;
  image.element.bytes = 8;
  image.width = image.height = 64;
  p = surface::plan(image).value();
  CHECK(p.levels[0].row_stride == 512 && p.levels[0].surface_stride == 2048);
  CHECK(surface::element_offset(image, p, 0, 0, 0, 5, 6).value() == 512 + 128 + 13 * 8);
  image.layout = Layout::kAfbc;   // AFBC of a compressed format
  CHECK(!surface::plan(image).has_value());

  // CRC after level 0 of a 1080p target.
  image = surface::ImageDesc{};
  image.element.bytes = 4;
  image.width = 1920;
  image.height = 1080;
  image.crc = true;
  p = surface::plan(image).value();
  CHECK(p.has_crc && p.crc_offset == 8294400 && p.crc_row_stride == 960 && p.crc_bytes == 64 + 960 * 68 && p.total_bytes == 8359936);
  image.layers = 2;
  CHECK(!surface::plan(image).has_value());
  image.layers = 1;
  image.samples = 4;
  CHECK(!surface::plan(image).has_value());

  // AFBC RGBA8 100 x 40: 7 x 3 superblocks.
  image = surface::ImageDesc{};
  image.layout = Layout::kAfbc;
  image.element.bytes = 4;
  image.width = 100;
  image.height = 40;
  p = surface::plan(image).value();
  CHECK(p.levels[0].afbc_header_bytes == 336 && p.levels[0].row_stride == 112 && p.levels[0].afbc_body_offset == 384);
  CHECK(p.levels[0].afbc_body_bytes == 21504 && p.levels[0].surface_stride == 21888);
  CHECK(!surface::element_offset(image, p, 0, 0, 0, 0, 0).has_value());

  // 3D: slices surface_stride apart, depth halves per level.
  image = surface::ImageDesc{};
  image.element.bytes = 4;
  image.width = image.height = 16;
  image.depth = 8;
  image.levels = 2;
  p = surface::plan(image).value();
  CHECK(p.levels[0].surface_stride == 1024 && p.levels[0].bytes == 8192 && p.levels[1].depth == 4 && p.levels[1].row_stride == 64);
  CHECK(p.levels[1].bytes == 2048 && surface::element_offset(image, p, 1, 0, 3, 0, 0).value() == 8192 + 3 * 512);
  image.layers = 2;
  CHECK(!surface::plan(image).has_value());
  // Multisampled: samples surface_stride apart.
  image = surface::ImageDesc{};
  image.element.bytes = 4;
  image.width = image.height = 16;
  image.samples = 4;
  p = surface::plan(image).value();
  CHECK(p.levels[0].bytes == 4 * 1024 && surface::element_offset(image, p, 0, 0, 3, 0, 0).value() == 3 * 1024);
  image.samples = 3;
  CHECK(!surface::plan(image).has_value());
  // More levels than the size allows, zero sizes, odd alignments.
  image = surface::ImageDesc{};
  image.levels = 2;
  CHECK(!surface::plan(image).has_value());
  image.levels = 1;
  image.width = 0;
  CHECK(!surface::plan(image).has_value());
  image.width = 1;
  image.element.alignment = 3;   // does not divide 4
  CHECK(!surface::plan(image).has_value());
  // A 3-byte pixel (RGB8): rows still 64-byte multiples.
  image = surface::ImageDesc{};
  image.element.bytes = 3;
  image.element.alignment = 1;
  image.width = 10;
  p = surface::plan(image).value();
  CHECK(p.levels[0].row_stride == 64);

  // Imported layouts (9.7).
  surface::Element rgba8;
  CHECK(surface::imported_layout_ok(rgba8, Layout::kLinear, 10, 40, 0));
  CHECK(!surface::imported_layout_ok(rgba8, Layout::kLinear, 10, 42, 0));
  CHECK(!surface::imported_layout_ok(rgba8, Layout::kLinear, 10, 36, 0));
  CHECK(!surface::imported_layout_ok(rgba8, Layout::kLinear, 10, 40, 2));
  CHECK(surface::imported_layout_ok(rgba8, Layout::kUInterleaved, 10, 1024, 0) && !surface::imported_layout_ok(rgba8, Layout::kUInterleaved, 17, 1024, 0));
  surface::Element rgb8;
  rgb8.bytes = 3;
  rgb8.alignment = 1;
  CHECK(surface::imported_layout_ok(rgb8, Layout::kLinear, 10, 31, 1));
  CHECK(!surface::imported_layout_ok(rgba8, Layout::kAfbc, 10, 64, 0));

  // AFBC formats (11.11).
  CHECK(surface::afbc_mode("B8G8R8A8_SRGB", 13) == surface::AfbcMode::kR8G8B8A8);
  CHECK(surface::afbc_mode("Z16_UNORM", 9) == surface::AfbcMode::kR8G8);
  CHECK(surface::afbc_mode("Z24_UNORM_S8_UINT", 17) == surface::AfbcMode::kR8G8B8A8);
  CHECK(surface::afbc_mode("R16_UNORM", 9) == surface::AfbcMode::kNone);
  CHECK(surface::afbc_mode("R11G11B10_FLOAT", 15) == surface::AfbcMode::kNone);
  CHECK(surface::afbc_mode("S8_UINT", 7) == surface::AfbcMode::kNone);
  CHECK(surface::afbc_mode("R8_UNORM", 7) == surface::AfbcMode::kNone);   // a prefix is not a match
  CHECK(surface::afbc_mode(nullptr, 0) == surface::AfbcMode::kNone);
  CHECK(surface::afbc_ytr_allowed(surface::AfbcMode::kR8G8B8A8) && !surface::afbc_ytr_allowed(surface::AfbcMode::kR8G8));
}

int main() {
  test_tiler();
  test_local_storage();
  test_blend_table();
  test_blend_target();
  test_surface();
  if (g_failed != 0) {
    printf("MaliMidgardRenderStateTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliMidgardRenderStateTest: all passed\n");
  return 0;
}
