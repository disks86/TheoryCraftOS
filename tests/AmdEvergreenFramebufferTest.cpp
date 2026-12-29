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

// docs/Hardware/AMD/EvergreenNorthernIslands.md 11.2 - 11.5: colour, RAT and depth targets, the DB control words, polygon offset,
// the multisample state of both paths, blend, rasterizer, scissor and the Cayman cliprect workaround. Every register value is
// compared with a number worked out by hand from the document and the StateRegisters companion (not from the code's constants),
// the writes are packed into PM4 and decoded back by an independent parser, and every failure path is checked to write nothing.
#include <stdint.h>
#include <stdio.h>
#include <map>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenFramebuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTables.hpp"

using namespace hardware::amd_evergreen;
using namespace hardware::amd_evergreen::framebuffer;
using hardware::amd_radeon::Family;
using surface::ArrayMode;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdEvergreenChip chip_of(Family family) {
  for (const tables::DeviceRow& row : tables::kDevices) {
    if (static_cast<uint32_t>(Family::Cedar) + row.family != static_cast<uint32_t>(family)) continue;
    AmdEvergreenChip chip;
    if (AmdEvergreenChip::identify(row.device, &chip)) return chip;
  }
  printf("FAILED: no device of family %u\n", static_cast<unsigned>(family));
  ++g_failed;
  return AmdEvergreenChip{};
}

uint32_t value(const StateWrites& w, uint32_t reg) {
  uint32_t v = 0;
  if (!w.find(reg, &v)) {
    printf("  register 0x%05X not written\n", reg);
    ++g_failed;
    return 0xDEADBEEF;
  }
  return v;
}
bool has(const StateWrites& w, uint32_t reg) {
  uint32_t v = 0;
  return w.find(reg, &v);
}

surface::TilingConfig config8() {
  surface::TilingConfig c;
  c.pipes = 8, c.banks = 8, c.group_bytes = 256, c.row_bytes = 2048;
  return c;
}

// A hand-made layout: two levels, 2D then 1D, four layers, with a stencil plane.
surface::SurfaceLayout hand_layout() {
  surface::SurfaceLayout s;
  s.mode = ArrayMode::Tiled2D;
  s.tiling.bank_width = 1, s.tiling.bank_height = 2, s.tiling.macro_aspect = 2, s.tiling.tile_split = 2048;
  s.tiling.stencil_tile_split = 512;
  s.levels = 2;
  s.level[0].offset = 0, s.level[0].nblk_x = 256, s.level[0].nblk_y = 128, s.level[0].width = 250, s.level[0].height = 120;
  s.level[0].layers = 4, s.level[0].mode = ArrayMode::Tiled2D;
  s.level[1].offset = 0x20000, s.level[1].nblk_x = 128, s.level[1].nblk_y = 64, s.level[1].width = 125, s.level[1].height = 60;
  s.level[1].layers = 4, s.level[1].mode = ArrayMode::Tiled1D;
  s.has_stencil = true;
  s.stencil_offset = 0x80000;
  s.stencil_level[0].offset = 0x80000;   // from the surface base, like layout_surface
  s.stencil_level[1].offset = 0x88000;
  return s;
}

ColorFormat rgba8_unorm() {
  ColorFormat f;
  f.format = 0x1A;   // COLOR_8_8_8_8
  f.number_type = 0; // UNORM
  return f;
}

// --- PM4 round trip: SET_CONTEXT_REG packets decoded into a register map.
std::map<uint32_t, uint32_t> decode_context(const uint32_t* words, uint32_t count, bool* ok) {
  std::map<uint32_t, uint32_t> regs;
  uint32_t i = 0;
  *ok = true;
  while (i < count) {
    const uint32_t header = words[i];
    const uint32_t body = ((header >> 16) & 0x3FFF) + 1;
    if ((header >> 30) != 3 || ((header >> 8) & 0xFF) != 0x69 || i + 1 + body > count) {
      *ok = false;
      return regs;
    }
    const uint32_t first = 0x28000 + words[i + 1] * 4;
    for (uint32_t k = 0; k + 1 < body; ++k) regs[first + 4 * k] = words[i + 2 + k];
    i += 1 + body;
  }
  return regs;
}

void color_info_rules() {
  uint32_t info = 0;
  // RGBA8 UNORM, 2D: FORMAT 0x1A << 2, ARRAY_MODE 4 << 8, BLEND_CLAMP (19), SIMPLE_FLOAT (21), EXPORT_4C_16BPC (24).
  CHECK(color_info(rgba8_unorm(), ArrayMode::Tiled2D, false, false, &info) &&
        info == ((0x1Au << 2) | (4u << 8) | (1u << 19) | (1u << 21) | (1u << 24)));
  // With an FMASK: COMPRESSION (18).
  CHECK(color_info(rgba8_unorm(), ArrayMode::Tiled2D, true, false, &info) && (info & (1u << 18)) != 0);
  // 32_32_32_32 UINT: BLEND_BYPASS (20), no clamp, 32 bpc.
  ColorFormat f{0x22, 4, 0, 0, true};
  CHECK(color_info(f, ArrayMode::Tiled1D, false, false, &info) &&
        info == ((0x22u << 2) | (2u << 8) | (4u << 12) | (1u << 20) | (1u << 21)));
  // 24_8 UNORM: depth-like, bypass and no clamp although UNORM; 24 bits -> 32 bpc.
  f = ColorFormat{0x13, 0, 0, 0, true};
  CHECK(color_info(f, ArrayMode::Tiled1D, false, false, &info) && (info & (1u << 20)) && !(info & (1u << 19)) &&
        ((info >> 24) & 3) == 0);
  CHECK(format_is_depth_like(0x11) && format_is_depth_like(0x12) && format_is_depth_like(0x14) && format_is_depth_like(0x1C) &&
        !format_is_depth_like(0x1A));
  // SOURCE_FORMAT: <= 11-bit normalized or <= 16-bit float -> 16 bpc.
  CHECK(exports_16bpc(ColorFormat{0x20, 7, 0, 0, true}));    // 16_16_16_16_FLOAT
  CHECK(exports_16bpc(ColorFormat{0x16, 7, 0, 0, true}));    // 10_11_11_FLOAT
  CHECK(exports_16bpc(ColorFormat{0x1B, 6, 0, 0, true}));    // 10_10_10_2 SRGB
  CHECK(!exports_16bpc(ColorFormat{0x0E, 7, 0, 0, true}));   // 32_FLOAT
  CHECK(!exports_16bpc(ColorFormat{0x0F, 0, 0, 0, true}));   // 16_16 UNORM: 16 > 11
  CHECK(!exports_16bpc(ColorFormat{0x1A, 4, 0, 0, true}));   // 8_8_8_8 UINT
  // SNORM and SRGB clamp; FLOAT does not.
  CHECK(color_info(ColorFormat{0x1A, 1, 0, 0, true}, ArrayMode::LinearAligned, false, false, &info) && (info & (1u << 19)));
  CHECK(color_info(ColorFormat{0x10, 7, 0, 0, true}, ArrayMode::LinearAligned, false, false, &info) && !(info & (1u << 19)));
  // ENDIAN, COMP_SWAP placed.
  CHECK(color_info(ColorFormat{0x1A, 0, 1, 2, true}, ArrayMode::LinearAligned, false, false, &info) && (info & 3) == 2 &&
        ((info >> 15) & 3) == 1);
  // Unknown codes refused.
  CHECK(!color_info(ColorFormat{0x00, 0, 0, 0, true}, ArrayMode::Tiled2D, false, false, &info));
  CHECK(!color_info(ColorFormat{0x21, 0, 0, 0, true}, ArrayMode::Tiled2D, false, false, &info));
  CHECK(!color_info(ColorFormat{0x40, 0, 0, 0, true}, ArrayMode::Tiled2D, false, false, &info));
  CHECK(!color_info(ColorFormat{0x1A, 8, 0, 0, true}, ArrayMode::Tiled2D, false, false, &info));
  CHECK(!color_info(ColorFormat{0x1A, 0, 4, 0, true}, ArrayMode::Tiled2D, false, false, &info));
  CHECK(!color_info(ColorFormat{0x1A, 0, 0, 4, true}, ArrayMode::Tiled2D, false, false, &info));
}

