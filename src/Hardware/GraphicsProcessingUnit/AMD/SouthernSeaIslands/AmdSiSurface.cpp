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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSurface.hpp"

namespace hardware::amd_si {

namespace {

constexpr bool is_pow2(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }
// log2 of a power of two (the callers check is_pow2 first, so the argument is never 0).
constexpr uint32_t log2_pow2(uint64_t v) { return static_cast<uint32_t>(__builtin_ctzll(v)); }
constexpr uint64_t align_up(uint64_t v, uint64_t pow2) { return (v + pow2 - 1) & ~(pow2 - 1); }
constexpr uint32_t next_pow2(uint32_t v) { return v <= 1 ? 1u : 1u << (32 - __builtin_clz(v - 1)); }
constexpr uint32_t max_u32(uint32_t a, uint32_t b) { return a > b ? a : b; }
constexpr uint32_t parity(uint32_t v) { return static_cast<uint32_t>(__builtin_popcount(v)) & 1u; }

// Element sizes 9.8 / 9.9 lay out (96 is handled before as three 32-bit elements).
constexpr bool valid_element_bits(uint32_t bits) { return is_pow2(bits) && bits <= 128; }
constexpr bool valid_samples(uint32_t samples) { return is_pow2(samples) && samples <= 16; }

// --- 9.9 micro-tile element index tables. A code is the coordinate (0 x, 1 y, 2 z) times 8 plus the bit of that coordinate.
constexpr uint8_t X(uint8_t n) { return n; }
constexpr uint8_t Y(uint8_t n) { return static_cast<uint8_t>(8 + n); }
constexpr uint8_t Z(uint8_t n) { return static_cast<uint8_t>(16 + n); }
struct IndexBits {
  uint8_t bits[6];
};
// Indexed by log2(bits per element / 8): 8, 16, 32, 64, 128.
constexpr IndexBits kDisplayIndex[5] = {
    {{X(0), X(1), X(2), Y(1), Y(0), Y(2)}}, {{X(0), X(1), X(2), Y(0), Y(1), Y(2)}}, {{X(0), X(1), Y(0), X(2), Y(1), Y(2)}},
    {{X(0), Y(0), X(1), X(2), Y(1), Y(2)}}, {{Y(0), X(0), X(1), X(2), Y(1), Y(2)}},
};
constexpr IndexBits kThinIndex = {{X(0), Y(0), X(1), Y(1), X(2), Y(2)}};
constexpr IndexBits kRotatedIndex[4] = {
    {{Y(0), Y(1), Y(2), X(1), X(0), X(2)}}, {{Y(0), Y(1), Y(2), X(0), X(1), X(2)}}, {{Y(0), Y(1), X(0), Y(2), X(1), X(2)}},
    {{Y(0), X(0), Y(1), X(1), X(2), Y(2)}},
};
constexpr IndexBits kThickIndex[5] = {
    {{X(0), Y(0), X(1), Y(1), Z(0), Z(1)}}, {{X(0), Y(0), X(1), Y(1), Z(0), Z(1)}}, {{X(0), Y(0), X(1), Z(0), Y(1), Z(1)}},
    {{X(0), Y(0), Z(0), X(1), Y(1), Z(1)}}, {{X(0), Y(0), Z(0), X(1), Y(1), Z(1)}},
};

// --- 9.9 step 8 pipe functions and step 9 bank functions. Bit i is the parity of (tx & x_mask[i]) ^ (ty & y_mask[i]), where bit k of a
// mask stands for coordinate bit k + 3 of the document's notation (x3 = bit 0 of tx).
struct XorRow {
  uint8_t count;
  uint8_t x_mask[4];
  uint8_t y_mask[4];
};
struct PipeRow {
  uint8_t config;
  XorRow row;
};
constexpr PipeRow kPipeRows[] = {
    {0, {1, {1}, {1}}},                                   // P2: x3^y3
    {4, {2, {2, 1}, {1, 2}}},                             // P4_8x16: x4^y3, x3^y4
    {5, {2, {3, 2}, {1, 2}}},                             // P4_16x16: x3^y3^x4, x4^y4
    {6, {2, {3, 2}, {1, 4}}},                             // P4_16x32: x3^y3^x4, x4^y5
    {7, {2, {5, 4}, {1, 4}}},                             // P4_32x32: x3^y3^x5, x5^y5
    {9, {3, {6, 1, 2}, {1, 2, 4}}},                       // P8_16x32_8x16: x4^y3^x5, x3^y4, x4^y5
    {10, {3, {6, 1, 4}, {1, 2, 4}}},                      // P8_32x32_8x16: x4^y3^x5, x3^y4, x5^y5
    {11, {3, {3, 4, 2}, {1, 2, 4}}},                      // P8_16x32_16x16: x3^y3^x4, x5^y4, x4^y5
    {12, {3, {3, 2, 4}, {1, 2, 4}}},                      // P8_32x32_16x16: x3^y3^x4, x4^y4, x5^y5
    {13, {3, {3, 2, 4}, {1, 8, 4}}},                      // P8_32x32_16x32: x3^y3^x4, x4^y6, x5^y5
    {14, {3, {5, 8, 4}, {1, 4, 8}}},                      // P8_32x64_32x32: x3^y3^x5, x6^y5, x5^y6
    {16, {4, {2, 1, 4, 8}, {1, 2, 8, 4}}},                // P16_32x32_8x16: x4^y3, x3^y4, x5^y6, x6^y5
    {17, {4, {3, 2, 4, 8}, {1, 2, 8, 4}}},                // P16_32x32_16x16: x3^y3^x4, x4^y4, x5^y6, x6^y5
};
// Banks 2, 4, 8, 16 (indexed by log2(banks) - 1).
constexpr XorRow kBankRows[4] = {
    {1, {1}, {1}},                                        // x3^y3
    {2, {1, 2}, {2, 1}},                                  // x3^y4, x4^y3
    {3, {1, 2, 4}, {4, 6, 1}},                            // x3^y5, x4^y4^y5, x5^y3
    {4, {1, 2, 4, 8}, {8, 12, 2, 1}},                     // x3^y6, x4^y5^y6, x5^y4, x6^y3
};

const PipeRow* find_pipe_row(uint32_t config) {
  for (const PipeRow& row : kPipeRows) {
    if (row.config == config) return &row;
  }
  return nullptr;
}

uint32_t evaluate(const XorRow& row, uint32_t tx, uint32_t ty) {
  uint32_t value = 0;
  for (uint32_t i = 0; i < row.count; ++i) value |= parity((tx & row.x_mask[i]) ^ (ty & row.y_mask[i])) << i;
  return value;
}

// --- 9.10 metadata element index by pipe configuration: shift, index bits, and the index bit functions over (tx & 3, ty & 3).
struct XmaskRow {
  uint8_t config;
  uint8_t shift;
  XorRow index;  // bit 0 first
};
constexpr XmaskRow kXmaskRows[] = {
    {0, 3, {3, {2, 2, 2}, {1, 2, 0}}},   // P2: bit0 tx1^ty0, bit1 tx1^ty1, bit2 tx1
    {4, 2, {2, {2, 2}, {2, 0}}},         // P4_8x16: tx1^ty1, tx1
    {5, 2, {2, {2, 2}, {1, 0}}},         // P4_16x16: tx1^ty0, tx1
    {6, 2, {2, {2, 2}, {1, 2}}},         // P4_16x32: tx1^ty0, tx1^ty1
    {7, 2, {3, {2, 2, 2}, {1, 2, 0}}},   // P4_32x32: tx1^ty0, tx1^ty1, tx1
    {8, 1, {1, {2}, {0}}},               // P8_16x16_8x16: tx1
    {9, 1, {1, {1}, {0}}},               // P8_16x32_8x16: tx0
    {10, 1, {2, {2, 2}, {2, 0}}},        // P8_32x32_8x16: tx1^ty1, tx1
    {11, 1, {1, {1}, {0}}},              // P8_16x32_16x16: tx0
    {12, 1, {2, {2, 2}, {1, 0}}},        // P8_32x32_16x16: tx1^ty0, tx1
    {13, 1, {2, {2, 2}, {1, 2}}},        // P8_32x32_16x32: tx1^ty0, tx1^ty1
    {14, 1, {3, {2, 2, 2}, {1, 2, 0}}},  // P8_32x64_32x32: tx1^ty0, tx1^ty1, tx1
    {16, 0, {2, {2, 2}, {2, 0}}},        // P16_32x32_8x16: tx1^ty1, tx1
    {17, 0, {2, {2, 2}, {1, 0}}},        // P16_32x32_16x16: tx1^ty0, tx1
};

const XmaskRow* find_xmask_row(uint32_t config) {
  for (const XmaskRow& row : kXmaskRows) {
    if (row.config == config) return &row;
  }
  return nullptr;
}

// GFX6: a thick level with fewer slices than its thickness degrades to the thin mode of the same class (9.8).
ArrayMode gfx6_thin_for_slices(ArrayMode mode, uint32_t slices) {
  switch (mode) {
    case ArrayMode::Tiled1DThick: return ArrayMode::Tiled1DThin1;
    case ArrayMode::Tiled2DThick: return ArrayMode::Tiled2DThin1;
    case ArrayMode::Tiled2DXThick: return slices >= 4 ? ArrayMode::Tiled2DThick : ArrayMode::Tiled2DThin1;
    case ArrayMode::PrtTiledThick: return ArrayMode::PrtTiledThin1;
    case ArrayMode::Prt2DTiledThick: return ArrayMode::Prt2DTiledThin1;
    case ArrayMode::Tiled3DThick: return ArrayMode::Tiled3DThin1;
    case ArrayMode::Tiled3DXThick: return slices >= 4 ? ArrayMode::Tiled3DThick : ArrayMode::Tiled3DThin1;
    case ArrayMode::Prt3DTiledThick: return ArrayMode::Prt3DTiledThin1;
    default: return mode;
  }
}

// 2D modes for the bank slice rotation of 9.9 step 9.
constexpr bool is_2d_rotated(ArrayMode mode) {
  return mode == ArrayMode::Tiled2DThin1 || mode == ArrayMode::Prt2DTiledThin1 || mode == ArrayMode::Tiled2DThick ||
         mode == ArrayMode::Tiled2DXThick || mode == ArrayMode::Prt2DTiledThick;
}
// PRT modes without rotation (9.9 step 7).
constexpr bool is_prt_unrotated(ArrayMode mode) { return mode == ArrayMode::PrtTiledThin1 || mode == ArrayMode::PrtTiledThick; }

}  // namespace

TileModeFields decode_tile_mode(uint32_t word) {
  TileModeFields f;
  f.micro_tile_mode = static_cast<uint8_t>(word & 3);
  f.array_mode = static_cast<uint8_t>((word >> 2) & 0xF);
  f.pipe_config = static_cast<uint8_t>((word >> 6) & 0x1F);
  f.tile_split = static_cast<uint8_t>((word >> 11) & 7);
  f.bank_width = static_cast<uint8_t>((word >> 14) & 3);
  f.bank_height = static_cast<uint8_t>((word >> 16) & 3);
  f.macro_tile_aspect = static_cast<uint8_t>((word >> 18) & 3);
  f.num_banks = static_cast<uint8_t>((word >> 20) & 3);
  f.micro_tile_mode_new = static_cast<uint8_t>((word >> 22) & 7);
  f.sample_split = static_cast<uint8_t>((word >> 25) & 3);
  return f;
}

MacroTileFields decode_macro_tile_mode(uint32_t word) {
  MacroTileFields f;
  f.bank_width = static_cast<uint8_t>(word & 3);
  f.bank_height = static_cast<uint8_t>((word >> 2) & 3);
  f.macro_tile_aspect = static_cast<uint8_t>((word >> 4) & 3);
  f.num_banks = static_cast<uint8_t>((word >> 6) & 3);
  return f;
}

AddrConfig decode_addr_config(uint32_t v) {
  AddrConfig c;
  c.pipes = 1u << (v & 7);
  c.pipe_interleave_bytes = 256u << ((v >> 4) & 7);
  c.bank_interleave = (v >> 8) & 7;
  c.shader_engines_code = (v >> 12) & 3;
  c.shader_engine_tile_size = (v >> 16) & 7;
  c.gpus = (v >> 20) & 7;
  c.multi_gpu_tile_size = (v >> 24) & 3;
  c.row_size = (v >> 28) & 3;
  c.num_lower_pipes = ((v >> 30) & 1) != 0;
  return c;
}

uint32_t array_mode_thickness(ArrayMode mode) {
  switch (mode) {
    case ArrayMode::Tiled1DThick:
    case ArrayMode::Tiled2DThick:
    case ArrayMode::PrtTiledThick:
    case ArrayMode::Prt2DTiledThick:
    case ArrayMode::Tiled3DThick:
    case ArrayMode::Prt3DTiledThick: return 4;
    case ArrayMode::Tiled2DXThick:
    case ArrayMode::Tiled3DXThick: return 8;
    default: return 1;
  }
}
bool array_mode_is_linear(ArrayMode mode) { return mode == ArrayMode::LinearGeneral || mode == ArrayMode::LinearAligned; }
bool array_mode_is_1d(ArrayMode mode) { return mode == ArrayMode::Tiled1DThin1 || mode == ArrayMode::Tiled1DThick; }
bool array_mode_is_macro(ArrayMode mode) { return static_cast<uint8_t>(mode) >= 4; }
bool array_mode_is_3d(ArrayMode mode) { return static_cast<uint8_t>(mode) >= 11; }
bool array_mode_is_prt(ArrayMode mode) {
  return mode == ArrayMode::PrtTiledThin1 || mode == ArrayMode::Prt2DTiledThin1 || mode == ArrayMode::PrtTiledThick ||
         mode == ArrayMode::Prt2DTiledThick || mode == ArrayMode::Prt3DTiledThin1 || mode == ArrayMode::Prt3DTiledThick;
}

Optional<uint32_t> pipe_config_pipes(uint32_t config) {
  if (config == 0) return 2u;
  if (config >= 4 && config <= 7) return 4u;
  if (config >= 8 && config <= 14) return 8u;
  if (config == 16 || config == 17) return 16u;
  return {};
}

Optional<uint32_t> micro_tile_element_index(MicroTileType micro, uint32_t thickness, uint32_t bits, uint32_t x, uint32_t y, uint32_t z) {
  if (!valid_element_bits(bits) || (thickness != 1 && thickness != 4 && thickness != 8)) [[unlikely]] return {};
  const IndexBits* table = nullptr;
  const uint32_t size_class = bits >= 8 ? log2_pow2(bits) - 3 : 0;
  switch (micro) {
    case MicroTileType::Display:
      if (bits >= 8) table = &kDisplayIndex[size_class];
      break;
    case MicroTileType::Thin:
    case MicroTileType::Depth: table = &kThinIndex; break;
    case MicroTileType::Rotated:
      if (bits >= 8 && bits <= 64) table = &kRotatedIndex[size_class];
      break;
    case MicroTileType::Thick:
      if (bits >= 8 && thickness > 1) table = &kThickIndex[size_class];
      break;
  }
  if (table == nullptr) [[unlikely]] return {};
  const uint32_t coords[3] = {x & 7, y & 7, z & 7};
  uint32_t index = 0;
  for (uint32_t i = 0; i < 6; ++i) {
    const uint8_t code = table->bits[i];
    index |= ((coords[code >> 3] >> (code & 7)) & 1u) << i;
  }
  if (thickness > 1) {
    // Bits 6 and 7: z0, z1 for the non-thick types; x2, y2 for the thick type. Bit 8 is z2 with thickness 8.
    if (micro == MicroTileType::Thick) {
      index |= ((coords[0] >> 2) & 1u) << 6;
      index |= ((coords[1] >> 2) & 1u) << 7;
    } else {
      index |= (coords[2] & 3u) << 6;
    }
    if (thickness == 8) index |= ((coords[2] >> 2) & 1u) << 8;
  }
  return index;
}

Optional<uint32_t> pipe_from_coord(uint32_t pipe_config, uint32_t x, uint32_t y) {
  // P8_16x16_8x16 is treated as unsupported (9.9 step 8): the address library's forward and inverse functions disagree on bit 2.
  const PipeRow* row = find_pipe_row(pipe_config);
  if (row == nullptr) [[unlikely]] return {};
  return evaluate(row->row, x >> 3, y >> 3);
}

uint32_t bank_from_coord(uint32_t banks, uint32_t bank_width, uint32_t pipes, uint32_t bank_height, uint32_t pipe_config, uint32_t x,
                         uint32_t y) {
  const uint32_t tx = (x >> 3) / (bank_width * pipes);
  const uint32_t ty = (y >> 3) / bank_height;
  uint32_t bank = evaluate(kBankRows[log2_pow2(banks) - 1], tx, ty);
  if (bank_width == 1 && (pipe_config == static_cast<uint32_t>(PipeConfig::P4_32x32) ||
                          pipe_config == static_cast<uint32_t>(PipeConfig::P8_32x64_32x32))) {
    // 9.9 step 9: bank bit 0 ORed with (bank bit 0 ^ bit 1 of x / 8 ^ bit 2 of x / 8).
    const uint32_t b0 = bank & 1;
    bank |= b0 ^ ((x >> 4) & 1) ^ ((x >> 5) & 1);
  }
  return bank;
}

Swizzle base_swizzle(uint64_t base, uint32_t pipes, uint32_t banks) {
  const uint64_t v = base >> 8;
  Swizzle s;
  s.pipe = static_cast<uint32_t>(v & (pipes - 1));
  s.bank = static_cast<uint32_t>((v >> log2_pow2(pipes)) & (banks - 1));
  return s;
}

Swizzle slice_swizzle(const TileInfo& tile, Swizzle base, uint32_t slice) {
  Swizzle s = base;
  if (array_mode_is_3d(tile.array_mode)) {
    const uint32_t rotation = max_u32(1, tile.pipes / 2 - 1);
    s.pipe = (base.pipe + slice * rotation) % tile.pipes;
    s.bank = (base.bank + slice * rotation / tile.pipes) % tile.banks;
  } else if (array_mode_is_macro(tile.array_mode)) {
    s.bank = (base.bank + slice * (tile.banks / 2 - 1)) % tile.banks;
  }
  return s;
}

Optional<uint64_t> element_bit_address(const LevelLayout& level, uint32_t bits, uint32_t samples, const ElementCoord& c,
                                       const Swizzle& swizzle) {
  if (!valid_element_bits(bits) || !valid_samples(samples)) [[unlikely]] return {};
  if (c.x >= level.pitch || c.y >= level.height || c.z >= level.slices || c.sample >= samples) [[unlikely]] return {};
  const ArrayMode mode = level.tile.array_mode;
  const uint64_t P = level.pitch;
  const uint64_t H = level.height;
  if (array_mode_is_linear(mode)) {
    return ((c.z + static_cast<uint64_t>(c.sample) * level.slices) * P * H + c.y * P + c.x) * bits;
  }
  const uint32_t T = array_mode_thickness(mode);
  Optional<uint32_t> index = micro_tile_element_index(level.tile.micro, T, bits, c.x, c.y, c.z);
  if (!index) [[unlikely]] return {};
  // Element offset inside the micro tile, in bits.
  const uint64_t e_bits = level.tile.micro == MicroTileType::Depth
                              ? static_cast<uint64_t>(*index) * bits * samples + static_cast<uint64_t>(c.sample) * bits
                              : static_cast<uint64_t>(*index) * bits + static_cast<uint64_t>(c.sample) * 64 * T * bits;
  uint64_t m = 8ull * T * bits * samples;  // micro tile bytes
  if (array_mode_is_1d(mode)) {
    const uint64_t slice_bytes = P * H * T * bits * samples / 8;
    const uint64_t byte = (c.z / T) * slice_bytes + ((c.y / 8) * (P / 8) + c.x / 8) * m;
    return byte * 8 + e_bits;
  }
  const TileInfo& t = level.tile;
  const uint64_t bit_position = e_bits & 7;
  uint64_t e = e_bits >> 3;
  // Step 2: tile split.
  uint64_t k = 1;
  uint64_t q = 0;
  if (m > t.tile_split_bytes && T == 1) {
    k = m / t.tile_split_bytes;
    q = e / t.tile_split_bytes;
    e %= t.tile_split_bytes;
    m = t.tile_split_bytes;
  }
  // Steps 3 to 6.
  const uint64_t W = level.macro_width;
  const uint64_t Hm = level.macro_height;
  const uint64_t pb = static_cast<uint64_t>(t.pipes) * t.banks;
  const uint64_t M = m * (W / 8) * (Hm / 8) / pb;
  const uint64_t macro_offset = ((c.y / Hm) * (P / W) + c.x / W) * M;
  const uint64_t slice_bytes = (P / W) * (H / Hm) * M;
  const uint64_t slice_offset = slice_bytes * (q + k * (c.z / T));
  const uint64_t row = (c.y / 8) % t.bank_height;
  const uint64_t column = ((c.x / 8) / t.pipes) % t.bank_width;
  const uint64_t tile_offset = (row * t.bank_width + column) * m;
  const uint64_t total = slice_offset + macro_offset + tile_offset + e;
  // Step 7: PRT modes without rotation use the coordinates inside the macro tile.
  const bool local = is_prt_unrotated(mode);
  const uint32_t px = local ? static_cast<uint32_t>(c.x % W) : c.x;
  const uint32_t py = local ? static_cast<uint32_t>(c.y % Hm) : c.y;
  // Step 8: pipe.
  Optional<uint32_t> pipe_bits = pipe_from_coord(t.pipe_config, px, py);
  if (!pipe_bits) [[unlikely]] return {};
  uint32_t pipe_swizzle = swizzle.pipe;
  const uint32_t slice_group = c.z / T;
  const bool three_d = array_mode_is_3d(mode);
  const uint32_t pipe_rotation = max_u32(1, t.pipes / 2 - 1);
  if (three_d) pipe_swizzle += pipe_rotation * slice_group;
  const uint32_t pipe = (*pipe_bits ^ (pipe_swizzle % t.pipes)) & (t.pipes - 1);
  // Step 9: bank.
  const uint32_t bank_bits = bank_from_coord(t.banks, t.bank_width, t.pipes, t.bank_height, t.pipe_config, px, py);
  uint32_t slice_rotation = 0;
  if (is_2d_rotated(mode)) slice_rotation = (t.banks / 2 - 1) * slice_group;
  else if (three_d) slice_rotation = pipe_rotation * slice_group / t.pipes;
  const uint32_t split_rotation = local ? 0 : (t.banks / 2 + 1) * static_cast<uint32_t>(q);
  const uint32_t bank = ((bank_bits ^ (swizzle.bank + slice_rotation)) ^ split_rotation) & (t.banks - 1);
  // Step 10.
  const uint32_t lp = log2_pow2(t.pipes);
  const uint32_t lb = log2_pow2(t.banks);
  const uint32_t li = log2_pow2(kPipeInterleaveBytes);
  const uint64_t address = (total & (kPipeInterleaveBytes - 1)) | (static_cast<uint64_t>(pipe) << li) |
                           (static_cast<uint64_t>(bank) << (li + lp)) | ((total >> li) << (li + lp + lb));
  return address * 8 + bit_position;
}

// --- 9.10 FMASK formats.
Optional<FmaskFormat> fmask_format(uint32_t samples, uint32_t fragments, bool resolved) {
  if (fragments == 0) fragments = samples;
  if (!valid_samples(samples) || samples < 2 || !is_pow2(fragments) || fragments > samples || fragments > 8) [[unlikely]] return {};
  FmaskFormat f;
  if (fragments == samples) {
    if (samples > 8) [[unlikely]] return {};
    if (!resolved) {
      f.bits_per_element = samples == 2 ? 1 : samples == 4 ? 2 : 4;
      f.samples = samples == 2 ? 8 : samples;
    } else {
      f.bits_per_element = samples == 8 ? 32 : 8;
      f.samples = 1;
    }
    return f;
  }
  // EQAA.
  if ((fragments == 2 || fragments == 4) && samples < 4) [[unlikely]] return {};
  if (fragments == 8 && samples != 16) [[unlikely]] return {};
  if (!resolved) {
    f.bits_per_element = fragments == 1 ? 1 : fragments == 2 ? 2 : 4;
    f.samples = fragments == 1 ? (samples == 16 ? 16 : 8) : samples;
  } else {
    f.bits_per_element = fragments == 1 ? (samples == 16 ? 16 : 8) : fragments == 8 ? 64 : samples * fragments;
    f.samples = 1;
  }
  return f;
}

Optional<uint32_t> fmask_gfx7_selection_bits(uint32_t samples, uint32_t fragments) {
  if (fragments == 0) fragments = samples;
  if (!valid_samples(samples) || samples < 2 || !is_pow2(fragments) || fragments > samples) [[unlikely]] return {};
  uint32_t bits = log2_pow2(fragments) + (samples > fragments ? 1u : 0u);
  if (bits == 3) bits = 4;
  return max_u32(8, bits * samples);
}

Optional<uint32_t> gfx6_fmask_tile_index(uint32_t pixel_bits) {
  switch (pixel_bits) {
    case 8: return 14u;
    case 16: return 15u;
    case 32: return 16u;
    case 64: return 17u;
    default: return {};
  }
}

// --- 9.10 metadata address.
Optional<uint64_t> metadata_bit_address(MetadataKind kind, const MetadataLayout& layout, uint32_t x, uint32_t y, uint32_t slice) {
  if (layout.macro_width == 0 || layout.macro_height == 0 || layout.slice_bytes == 0) [[unlikely]] return {};
  if (x >= layout.pitch || y >= layout.height || slice >= layout.size / layout.slice_bytes) [[unlikely]] return {};
  const XmaskRow* row = find_xmask_row(layout.pipe_config);
  Optional<uint32_t> pipe = pipe_from_coord(layout.pipe_config, x, y);
  if (row == nullptr || !pipe) [[unlikely]] return {};
  const uint32_t tx = x >> 3;
  const uint32_t ty = y >> 3;
  const uint64_t e = kind == MetadataKind::Cmask ? 4 : 32;
  const uint64_t n = kind == MetadataKind::Cmask ? 256 : 512;
  const uint64_t W = layout.macro_width;
  const uint64_t Hm = layout.macro_height;
  const uint64_t P = layout.pitch;
  const uint64_t Hs = layout.height;
  const uint64_t macro_number = x / W + (y / Hm) * (P / W) + static_cast<uint64_t>(slice) * (P / W) * (Hs / Hm);
  const uint64_t macro_offset = macro_number * n * e;
  uint64_t u = (((x % W) / 32) + ((y % Hm) / 32) * (W / 32)) << row->shift;
  const uint64_t index = evaluate(row->index, tx & 3, ty & 3);
  const uint64_t index_mask = (1ull << row->index.count) - 1;
  u = (u & ~index_mask) | index;
  const uint64_t o = e * u + macro_offset;
  const uint64_t span = 8ull * kPipeInterleaveBytes;
  return (o % span) + static_cast<uint64_t>(*pipe) * span + (o / span) * span * layout.pipes;
}

uint32_t metadata_linear_tile_size(Generation generation, uint32_t config) {
  using PC = PipeConfig;
  const auto is = [config](PC c) { return config == static_cast<uint32_t>(c); };
  bool large = false;
  if (generation == Generation::Gfx6) {
    large = is(PC::P8_32x64_32x32) || is(PC::P16_32x32_8x16) || is(PC::P8_32x32_16x16);
  } else {
    large = is(PC::P16_32x32_8x16) || is(PC::P16_32x32_16x16) || is(PC::P8_32x64_32x32) || is(PC::P8_32x32_16x32) ||
            is(PC::P8_32x32_16x16) || is(PC::P8_32x32_8x16) || is(PC::P4_32x32);
  }
  return large ? 64 : 32;
}

// --- PRT and tile-index choices.
Optional<PrtShape> prt_tile_shape(uint32_t bits, bool block_compressed, uint32_t fragments, bool one_dimensional) {
  if (bits < 8 || !valid_element_bits(bits)) [[unlikely]] return {};
  if (fragments == 0) fragments = 1;
  PrtShape s;
  const uint32_t c = log2_pow2(bits) - 3;  // 8 -> 0 ... 128 -> 4
  if (one_dimensional) {
    s.width = 65536u >> c;
    s.height = 1;
    return s;
  }
  if (block_compressed) {
    if (bits == 64) s = {512, 256};
    else if (bits == 128) s = {256, 256};
    else [[unlikely]] return {};
  } else {
    constexpr PrtShape kShapes[5] = {{256, 256}, {256, 128}, {128, 128}, {128, 64}, {64, 64}};
    s = kShapes[c];
  }
  switch (fragments) {
    case 1: break;
    case 2: s.width /= 2; break;
    case 4: s.width /= 2; s.height /= 2; break;
    case 8: s.width /= 4; s.height /= 2; break;
    default: return {};
  }
  return s;
}

Optional<uint32_t> gfx6_prt_tile_index(bool depth, uint32_t bits) {
  if (depth) {
    if (bits == 16) return 3u;
    if (bits == 32) return 6u;
    return {};
  }
  switch (bits) {
    case 8: return 21u;
    case 16: return 22u;
    case 32: return 23u;
    case 64: return 24u;
    case 128: return 25u;
    default: return {};
  }
}

uint32_t default_tile_index(Generation generation, bool tiled_2d, bool display, uint32_t bits) {
  if (!tiled_2d) return display ? 9 : 13;
  if (generation == Generation::Gfx7) return display ? 10 : 14;
  if (display) return bits <= 8 ? 10 : bits <= 16 ? 11 : 12;
  return bits <= 8 ? 14 : bits <= 16 ? 15 : bits <= 32 ? 16 : 17;
}

// --- AmdSiSurfaceLayout.
AmdSiSurfaceLayout::AmdSiSurfaceLayout(Generation generation, const TileModes& tiles, uint32_t row_bytes, uint32_t chip_pipes)
    : generation_(generation), tiles_(tiles), row_bytes_(row_bytes), chip_pipes_(chip_pipes) {}

Optional<TileInfo> AmdSiSurfaceLayout::tile_info(const TileQuery& query) const {
  TileInfo info;
  if (query.index == kLinearGeneralIndex) return info;
  if (query.index >= kTileModeCount || !valid_element_bits(query.bits_per_element) || !valid_samples(query.samples)) [[unlikely]] {
    return {};
  }
  const TileModeFields f = decode_tile_mode(tiles_.modes[query.index]);
  info.array_mode = static_cast<ArrayMode>(f.array_mode);
  info.pipe_config = f.pipe_config;
  Optional<uint32_t> pipes = pipe_config_pipes(f.pipe_config);
  const bool macro = array_mode_is_macro(info.array_mode);
  if (macro && (!pipes || find_pipe_row(f.pipe_config) == nullptr)) [[unlikely]] return {};
  info.pipes = pipes ? *pipes : 2u;
  const uint32_t T = array_mode_thickness(info.array_mode);
  if (generation_ == Generation::Gfx6) {
    info.micro = static_cast<MicroTileType>(f.micro_tile_mode);
    if (macro) {
      info.banks = 2u << f.num_banks;
      info.bank_width = 1u << f.bank_width;
      info.bank_height = 1u << f.bank_height;
      info.macro_aspect = 1u << f.macro_tile_aspect;
    }
    info.tile_split_bytes = 64u << f.tile_split;
    return info;
  }
  if (f.micro_tile_mode_new > static_cast<uint8_t>(MicroTileType::Thick)) [[unlikely]] return {};
  info.micro = static_cast<MicroTileType>(f.micro_tile_mode_new);
  // GFX7 tile split: the TILE_SPLIT field for depth entries, else the sample split rule (FMASK: the selection value, no samples).
  const bool fmask = query.fmask_selection_bits != 0;
  const uint64_t bits = fmask ? query.fmask_selection_bits : query.bits_per_element;
  const uint64_t samples = fmask ? 1 : query.samples;
  uint64_t split = 64u << f.tile_split;
  if (info.micro != MicroTileType::Depth) {
    const uint64_t sample_split = 1u << f.sample_split;
    const uint64_t wanted = sample_split * 8 * T * bits;
    split = wanted > 256 ? wanted : 256;
    if (split > row_bytes_) split = row_bytes_;
  }
  info.tile_split_bytes = static_cast<uint32_t>(split);
  if (!macro) return info;
  uint64_t tile_bytes = samples * 8 * T * bits;
  if (tile_bytes > split) tile_bytes = split;
  if (tile_bytes < 64) tile_bytes = 64;
  if (!is_pow2(tile_bytes) || !tiles_.has_macro) [[unlikely]] return {};
  const uint32_t macro_index = log2_pow2(tile_bytes / 64) + (query.prt ? 8u : 0u);
  if (macro_index >= kMacroTileModeCount) [[unlikely]] return {};
  const MacroTileFields mf = decode_macro_tile_mode(tiles_.macro[macro_index]);
  info.banks = 2u << mf.num_banks;
  info.bank_width = 1u << mf.bank_width;
  info.bank_height = 1u << mf.bank_height;
  info.macro_aspect = 1u << mf.macro_tile_aspect;
  info.macro_index = macro_index;
  return info;
}

Optional<LevelLayout> AmdSiSurfaceLayout::layout_level(const SurfaceDesc& desc, const TileInfo& entry, uint32_t level, uint32_t w,
                                                       uint32_t h, uint32_t slices) const {
  LevelLayout out;
  out.width = w;
  out.height_unaligned = h;
  TileInfo t = entry;
  const uint64_t bits = desc.bits_per_element == 96 ? 32 : desc.bits_per_element;
  const uint64_t N = desc.samples;
  ArrayMode mode = t.array_mode;
  if (generation_ == Generation::Gfx6 && array_mode_thickness(mode) > slices) mode = gfx6_thin_for_slices(mode, slices);
  const bool prt = desc.prt || array_mode_is_prt(mode);

  uint32_t W = 0, Hm = 0;
  uint64_t tile_bytes = 0;
  uint64_t base = 0;
  if (array_mode_is_macro(mode)) {
    const uint32_t T = array_mode_thickness(mode);
    const uint64_t micro_bytes = 8ull * T * bits * N;
    tile_bytes = micro_bytes < t.tile_split_bytes ? micro_bytes : t.tile_split_bytes;
    // Parameter adjustments of 9.8, all powers of two.
    const uint64_t tb_bw = tile_bytes * t.bank_width;
    const uint32_t bank_height_min = tb_bw >= 256 ? 1u : next_pow2(static_cast<uint32_t>(256 / tb_bw));
    t.bank_height = max_u32(t.bank_height, bank_height_min);
    if (N == 1) {
      const uint64_t tb_p_bw = tb_bw * t.pipes;
      const uint32_t aspect_min = tb_p_bw >= 256 ? 1u : next_pow2(static_cast<uint32_t>(256 / tb_p_bw));
      t.macro_aspect = max_u32(t.macro_aspect, aspect_min);
    }
    // The DRAM row limit: bank width first, then bank height (not below its minimum; skipped for depth of 64 or more bits).
    while (tile_bytes * t.bank_width * t.bank_height > row_bytes_ && t.bank_width > 1) t.bank_width /= 2;
    if (!(desc.is_depth && bits >= 64)) {
      while (tile_bytes * t.bank_width * t.bank_height > row_bytes_ && t.bank_height > bank_height_min) t.bank_height /= 2;
    }
    if (t.macro_aspect > t.bank_height * t.banks) [[unlikely]] return {};
    W = 8 * t.bank_width * t.pipes * t.macro_aspect;
    Hm = 8 * t.bank_height * t.banks / t.macro_aspect;
    if (!prt) {
      const bool small = w < W || h < Hm;
      const bool narrow = 256 > tile_bytes * t.pipes * t.bank_width * t.macro_aspect || 256 > tile_bytes * t.bank_width * t.bank_height;
      if (small || (T == 1 && narrow)) mode = T == 1 ? ArrayMode::Tiled1DThin1 : ArrayMode::Tiled1DThick;
    }
  }
  t.array_mode = mode;
  const uint32_t T = array_mode_thickness(mode);
  uint64_t P = w;
  uint64_t H = h;
  uint64_t S = align_up(slices, T);
  if (mode == ArrayMode::LinearGeneral) {
    base = bits >= 8 ? bits / 8 : 1;
  } else if (mode == ArrayMode::LinearAligned) {
    const uint64_t pitch_align = 512 / bits > 8 ? 512 / bits : 8;
    const uint64_t slice_multiple = 2048 / bits > 64 ? 2048 / bits : 64;
    // Increasing the pitch by its alignment until pitch * height * samples is a multiple of slice_multiple: both are powers of two,
    // so the result is the pitch aligned to the larger of pitch_align and slice_multiple / gcd(slice_multiple, height * samples).
    const uint64_t hn = H * N;
    const uint32_t hn_twos = static_cast<uint32_t>(__builtin_ctzll(hn));
    const uint64_t needed = hn_twos >= log2_pow2(slice_multiple) ? 1 : slice_multiple >> hn_twos;
    P = align_up(P, pitch_align > needed ? pitch_align : needed);
    base = kPipeInterleaveBytes;
  } else if (array_mode_is_1d(mode)) {
    P = align_up(P, 8);
    H = align_up(H, 8);
    // Pitch increased by 8 until a slice (times the thickness) is a multiple of 256 bytes, and the stencil slice too.
    const auto pitch_factor = [](uint64_t other_bits) -> uint64_t {
      const uint32_t twos = static_cast<uint32_t>(__builtin_ctzll(other_bits));
      return twos >= 11 ? 1 : 2048ull >> twos;  // 256 bytes = 2048 bits
    };
    uint64_t needed = pitch_factor(H * T * bits * N);
    if (desc.is_depth && desc.has_stencil) {
      const uint64_t stencil = pitch_factor(H * T * 8 * N);
      needed = stencil > needed ? stencil : needed;
    }
    P = align_up(P, needed > 8 ? needed : 8);
    base = kPipeInterleaveBytes;
  } else {
    uint64_t pitch_align = W;
    base = static_cast<uint64_t>(t.pipes) * t.bank_width * t.banks * t.bank_height * tile_bytes;
    if (prt && level == 0) {
      if (generation_ == Generation::Gfx6) {
        const uint64_t macro_bytes = static_cast<uint64_t>(W) * Hm * N * bits / 8;
        if (macro_bytes < kPrtTileBytes) {
          const uint64_t factor = kPrtTileBytes / macro_bytes;
          pitch_align *= factor;
          base *= factor;
        }
      } else if (base < kPrtTileBytes) {
        base = kPrtTileBytes;
      }
    }
    P = align_up(P, pitch_align);
    H = align_up(H, Hm);
    out.macro_width = W;
    out.macro_height = Hm;
    out.tile_bytes = static_cast<uint32_t>(tile_bytes);
  }
  if (P > 0xFFFFFFFFull || H > 0xFFFFFFFFull) [[unlikely]] return {};
  out.pitch = static_cast<uint32_t>(P);
  out.height = static_cast<uint32_t>(H);
  out.slices = static_cast<uint32_t>(S);
  out.slice_bytes = (P * H * bits * N + 7) / 8;
  out.size = out.slice_bytes * S;
  out.base_alignment = base;
  out.tile = t;
  return out;
}

Optional<SurfaceLayout> AmdSiSurfaceLayout::layout(const SurfaceDesc& desc) const {
  const bool wide = desc.bits_per_element == 96;
  if (desc.width == 0 || desc.height == 0 || desc.depth == 0 || desc.array_layers == 0 || desc.width > kMaxSurfaceDimension ||
      desc.height > kMaxSurfaceDimension || desc.depth > kMaxSurfaceSlices || desc.array_layers > kMaxSurfaceSlices ||
      desc.levels == 0 || desc.levels > kMaxMipLevels || !valid_samples(desc.samples) ||
      (!wide && !valid_element_bits(desc.bits_per_element))) [[unlikely]] {
    return {};
  }
  if (static_cast<uint64_t>(desc.depth) * desc.array_layers > kMaxSurfaceSlices) [[unlikely]] return {};
  const uint32_t largest = max_u32(max_u32(desc.width, desc.height), desc.depth);
  if (desc.levels > 32 - static_cast<uint32_t>(__builtin_clz(largest))) [[unlikely]] return {};
  const uint32_t bits = wide ? 32 : desc.bits_per_element;
  TileQuery query;
  query.index = desc.tile_index;
  query.bits_per_element = bits;
  query.samples = desc.samples;
  query.prt = desc.prt;
  query.fmask_selection_bits = desc.fmask_selection_bits;
  Optional<TileInfo> entry = tile_info(query);
  if (!entry) [[unlikely]] return {};
  // 96-bit elements: linear aligned only (9.10).
  if (wide && entry->array_mode != ArrayMode::LinearAligned) [[unlikely]] return {};

  SurfaceLayout out;
  out.bits_per_element = bits;
  out.width_multiplier = wide ? 3 : 1;
  uint64_t total = 0;
  for (uint32_t level = 0; level < desc.levels; ++level) {
    uint32_t w = max_u32(1, desc.width >> level) * out.width_multiplier;
    uint32_t h = max_u32(1, desc.height >> level);
    uint32_t d = max_u32(1, desc.depth >> level);
    if (desc.levels > 1 && level > 0) {
      // Power-of-two padding of the levels after the first (9.10 "requested only for surfaces with more than one level").
      w = next_pow2(w);
      h = next_pow2(h);
      d = next_pow2(d);
    }
    const uint32_t slices = d * desc.array_layers;
    Optional<LevelLayout> lev = layout_level(desc, *entry, level, w, h, slices);
    if (!lev) [[unlikely]] return {};
    if (level == 0 && generation_ == Generation::Gfx7 && desc.prt && array_mode_is_macro(lev->tile.array_mode) && entry->pipes >= 8) {
      // GFX7 PRT with 8 or more pipes: the macro tile must be 64 KiB, else the next tile-mode entry is used, which must be.
      const auto macro_bytes = [&](const LevelLayout& l) {
        return static_cast<uint64_t>(l.macro_width) * l.macro_height * array_mode_thickness(l.tile.array_mode) * bits * desc.samples / 8;
      };
      if (macro_bytes(*lev) != kPrtTileBytes) {
        query.index = desc.tile_index + 1;
        entry = tile_info(query);
        if (!entry) [[unlikely]] return {};
        lev = layout_level(desc, *entry, level, w, h, slices);
        if (!lev || macro_bytes(*lev) != kPrtTileBytes) [[unlikely]] return {};
      }
    }
    lev->offset = align_up(total, lev->base_alignment);
    total = lev->offset + lev->size;
    if (lev->base_alignment > out.base_alignment) out.base_alignment = lev->base_alignment;
    out.levels[level] = *lev;
  }
  out.level_count = desc.levels;
  out.total_bytes = total;
  return out;
}

Optional<FmaskLayout> AmdSiSurfaceLayout::fmask_layout(const SurfaceDesc& color, uint32_t fragments, bool resolved) const {
  Optional<FmaskFormat> format = fmask_format(color.samples, fragments, resolved);
  if (!format) [[unlikely]] return {};
  FmaskLayout out;
  out.format = *format;
  SurfaceDesc desc;
  desc.width = color.width;
  desc.height = color.height;
  desc.array_layers = color.array_layers;
  desc.levels = 1;
  desc.samples = format->samples;
  desc.bits_per_element = format->bits_per_element;
  if (generation_ == Generation::Gfx6) {
    Optional<uint32_t> index = gfx6_fmask_tile_index(format->bits_per_element * format->samples);
    if (!index) [[unlikely]] return {};
    out.tile_index = *index;
  } else {
    if (color.tile_index >= kTileModeCount) [[unlikely]] return {};
    const ArrayMode color_mode = static_cast<ArrayMode>(decode_tile_mode(tiles_.modes[color.tile_index]).array_mode);
    out.tile_index = color_mode == ArrayMode::Tiled3DThin1 ? 15 : 14;
    Optional<uint32_t> selection = fmask_gfx7_selection_bits(color.samples, fragments);
    if (!selection) [[unlikely]] return {};
    desc.fmask_selection_bits = *selection;
  }
  desc.tile_index = out.tile_index;
  Optional<SurfaceLayout> surface = layout(desc);
  if (!surface) [[unlikely]] return {};
  out.surface = *surface;
  const LevelLayout& l0 = surface->levels[0];
  out.slice_tile_max = static_cast<uint32_t>(static_cast<uint64_t>(l0.pitch) * l0.height / 64 - 1);
  out.pitch_tile_max = l0.pitch / 8 - 1;
  out.bank_height_code = log2_pow2(l0.tile.bank_height);
  return out;
}

Optional<MetadataLayout> AmdSiSurfaceLayout::htile_layout(const LevelLayout& depth, uint32_t slices) const {
  // The linear HTILE layout needs the HTILE cache size, which 9.10 does not give; depth surfaces are tiled.
  if (array_mode_is_linear(depth.tile.array_mode) || slices == 0 || depth.pitch == 0 || depth.height == 0) [[unlikely]] return {};
  Optional<uint32_t> pipes = pipe_config_pipes(depth.tile.pipe_config);
  if (!pipes || !is_pow2(chip_pipes_)) [[unlikely]] return {};
  const uint32_t p = *pipes;
  uint32_t w = 512, h = 1;
  while (w > 2 * h * p) {
    w /= 2;
    h *= 2;
  }
  MetadataLayout out;
  out.macro_width = 8 * w;
  out.macro_height = 8 * h * p;
  out.pitch = static_cast<uint32_t>(align_up(depth.pitch, out.macro_width));
  out.height = static_cast<uint32_t>(align_up(depth.height, out.macro_height));
  out.slice_bytes = align_up(static_cast<uint64_t>(out.pitch) * out.height / 16, 2048ull * chip_pipes_);
  out.size = out.slice_bytes * slices;
  out.base_alignment = 256ull * p;
  out.pipe_config = depth.tile.pipe_config;
  out.pipes = p;
  return out;
}

Optional<MetadataLayout> AmdSiSurfaceLayout::cmask_layout(const LevelLayout& color, uint32_t slices) const {
  if (array_mode_is_linear(color.tile.array_mode) || slices == 0 || color.pitch == 0 || color.height == 0) [[unlikely]] return {};
  uint32_t cl_width = 0, cl_height = 0;
  switch (chip_pipes_) {
    case 2: cl_width = 32; cl_height = 16; break;
    case 4: cl_width = 32; cl_height = 32; break;
    case 8: cl_width = 64; cl_height = 32; break;
    case 16: cl_width = 64; cl_height = 64; break;
    default: return {};
  }
  Optional<uint32_t> pipes = pipe_config_pipes(color.tile.pipe_config);
  if (!pipes) [[unlikely]] return {};
  MetadataLayout out;
  out.macro_width = 8 * cl_width;
  out.macro_height = 8 * cl_height;
  out.pitch = static_cast<uint32_t>(align_up(color.pitch, out.macro_width));
  out.height = static_cast<uint32_t>(align_up(color.height, out.macro_height));
  out.slice_bytes = align_up(static_cast<uint64_t>(out.pitch) * out.height / 128, 256ull * chip_pipes_);
  out.size = out.slice_bytes * slices;
  out.base_alignment = 256ull * chip_pipes_;
  out.slice_register = static_cast<uint32_t>(out.slice_bytes / 128 - 1);
  out.pipe_config = color.tile.pipe_config;
  out.pipes = *pipes;
  return out;
}

}  // namespace hardware::amd_si
