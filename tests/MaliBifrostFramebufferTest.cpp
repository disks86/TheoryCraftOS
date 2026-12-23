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

// The framebuffer descriptor of a render pass (MaliBifrostFramebuffer, MaliBifrostClear; docs/Hardware/Arm/MaliBifrost.md section 11 "Framebuffer
// descriptor"): tile size selection worked by hand for the chips' tile-buffer sizes (both architectures, MSAA, several targets, missing targets, the v7
// doubling and downscaling, the 16 x 16 clamp), Internal Buffer Offsets and the colour allocation, the CRC rules (which target, read / write / zero-fill,
// forced clean-tile writes, v6's 1600-byte budget, AFBC superblocks, partial passes), empty-tile elimination, the v7 CRC clear colour against the
// document's hash, clean-tile writes and issue TSIX-2033, the descriptor bit for bit (parameters, ZS / CRC extension, linear / u-interleaved / AFBC
// targets, unused slots) and the tagged pointer, the fragment job, the clear-colour packing against host float arithmetic (UNORM, dithered, sRGB, raw
// float / integer / normalized pixels, R11G11B10F), and every refusal.
#include <math.h>
#include <initializer_list>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostClear.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDescriptorPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDispatch.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostFramebuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostTilerJobs.hpp"

using namespace hardware;
using namespace hardware::mali_bifrost;
using graphics::Format;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t bits_of(float f) {
  uint32_t b = 0;
  memcpy(&b, &f, 4);
  return b;
}
uint32_t word(const uint8_t* bytes, uint32_t index) {
  uint32_t w = 0;
  memcpy(&w, bytes + 4 * index, 4);
  return w;
}
uint64_t dword(const uint8_t* bytes, uint32_t index) { return uint64_t{word(bytes, index)} | uint64_t{word(bytes, index + 1)} << 32; }

// --- clear colours ------------------------------------------------------------------------------------------------------------------------------

float saturate(float f) { return f != f ? 0.0f : f < 0 ? 0.0f : f > 1 ? 1.0f : f; }
uint32_t ref_unorm(float f, uint32_t scale) { return static_cast<uint32_t>(nearbyintf(saturate(f) * static_cast<float>(scale))); }
double srgb(double x) { return x < 0.0031308 ? 12.92 * x : 1.055 * pow(x, 1 / 2.4) - 0.055; }

void test_clear_unorm() {
  // The conversion against the host's float arithmetic for many values and scales.
  srand(7);
  for (uint32_t i = 0; i < 20000; ++i) {
    const float f = static_cast<float>(rand()) / RAND_MAX * 1.4f - 0.2f;
    for (uint32_t scale : {1u, 3u, 15u, 31u, 63u, 255u, 1020u, 1023u, 240u, 496u, 65535u}) CHECK(unorm_from_float_bits(bits_of(f), scale) == ref_unorm(f, scale));
  }
  CHECK(unorm_from_float_bits(0x7FC00000u, 255) == 0 && unorm_from_float_bits(bits_of(-0.0f), 255) == 0 && unorm_from_float_bits(bits_of(INFINITY), 255) == 255);
  CHECK(unorm_from_float_bits(bits_of(0.5f), 255) == 128);   // 127.5 rounds to even

  // sRGB: the table against the formula (values within 1e-4 of a code boundary are left out).
  for (uint32_t i = 0; i < 40000; ++i) {
    const float f = static_cast<float>(rand()) / RAND_MAX;
    const double e = srgb(f) * 255;
    if (fabs(e - floor(e) - 0.5) < 1e-4) continue;
    CHECK(srgb_encode_8bit(bits_of(f)) == static_cast<uint32_t>(floor(e + 0.5)));
  }
  CHECK(srgb_encode_8bit(bits_of(0.0f)) == 0 && srgb_encode_8bit(bits_of(1.0f)) == 255 && srgb_encode_8bit(bits_of(2.0f)) == 255);
  CHECK(srgb_encode_8bit(bits_of(-1.0f)) == 0 && srgb_encode_8bit(0x7FC00000u) == 0);
  CHECK(srgb_encode_8bit(bits_of(0.5f)) == 188);   // 0.7354 x 255 = 187.5... -> 188

  uint32_t out[4];
  const uint32_t rgba[4] = {bits_of(0.2f), bits_of(0.4f), bits_of(0.6f), bits_of(0.8f)};
  // RGBA8 and BGRA8: R in the low byte whatever the memory order, the word in all four Color words.
  for (Format f : {Format::R8G8B8A8Unorm, Format::B8G8R8A8Unorm}) {
    CHECK(pack_clear_color(*find_format(f), rgba, false, out));
    const uint32_t expect = ref_unorm(0.2f, 255) | ref_unorm(0.4f, 255) << 8 | ref_unorm(0.6f, 255) << 16 | ref_unorm(0.8f, 255) << 24;
    CHECK(out[0] == expect && out[1] == expect && out[2] == expect && out[3] == expect);
    // RGBA8 has no fraction bits: dithered gives the same word.
    uint32_t dithered[4];
    CHECK(pack_clear_color(*find_format(f), rgba, true, dithered) && dithered[0] == expect);
  }
  // R8: no alpha, so alpha is 1.0 in the tile buffer; G and B keep what was given.
  CHECK(pack_clear_color(*find_format(Format::R8Unorm), rgba, false, out) && out[0] >> 24 == 255 && (out[0] & 0xFF) == 51);
  // sRGB: the colour channels encoded, alpha linear.
  CHECK(pack_clear_color(*find_format(Format::R8G8B8A8Srgb), rgba, false, out));
  CHECK(out[0] == (srgb_encode_8bit(rgba[0]) | srgb_encode_8bit(rgba[1]) << 8 | srgb_encode_8bit(rgba[2]) << 16 | ref_unorm(0.8f, 255) << 24));
  CHECK((out[0] & 0xFF) == 124);   // srgb(0.2) = 0.4845 -> 123.6
  // RGB565, internal R5G6B5A0: R 5.5, G 6.4, B 5.5, A 0.2 (no alpha bits: 0).
  CHECK(pack_clear_color(*find_format(Format::B5G6R5Unorm), rgba, false, out));
  CHECK(out[0] == (ref_unorm(0.2f, 31) << 5 | (ref_unorm(0.4f, 63) << 4) << 10 | (ref_unorm(0.6f, 31) << 5) << 20));
  CHECK(pack_clear_color(*find_format(Format::B5G6R5Unorm), rgba, true, out));
  CHECK(out[0] == (ref_unorm(0.2f, 31 << 5) | ref_unorm(0.4f, 63 << 4) << 10 | ref_unorm(0.6f, 31 << 5) << 20));
  // RGBA4, internal 4.4 per channel; RGB5A1 5.5 / 1.1; RGB10A2 10 / 2 with no fraction.
  CHECK(pack_clear_color(*find_format(Format::B4G4R4A4Unorm), rgba, true, out));
  CHECK(out[0] == (ref_unorm(0.2f, 240) | ref_unorm(0.4f, 240) << 8 | ref_unorm(0.6f, 240) << 16 | ref_unorm(0.8f, 240) << 24));
  CHECK(pack_clear_color(*find_format(Format::B5G5R5A1Unorm), rgba, false, out));
  CHECK(out[0] == (ref_unorm(0.2f, 31) << 5 | ref_unorm(0.4f, 31) << 15 | ref_unorm(0.6f, 31) << 25 | ref_unorm(0.8f, 1) << 31));
  CHECK(pack_clear_color(*find_format(Format::R10G10B10A2Unorm), rgba, true, out));
  CHECK(out[0] == (ref_unorm(0.2f, 1023) | ref_unorm(0.4f, 1023) << 10 | ref_unorm(0.6f, 1023) << 20 | ref_unorm(0.8f, 3) << 30));
}