void color_targets() {
  const AmdEvergreenChip cypress = chip_of(Family::Cypress);
  const AmdEvergreenChip cayman = chip_of(Family::Cayman);
  const surface::SurfaceLayout layout = hand_layout();
  ColorTarget t;
  t.layout = &layout, t.base = 0x100000, t.level = 0, t.first_layer = 1, t.last_layer = 3, t.format = rgba8_unorm();
  StateWrites w;
  CHECK(build_color_target(cypress, config8(), 3, t, &w) == FbError::Ok && w.count() == 15);
  const uint32_t r = 0x28C60 + 3 * 0x3C;
  CHECK(value(w, r + 0x00) == 0x1000);
  CHECK(value(w, r + 0x04) == 31);                    // 256 / 8 - 1
  CHECK(value(w, r + 0x08) == 511);                   // 256 x 128 / 64 - 1
  CHECK(value(w, r + 0x0C) == (1u | (3u << 13)));
  CHECK(value(w, r + 0x10) == ((0x1Au << 2) | (4u << 8) | (1u << 19) | (1u << 21) | (1u << 24)));
  // NON_DISP 1<<4, TILE_SPLIT 2048 = 5 << 5, NUM_BANKS 8 = 2 << 10, BANK_HEIGHT 2 = 1 << 16, MACRO_TILE_ASPECT 2 = 1 << 19.
  CHECK(value(w, r + 0x14) == ((1u << 4) | (5u << 5) | (2u << 10) | (1u << 16) | (1u << 19)));
  CHECK(value(w, r + 0x18) == (249u | (119u << 16)));
  CHECK(value(w, r + 0x1C) == 0x1000 && value(w, r + 0x20) == 0);            // no CMASK: the colour base
  CHECK(value(w, r + 0x24) == 0x1000 && value(w, r + 0x28) == 511);          // no FMASK: base and colour slice
  CHECK(value(w, r + 0x2C) == 0 && value(w, r + 0x38) == 0);

  // CMASK, FMASK and clear words; the displayable order.
  t.cmask = ColorMetadata{true, 0x200000, 7, 1};
  t.fmask = ColorMetadata{true, 0x300000, 100, 4};
  t.clear_word[0] = 0x11, t.clear_word[3] = 0x44;
  t.non_displayable = false;
  w = StateWrites{};
  CHECK(build_color_target(cypress, config8(), 0, t, &w) == FbError::Ok);
  CHECK(value(w, 0x28C7C) == 0x2000 && value(w, 0x28C80) == 7 && value(w, 0x28C84) == 0x3000 && value(w, 0x28C88) == 100);
  CHECK((value(w, 0x28C70) & (1u << 18)) != 0);                              // COMPRESSION
  CHECK(value(w, 0x28C74) == ((5u << 5) | (2u << 10) | (1u << 16) | (1u << 19) | (2u << 22)));   // FMASK_BANK_HEIGHT 4 = 2
  CHECK(value(w, 0x28C8C) == 0x11 && value(w, 0x28C98) == 0x44);

  // Level 1 is 1D: ARRAY_MODE 2, base + 0x20000; linear forces NON_DISP.
  t = ColorTarget{};
  t.layout = &layout, t.base = 0x100000, t.level = 1, t.last_layer = 0, t.format = rgba8_unorm(), t.non_displayable = false;
  w = StateWrites{};
  CHECK(build_color_target(cypress, config8(), 0, t, &w) == FbError::Ok);
  CHECK(value(w, 0x28C60) == 0x1200 && ((value(w, 0x28C70) >> 8) & 0xF) == 2 && value(w, 0x28C64) == 15 &&
        value(w, 0x28C68) == 127 && value(w, 0x28C78) == (124u | (59u << 16)));
  surface::SurfaceLayout linear = layout;
  linear.level[0].mode = ArrayMode::LinearAligned;
  t.layout = &linear, t.level = 0;
  w = StateWrites{};
  CHECK(build_color_target(cypress, config8(), 0, t, &w) == FbError::Ok && (value(w, 0x28C74) & (1u << 4)) != 0);

  // Cayman: 4 samples -> NUM_SAMPLES 2 << 24, NUM_FRAGMENTS 2 << 27; no alpha -> FORCE_DST_ALPHA_1; a 16-byte format forces NON_DISP.
  t = ColorTarget{};
  t.layout = &layout, t.base = 0x100000, t.samples = 4, t.format = rgba8_unorm(), t.non_displayable = false;
  t.format.has_alpha = false;
  w = StateWrites{};
  CHECK(build_color_target(cayman, config8(), 0, t, &w) == FbError::Ok);
  CHECK(value(w, 0x28C74) == ((5u << 5) | (2u << 10) | (1u << 16) | (1u << 19) | (2u << 24) | (2u << 27) | (1u << 31)));
  w = StateWrites{};
  CHECK(build_color_target(cypress, config8(), 0, t, &w) == FbError::Ok &&
        value(w, 0x28C74) == ((5u << 5) | (2u << 10) | (1u << 16) | (1u << 19)));   // Evergreen: no sample fields
  t.format = ColorFormat{0x23, 7, 0, 0, true};
  t.samples = 1;
  w = StateWrites{};
  CHECK(build_color_target(cayman, config8(), 0, t, &w) == FbError::Ok && (value(w, 0x28C74) & (1u << 4)) != 0);
  w = StateWrites{};
  CHECK(build_color_target(cypress, config8(), 0, t, &w) == FbError::Ok && (value(w, 0x28C74) & (1u << 4)) == 0);

  // Targets 8-11: seven registers 0x1C apart from 0x28E40; no CMASK/FMASK.
  t = ColorTarget{};
  t.layout = &layout, t.base = 0x100000, t.format = rgba8_unorm();
  w = StateWrites{};
  CHECK(build_color_target(cypress, config8(), 9, t, &w) == FbError::Ok && w.count() == 7);
  CHECK(value(w, 0x28E5C) == 0x1000 && value(w, 0x28E5C + 0x18) == (249u | (119u << 16)) && !has(w, 0x28E5C + 0x1C));
  t.fmask.present = true, t.fmask.address = 0x300000;
  w = StateWrites{};
  CHECK(build_color_target(cypress, config8(), 9, t, &w) == FbError::NoMetadata && w.count() == 0);

  // Unused targets: INFO = 0.
  w = StateWrites{};
  CHECK(build_unused_color_target(2, &w) == FbError::Ok && w.count() == 1 && value(w, 0x28C60 + 2 * 0x3C + 0x10) == 0);
  CHECK(build_unused_color_target(11, &w) == FbError::Ok && value(w, 0x28E40 + 3 * 0x1C + 0x10) == 0);
  CHECK(build_unused_color_target(12, &w) == FbError::BadIndex);
}

