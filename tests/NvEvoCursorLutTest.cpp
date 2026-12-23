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

// Cursors and LUTs of the NvEvo unit (DisplayEvo.md 9.2, 9.3, 12.2.2 `curs` and `olut`, 12.1.7): the cursor methods of every head layout
// (507d without a cursor ctxdma, 827d, 907d, 917d with Kepler's 128x128 limit, GM107's 256x256, c37d with composition, ca7d with the
// SURFACE_ADDRESS methods), the cursor channel's position through the PIO user area (EVO and NVDisplay), the LUT shapes, the table bytes
// of each encoding (11-bit << 3, 14-bit + 0x6000, the c57d header, identity and 256-to-1024 expansion), the LUT methods of every layout,
// the double buffer, the NV04/NV11 pixel conversions, and every rejected request.
#include <stdio.h>
#include <vector>
#include "FakeNvEvoDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCursorLut.hpp"

using namespace hardware::nv_evo;
using drivertest::FakeNvEvoDisplay;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

NvEvoChip chip(uint32_t chipset) { return *nv_evo_identify_chipset(chipset); }

bool has(const NvEvoMethodList& l, uint32_t offset, uint32_t want) {
  uint32_t v = 0;
  return l.find(offset, v) && v == want;
}
bool lacks(const NvEvoMethodList& l, uint32_t offset) {
  uint32_t v = 0;
  return !l.find(offset, v);
}

NvEvoCursor cursor(uint32_t size, uint64_t offset) {
  NvEvoCursor c;
  c.enable = true;
  c.size = size;
  c.image = {kNvEvoVramCtxDma, offset, surface_target::kVram};
  return c;
}