// The nearest unsigned small float (ties to even) by searching all codes.
uint32_t ref_small_float(float f, uint32_t mantissa_bits) {
  uint32_t best = 0;
  double best_error = 1e300;
  for (uint32_t code = 0; code < (31u << mantissa_bits); ++code) {
    const uint32_t e = code >> mantissa_bits, m = code & ((1u << mantissa_bits) - 1);
    const double value = e == 0 ? ldexp(m, -14 - static_cast<int>(mantissa_bits)) : ldexp(1.0 + ldexp(m, -static_cast<int>(mantissa_bits)), static_cast<int>(e) - 15);
    const double error = fabs(value - f);
    if (error < best_error || (error == best_error && (code & 1) == 0)) {
      best = code;
      best_error = error;
    }
  }
  return best;
}

void test_clear_raw() {
  uint32_t out[4];
  // RGBA16F: binary16 values, the 8-byte pixel repeated.
  const uint32_t half_rgba[4] = {bits_of(1.0f), bits_of(0.5f), bits_of(-2.0f), bits_of(70000.0f)};
  CHECK(pack_clear_color(*find_format(Format::R16G16B16A16Float), half_rgba, false, out));
  CHECK(out[0] == (0x3C00u | 0x3800u << 16) && out[1] == (0xC000u | 0x7C00u << 16) && out[2] == out[0] && out[3] == out[1]);
  // R32F and RG32F.
  const uint32_t f32[4] = {bits_of(3.25f), bits_of(-1.5f), 0, 0};
  CHECK(pack_clear_color(*find_format(Format::R32Float), f32, false, out) && out[0] == bits_of(3.25f) && out[3] == bits_of(3.25f));
  CHECK(pack_clear_color(*find_format(Format::R32G32Float), f32, false, out) && out[0] == bits_of(3.25f) && out[1] == bits_of(-1.5f) && out[2] == out[0]);
  // Integers: rounded toward zero and saturated; one- and two-byte pixels fill a word first.
  const uint32_t ints[4] = {bits_of(300.0f), bits_of(-3.7f), bits_of(7.9f), bits_of(-100000.0f)};
  CHECK(pack_clear_color(*find_format(Format::R8Uint), ints, false, out) && out[0] == 0xFFFFFFFFu && out[3] == 0xFFFFFFFFu);
  const uint32_t neg[4] = {bits_of(-3.7f), 0, 0, 0};
  CHECK(pack_clear_color(*find_format(Format::R8Sint), neg, false, out) && out[0] == 0xFDFDFDFDu);
  CHECK(pack_clear_color(*find_format(Format::R16G16B16A16Sint), ints, false, out) && out[0] == (300u | 0xFFFDu << 16) && out[1] == (7u | 0x8000u << 16));
  CHECK(pack_clear_color(*find_format(Format::R32G32B32A32Uint), ints, false, out) && out[0] == 300 && out[1] == 0 && out[2] == 7 && out[3] == 0);
  CHECK(pack_clear_color(*find_format(Format::R10G10B10A2Uint), ints, false, out) && out[0] == (300u | 0u << 10 | 7u << 20 | 0u << 30));
  // Normalized 16-bit and signed.
  const uint32_t norm[4] = {bits_of(-1.0f), bits_of(0.5f), bits_of(2.0f), bits_of(-0.25f)};
  CHECK(pack_clear_color(*find_format(Format::R16Snorm), norm, false, out) && out[0] == 0x80018001u);
  CHECK(pack_clear_color(*find_format(Format::R16G16B16A16Unorm), norm, false, out) && out[0] == (0u | 32768u << 16) && out[1] == 65535u);
  CHECK(pack_clear_color(*find_format(Format::R8G8B8A8Snorm), norm, false, out) && out[0] == (0x81u | 64u << 8 | 127u << 16 | 0xE0u << 24));
  // R11G11B10F.
  const uint32_t one[4] = {bits_of(1.0f), bits_of(1.0f), bits_of(1.0f), 0};
  CHECK(pack_clear_color(*find_format(Format::R11G11B10Float), one, false, out) && out[0] == (0x3C0u | 0x3C0u << 11 | 0x1E0u << 22));
  CHECK(unsigned_small_float(bits_of(0.0f), 6) == 0 && unsigned_small_float(bits_of(-1.0f), 6) == 0 && unsigned_small_float(bits_of(-0.0f), 5) == 0);
  CHECK(unsigned_small_float(bits_of(INFINITY), 6) == 0x7C0 && unsigned_small_float(bits_of(1e10f), 5) == 0x3E0);
  CHECK(unsigned_small_float(0x7FC00000u, 6) == 0x7E0 && unsigned_small_float(0x7FC00000u, 5) == 0x3F0);
  CHECK(unsigned_small_float(bits_of(65024.0f), 6) == 0x7BF && unsigned_small_float(bits_of(65535.0f), 6) == 0x7C0);
  srand(11);
  for (uint32_t i = 0; i < 3000; ++i) {
    const float f = ldexpf(static_cast<float>(rand()) / RAND_MAX, rand() % 39 - 24);
    CHECK(unsigned_small_float(bits_of(f), 6) == ref_small_float(f, 6));
    CHECK(unsigned_small_float(bits_of(f), 5) == ref_small_float(f, 5));
  }
  // Ties go to even: the smallest denormal and 1.5 of it.
  CHECK(unsigned_small_float(bits_of(ldexpf(1.0f, -21)), 6) == 0 && unsigned_small_float(bits_of(ldexpf(1.5f, -20)), 6) == 2);
  // Refusals: no target.
  CHECK(!pack_clear_color(*find_format(Format::Bc1Unorm), one, false, out));
  CHECK(!pack_clear_color(*find_format(Format::D32Float), one, false, out));
  CHECK(!pack_clear_color(*find_format(Format::R32G32B32Float), one, false, out));
}