void color_failures() {
  const AmdEvergreenChip cypress = chip_of(Family::Cypress);
  const AmdEvergreenChip cayman = chip_of(Family::Cayman);
  const surface::SurfaceLayout layout = hand_layout();
  ColorTarget good;
  good.layout = &layout, good.base = 0x100000, good.format = rgba8_unorm();
  auto expect = [&](const AmdEvergreenChip& chip, uint32_t index, const ColorTarget& t, FbError e) {
    StateWrites w;
    const FbError got = build_color_target(chip, config8(), index, t, &w);
    if (got != e || w.count() != 0) {
      printf("  expected %s, got %s with %u writes\n", fb_error_name(e), fb_error_name(got), w.count());
      ++g_failed;
    }
  };
  expect(cypress, 12, good, FbError::BadIndex);
  ColorTarget t = good;
  t.layout = nullptr;
  expect(cypress, 0, t, FbError::BadIndex);
  t = good, t.level = 2;
  expect(cypress, 0, t, FbError::BadIndex);
  t = good, t.last_layer = 4;
  expect(cypress, 0, t, FbError::BadArgument);
  t = good, t.first_layer = 2, t.last_layer = 1;
  expect(cypress, 0, t, FbError::BadArgument);
  t = good, t.base = 0x100010;
  expect(cypress, 0, t, FbError::Misaligned);
  t = good, t.base = uint64_t{1} << 36;   // outside Evergreen's 36-bit MC space, inside Cayman's 40 bits
  expect(cypress, 0, t, FbError::Misaligned);
  {
    StateWrites w;
    CHECK(build_color_target(cayman, config8(), 0, t, &w) == FbError::Ok && value(w, 0x28C60) == (1u << 28));
  }
  t = good, t.base = UINT64_MAX - 0xFF;
  expect(cayman, 0, t, FbError::Misaligned);
  t = good, t.cmask = ColorMetadata{true, 0x200080, 0, 1};
  expect(cypress, 0, t, FbError::Misaligned);
  t = good, t.cmask = ColorMetadata{true, 0x200000, 1u << 14, 1};
  expect(cypress, 0, t, FbError::FieldOverflow);
  t = good, t.fmask = ColorMetadata{true, 0x300000, 0, 3};
  expect(cypress, 0, t, FbError::BadArgument);
  t = good, t.samples = 3;
  expect(cypress, 0, t, FbError::BadSamples);
  t = good, t.samples = 16;
  expect(cayman, 0, t, FbError::BadSamples);
  t = good, t.format.format = 0x21;
  expect(cypress, 0, t, FbError::BadArgument);
  surface::SurfaceLayout bad = layout;
  bad.tiling.tile_split = 3000;
  t = good, t.layout = &bad;
  expect(cypress, 0, t, FbError::BadArgument);
  bad = layout, bad.level[0].nblk_x = 260;   // not a multiple of 8
  expect(cypress, 0, t, FbError::BadArgument);
  bad = layout, bad.level[0].nblk_x = 16392, bad.level[0].nblk_y = 8;   // pitch / 8 - 1 = 2048 > 11 bits
  expect(cypress, 0, t, FbError::FieldOverflow);
  bad = layout, bad.level[0].width = 0;
  expect(cypress, 0, t, FbError::BadArgument);
  bad = layout, bad.level[0].layers = 4096;
  t.last_layer = 2048;   // SLICE_MAX is 11 bits
  expect(cypress, 0, t, FbError::FieldOverflow);
  // A full list refuses without writing.
  StateWrites w;
  for (uint32_t i = 0; i + 14 < StateWrites::kCapacity; ++i) w.add(0x28000, 0);
  const uint32_t before = w.count();
  CHECK(build_color_target(cypress, config8(), 0, good, &w) == FbError::Overflow && w.count() == before && !w.overflowed());
}