void cursor_methods() {
  NvEvoMethodList l;
  // 507d head 1: CONTROL (enable, A8R8G8B8, 64x64, alpha blend) and OFFSET; no cursor ctxdma on NV50.
  CHECK(nv_evo_head_cursor(chip(0x50), 1, cursor(64, 0x123400), l) == NvEvoStatus::Ok && l.size() == 2);
  CHECK(has(l, 0xc80, 0x85000000u) && has(l, 0xc84, 0x1234));
  // 827d head 0: 32x32 and the cursor ctxdma.
  l.clear();
  CHECK(nv_evo_head_cursor(chip(0x84), 0, cursor(32, 0x1000), l) == NvEvoStatus::Ok && has(l, 0x880, 0x81000000u) && has(l, 0x884, 0x10) &&
        has(l, 0x89c, kNvEvoVramCtxDma));
  // A1R5G5B5 is format 0 on EVO.
  l.clear();
  NvEvoCursor c = cursor(64, 0);
  c.a1r5g5b5 = true;
  CHECK(nv_evo_head_cursor(chip(0x84), 0, c, l) == NvEvoStatus::Ok && has(l, 0x880, 0x84000000u));
  // 907d head 2 (stride 0x300).
  l.clear();
  CHECK(nv_evo_head_cursor(chip(0xd9), 2, cursor(64, 0x200), l) == NvEvoStatus::Ok && has(l, 0xa80, 0x85000000u) && has(l, 0xa84, 2) &&
        has(l, 0xa8c, kNvEvoVramCtxDma));
  // Kepler: up to 128x128 (size code 2); GM107: 256x256 (code 3).
  l.clear();
  CHECK(nv_evo_head_cursor(chip(0xe4), 0, cursor(128, 0), l) == NvEvoStatus::Ok && has(l, 0x480, 0x89000000u));
  CHECK(nv_evo_head_cursor(chip(0xe4), 0, cursor(256, 0), l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_head_cursor(chip(0xf0), 0, cursor(256, 0), l) == NvEvoStatus::BadArgument);
  l.clear();
  CHECK(nv_evo_head_cursor(chip(0x117), 3, cursor(256, 0x4000), l) == NvEvoStatus::Ok && has(l, 0xd80, 0x8d000000u) && has(l, 0xd84, 0x40) &&
        has(l, 0xd8c, kNvEvoVramCtxDma));
  CHECK(nv_evo_cursor_max_size(chip(0x50)) == 64 && nv_evo_cursor_max_size(chip(0xd9)) == 64 && nv_evo_cursor_max_size(chip(0x132)) == 256 &&
        nv_evo_cursor_max_size(chip(0x140)) == 256 && nv_evo_cursor_max_size(chip(0x40)) == 0);
  // c37d head 1: CONTROL (enable, 0xcf, 64x64), COMPOSITION (K1 0xff, K1, -K1 x src alpha, blend), CONTEXT_DMA_CURSOR(0), OFFSET(0).
  l.clear();
  CHECK(nv_evo_head_cursor(chip(0x140), 1, cursor(64, 0x8000), l) == NvEvoStatus::Ok && l.size() == 4);
  CHECK(has(l, 0x249c, 0x800001cfu) && has(l, 0x24a0, 0x72ffu) && has(l, 0x2488, kNvEvoVramCtxDma) && has(l, 0x2490, 0x80));
  CHECK(l.offsets()[0] == 0x249c && l.offsets()[1] == 0x24a0 && l.offsets()[2] == 0x2488 && l.offsets()[3] == 0x2490);
  // c57d 256x256 and A1R5G5B5 (0xe9).
  l.clear();
  c = cursor(256, 0);
  c.a1r5g5b5 = true;
  CHECK(nv_evo_head_cursor(chip(0x162), 7, c, l) == NvEvoStatus::Ok && has(l, 0x209c + 7 * 0x400, 0x800003e9u));
  // ca7d head 1: SURFACE_ADDRESS_HI/LO_CURSOR(0) with TARGET and ENABLE, head stride 0x800.
  l.clear();
  c = cursor(128, 0x1234567800ull);
  CHECK(nv_evo_head_cursor(chip(0x1a2), 1, c, l) == NvEvoStatus::Ok && l.size() == 4);
  CHECK(has(l, 0x289c, 0x800002cfu) && has(l, 0x28a0, 0x72ffu) && has(l, 0x2970, 0x12) && has(l, 0x2978, 0x34567805u));
  c.image.target = surface_target::kPciCoherent;
  c.image.offset = 0x10;   // GB202 addresses are 16-byte units
  l.clear();
  CHECK(nv_evo_head_cursor(chip(0x1a2), 0, c, l) == NvEvoStatus::Ok && has(l, 0x2178, 0x1du));
  // Disable: EVO CONTROL with ENABLE 0 (827d on also the ctxdma 0); NVDisplay CONTROL 0xcf, ctxdma 0; ca7d LO 0.
  NvEvoCursor off;
  l.clear();
  CHECK(nv_evo_head_cursor(chip(0x50), 0, off, l) == NvEvoStatus::Ok && l.size() == 1 && has(l, 0x880, 0x01000000u));
  l.clear();
  CHECK(nv_evo_head_cursor(chip(0xd9), 0, off, l) == NvEvoStatus::Ok && l.size() == 2 && has(l, 0x48c, 0) && lacks(l, 0x484));
  l.clear();
  CHECK(nv_evo_head_cursor(chip(0x140), 0, off, l) == NvEvoStatus::Ok && has(l, 0x209c, 0xcf) && has(l, 0x2088, 0) && lacks(l, 0x2090));
  l.clear();
  CHECK(nv_evo_head_cursor(chip(0x1a2), 0, off, l) == NvEvoStatus::Ok && has(l, 0x2178, 0) && lacks(l, 0x2170));
  // Rejected: a size above the class's (NV50 128), a size that is not a power, an unaligned image, a head the class lacks, NV04.
  CHECK(nv_evo_head_cursor(chip(0x50), 0, cursor(128, 0), l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_head_cursor(chip(0x140), 0, cursor(48, 0), l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_head_cursor(chip(0x140), 0, cursor(64, 0x80), l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_head_cursor(chip(0x140), 0, cursor(64, 1ull << 40), l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_head_cursor(chip(0x1a2), 0, cursor(64, 0x8), l) == NvEvoStatus::BadArgument);
  c = cursor(64, 0);
  c.image.target = 4;
  CHECK(nv_evo_head_cursor(chip(0x1a2), 0, c, l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_head_cursor(chip(0x50), 2, cursor(64, 0), l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_head_cursor(chip(0x140), 8, cursor(64, 0), l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_head_cursor(chip(0x40), 0, cursor(64, 0), l) == NvEvoStatus::Unsupported);
  // A full list.
  NvEvoMethodList full;
  for (uint32_t i = 0; i < NvEvoMethodList::kCapacity; ++i) CHECK(full.add(0x10000 - 4 - i * 4, i) == NvEvoStatus::Ok);
  CHECK(nv_evo_head_cursor(chip(0x140), 0, cursor(64, 0), full) == NvEvoStatus::NoSpace);
}

void cursor_position() {
  NvEvoPioMethod m[2];
  CHECK(nv_evo_cursor_position_methods(chip(0x50), -1, 5, m) == NvEvoStatus::Ok);
  CHECK(m[0].method == 0x84 && m[0].data == (5u << 16 | 0xffffu) && m[1].method == 0x80 && m[1].data == 0);
  CHECK(nv_evo_cursor_position_methods(chip(0x140), 100, -2, m) == NvEvoStatus::Ok);
  CHECK(m[0].method == 0x208 && m[0].data == (0xfffeu << 16 | 100u) && m[1].method == 0x200 && m[1].data == 1);
  CHECK(nv_evo_cursor_position_methods(chip(0xe4), -32768, 32767, m) == NvEvoStatus::Ok && m[0].data == (0x7fffu << 16 | 0x8000u));
  CHECK(nv_evo_cursor_position_methods(chip(0x50), 32768, 0, m) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_cursor_position_methods(chip(0x50), 0, -32769, m) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_cursor_position_methods(chip(0x40), 0, 0, m) == NvEvoStatus::Unsupported);

  // Through the PIO channel: the position is written before UPDATE, each after FREE reports room.
  for (const uint32_t chipset : {0x50u, 0xd9u, 0x140u}) {
    const NvEvoChip c = chip(chipset);
    FakeNvEvoDisplay fake(c);
    NvEvoEngine engine(c, fake.bar, fake.time);
    NvEvoChannelId id;
    CHECK(nv_evo_channel(c, NvEvoChannelKind::Cursor, 1, id) == NvEvoStatus::Ok);
    const NvEvoUserArea user = nv_evo_user_area(c, id);
    const bool nvd = c.family == NvEvoFamily::NvDisplay;
    const uint32_t pos = nvd ? 0x208u : 0x84u, upd = nvd ? 0x200u : 0x80u;
    bool ordered = false;
    fake.bar.define(user.offset + upd).on_write([&](uint64_t) { ordered = fake.bar.peek(user.offset + pos) == (20u << 16 | 10u); });
    CHECK(nv_evo_cursor_move(engine, c, 1, 10, 20) == NvEvoStatus::Ok && ordered);
    CHECK(fake.bar.peek(user.offset + upd) == (nvd ? 1u : 0u));
    // FREE never reports room: the 100 ms timeout is passed up.
    fake.pio_free = 0;
    CHECK(nv_evo_cursor_move(engine, c, 1, 0, 0) == NvEvoStatus::Timeout);
    // A head without a cursor channel.
    CHECK(nv_evo_cursor_move(engine, c, 9, 0, 0) == NvEvoStatus::BadArgument);
  }
}

void nv04_pixels() {
  CHECK(nv_evo_nv04_cursor_pixel(0xffff0000u) == 0xfc00 && nv_evo_nv04_cursor_pixel(0x0000ff00u) == 0x03e0);
  CHECK(nv_evo_nv04_cursor_pixel(0x7f0000ffu) == 0x001f && nv_evo_nv04_cursor_pixel(0x80080808u) == 0x8421);
  CHECK(nv_evo_nv04_cursor_pixel(0x00070707u) == 0);
  CHECK(nv_evo_nv11_cursor_pixel(0x80123456u, false) == 0x81123456u && nv_evo_nv11_cursor_pixel(0xff123456u, false) == 0xff123456u);
  CHECK(nv_evo_nv11_cursor_pixel(0x00123456u, false) == 0x00123456u && nv_evo_nv11_cursor_pixel(0x01000000u, false) == 0x02000000u);
  CHECK(nv_evo_nv11_cursor_pixel(0xfe000000u, false) == 0xff000000u && nv_evo_nv11_cursor_pixel(0x80123456u, true) == 0x56341281u);
  const uint32_t argb[3] = {0xffff0000u, 0x80ffffffu, 0};
  uint16_t out16[3] = {};
  uint32_t out32[3] = {};
  CHECK(nv_evo_nv04_cursor_convert(ArrayView<const uint32_t>(argb), ArrayView<uint16_t>(out16)) == NvEvoStatus::Ok);
  CHECK(out16[0] == 0xfc00 && out16[1] == 0xffff && out16[2] == 0);
  CHECK(nv_evo_nv11_cursor_convert(ArrayView<const uint32_t>(argb), false, ArrayView<uint32_t>(out32)) == NvEvoStatus::Ok && out32[1] == 0x81ffffffu);
  CHECK(nv_evo_nv04_cursor_convert(ArrayView<const uint32_t>(argb), ArrayView<uint16_t>(out16, 2)) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_nv11_cursor_convert(ArrayView<const uint32_t>(argb, 2), true, ArrayView<uint32_t>(out32)) == NvEvoStatus::BadArgument);
}

uint16_t le16(const std::vector<uint8_t>& b, size_t at) { return static_cast<uint16_t>(b[at] | b[at + 1] << 8); }

std::vector<NvEvoGammaEntry> ramp(uint32_t n, uint32_t step) {
  std::vector<NvEvoGammaEntry> g(n);
  for (uint32_t i = 0; i < n; ++i) {
    const uint16_t v = static_cast<uint16_t>(i * step > 0xffff ? 0xffff : i * step);
    g[i] = {v, static_cast<uint16_t>(v / 2), static_cast<uint16_t>(0xffff - v)};
  }
  return g;
}

void lut_tables() {
  NvEvoLutShape s;
  CHECK(nv_evo_lut_shape(chip(0x50), 256, s) == NvEvoStatus::Ok && s.entries == 256 && s.bytes == 257 * 8);
  CHECK(nv_evo_lut_shape(chip(0x50), 1024, s) == NvEvoStatus::BadArgument && nv_evo_lut_shape(chip(0x84), 0, s) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_lut_shape(chip(0xd9), 1024, s) == NvEvoStatus::Ok && s.entries == 1024 && s.bytes == 1025 * 8);
  CHECK(nv_evo_lut_shape(chip(0x140), 256, s) == NvEvoStatus::Ok && s.bytes == 257 * 8);
  CHECK(nv_evo_lut_shape(chip(0x162), 0, s) == NvEvoStatus::Ok && s.entries == 1024 && s.bytes == 32 + 1025 * 8);
  CHECK(nv_evo_lut_shape(chip(0x1a2), 256, s) == NvEvoStatus::Ok && s.bytes == 32 + 1025 * 8);
  CHECK(nv_evo_lut_shape(chip(0x162), 300, s) == NvEvoStatus::BadArgument && nv_evo_lut_shape(chip(0x40), 256, s) == NvEvoStatus::Unsupported);
  CHECK(nv_evo_lut_max_bytes(chip(0x50)) == 2056 && nv_evo_lut_max_bytes(chip(0xe4)) == 8200 && nv_evo_lut_max_bytes(chip(0x172)) == 8232);

  // 507d: the 11-bit value << 3, rounded; the last entry repeated; +6 zero.
  std::vector<uint8_t> out(9000, 0xaa);
  std::vector<NvEvoGammaEntry> g = ramp(256, 257);
  CHECK(nv_evo_lut_fill(chip(0x50), ArrayView<const NvEvoGammaEntry>(g.data(), g.size()), ArrayView<uint8_t>(out.data(), out.size())) == NvEvoStatus::Ok);
  CHECK(le16(out, 0) == 0 && le16(out, 2) == 0 && le16(out, 4) == 0x3ff8 && le16(out, 6) == 0);
  CHECK(le16(out, 255 * 8) == 0x3ff8 && le16(out, 256 * 8) == 0x3ff8 && le16(out, 256 * 8 + 4) == 0 && out[257 * 8] == 0xaa);
  // Entry 1: 257 -> (257 + 16) >> 5 = 8 -> 64; green 128 -> (128 + 16) >> 5 = 4 -> 32.
  CHECK(le16(out, 8) == 64 && le16(out, 10) == 32);
  // 907d with 1024 entries: the 14-bit value + 0x6000 (0x6000 to 0x9fff).
  g = ramp(1024, 64);
  CHECK(nv_evo_lut_fill(chip(0xd9), ArrayView<const NvEvoGammaEntry>(g.data(), g.size()), ArrayView<uint8_t>(out.data(), out.size())) == NvEvoStatus::Ok);
  CHECK(le16(out, 0) == 0x6000 && le16(out, 4) == 0x9fff && le16(out, 8) == 0x6010 && le16(out, 1023 * 8) == 0x9ff0);
  CHECK(le16(out, 1024 * 8) == le16(out, 1023 * 8));
  // c57d identity: 32-byte zero header, a 16-bit ramp, the last entry repeated.
  std::fill(out.begin(), out.end(), 0xaa);
  CHECK(nv_evo_lut_fill(chip(0x162), ArrayView<const NvEvoGammaEntry>(), ArrayView<uint8_t>(out.data(), out.size())) == NvEvoStatus::Ok);
  bool header_zero = true;
  for (int i = 0; i < 32; ++i) header_zero &= out[i] == 0;
  CHECK(header_zero && le16(out, 32) == 0 && le16(out, 32 + 8) == 64 && le16(out, 32 + 1023 * 8) == 0xffff && le16(out, 32 + 1024 * 8 + 2) == 0xffff);
  CHECK(le16(out, 32 + 512 * 8) == static_cast<uint16_t>((512u * 0xffffu + 511u) / 1023u) && out[32 + 1025 * 8] == 0xaa);
  // c57d with 256 entries: three interpolated entries after each, the last towards itself.
  std::vector<NvEvoGammaEntry> g256(256);
  for (uint32_t i = 0; i < 256; ++i) g256[i] = {static_cast<uint16_t>(i * 256), 0, static_cast<uint16_t>(0xffff - i * 256)};
  CHECK(nv_evo_lut_fill(chip(0x172), ArrayView<const NvEvoGammaEntry>(g256.data(), g256.size()), ArrayView<uint8_t>(out.data(), out.size())) == NvEvoStatus::Ok);
  CHECK(le16(out, 32 + 4 * 8) == 256 && le16(out, 32 + 5 * 8) == 320 && le16(out, 32 + 6 * 8) == 384 && le16(out, 32 + 7 * 8) == 448);
  CHECK(le16(out, 32 + 5 * 8 + 4) == 0xffff - 320 && le16(out, 32 + 1020 * 8) == 65280 && le16(out, 32 + 1023 * 8) == 65280 && le16(out, 32 + 1024 * 8) == 65280);
  // Rejected: a short output view, a count that is not 256 or 1024, 1024 entries on 507d.
  CHECK(nv_evo_lut_fill(chip(0x162), ArrayView<const NvEvoGammaEntry>(), ArrayView<uint8_t>(out.data(), 8231)) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_lut_fill(chip(0xd9), ArrayView<const NvEvoGammaEntry>(g.data(), 300), ArrayView<uint8_t>(out.data(), out.size())) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_lut_fill(chip(0x50), ArrayView<const NvEvoGammaEntry>(g.data(), 1024), ArrayView<uint8_t>(out.data(), out.size())) == NvEvoStatus::BadArgument);
  std::vector<NvEvoGammaEntry> big(1025);
  CHECK(nv_evo_lut_fill(chip(0x162), ArrayView<const NvEvoGammaEntry>(big.data(), big.size()), ArrayView<uint8_t>(out.data(), out.size())) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_lut_extract(0xffff, 11) == 2047 && nv_evo_lut_extract(0xffef, 11) == 2047 && nv_evo_lut_extract(0x8000, 14) == 0x2000 && nv_evo_lut_extract(7, 16) == 7);
}

NvEvoHeadLut lut(uint32_t entries, uint64_t offset) {
  NvEvoHeadLut l;
  l.enable = true;
  l.gamma_entries = entries;
  l.table = {kNvEvoVramCtxDma, offset, surface_target::kVram};
  return l;
}

void lut_methods() {
  NvEvoMethodList l;
  // 507d: BASE_LUT_LO (ENABLE, HIRES) and HI; indexed surfaces use LORES; no ctxdma method.
  CHECK(nv_evo_head_lut(chip(0x50), 0, lut(256, 0x2000), l) == NvEvoStatus::Ok && l.size() == 2 && has(l, 0x840, 0xc0000000u) && has(l, 0x844, 0x20));
  l.clear();
  NvEvoHeadLut x = lut(256, 0x2000);
  x.indexed = true;
  CHECK(nv_evo_head_lut(chip(0x50), 0, x, l) == NvEvoStatus::Ok && has(l, 0x840, 0x80000000u));
  // 827d head 1: and CONTEXT_DMA_LUT.
  l.clear();
  CHECK(nv_evo_head_lut(chip(0x94), 1, lut(256, 0x2100), l) == NvEvoStatus::Ok && has(l, 0xc40, 0xc0000000u) && has(l, 0xc44, 0x21) &&
        has(l, 0xc5c, kNvEvoVramCtxDma));
  // 907d: OUTPUT_LUT_LO with INTERPOLATE_257_UNITY_RANGE (7) or INTERPOLATE_1025_UNITY_RANGE (4).
  l.clear();
  CHECK(nv_evo_head_lut(chip(0xd9), 0, lut(256, 0x100), l) == NvEvoStatus::Ok && has(l, 0x448, 0x87000000u) && has(l, 0x44c, 1) && has(l, 0x45c, kNvEvoVramCtxDma));
  l.clear();
  CHECK(nv_evo_head_lut(chip(0x132), 3, lut(1024, 0x100), l) == NvEvoStatus::Ok && has(l, 0x448 + 0x900, 0x84000000u));
  // c37d: CONTROL_OUTPUT_LUT (SIZE_1025, UNITY, INTERPOLATE), OFFSET, CONTEXT_DMA.
  l.clear();
  CHECK(nv_evo_head_lut(chip(0x140), 0, lut(1024, 0x300), l) == NvEvoStatus::Ok && has(l, 0x20a4, 0x102) && has(l, 0x20a8, 3) && has(l, 0x20ac, kNvEvoVramCtxDma));
  l.clear();
  CHECK(nv_evo_head_lut(chip(0x140), 2, lut(256, 0x300), l) == NvEvoStatus::Ok && has(l, 0x28a4, 0x100));
  // c57d head 1: OLUT_CONTROL (INTERPOLATE, DIRECT10, SIZE 1029), FP_NORM_SCALE, CONTEXT_DMA_OLUT, OFFSET_OLUT.
  l.clear();
  CHECK(nv_evo_head_lut(chip(0x162), 1, lut(0, 0x400), l) == NvEvoStatus::Ok && l.size() == 4);
  CHECK(has(l, 0x2680, 0x40509u) && has(l, 0x2684, 0xffffffffu) && has(l, 0x2688, kNvEvoVramCtxDma) && has(l, 0x268c, 4));
  // ca7d head 1: SURFACE_ADDRESS_HI/LO_OLUT (stride 0x800).
  l.clear();
  CHECK(nv_evo_head_lut(chip(0x1a2), 1, lut(256, 0x2'0000'1000ull), l) == NvEvoStatus::Ok && has(l, 0x2a80, 0x40509u) && has(l, 0x2a84, 0xffffffffu) &&
        has(l, 0x2958, 2) && has(l, 0x295c, 0x1005u));
  // Disable: 507d LO 0; 827d also ctxdma 0; 907d LO 0 and ctxdma 0; c37d ctxdma 0 only; c57d on must keep a table.
  NvEvoHeadLut off;
  l.clear();
  CHECK(nv_evo_head_lut(chip(0x50), 1, off, l) == NvEvoStatus::Ok && l.size() == 1 && has(l, 0xc40, 0));
  l.clear();
  CHECK(nv_evo_head_lut(chip(0x84), 0, off, l) == NvEvoStatus::Ok && l.size() == 2 && has(l, 0x85c, 0));
  l.clear();
  CHECK(nv_evo_head_lut(chip(0xd9), 0, off, l) == NvEvoStatus::Ok && l.size() == 2 && has(l, 0x448, 0) && has(l, 0x45c, 0));
  l.clear();
  CHECK(nv_evo_head_lut(chip(0x140), 0, off, l) == NvEvoStatus::Ok && l.size() == 1 && has(l, 0x20ac, 0));
  CHECK(nv_evo_head_lut(chip(0x162), 0, off, l) == NvEvoStatus::BadArgument);
  // Rejected: unaligned table, an identity before c57d, 1024 on 827d, a bad head, NV04.
  CHECK(nv_evo_head_lut(chip(0xd9), 0, lut(256, 0x180), l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_head_lut(chip(0x1a2), 0, lut(256, 0x10), l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_head_lut(chip(0x140), 0, lut(0, 0), l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_head_lut(chip(0x84), 0, lut(1024, 0), l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_head_lut(chip(0x84), 2, lut(256, 0), l) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_head_lut(chip(0x40), 0, lut(256, 0), l) == NvEvoStatus::Unsupported);

  // Double buffering: the copy to write alternates on every flip.
  NvEvoLutBuffers buffers({kNvEvoVramCtxDma, 0x10000, surface_target::kVram}, {kNvEvoVramCtxDma, 0x12100, surface_target::kVram});
  CHECK(buffers.next().offset == 0x10000 && buffers.next_index() == 0);
  buffers.flip();
  CHECK(buffers.next().offset == 0x12100 && buffers.next_index() == 1);
  buffers.flip();
  CHECK(buffers.next().offset == 0x10000);
}

}  // namespace

int main() {
  cursor_methods();
  cursor_position();
  nv04_pixels();
  lut_tables();
  lut_methods();
  if (g_failed) {
    printf("NvEvoCursorLutTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("NvEvoCursorLutTest: all passed\n");
  return 0;
}