// --- tile size -----------------------------------------------------------------------------------------------------------------------------------

void test_tile_size() {
  TileSizeChoice t;
  const FormatInfo* rgba8 = find_format(Format::R8G8B8A8Unorm);
  const FormatInfo* rgba16f = find_format(Format::R16G16B16A16Float);
  const FormatInfo* rgba32f = find_format(Format::R32G32B32A32Float);
  TileTarget one[1] = {{rgba8}};
  // G52 (v7, 16 KiB colour, 8 KiB depth), RGBA8, one sample: 8192 >> 2 = 2048, clamped to 256 (16 x 16); allocation 4 x 256.
  CHECK(select_tile_size(7, 16384, 8192, ArrayView<const TileTarget>(one), 1, false, &t));
  CHECK(t.pixels == 256 && t.width == 16 && t.height == 16 && t.color_bytes_per_pixel == 4 && t.color_buffer_allocation == 1024);
  // G71 (v6, 4 KiB / 4 KiB), 4 samples: 16 bytes a pixel, 4096 >> 4 = 256.
  CHECK(select_tile_size(6, 4096, 4096, ArrayView<const TileTarget>(one), 4, false, &t) && t.pixels == 256 && t.color_buffer_allocation == 4096);
  // G71, 16 samples of RGBA32F: 256 bytes a pixel -> 16 pixels (4 x 4); depth allows 64. v6 never doubles.
  TileTarget wide[1] = {{rgba32f}};
  CHECK(select_tile_size(6, 4096, 4096, ArrayView<const TileTarget>(wide), 16, false, &t));
  CHECK(t.pixels == 16 && t.width == 4 && t.height == 4 && t.color_bytes_per_pixel == 256 && t.color_buffer_allocation == 4096);
  // G31 (v7, 8 KiB / 8 KiB): half of 8192 >> 8 = 16, not below 16; downscaling doubles to 32 (8 x 4).
  CHECK(select_tile_size(7, 8192, 8192, ArrayView<const TileTarget>(wide), 16, false, &t) && t.pixels == 16);
  CHECK(select_tile_size(7, 8192, 8192, ArrayView<const TileTarget>(wide), 16, true, &t) && t.pixels == 32 && t.width == 8 && t.height == 4);
  // Eight RGBA32F targets at 16 samples: 2048 bytes -> 2 pixels, doubled to 4 on v7.
  TileTarget eight[8];
  for (TileTarget& e : eight) e.format = rgba32f;
  CHECK(select_tile_size(7, 8192, 8192, ArrayView<const TileTarget>(eight), 16, false, &t) && t.pixels == 4 && t.width == 2 && t.height == 2);
  CHECK(select_tile_size(6, 4096, 4096, ArrayView<const TileTarget>(eight), 16, false, &t) && t.pixels == 2 && t.width == 2 && t.height == 1);
  // A missing target counts 4 bytes a sample; RGBA16F 8: 4 + 8 + 4 = 16 -> 4096 >> 4.
  TileTarget mixed[3] = {{rgba8}, {rgba16f}, {nullptr}};
  CHECK(select_tile_size(6, 4096, 4096, ArrayView<const TileTarget>(mixed), 1, false, &t) && t.pixels == 256 && t.color_bytes_per_pixel == 16);
  // The depth budget limits: 16 samples x 4 bytes = 64 -> 4096 >> 6 = 64 while colour would allow 256.
  CHECK(select_tile_size(6, 65536, 4096, ArrayView<const TileTarget>(one), 16, false, &t) && t.pixels == 64 && t.width == 8 && t.height == 8);
  // Refusals.
  CHECK(!select_tile_size(5, 4096, 4096, ArrayView<const TileTarget>(one), 1, false, &t));
  CHECK(!select_tile_size(7, 4096, 4096, ArrayView<const TileTarget>(), 1, false, &t));
  CHECK(!select_tile_size(7, 4096, 4096, ArrayView<const TileTarget>(one), 0, false, &t));
  CHECK(!select_tile_size(7, 0, 4096, ArrayView<const TileTarget>(one), 1, false, &t));
  TileTarget compressed[1] = {{find_format(Format::Bc1Unorm)}};
  CHECK(!select_tile_size(7, 4096, 4096, ArrayView<const TileTarget>(compressed), 1, false, &t));
  TileTarget nine[9];
  CHECK(!select_tile_size(7, 4096, 4096, ArrayView<const TileTarget>(nine), 1, false, &t));
}

// --- framebuffer ---------------------------------------------------------------------------------------------------------------------------------

ColorTarget linear_target(Format format, uint64_t base, uint32_t width) {
  ColorTarget t;
  t.format = find_format(format);
  t.layout = ImageLayout::Linear;
  t.base = base;
  t.row_stride = width * t.format->block_bytes;
  t.surface_stride = t.row_stride * 64;
  return t;
}