void with_real_layout() {
  const AmdEvergreenChip barts = chip_of(Family::Barts);
  surface::TilingConfig c;
  c.pipes = 4, c.banks = 8, c.group_bytes = 256, c.row_bytes = 2048;
  surface::SurfaceRequest req;
  req.width = 640, req.height = 480, req.bpe = 4, req.mode = ArrayMode::Tiled2D;
  surface::SurfaceLayout layout;
  CHECK(surface::layout_surface(c, req, &layout) == surface::SurfaceError::Ok);
  ColorTarget t;
  t.layout = &layout, t.base = 0x400000, t.format = rgba8_unorm();
  StateWrites w;
  CHECK(build_color_target(barts, c, 0, t, &w) == FbError::Ok);
  CHECK(value(w, 0x28C64) == layout.level[0].nblk_x / 8 - 1);
  CHECK(value(w, 0x28C68) == layout.level[0].nblk_x * layout.level[0].nblk_y / 64 - 1);
  CHECK(value(w, 0x28C78) == (639u | (479u << 16)));
  // A depth/stencil layout from the surface code.
  surface::SurfaceRequest dreq;
  dreq.width = 512, dreq.height = 512, dreq.bpe = 4, dreq.mode = ArrayMode::Tiled2D, dreq.depth_surface = true;
  dreq.has_stencil = true;
  surface::SurfaceLayout dl;
  CHECK(surface::layout_surface(c, dreq, &dl) == surface::SurfaceError::Ok && dl.has_stencil);
  DepthTarget d;
  d.layout = &dl, d.base = 0x1000000, d.stencil = true;
  w = StateWrites{};
  CHECK(build_depth_target(barts, c, d, &w) == FbError::Ok);
  CHECK(dl.stencil_level[0].offset == dl.stencil_offset &&
        value(w, 0x2804C) == static_cast<uint32_t>((0x1000000 + dl.stencil_offset) >> 8));
  CHECK(value(w, 0x28058) == ((dl.level[0].nblk_x / 8 - 1) | ((dl.level[0].nblk_y / 8 - 1) << 11)));
}

void rat_targets() {
  const AmdEvergreenChip cypress = chip_of(Family::Cypress);
  RatTarget rat;
  rat.base = 0x500000, rat.immediate_base = 0x600000, rat.elements = 100, rat.element_bytes = 4;
  rat.format = ColorFormat{0x0D, 4, 0, 0, true};   // COLOR_32 UINT
  CHECK(rat_pitch_elements(config8(), 100, 4) == 128);   // max(64, 256 / 4) = 64 -> 128
  surface::TilingConfig c512 = config8();
  c512.group_bytes = 512;
  CHECK(rat_pitch_elements(c512, 100, 1) == 512);       // 512 / 1
  CHECK(rat_pitch_elements(c512, 100, 16) == 128);      // max(64, 32)
  StateWrites w;
  CHECK(build_rat_target(cypress, config8(), 3, rat, &w) == FbError::Ok && w.count() == 12);
  const uint32_t r = 0x28C60 + 3 * 0x3C;
  CHECK(value(w, r) == 0x5000 && value(w, r + 0x04) == 15 && value(w, r + 0x08) == 1 && value(w, r + 0x0C) == 0);
  // FORMAT 0x0D << 2, LINEAR_ALIGNED 1 << 8, UINT 4 << 12, BLEND_BYPASS, SIMPLE_FLOAT, RAT (26), 32 bpc.
  CHECK(value(w, r + 0x10) == ((0x0Du << 2) | (1u << 8) | (4u << 12) | (1u << 20) | (1u << 21) | (1u << 26)));
  CHECK(value(w, r + 0x14) == (1u << 4) && value(w, r + 0x18) == 99);
  CHECK(value(w, r + 0x24) == 0x5000 && value(w, r + 0x1C) == 0x5000);
  CHECK(value(w, 0x28B9C + 12) == 0x6000);
  // A UNORM RAT bypasses blending and so does not clamp.
  rat.format = rgba8_unorm();
  w = StateWrites{};
  CHECK(build_rat_target(cypress, config8(), 10, rat, &w) == FbError::Ok && w.count() == 8);
  const uint32_t info = value(w, 0x28E40 + 2 * 0x1C + 0x10);
  CHECK((info & (1u << 20)) && !(info & (1u << 19)) && (info & (1u << 26)));
  CHECK(value(w, 0x28B9C + 40) == 0x6000);
  // Failures write nothing.
  auto expect = [&](const RatTarget& t, FbError e) {
    StateWrites x;
    CHECK(build_rat_target(cypress, config8(), 0, t, &x) == e && x.count() == 0);
  };
  RatTarget t = rat;
  t.elements = 0;
  expect(t, FbError::BadArgument);
  t = rat, t.element_bytes = 3;
  expect(t, FbError::BadArgument);
  t = rat, t.element_bytes = 32;
  expect(t, FbError::BadArgument);
  t = rat, t.immediate_base = 0x600004;
  expect(t, FbError::Misaligned);
  t = rat, t.elements = 20000;
  expect(t, FbError::FieldOverflow);
  t = rat, t.elements = 16384;
  {
    StateWrites x;
    CHECK(build_rat_target(cypress, config8(), 0, t, &x) == FbError::Ok && value(x, 0x28C64) == 2047);
  }
  StateWrites y;
  CHECK(build_rat_target(cypress, config8(), 12, rat, &y) == FbError::BadIndex);
}

void masks() {
  CHECK(target_mask(0xFFFF, 0x5, 3, 0xF) == 0xFF0F);
  CHECK(target_mask(0x00000F0F, 0xFF, 3, 0x1) == 0x00001F0F);
  CHECK(target_mask(0xFFFFFFFF, 0xFF, 8, 0xF) == 0xFFFFFFFF);   // the RAT mask shifted out
  CHECK(target_mask(0x1234, 0x0, 0, 0) == 0);
  CHECK(shader_mask(0x3) == 0xFF && shader_mask(0x81) == 0xF000000F && shader_mask(0) == 0);
  StateWrites w;
  CHECK(build_target_masks(0xFF, 0xF, &w) == FbError::Ok && value(w, 0x28238) == 0xFF && value(w, 0x2823C) == 0xF);
}