FramebufferRequest basic_request(uint32_t arch) {
  FramebufferRequest r;
  r.arch = arch;
  r.color_tile_buffer_bytes = arch == 7 ? 16384 : 4096;
  r.depth_tile_buffer_bytes = arch == 7 ? 8192 : 4096;
  r.width = 256;
  r.height = 128;
  r.max_x = 255;
  r.max_y = 127;
  r.sample_positions = 0x100000;
  r.tiler_context = 0x200000;
  r.colors[0] = linear_target(Format::B8G8R8A8Unorm, 0x1000000, 256);
  r.color_count = 1;
  return r;
}

void test_crc_rules() {
  FramebufferPlan plan;
  // v7, one target with a valid CRC buffer: read and write, empty tiles both ways, the target keeps valid checksums.
  FramebufferRequest r = basic_request(7);
  r.colors[0].crc_base = 0x1800000;
  r.colors[0].crc_row_stride = 128;
  r.colors[0].crc_valid = true;
  CHECK(plan_framebuffer(r, &plan) == FramebufferError::None);
  CHECK(plan.crc_target == 0 && plan.crc_read && plan.crc_write && !plan.zero_crc_buffer && plan.empty_tile_read && plan.empty_tile_write);
  CHECK(plan.crc_valid_after[0] && plan.zs_crc_extension && !plan.clean_tile[0]);
  // Not valid, CPU-visible: zero-filled, then read and write.
  r.colors[0].crc_valid = false;
  r.colors[0].crc_cpu_visible = true;
  CHECK(plan_framebuffer(r, &plan) == FramebufferError::None && plan.zero_crc_buffer && plan.crc_read && plan.crc_write && plan.crc_valid_after[0]);
  // Not valid, not visible: write only with clean-tile write forced, and TSIX-2033 turns an INTERSECT pre-frame into ALWAYS.
  r.colors[0].crc_cpu_visible = false;
  r.frame_shaders.pre_frame0 = desc::common::pre_post_frame_shader_mode::kIntersect;
  r.frame_shaders.pre_frame1 = desc::common::pre_post_frame_shader_mode::kIntersect;
  r.frame_shaders.post_frame = desc::common::pre_post_frame_shader_mode::kIntersect;
  r.frame_shaders.dcds = 0x300000;
  CHECK(plan_framebuffer(r, &plan) == FramebufferError::None && !plan.crc_read && plan.crc_write && plan.clean_tile[0]);
  CHECK(plan.empty_tile_write && !plan.empty_tile_read && plan.crc_valid_after[0]);
  CHECK(plan.pre_frame0 == desc::common::pre_post_frame_shader_mode::kAlways && plan.pre_frame1 == desc::common::pre_post_frame_shader_mode::kAlways);
  CHECK(plan.post_frame == desc::common::pre_post_frame_shader_mode::kIntersect);
  // A partial pass cannot start a CRC buffer that is not valid: no CRC, the written target loses its checksums, INTERSECT stays.
  r.max_x = 100;
  CHECK(plan_framebuffer(r, &plan) == FramebufferError::None && plan.crc_target < 0 && !plan.crc_write && !plan.crc_valid_after[0]);
  CHECK(!plan.zs_crc_extension && plan.pre_frame0 == desc::common::pre_post_frame_shader_mode::kIntersect && !plan.empty_tile_write);
  // ... but a valid one is used.
  r.colors[0].crc_valid = true;
  CHECK(plan_framebuffer(r, &plan) == FramebufferError::None && plan.crc_target == 0 && plan.crc_read && plan.crc_write);
  r.max_x = 255;

  // v7, two targets: the first eligible one with valid checksums carries the CRC; the other target's buffer becomes invalid; no empty-tile read.
  r = basic_request(7);
  r.colors[1] = linear_target(Format::R8G8B8A8Unorm, 0x2000000, 256);
  r.colors[1].crc_base = 0x2800000;
  r.colors[1].crc_row_stride = 128;
  r.colors[1].crc_valid = true;
  r.colors[0].crc_base = 0x1800000;
  r.colors[0].crc_row_stride = 128;
  r.colors[0].crc_valid = false;
  r.color_count = 2;
  CHECK(plan_framebuffer(r, &plan) == FramebufferError::None && plan.crc_target == 1 && plan.crc_read && plan.empty_tile_write && !plan.empty_tile_read);
  CHECK(!plan.crc_valid_after[0] && plan.crc_valid_after[1]);
  // Neither valid: the first eligible one on a full pass.
  r.colors[1].crc_valid = false;
  CHECK(plan_framebuffer(r, &plan) == FramebufferError::None && plan.crc_target == 0 && !plan.crc_read && plan.clean_tile[0] && !plan.clean_tile[1]);
  // A target that is not written keeps its checksums.
  r.colors[1].write = false;
  r.colors[1].crc_valid = true;
  CHECK(plan_framebuffer(r, &plan) == FramebufferError::None && plan.crc_target == 0 && plan.crc_valid_after[1]);

  // Tiles smaller than 16 x 16 (16 samples of RGBA32F) take no CRC.
  r = basic_request(7);
  r.colors[0] = linear_target(Format::R32G32B32A32Float, 0x1000000, 256);
  r.colors[0].samples = 16;
  r.colors[0].crc_base = 0x1800000;
  r.colors[0].crc_row_stride = 128;
  r.colors[0].crc_valid = true;
  r.samples = 16;
  CHECK(plan_framebuffer(r, &plan) == FramebufferError::None && plan.tile.pixels < 256 && plan.crc_target < 0);

  // AFBC: 16 x 16 superblocks fit the tile, 32 x 8 do not (and force clean-tile writes: a partly written superblock would be corrupt).
  r = basic_request(7);
  ColorTarget afbc;
  afbc.format = find_format(Format::R8G8B8A8Unorm);
  afbc.layout = ImageLayout::Afbc;
  afbc.afbc_header = 0x1000000;
  afbc.afbc_body = 0x1002000;
  afbc.afbc_row_superblocks = 16;
  afbc.crc_base = 0x1800000;
  afbc.crc_row_stride = 128;
  afbc.crc_valid = true;
  r.colors[0] = afbc;
  CHECK(plan_framebuffer(r, &plan) == FramebufferError::None && plan.crc_target == 0 && !plan.clean_tile[0]);
  r.colors[0].afbc.wide = true;
  CHECK(plan_framebuffer(r, &plan) == FramebufferError::None && plan.crc_target < 0 && plan.clean_tile[0]);
  CHECK(!crc_eligible(r.colors[0], plan.tile));

  // v6: one CRC over every target in the first target's buffer, within 1600 bytes of writes per tile with several targets.
  r = basic_request(6);
  r.colors[0].crc_base = 0x1800000;
  r.colors[0].crc_row_stride = 128;
  r.colors[0].crc_valid = true;
  CHECK(plan_framebuffer(r, &plan) == FramebufferError::None && plan.crc_target == 0 && plan.crc_read && plan.empty_tile_read && plan.empty_tile_write);
  r.colors[1] = linear_target(Format::R8Unorm, 0x2000000, 256);   // 1024 + 256 bytes a tile
  r.color_count = 2;
  CHECK(plan_framebuffer(r, &plan) == FramebufferError::None && plan.crc_target == 0 && plan.crc_read);
  CHECK(!plan.empty_tile_read && !plan.empty_tile_write);   // v6: empty tiles only with one target
  r.colors[1] = linear_target(Format::R8G8B8A8Unorm, 0x2000000, 256);   // 2048 bytes
  CHECK(plan_framebuffer(r, &plan) == FramebufferError::None && plan.crc_target < 0 && !plan.crc_write);
  // v6 without valid checksums: only a full pass, write only, clean-tile forced.
  r.color_count = 1;
  r.colors[0].crc_valid = false;
  r.colors[0].crc_cpu_visible = true;   // (v6 cannot zero-fill)
  CHECK(plan_framebuffer(r, &plan) == FramebufferError::None && plan.crc_write && !plan.crc_read && !plan.zero_crc_buffer && plan.clean_tile[0]);
  r.min_y = 1;
  CHECK(plan_framebuffer(r, &plan) == FramebufferError::None && !plan.crc_write);
}