void depth_targets() {
  const AmdEvergreenChip cypress = chip_of(Family::Cypress);
  const AmdEvergreenChip cayman = chip_of(Family::Cayman);
  const surface::SurfaceLayout layout = hand_layout();
  DepthTarget d;
  d.layout = &layout, d.base = 0x100000, d.stencil = true, d.htile = true, d.htile_base = 0x300000, d.depth_clear = 0x3F800000;
  d.first_layer = 0, d.last_layer = 2;
  StateWrites w;
  CHECK(build_depth_target(cypress, config8(), d, &w) == FbError::Ok && w.count() == 13);
  // Z24 = 2, ARRAY_MODE 4 << 4, TILE_SPLIT 5 << 8, NUM_BANKS 2 << 12, BANK_HEIGHT 1 << 20, ASPECT 1 << 24, TILE_SURFACE_ENABLE 29.
  CHECK(value(w, 0x28040) == (2u | (4u << 4) | (5u << 8) | (2u << 12) | (1u << 20) | (1u << 24) | (1u << 29)));
  CHECK(value(w, 0x28044) == (1u | (3u << 8)));        // STENCIL_8, tile split 512 = 3
  CHECK(value(w, 0x28048) == 0x1000 && value(w, 0x28050) == 0x1000);
  CHECK(value(w, 0x2804C) == 0x1800 && value(w, 0x28054) == 0x1800);
  CHECK(value(w, 0x28058) == (31u | (15u << 11)));
  CHECK(value(w, 0x2805C) == 511);
  CHECK(value(w, 0x28008) == (2u << 13));
  CHECK(value(w, 0x28014) == 0x3000 && value(w, 0x28ABC) == 0xB && value(w, 0x28AC8) == 0 && value(w, 0x2802C) == 0x3F800000);
  // Level 1 (1D) of the stencil plane.
  d.level = 1, d.htile = false, d.last_layer = 0;
  w = StateWrites{};
  CHECK(build_depth_target(cypress, config8(), d, &w) == FbError::Ok);
  CHECK(value(w, 0x28048) == 0x1200 && value(w, 0x2804C) == 0x1880 && ((value(w, 0x28040) >> 4) & 0xF) == 2);
  CHECK(value(w, 0x28ABC) == 0 && value(w, 0x28014) == 0 && (value(w, 0x28040) & (1u << 29)) == 0);
  // No stencil: STENCIL_INFO INVALID, the stencil bases point at the depth plane.
  d = DepthTarget{};
  d.layout = &layout, d.base = 0x100000, d.format = DepthFormat::Z16;
  w = StateWrites{};
  CHECK(build_depth_target(cypress, config8(), d, &w) == FbError::Ok && value(w, 0x28044) == 0 && value(w, 0x2804C) == 0x1000 &&
        (value(w, 0x28040) & 3) == 1);
  // Cayman NUM_SAMPLES (log2) in Z_INFO, 16 samples allowed; Evergreen has neither.
  d.samples = 8;
  w = StateWrites{};
  CHECK(build_depth_target(cayman, config8(), d, &w) == FbError::Ok && ((value(w, 0x28040) >> 2) & 3) == 3);
  w = StateWrites{};
  CHECK(build_depth_target(cypress, config8(), d, &w) == FbError::Ok && ((value(w, 0x28040) >> 2) & 3) == 0);
  d.samples = 16;
  w = StateWrites{};
  CHECK(build_depth_target(cayman, config8(), d, &w) == FbError::Ok);
  w = StateWrites{};
  CHECK(build_depth_target(cypress, config8(), d, &w) == FbError::BadSamples && w.count() == 0);
  // Failures.
  auto expect = [&](const DepthTarget& t, FbError e) {
    StateWrites x;
    const FbError got = build_depth_target(cypress, config8(), t, &x);
    if (got != e || x.count() != 0) {
      printf("  depth: expected %s, got %s\n", fb_error_name(e), fb_error_name(got));
      ++g_failed;
    }
  };
  DepthTarget good;
  good.layout = &layout, good.base = 0x100000;
  surface::SurfaceLayout linear = layout;
  linear.level[0].mode = ArrayMode::LinearAligned;
  DepthTarget t = good;
  t.layout = &linear;
  expect(t, FbError::LinearDepth);
  surface::SurfaceLayout no_stencil = layout;
  no_stencil.has_stencil = false;
  t = good, t.layout = &no_stencil, t.stencil = true;
  expect(t, FbError::BadArgument);
  t = good, t.htile = true, t.htile_base = 0x300001;
  expect(t, FbError::Misaligned);
  t = good, t.base = 0x100100 + 0x80;
  expect(t, FbError::Misaligned);
  t = good, t.format = static_cast<DepthFormat>(0);
  expect(t, FbError::BadArgument);
  t = good, t.last_layer = 9;
  expect(t, FbError::BadArgument);
  surface::SurfaceLayout bad = layout;
  bad.tiling.stencil_tile_split = 8192;
  t = good, t.layout = &bad;
  expect(t, FbError::BadArgument);
  t = good, t.layout = nullptr;
  expect(t, FbError::BadIndex);

  StateWrites full;
  for (uint32_t i = 0; i + 12 < StateWrites::kCapacity; ++i) full.add(0x28000, 0);
  const uint32_t before = full.count();
  CHECK(build_depth_target(cypress, config8(), good, &full) == FbError::Overflow && full.count() == before);
  for (uint32_t i = 0; i < 8; ++i) full.add(0x28000, 0);
  CHECK(build_null_depth_target(&full) == FbError::Overflow && full.count() == before + 8);

  w = StateWrites{};
  CHECK(build_null_depth_target(&w) == FbError::Ok && value(w, 0x28040) == 0 && value(w, 0x28044) == 0 &&
        value(w, 0x28ABC) == 0 && value(w, 0x28AC8) == 0);
}