void test_crc_clear_color() {
  FramebufferRequest r = basic_request(7);
  r.colors[1] = linear_target(Format::R8G8B8A8Unorm, 0x2000000, 256);
  r.colors[2] = linear_target(Format::R8G8B8A8Unorm, 0x3000000, 256);
  r.color_count = 3;
  r.colors[0].clear = true;
  r.colors[2].clear = true;
  const uint32_t w0[4] = {0xFFFFFFFFu, 0x12345678u, 0, 0xDEADBEEFu}, w2[4] = {1, 2, 3, 4};
  memcpy(r.colors[0].clear_words, w0, sizeof(w0));
  memcpy(r.colors[2].clear_words, w2, sizeof(w2));
  r.colors[1].clear_words[0] = 99;   // not cleared: not hashed
  const uint64_t primes[4] = {16381, 16369, 16363, 16361};
  uint64_t hash = 0;
  for (uint32_t c = 0; c < 4; ++c) hash ^= primes[c] * w0[c] * 1;
  for (uint32_t c = 0; c < 4; ++c) hash ^= primes[c] * w2[c] * 3;
  const uint64_t value = crc_clear_color(r);
  CHECK(value == ((uint64_t{1} << 62) | hash << 16));
  CHECK((value >> 63) == 0 && ((value >> 62) & 1) == 1 && (value & 0xFFFF) == 0);
  // Nothing cleared: only bit 62.
  r.colors[0].clear = r.colors[2].clear = false;
  CHECK(crc_clear_color(r) == uint64_t{1} << 62);
}