void db_control() {
  const AmdEvergreenChip cypress = chip_of(Family::Cypress);
  const AmdEvergreenChip cayman = chip_of(Family::Cayman);
  DbControlWords words;
  DbControlState s;
  CHECK(db_control_words(cypress, s, &words) && words.render_control == 0 && words.count_control == 1 &&
        words.render_override == 0x28);   // FORCE_HIS_ENABLE0/1 = FORCE_DISABLE (2)
  s.occlusion_query = true, s.samples = 4;
  CHECK(db_control_words(cayman, s, &words) && words.count_control == 0x22 && words.render_override == 0x228);
  CHECK(db_control_words(cypress, s, &words) && words.count_control == 0x2);   // no SAMPLE_RATE on Evergreen
  s = DbControlState{};
  s.alpha_test = true;
  CHECK(db_control_words(cypress, s, &words) && words.render_override == (0x28u | (1u << 6)));
  s = DbControlState{};
  s.in_place_decompress = true;
  CHECK(db_control_words(cypress, s, &words) && words.render_control == 0x60 && words.render_override == (0x28u | (1u << 26)));
  s = DbControlState{};
  s.depth_copy = true, s.copy_centroid = true, s.copy_sample = 3;
  CHECK(db_control_words(cypress, s, &words) && words.render_control == 0x384);
  s.depth_copy = false;   // no copy: centroid and sample ignored
  CHECK(db_control_words(cypress, s, &words) && words.render_control == 0);
  s = DbControlState{};
  s.depth_clear = true, s.stencil_clear = true;
  CHECK(db_control_words(cypress, s, &words) && words.render_control == 3);
  s.copy_sample = 8;
  CHECK(!db_control_words(cypress, s, &words));
  s = DbControlState{};
  s.samples = 16;
  CHECK(!db_control_words(cypress, s, &words) && db_control_words(cayman, s, &words));
  StateWrites w;
  s = DbControlState{};
  CHECK(build_db_control(cypress, s, &w) == FbError::Ok && value(w, 0x28000) == 0 && value(w, 0x28004) == 1 &&
        value(w, 0x2800C) == 0x28);
  s.copy_sample = 9;
  StateWrites x;
  CHECK(build_db_control(cypress, s, &x) == FbError::BadArgument && x.count() == 0);

  CHECK(poly_offset_units_scale(DepthFormat::Z24) == 2 && poly_offset_units_scale(DepthFormat::Z16) == 4 &&
        poly_offset_units_scale(DepthFormat::Z32Float) == 1);
  CHECK(poly_offset_db_fmt_cntl(DepthFormat::Z24) == 0xE8 && poly_offset_db_fmt_cntl(DepthFormat::Z16) == 0xF0 &&
        poly_offset_db_fmt_cntl(DepthFormat::Z32Float) == 0x1E9);
}

void sample_patterns() {
  uint32_t p[4], n = 0;
  CHECK(sample_pattern(2, false, p, &n) && n == 1 && p[0] == 0xCC44CC44);
  CHECK(sample_pattern(4, false, p, &n) && n == 1 && p[0] == 0x622AE6AE);
  // The tables of 11.4, decoded back.
  const int expected8eg[8][2] = {{-1, 1}, {1, 5}, {3, -5}, {5, 3}, {-7, -1}, {-3, -7}, {7, -3}, {-5, 7}};
  CHECK(sample_pattern(8, false, p, &n) && n == 2);
  for (uint32_t s = 0; s < 8; ++s) {
    const SampleLocation l = decode_sample(p[s / 4], s % 4);
    CHECK(l.x == expected8eg[s][0] && l.y == expected8eg[s][1]);
  }
  const int expected8cm[8][2] = {{1, -3}, {-1, 3}, {5, 1}, {-3, -5}, {-5, 5}, {-7, -1}, {3, 7}, {7, -7}};
  CHECK(sample_pattern(8, true, p, &n) && n == 2);
  for (uint32_t s = 0; s < 8; ++s) {
    const SampleLocation l = decode_sample(p[s / 4], s % 4);
    CHECK(l.x == expected8cm[s][0] && l.y == expected8cm[s][1]);
  }
  const int expected16[16][2] = {{1, 1},  {-1, -3}, {-3, 2},  {4, -1}, {-5, -2}, {2, 5},  {5, 3},  {3, -5},
                                 {-2, 6}, {0, -7},  {-4, -6}, {-6, 4}, {-8, 0},  {7, -4}, {6, 7},  {-7, -8}};
  CHECK(sample_pattern(16, true, p, &n) && n == 4);
  for (uint32_t s = 0; s < 16; ++s) {
    const SampleLocation l = decode_sample(p[s / 4], s % 4);
    CHECK(l.x == expected16[s][0] && l.y == expected16[s][1]);
  }
  CHECK(!sample_pattern(16, false, p, &n) && !sample_pattern(1, false, p, &n) && !sample_pattern(3, true, p, &n) &&
        !sample_pattern(32, true, p, &n));
  CHECK(max_sample_distance(1, false) == 0 && max_sample_distance(2, false) == 4 && max_sample_distance(4, true) == 6 &&
        max_sample_distance(8, false) == 7 && max_sample_distance(8, true) == 8 && max_sample_distance(16, true) == 8 &&
        max_sample_distance(16, false) == 0);
}