void test_descriptor_v7() {
  // Two targets (BGRA8 linear cleared with CRC, RGBA16F u-interleaved), an unused third, D32 depth with a separate S8 stencil, 4 samples.
  FramebufferRequest r = basic_request(7);
  r.samples = 4;
  r.colors[0].samples = 4;
  r.colors[0].surface_stride = 0x8000;
  r.colors[0].clear = true;
  r.colors[0].dithered = true;
  const uint32_t clear_rgba[4] = {bits_of(1.0f), bits_of(0.0f), bits_of(0.5f), bits_of(1.0f)};
  CHECK(pack_clear_color(*r.colors[0].format, clear_rgba, true, r.colors[0].clear_words));
  r.colors[0].crc_base = 0x1800000;
  r.colors[0].crc_row_stride = 128;
  r.colors[0].crc_valid = true;
  r.colors[1].format = find_format(Format::R16G16B16A16Float);
  r.colors[1].layout = ImageLayout::UInterleaved;
  r.colors[1].base = 0x4000000;
  r.colors[1].row_stride = 256 * 8 * 16;
  r.colors[1].surface_stride = 0;
  r.colors[1].samples = 1;   // resolved on writeback
  r.color_count = 3;         // colors[2] stays unused
  r.zs.depth = true;
  r.zs.format = DepthFormat::D32;
  r.zs.samples = 4;
  r.zs.base = 0x5000000;
  r.zs.row_stride = 1024;
  r.zs.surface_stride = 0x20000;
  r.zs.depth_clear = true;
  r.zs.depth_clear_bits = bits_of(0.75f);
  r.zs.stencil = true;
  r.zs.separate_stencil = true;
  r.zs.stencil_base = 0x6000000;
  r.zs.stencil_row_stride = 256;
  r.zs.stencil_surface_stride = 0x8000;
  r.zs.stencil_clear = true;
  r.zs.stencil_clear_value = 0x5A;
  r.min_x = 16;
  r.min_y = 32;
  r.max_x = 255;
  r.max_y = 127;
  FramebufferPlan plan;
  CHECK(plan_framebuffer(r, &plan) == FramebufferError::None);
  // 4 + 8 + 4 bytes x 4 samples = 64 -> (16384 / 2) >> 6 = 128 pixels (16 x 8); no CRC with that tile.
  CHECK(plan.tile.pixels == 128 && plan.tile.width == 16 && plan.tile.height == 8 && plan.tile.color_buffer_allocation == 8192);
  CHECK(plan.internal_offset[0] == 0 && plan.internal_offset[1] == 4 * 128 * 4 && plan.internal_offset[2] == (4 + 8) * 128 * 4);
  CHECK(plan.crc_target < 0 && plan.zs_crc_extension && plan.zs_clean_tile && plan.s_clean_tile && plan.clean_tile[0] && !plan.clean_tile[1]);
  CHECK(plan.descriptor_bytes == 128 + 64 + 3 * 64);
  alignas(64) uint8_t fb[512];
  memset(fb, 0xEE, sizeof(fb));
  uint64_t pointer = 0;
  const uint64_t va = 0x7000040;
  CHECK(write_framebuffer(ByteView(fb), va, r, plan, &pointer) == FramebufferError::None);
  CHECK(pointer == (va | 1 | 1u << 1 | 2u << 2));
  CHECK(fb[plan.descriptor_bytes] == 0xEE);
  // Framebuffer Parameters (words from MaliBifrost.Descriptors.md).
  CHECK(dword(fb, 4) == 0x100000 + 2 * 256);   // Sample Locations: the rotated-4x block
  CHECK(word(fb, 8) == (255u | 127u << 16));    // width - 1, height - 1
  CHECK(word(fb, 9) == (16u | 32u << 16) && word(fb, 10) == (255u | 127u << 16));
  // Word 11: sample count log2 [2:0] = 2, pattern [5:3] = 2, tie-break [8:6] = 2 (-180 in, 0 out), tile size log2 [12:9] = 7, RT count - 1
  // [22:19] = 2, allocation >> 10 [31:24] = 8.
  CHECK(word(fb, 11) == (2u | 2u << 3 | 2u << 6 | 7u << 9 | 2u << 19 | 8u << 24));
  // Word 12: S clear [7:0], S write [8], Z internal D32 [17:16] = 2, Z write [18], extension [21]; no CRC or empty tiles.
  CHECK(word(fb, 12) == (0x5Au | 1u << 8 | 2u << 16 | 1u << 18 | 1u << 21));
  CHECK(word(fb, 13) == bits_of(0.75f) && dword(fb, 14) == 0x200000);
  for (uint32_t i = 64; i < 128; ++i) CHECK(fb[i] == 0);   // padding
  // Extension at 128: ZS target (write format D32 = 14, block linear = 2, MSAA multiple = 2 at [9:8], clean tile [10]); S target (clean [10],
  // write format S8 [19:16], block linear [23:20], MSAA [25:24]); bases and strides.
  const uint8_t* ext = fb + 128;
  CHECK(word(ext, 3) == (14u | 2u << 4 | 2u << 8 | 1u << 10 | 1u << 16 | 2u << 20 | 2u << 24));
  CHECK(dword(ext, 4) == 0x5000000 && word(ext, 6) == 1024 && word(ext, 7) == 0x20000);
  CHECK(dword(ext, 8) == 0x6000000 && word(ext, 10) == 256 && word(ext, 11) == 0x8000);
  CHECK(dword(ext, 0) == 0 && word(ext, 2) == 0 && dword(ext, 12) == 0);   // no CRC
  // Target 0 at 192: BGRA8 linear, dithered, sRGB off, 4 samples written as multiple.
  const uint8_t* rt0 = fb + 192;
  uint32_t swizzle = 0;
  CHECK(swizzle_bits(r.colors[0].format->memory, &swizzle));
  CHECK(word(rt0, 0) == (0u << 4 | 1u << 25 | 1u << 26));   // offset 0, dithered clear, internal RGBA8 (1)
  CHECK(word(rt0, 1) == (1u | 19u << 3 | 2u << 8 | 2u << 12 | 1u << 15 | swizzle << 16 | 1u << 31));   // write, R8G8B8A8, linear, multiple, dither
  CHECK(dword(rt0, 8) == 0x1000000 && word(rt0, 10) == 1024 && word(rt0, 11) == 0x8000);
  CHECK(word(rt0, 12) == r.colors[0].clear_words[0] && word(rt0, 15) == r.colors[0].clear_words[3]);
  CHECK(word(rt0, 12) == (255u | 0u << 8 | 128u << 16 | 255u << 24));
  // Target 1: RGBA16F raw (RAW64 internal 35, writeback RAW64 5), u-interleaved (1), averaged into one sample.
  const uint8_t* rt1 = fb + 256;
  CHECK(word(rt1, 0) == ((2048u >> 4) << 4 | 35u << 26));
  CHECK(((word(rt1, 1) >> 3) & 31) == 5 && ((word(rt1, 1) >> 8) & 15) == 1 && ((word(rt1, 1) >> 12) & 3) == 1 && (word(rt1, 1) >> 31) == 0);
  CHECK(dword(rt1, 8) == 0x4000000 && word(rt1, 10) == 256 * 8 * 16);
  // Target 2 unused: offset, RGBA8, dithering, u-interleaved writeback block, nothing written.
  const uint8_t* rt2 = fb + 320;
  CHECK(word(rt2, 0) == ((6144u >> 4) << 4 | 1u << 26) && word(rt2, 1) == (1u << 8 | 1u << 15));
  for (uint32_t i = 8; i < 64; ++i) CHECK(rt2[i] == 0);

  // The fragment job: tile bounds and the pointer.
  alignas(64) uint8_t job[64];
  CHECK(write_fragment_job(ByteView(job), fragment_job_header(), r, pointer));
  CHECK(((word(job, 4) >> 1) & 0x7F) == 9 && (word(job, 4) >> 16) == 1);
  CHECK(word(job, 8) == (1u | 2u << 16) && word(job, 9) == (15u | 7u << 16) && dword(job, 10) == pointer && dword(job, 12) == 0);
  CHECK(!write_fragment_job(ByteView(job), JobHeader{}, r, pointer));      // a Null header
  CHECK(!write_fragment_job(ByteView(job), fragment_job_header(), r, 0));  // not a framebuffer pointer
  CHECK(!write_fragment_job(ByteView(job).first(63), fragment_job_header(), r, pointer));

  // A view shorter than the plan, or an unaligned address, writes nothing.
  memset(fb, 0xEE, sizeof(fb));
  CHECK(write_framebuffer(ByteView(fb).first(plan.descriptor_bytes - 1), va, r, plan, &pointer) == FramebufferError::ShortView);
  CHECK(write_framebuffer(ByteView(fb), va + 32, r, plan, &pointer) == FramebufferError::BadArguments && fb[0] == 0xEE);
  FramebufferPlan altered = plan;
  altered.descriptor_bytes -= 64;
  CHECK(write_framebuffer(ByteView(fb), va, r, altered, &pointer) == FramebufferError::BadArguments);
}