void msaa_state() {
  const AmdEvergreenChip cypress = chip_of(Family::Cypress);
  const AmdEvergreenChip cayman = chip_of(Family::Cayman);
  StateWrites w;
  MsaaState m;
  m.samples = 4;
  CHECK(build_msaa_state(cypress, m, &w) == FbError::Ok && w.count() == 7);
  CHECK(value(w, 0x28C00) == ((1u << 10) | (1u << 9)));
  CHECK(value(w, 0x28C04) == (2u | (6u << 13)));
  for (uint32_t i = 0; i < 4; ++i) CHECK(value(w, 0x28C1C + 4 * i) == 0x622AE6AE);
  CHECK(!has(w, 0x28C2C));
  CHECK(value(w, 0x28A4C) == 0x06000000);
  // 8x: eight dwords, the pair repeated per quadrant; sample shading sets PS_ITER_SAMPLE.
  m.samples = 8, m.ps_iter_samples = 8;
  w = StateWrites{};
  uint32_t p[4], n = 0;
  CHECK(sample_pattern(8, false, p, &n));
  CHECK(build_msaa_state(cypress, m, &w) == FbError::Ok && w.count() == 11);
  for (uint32_t i = 0; i < 8; ++i) CHECK(value(w, 0x28C1C + 4 * i) == p[i % 2]);
  CHECK(value(w, 0x28C04) == (3u | (7u << 13)) && value(w, 0x28A4C) == (0x06000000u | (1u << 16)));
  // One sample: no locations, no line expansion, AA_CONFIG 0.
  m = MsaaState{};
  w = StateWrites{};
  CHECK(build_msaa_state(cypress, m, &w) == FbError::Ok && w.count() == 3 && value(w, 0x28C00) == (1u << 10) &&
        value(w, 0x28C04) == 0);

  // Cayman 16x: four pixels x four registers, DB_EQAA with every log2 field.
  m.samples = 16, m.ps_iter_samples = 2, m.overrasterization = 3;
  w = StateWrites{};
  CHECK(sample_pattern(16, true, p, &n));
  CHECK(build_msaa_state(cayman, m, &w) == FbError::Ok && w.count() == 20);
  const uint32_t pixel_base[4] = {0x28BF8, 0x28C08, 0x28C18, 0x28C28};
  for (uint32_t px = 0; px < 4; ++px)
    for (uint32_t k = 0; k < 4; ++k) CHECK(value(w, pixel_base[px] + 4 * k) == p[k]);
  CHECK(value(w, 0x28BDC) == ((1u << 9) | (1u << 10) | (1u << 12)));
  CHECK(value(w, 0x28BE0) == (4u | (8u << 13) | (4u << 20)));
  CHECK(value(w, 0x28804) == (4u | (1u << 4) | (4u << 8) | (4u << 12) | (1u << 16) | (1u << 20) | (3u << 24)));
  // Cayman 8x: dwords 2 and 3 of every pixel are zero.
  m = MsaaState{};
  m.samples = 8;
  w = StateWrites{};
  CHECK(sample_pattern(8, true, p, &n));
  CHECK(build_msaa_state(cayman, m, &w) == FbError::Ok);
  for (uint32_t px = 0; px < 4; ++px) {
    CHECK(value(w, pixel_base[px]) == p[0] && value(w, pixel_base[px] + 4) == p[1] && value(w, pixel_base[px] + 8) == 0 &&
          value(w, pixel_base[px] + 12) == 0);
  }
  // Cayman 1x: zero locations, the two always-on DB_EQAA bits, the diamond test.
  m = MsaaState{};
  w = StateWrites{};
  CHECK(build_msaa_state(cayman, m, &w) == FbError::Ok && value(w, 0x28804) == 0x110000 && value(w, 0x28BDC) == 0x1400 &&
        value(w, 0x28BE0) == 0 && value(w, 0x28BF8) == 0 && value(w, 0x28C34) == 0);
  // Failures.
  auto expect = [&](const AmdEvergreenChip& chip, const MsaaState& s, FbError e) {
    StateWrites x;
    CHECK(build_msaa_state(chip, s, &x) == e && x.count() == 0);
  };
  m = MsaaState{};
  m.samples = 16;
  expect(cypress, m, FbError::BadSamples);
  m.samples = 6;
  expect(cayman, m, FbError::BadSamples);
  m.samples = 4, m.ps_iter_samples = 8;
  expect(cayman, m, FbError::BadSamples);
  m.ps_iter_samples = 3;
  expect(cayman, m, FbError::BadSamples);
  m.ps_iter_samples = 1, m.overrasterization = 1;
  expect(cypress, m, FbError::BadArgument);
  m.overrasterization = 8;
  expect(cayman, m, FbError::BadArgument);
  StateWrites full;
  for (uint32_t i = 0; i + 10 < StateWrites::kCapacity; ++i) full.add(0x28000, 0);
  const uint32_t before = full.count();
  m = MsaaState{};
  m.samples = 4;
  CHECK(build_msaa_state(cayman, m, &full) == FbError::Overflow && full.count() == before);
}

void blend_raster() {
  const AmdEvergreenChip cypress = chip_of(Family::Cypress);
  const AmdEvergreenChip cayman = chip_of(Family::Cayman);
  CHECK(cb_color_control(CbMode::Normal, kRop3Copy) == 0xCC0010);
  CHECK(cb_color_control(CbMode::Resolve, kRop3Copy) == 0xCC0030);
  BlendTarget b;
  b.enable = true, b.color_src = 4, b.color_dst = 5, b.alpha_src = 1, b.alpha_dst = 0;
  uint32_t word = 0;
  CHECK(cb_blend_control(b, &word) && word == 0x40010504);
  b.separate_alpha = true, b.alpha_func = 3, b.color_func = 1;
  CHECK(cb_blend_control(b, &word) && word == (0x40010504u | (1u << 29) | (3u << 21) | (1u << 5)));
  b.color_dst = 0x15;
  CHECK(!cb_blend_control(b, &word));
  b.color_dst = 5, b.alpha_func = 5;
  CHECK(!cb_blend_control(b, &word));
  BlendTarget targets[kFullColorTargets];
  targets[5].enable = true;
  StateWrites w;
  CHECK(build_blend_state(CbMode::Normal, kRop3Copy, targets, &w) == FbError::Ok && w.count() == 9);
  CHECK(value(w, 0x28780) == 0x10001 && value(w, 0x28780 + 20) == (0x10001u | (1u << 30)) && value(w, 0x28808) == 0xCC0010);
  targets[7].alpha_src = 0x1F;
  StateWrites x;
  CHECK(build_blend_state(CbMode::Normal, kRop3Copy, targets, &x) == FbError::BadArgument && x.count() == 0);
  targets[7].alpha_src = 1;
  CHECK(build_blend_state(static_cast<CbMode>(6), kRop3Copy, targets, &x) == FbError::BadArgument &&
        build_blend_state(CbMode::Normal, 0x100, targets, &x) == FbError::BadArgument && x.count() == 0);

  CHECK(db_alpha_to_mask(true, true) == 0x18701 && db_alpha_to_mask(true, false) == 0xAA01 && db_alpha_to_mask(false, false) == 0xAA00);
  CHECK(pa_su_point_size(16) == 0x00080008 && pa_su_point_size(0) == 0 && pa_su_point_size(0x40000) == 0xFFFFFFFF);
  CHECK(pa_su_line_cntl(32) == 0x10 && pa_su_line_cntl(0x30000) == 0xFFFF);
  CHECK(spi_interp_control_0(true, true, false) == 0x486A && spi_interp_control_0(true, false, true) == 0x086B &&
        spi_interp_control_0(false, true, true) == 1);
  CHECK(pa_su_vtx_cntl(true) == 0x2D && pa_su_vtx_cntl(false) == 0x2C);
  CHECK(pa_su_vtx_cntl_register(cypress) == 0x28C08 && pa_su_vtx_cntl_register(cayman) == 0x28BE4);
  w = StateWrites{};
  CHECK(build_raster_state(cayman, true, 16, 32, true, true, false, &w) == FbError::Ok && w.count() == 4 &&
        value(w, 0x28A00) == 0x00080008 && value(w, 0x28A08) == 0x10 && value(w, 0x286D4) == 0x486A && value(w, 0x28BE4) == 0x2D &&
        !has(w, 0x28C08));
}

void scissors() {
  const AmdEvergreenChip cypress = chip_of(Family::Cypress);
  const AmdEvergreenChip cayman = chip_of(Family::Cayman);
  Scissor s = fix_scissor(cypress, Scissor{0, 0, 0, 0});
  CHECK(s.minx == 1 && s.miny == 1 && s.maxx == 0 && s.maxy == 0);
  s = fix_scissor(cypress, Scissor{5, 6, 0, 10});
  CHECK(s.minx == 1 && s.miny == 6 && s.maxx == 0 && s.maxy == 10);
  s = fix_scissor(cypress, Scissor{0, 0, 1, 1});
  CHECK(s.maxx == 1 && s.maxy == 1);
  s = fix_scissor(cayman, Scissor{0, 0, 1, 1});
  CHECK(s.minx == 0 && s.maxx == 2 && s.maxy == 1);
  s = fix_scissor(cayman, Scissor{0, 0, 1, 2});
  CHECK(s.maxx == 1);
  s = fix_scissor(cypress, Scissor{20000, 3, 30000, 40000});
  CHECK(s.minx == 16384 && s.maxx == 16384 && s.maxy == 16384 && s.miny == 3);
  StateWrites w;
  CHECK(build_viewport_scissor(cypress, 3, Scissor{10, 20, 300, 400}, &w) == FbError::Ok &&
        value(w, 0x28250 + 24) == (10u | (20u << 16)) && value(w, 0x28254 + 24) == (300u | (400u << 16)));
  CHECK(build_viewport_scissor(cypress, 15, Scissor{0, 0, 0, 0}, &w) == FbError::Ok &&
        value(w, 0x28250 + 120) == (1u | (1u << 16)) && value(w, 0x28254 + 120) == 0);
  StateWrites x;
  CHECK(build_viewport_scissor(cypress, 16, Scissor{}, &x) == FbError::BadIndex && x.count() == 0);
  w = StateWrites{};
  CHECK(build_window_scissor(cayman, 1, 1, &w) == FbError::Ok && value(w, 0x28204) == 0 && value(w, 0x28208) == (2u | (1u << 16)));
  w = StateWrites{};
  CHECK(build_window_scissor(cypress, 1, 1, &w) == FbError::Ok && value(w, 0x28208) == (1u | (1u << 16)));
  w = StateWrites{};
  CHECK(build_window_scissor(cayman, 1920, 1080, &w) == FbError::Ok && value(w, 0x28208) == (1920u | (1080u << 16)));
  CHECK(build_window_scissor(cayman, 0, 1, &x) == FbError::BadArgument && build_window_scissor(cayman, 16385, 1, &x) == FbError::BadArgument &&
        x.count() == 0);

  AmdEvergreenCliprectWorkaround cm(cayman);
  AmdEvergreenCliprectWorkaround eg(cypress);
  CHECK(cm.applies(1, 1, false, false) && cm.applies(640, 480, true, false) && !cm.applies(1, 1, true, true) &&
        !cm.applies(2, 1, false, false));
  CHECK(!eg.applies(1, 1, true, false));
  w = StateWrites{};
  CHECK(cm.update(true, &w) == FbError::Ok && w.count() == 3 && cm.active());
  CHECK(value(w, 0x2820C) == 0x5555 && value(w, 0x28210) == 1 && value(w, 0x28214) == (2u | (1u << 16)));
  CHECK(cm.update(true, &w) == FbError::Ok && w.count() == 3);   // no change, no writes
  CHECK(cm.update(false, &w) == FbError::Ok && w.count() == 4 && !cm.active());
  CHECK(value(w, 0x2820C) == 0xFFFF);
  StateWrites e;
  CHECK(eg.update(true, &e) == FbError::Ok && e.count() == 0 && !eg.active());
  StateWrites full;
  for (uint32_t i = 0; i + 2 < StateWrites::kCapacity; ++i) full.add(0x28000, 0);
  const uint32_t before = full.count();
  CHECK(cm.update(true, &full) == FbError::Overflow && full.count() == before && !cm.active());
}

void pm4_round_trip() {
  const AmdEvergreenChip cayman = chip_of(Family::Cayman);
  const surface::SurfaceLayout layout = hand_layout();
  StateWrites w;
  ColorTarget t;
  t.layout = &layout, t.base = 0x100000, t.format = rgba8_unorm();
  DepthTarget d;
  d.layout = &layout, d.base = 0x2000000, d.stencil = true, d.htile = true, d.htile_base = 0x3000000;
  MsaaState m;
  m.samples = 8;
  CHECK(build_color_target(cayman, config8(), 0, t, &w) == FbError::Ok);
  CHECK(build_color_target(cayman, config8(), 1, t, &w) == FbError::Ok);
  CHECK(build_depth_target(cayman, config8(), d, &w) == FbError::Ok);
  CHECK(build_msaa_state(cayman, m, &w) == FbError::Ok);
  CHECK(build_target_masks(target_mask(0xFF, 0x3, 2, 0), shader_mask(0x3), &w) == FbError::Ok);
  const uint32_t words = state_writes_words(w.view());
  CHECK(words > w.count());
  uint32_t buffer[512] = {};
  AmdEvergreenWordWriter out(ArrayView<uint32_t>(buffer, words));
  CHECK(emit_state_writes(out, w.view()) && out.used() == words);
  bool ok = false;
  const std::map<uint32_t, uint32_t> regs = decode_context(buffer, words, &ok);
  CHECK(ok);
  for (const StateWrite& s : w.view()) {
    uint32_t last = 0;
    CHECK(w.find(s.reg, &last));
    auto it = regs.find(s.reg);
    CHECK(it != regs.end() && it->second == last);
  }
  // Colour targets 0 and 1 are 30 consecutive registers: one packet.
  CHECK(buffer[0] >> 30 == 3 && ((buffer[0] >> 16) & 0x3FFF) + 1 == 31 && buffer[1] == (0x28C60 - 0x28000) / 4);
}

}  // namespace

int main() {
  color_info_rules();
  color_targets();
  color_failures();
  with_real_layout();
  rat_targets();
  masks();
  depth_targets();
  db_control();
  sample_patterns();
  msaa_state();
  blend_raster();
  scissors();
  pm4_round_trip();
  if (g_failed != 0) {
    printf("AmdEvergreenFramebufferTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenFramebufferTest: all passed\n");
  return 0;
}