void test_descriptor_crc_and_afbc() {
  // v7 AFBC target with tiled headers and a valid CRC buffer, D24S8 AFBC depth: the CRC part (render target, clear colour) shares the extension.
  FramebufferRequest r = basic_request(7);
  ColorTarget& t = r.colors[0];
  t = ColorTarget();
  t.format = find_format(Format::R8G8B8A8Srgb);
  t.layout = ImageLayout::Afbc;
  t.afbc.tiled_headers = true;
  t.afbc.split = true;
  t.afbc.ytr = true;
  t.afbc_header = 0x1000000;
  t.afbc_body = 0x1004000;
  t.afbc_row_superblocks = 16;
  t.crc_base = 0x1800040;
  t.crc_row_stride = 192;
  t.crc_valid = true;
  t.clear = true;
  const uint32_t black[4] = {0, 0, 0, bits_of(1.0f)};
  CHECK(pack_clear_color(*t.format, black, false, t.clear_words));
  r.zs.depth = true;
  r.zs.format = DepthFormat::D24S8;
  r.zs.layout = ImageLayout::Afbc;
  r.zs.base = 0x5000000;
  r.zs.afbc_body = 0x5004000;
  r.zs.afbc_row_superblocks = 16;
  r.zs.stencil = true;
  r.zs.depth_write = false;
  r.zs.depth_preload = true;
  FramebufferPlan plan;
  CHECK(plan_framebuffer(r, &plan) == FramebufferError::None && plan.crc_target == 0 && plan.crc_read && plan.crc_write && plan.tile.pixels == 256);
  alignas(64) uint8_t fb[256];
  uint64_t pointer = 0;
  CHECK(write_framebuffer(ByteView(fb), 0x7000000, r, plan, &pointer) == FramebufferError::None && pointer == (0x7000000u | 3u));
  // Parameters word 12: S write [8] (the D24S8 stencil), Z internal D24 (1), preload [19], extension [21], empty tile read/write [28]/[29], CRC
  // read/write [30]/[31].
  CHECK(word(fb, 12) == (1u << 8 | 1u << 16 | 1u << 19 | 1u << 21 | 1u << 28 | 1u << 29 | 1u << 30 | 1u << 31));
  const uint8_t* ext = fb + 128;
  CHECK(dword(ext, 0) == 0x1800040 && word(ext, 2) == 192 && dword(ext, 12) == crc_clear_color(r));
  // Word 3: ZS write format D24S8 (5) [3:0], block AFBC (12) [7:4], MSAA single, CRC render target 0 in [13:11]; no reverse order with 16 x 16 tiles.
  CHECK(word(ext, 3) == (5u | 12u << 4));
  CHECK(dword(ext, 4) == 0x5000000 && (word(ext, 6) & 0x1FFF) == 16 && dword(ext, 8) == 0x5004000);
  const uint8_t* rt = fb + 192;
  // AFBC tiled block format (13), sRGB, header, row stride in superblocks, split and YTR, no wide block, body.
  CHECK(((word(rt, 1) >> 8) & 15) == 13 && ((word(rt, 1) >> 14) & 1) == 1 && (word(rt, 1) >> 31) == 1);
  CHECK(dword(rt, 4) == 0x1000000 && (word(rt, 6) & 0x1FFF) == 16 && word(rt, 7) == (1u << 17 | 1u << 18) && dword(rt, 8) == 0x1004000);
  CHECK(word(rt, 12) == 0xFF000000u);
  // A wide AFBC target on v7 gets the reverse issue order bit (32 x 8 superblocks are wider than the 16 x 16 tile).
  t.afbc.wide = true;
  CHECK(plan_framebuffer(r, &plan) == FramebufferError::None && plan.crc_target < 0);
  CHECK(write_framebuffer(ByteView(fb), 0x7000000, r, plan, &pointer) == FramebufferError::None);
  CHECK(((word(fb + 192, 7) >> 19) & 1) == 1 && ((word(fb + 192, 7) >> 20) & 1) == 1);
  // v6 has no reverse order (the generated layout has the bit; the document says v6 lacks the guarantee): it stays 0; AFBC block format 3.
  r.arch = 6;
  r.color_tile_buffer_bytes = r.depth_tile_buffer_bytes = 4096;
  t.afbc.tiled_headers = false;
  CHECK(plan_framebuffer(r, &plan) == FramebufferError::None && write_framebuffer(ByteView(fb), 0x7000000, r, plan, &pointer) == FramebufferError::None);
  CHECK(((word(fb + 192, 7) >> 20) & 1) == 0 && ((word(fb + 192, 1) >> 10) & 3) == 3);
  CHECK(word(fb + 128, 3) == (5u | 3u << 4));   // v6 ZS: AFBC block format 3 in [5:4]

  // 16x MSAA uses the "-180 out, 0 in" tie-break rule.
  FramebufferRequest m = basic_request(7);
  m.samples = 16;
  m.colors[0].samples = 16;
  m.colors[0].surface_stride = 0x20000;
  CHECK(plan_framebuffer(m, &plan) == FramebufferError::None && write_framebuffer(ByteView(fb), 0x7000000, m, plan, &pointer) == FramebufferError::None);
  CHECK(((word(fb, 11) >> 6) & 7) == 3 && ((word(fb, 11) >> 3) & 7) == 4 && (word(fb, 11) & 7) == 4);
}

void test_refusals() {
  FramebufferPlan plan;
  auto expect = [&](const FramebufferRequest& r, FramebufferError e) { return plan_framebuffer(r, &plan) == e; };
  FramebufferRequest r = basic_request(7);
  CHECK(expect(r, FramebufferError::None));
  r.arch = 5;
  CHECK(expect(r, FramebufferError::BadArguments));
  r = basic_request(7);
  r.width = 0;
  CHECK(expect(r, FramebufferError::BadArguments));
  r = basic_request(7);
  r.max_x = 256;
  CHECK(expect(r, FramebufferError::BadArguments));
  r = basic_request(7);
  r.min_y = 100;
  r.max_y = 99;
  CHECK(expect(r, FramebufferError::BadArguments));
  r = basic_request(7);
  r.samples = 2;   // no pattern
  CHECK(expect(r, FramebufferError::BadArguments));
  r = basic_request(7);
  r.color_count = 0;
  CHECK(expect(r, FramebufferError::BadArguments));
  r.color_count = 9;
  CHECK(expect(r, FramebufferError::BadArguments));
  r = basic_request(7);
  r.tiler_context = 0x200020;
  CHECK(expect(r, FramebufferError::BadArguments));
  r = basic_request(7);
  r.sample_positions = 0;
  CHECK(expect(r, FramebufferError::BadArguments));
  r = basic_request(7);
  r.frame_shaders.pre_frame0 = desc::common::pre_post_frame_shader_mode::kAlways;   // no DCDs
  CHECK(expect(r, FramebufferError::BadArguments));
  r.frame_shaders.dcds = 0x1000;
  r.frame_shaders.post_frame = 4;
  CHECK(expect(r, FramebufferError::BadArguments));
  // Targets.
  r = basic_request(7);
  r.colors[0].format = find_format(Format::Bc1Unorm);
  CHECK(expect(r, FramebufferError::BadTarget));
  r.colors[0].format = find_format(Format::R32G32B32Float);
  CHECK(expect(r, FramebufferError::BadTarget));
  r.colors[0].format = find_format(Format::D32Float);
  CHECK(expect(r, FramebufferError::BadTarget));
  r = basic_request(7);
  r.colors[0].samples = 4;   // the pass has one
  CHECK(expect(r, FramebufferError::BadTarget));
  r = basic_request(7);
  r.colors[0].base = 0x1000010;
  CHECK(expect(r, FramebufferError::BadArguments));
  r = basic_request(7);
  r.colors[0].row_stride = 0;
  CHECK(expect(r, FramebufferError::BadArguments));
  r = basic_request(7);
  r.colors[0].layout = ImageLayout::Afbc;
  CHECK(expect(r, FramebufferError::BadArguments));   // no header
  r.colors[0].afbc_header = 0x1000000;
  r.colors[0].afbc_body = 0x1001000;
  r.colors[0].afbc_row_superblocks = 16;
  CHECK(expect(r, FramebufferError::None));
  r.colors[0].format = find_format(Format::R16G16B16A16Float);   // no AFBC
  CHECK(expect(r, FramebufferError::BadTarget));
  r.colors[0].format = find_format(Format::R8G8B8A8Unorm);
  r.arch = 6;
  r.colors[0].afbc.tiled_headers = true;
  CHECK(expect(r, FramebufferError::BadTarget));
  r = basic_request(7);
  r.colors[0].crc_base = 0x1800010;
  r.colors[0].crc_row_stride = 64;
  CHECK(expect(r, FramebufferError::BadArguments));
  // An unused slot with nothing else is a pass without colour.
  r = basic_request(7);
  r.colors[0] = ColorTarget();
  CHECK(expect(r, FramebufferError::None) && plan.descriptor_bytes == 192 && !plan.clean_tile[0]);
  // Depth / stencil.
  r = basic_request(7);
  r.zs.depth = true;
  CHECK(expect(r, FramebufferError::BadArguments));   // no base
  r.zs.base = 0x5000000;
  r.zs.row_stride = 1024;
  CHECK(expect(r, FramebufferError::None));
  r.zs.stencil = true;   // D32 needs the S8 plane
  CHECK(expect(r, FramebufferError::BadDepth));
  r.zs.separate_stencil = true;
  CHECK(expect(r, FramebufferError::BadArguments));   // no stencil base
  r.zs.stencil_base = 0x6000000;
  r.zs.stencil_row_stride = 256;
  CHECK(expect(r, FramebufferError::None));
  r.zs.stencil_layout = ImageLayout::Afbc;
  CHECK(expect(r, FramebufferError::BadDepth));
  r.zs.stencil_layout = ImageLayout::Linear;
  r.zs.stencil_clear = r.zs.stencil_preload = true;
  CHECK(expect(r, FramebufferError::BadDepth));
  r.zs.stencil_preload = false;
  r.zs.layout = ImageLayout::Afbc;   // AFBC depth with a separate stencil plane
  CHECK(expect(r, FramebufferError::BadDepth));
  r.zs.format = DepthFormat::D24S8;
  r.zs.separate_stencil = false;
  CHECK(expect(r, FramebufferError::BadArguments));   // no AFBC body
  r.zs.afbc_body = 0x5004000;
  r.zs.afbc_row_superblocks = 16;
  CHECK(expect(r, FramebufferError::None));
  r.zs.format = DepthFormat::D32;
  CHECK(expect(r, FramebufferError::BadDepth));
  r = basic_request(7);
  r.zs.depth = true;
  r.zs.base = 0x5000000;
  r.zs.row_stride = 1024;
  r.zs.depth_clear = r.zs.depth_preload = true;
  CHECK(expect(r, FramebufferError::BadDepth));
  r.zs.depth_preload = false;
  r.zs.samples = 4;
  CHECK(expect(r, FramebufferError::BadDepth));
  r = basic_request(7);
  r.zs.separate_stencil = true;   // a plane without stencil
  CHECK(expect(r, FramebufferError::BadDepth));
  // A stencil-only pass: Z internal D24.
  r.zs.stencil = true;
  r.zs.stencil_base = 0x6000000;
  r.zs.stencil_row_stride = 256;
  CHECK(expect(r, FramebufferError::None) && plan.zs_crc_extension);
  // The tile buffer: eight 16-byte targets at 16 samples need offsets past the 12-bit field on v6 (2 x 16 x 16 = 512 a target is fine; use the
  // budget instead: a colour budget below one pixel).
  r = basic_request(7);
  r.color_tile_buffer_bytes = 1;
  CHECK(expect(r, FramebufferError::TileBuffer));
  CHECK(framebuffer_error_name(FramebufferError::TileBuffer)[0] != '?' && framebuffer_error_name(static_cast<FramebufferError>(99))[0] == '?');
}

}  // namespace

int main() {
  test_clear_unorm();
  test_clear_raw();
  test_tile_size();
  test_crc_rules();
  test_crc_clear_color();
  test_descriptor_v7();
  test_descriptor_crc_and_afbc();
  test_refusals();
  if (g_failed) {
    printf("MaliBifrostFramebufferTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("MaliBifrostFramebufferTest: all passed\n");
  return 0;
}
