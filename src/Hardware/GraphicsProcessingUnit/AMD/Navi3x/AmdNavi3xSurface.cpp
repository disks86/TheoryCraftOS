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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSurface.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xRenderRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSwizzleTables.hpp"

namespace hardware::amd_navi3x::surface {
namespace {

namespace tables = swizzle_tables;
using tables::Table;

// Per raw mode value 0..31: block log2 (0 = not a GFX11 mode, 1 = LINEAR), XOR mode, name.
struct ModeRow {
  uint8_t block_log2;
  bool xor_mode;
  const char* name;
};
constexpr ModeRow kModes[32] = {
    {1, false, "LINEAR"},     {0, false, nullptr},      {8, false, "256B_D"},     {0, false, nullptr},
    {0, false, nullptr},      {12, false, "4KB_S"},     {12, false, "4KB_D"},     {0, false, nullptr},
    {0, false, nullptr},      {16, false, "64KB_S"},    {16, false, "64KB_D"},    {0, false, nullptr},
    {0, false, nullptr},      {0, false, nullptr},      {0, false, nullptr},      {0, false, nullptr},
    {0, false, nullptr},      {16, true, "64KB_S_T"},   {16, true, "64KB_D_T"},   {0, false, nullptr},
    {0, false, nullptr},      {12, true, "4KB_S_X"},    {12, true, "4KB_D_X"},    {0, false, nullptr},
    {16, true, "64KB_Z_X"},   {16, true, "64KB_S_X"},   {16, true, "64KB_D_X"},   {16, true, "64KB_R_X"},
    {18, true, "256KB_Z_X"},  {18, true, "256KB_S_X"},  {18, true, "256KB_D_X"},  {18, true, "256KB_R_X"},
};
constexpr uint32_t raw(SwizzleMode mode) { return static_cast<uint32_t>(mode) & 31; }

bool is_s_mode(SwizzleMode m) {
  return m == SwizzleMode::k4KB_S || m == SwizzleMode::k64KB_S || m == SwizzleMode::k64KB_S_T || m == SwizzleMode::k4KB_S_X ||
         m == SwizzleMode::k64KB_S_X || m == SwizzleMode::k256KB_S_X;
}
bool is_zr_mode(SwizzleMode m) {
  return m == SwizzleMode::k64KB_Z_X || m == SwizzleMode::k64KB_R_X || m == SwizzleMode::k256KB_Z_X || m == SwizzleMode::k256KB_R_X;
}

// The swizzle table of a mode for the resource and sample count (Navi3x.Swizzle.md table names).
Optional<Table> table_for(SwizzleMode mode, ResourceType type, uint32_t samples_log2) {
  if (samples_log2 > 3) [[unlikely]] return {};
  if (is_zr_mode(mode)) {
    const bool big = mode == SwizzleMode::k256KB_Z_X || mode == SwizzleMode::k256KB_R_X;
    return static_cast<Table>(static_cast<uint32_t>(big ? Table::k256KZrX1xaa : Table::k64KZrX1xaa) + samples_log2);
  }
  if (samples_log2 != 0) [[unlikely]] return {};
  switch (mode) {
    case SwizzleMode::k256B_D: return Table::k256D;
    case SwizzleMode::k4KB_D: return Table::k4KD;
    case SwizzleMode::k4KB_D_X: return Table::k4KDX;
    case SwizzleMode::k64KB_D: return Table::k64KD;
    case SwizzleMode::k64KB_D_X: return type == ResourceType::k3D ? Table::k64KD3X : Table::k64KDX;
    case SwizzleMode::k64KB_D_T: return Table::k64KDT;
    case SwizzleMode::k256KB_D_X: return Table::k256KDX;
    case SwizzleMode::k4KB_S: return Table::k4KS3;
    case SwizzleMode::k4KB_S_X: return Table::k4KS3X;
    case SwizzleMode::k64KB_S: return Table::k64KS3;
    case SwizzleMode::k64KB_S_X: return Table::k64KS3X;
    case SwizzleMode::k64KB_S_T: return Table::k64KS3T;
    case SwizzleMode::k256KB_S_X: return Table::k256KS3X;
    default: return {};
  }
}

// Whether a row label names this configuration (pipes 0 in a label: any).
bool label_matches(const tables::RowLabel& label, PipeConfig config, uint32_t size, bool pipe_aligned) {
  const uint32_t pipes = 1u << config.pipes_log2, packers = 1u << config.packers_log2;
  const bool pipes_ok = label.pipes == 0 || label.pipes == pipes;
  const bool packers_ok = label.pipes == 0 || (label.packers_low <= packers && packers <= label.packers_high);
  return pipes_ok && packers_ok && label.size == size && label.pipe_aligned == pipe_aligned;
}

bool config_in_range(PipeConfig config) { return config.pipes_log2 <= 6 && config.packers_log2 <= 5; }

// The parity of a 64-bit word by folding, without a library call for popcount on targets without the instruction.
constexpr uint64_t parity(uint64_t v) {
  v ^= v >> 32;
  v ^= v >> 16;
  v ^= v >> 8;
  v ^= v >> 4;
  return (0x6996u >> (v & 0xF)) & 1;
}

bool add_to(uint64_t* total, uint64_t value) { return !__builtin_add_overflow(*total, value, total); }
bool mul_add_to(uint64_t* total, uint64_t a, uint64_t b) {
  uint64_t product = 0;
  if (__builtin_mul_overflow(a, b, &product)) [[unlikely]] return false;
  return add_to(total, product);
}

// The thick 1 KiB base blocks of 11.3 by element size: 16x8x8, 8x8x8, 8x8x4, 8x4x4, 4x4x4 (log2).
constexpr uint8_t kThickBase[5][3] = {{4, 3, 3}, {3, 3, 3}, {3, 3, 2}, {3, 2, 2}, {2, 2, 2}};

}  // namespace

Optional<SwizzleMode> swizzle_mode(uint32_t value) {
  if (value >= 32 || kModes[value].block_log2 == 0) [[unlikely]] return {};
  return static_cast<SwizzleMode>(value);
}

const char* swizzle_mode_name(SwizzleMode mode) {
  const char* name = kModes[raw(mode)].name;
  return name ? name : "invalid";
}

uint32_t block_log2(SwizzleMode mode) {
  const uint32_t b = kModes[raw(mode)].block_log2;
  return b > 1 ? b : 0;
}

bool is_xor_mode(SwizzleMode mode) { return kModes[raw(mode)].xor_mode; }

bool mode_allowed(SwizzleMode mode, ResourceType type, uint32_t uses) {
  if (kModes[raw(mode)].block_log2 == 0) [[unlikely]] return false;
  bool type_ok = false;
  switch (type) {
    case ResourceType::k1D:
      type_ok = mode == SwizzleMode::kLinear || mode == SwizzleMode::k64KB_Z_X || mode == SwizzleMode::k64KB_R_X;
      break;
    case ResourceType::k2D:
      type_ok = !is_s_mode(mode);
      break;
    case ResourceType::k3D:
      type_ok = mode == SwizzleMode::kLinear || is_s_mode(mode) || is_zr_mode(mode) || mode == SwizzleMode::k64KB_D_X;
      break;
  }
  const bool z_mode = mode == SwizzleMode::k64KB_Z_X || mode == SwizzleMode::k256KB_Z_X;
  const bool r_mode = mode == SwizzleMode::k64KB_R_X || mode == SwizzleMode::k256KB_R_X;
  const uint32_t b = kModes[raw(mode)].block_log2;
  const bool prt_mode = (b == 12 || b == 16) && !(mode == SwizzleMode::k4KB_S_X || mode == SwizzleMode::k4KB_D_X ||
                                                  mode == SwizzleMode::k64KB_Z_X || mode == SwizzleMode::k64KB_S_X ||
                                                  mode == SwizzleMode::k64KB_D_X || mode == SwizzleMode::k64KB_R_X);
  const bool depth_ok = !(uses & kUseDepthStencil) || z_mode;
  const bool dcc_ok = !(uses & kUseDcc) || r_mode;
  const bool prt_ok = !(uses & kUsePrt) || (prt_mode && type != ResourceType::k1D);
  return type_ok & depth_ok & dcc_ok & prt_ok;
}

bool is_thick(SwizzleMode mode, ResourceType type) {
  return type == ResourceType::k3D && (is_s_mode(mode) || mode == SwizzleMode::k64KB_D_X);
}

Optional<BlockExtent> block_extent(SwizzleMode mode, ResourceType type, uint32_t elem_log2, uint32_t samples_log2) {
  const uint32_t b = block_log2(mode);
  if (b == 0 || elem_log2 > 4 || samples_log2 > 3) [[unlikely]] return {};
  if (samples_log2 != 0 && !is_zr_mode(mode)) [[unlikely]] return {};
  if (is_thick(mode, type)) {
    if (samples_log2 != 0) [[unlikely]] return {};
    const uint32_t k = b - 10, a = k / 3, r = k % 3;
    return BlockExtent{kThickBase[elem_log2][0] + a, kThickBase[elem_log2][1] + a + r / 2, kThickBase[elem_log2][2] + a + (r != 0)};
  }
  if (elem_log2 + samples_log2 > b) [[unlikely]] return {};
  const uint32_t n = b - elem_log2 - samples_log2;
  const uint32_t w = ((samples_log2 & 1) == 0) | ((b & 1) == 1);
  const uint32_t width = (n + w) / 2;
  return BlockExtent{width, n - width, 0};
}

uint64_t AddressEquation::evaluate(uint32_t x, uint32_t y, uint32_t z, uint32_t s) const {
  const uint64_t word = uint64_t{x & 0xFFFFu} | uint64_t{y & 0xFFFFu} << 16 | uint64_t{z & 0xFFFFu} << 32 | uint64_t{s & 0xFFu} << 48;
  uint64_t offset = 0;
  uint32_t bit = 0;
  for (const uint16_t id : bits_) {
    offset |= parity(tables::kMasks[id] & word) << bit;
    ++bit;
  }
  return offset;
}

uint64_t AddressEquation::mask(uint32_t bit) const {
  uint16_t id = 0;
  return bits_.try_get(bit, &id) ? tables::kMasks[id] : 0;
}

Optional<uint32_t> swizzle_row(SwizzleMode mode, uint32_t elem_log2, PipeConfig config) {
  if (block_log2(mode) == 0 || elem_log2 > 4 || !config_in_range(config)) [[unlikely]] return {};
  if (!is_xor_mode(mode)) return elem_log2;
  const uint32_t lp = config.pipes_log2, lk = config.packers_log2;
  const uint32_t color_base = 5 * lp + (lk >= 2 ? 5 * (2 * lk - 2) : 0);
  const uint32_t row = color_base + elem_log2;
  if (row >= tables::kRowsPerTable) [[unlikely]] return {};
  if (!label_matches(tables::kRowLabels[row], config, 1u << elem_log2, false)) [[unlikely]] return {};
  return row;
}

Optional<AddressEquation> swizzle_equation(SwizzleMode mode, ResourceType type, uint32_t elem_log2, uint32_t samples_log2,
                                           PipeConfig config) {
  if (!block_extent(mode, type, elem_log2, samples_log2).has_value()) [[unlikely]] return {};
  const Optional<Table> table = table_for(mode, type, samples_log2);
  const Optional<uint32_t> row = swizzle_row(mode, elem_log2, config);
  if (!table.has_value() || !row.has_value()) [[unlikely]] return {};
  const uint32_t t = static_cast<uint32_t>(table.value());
  const uint16_t id = tables::kRows[t][row.value()];
  return AddressEquation(ArrayView<const uint16_t>(tables::kEquations[id], tables::kTableBits[t]));
}

uint64_t pipe_bank_xor_term(SwizzleMode mode, uint32_t pipe_bank_xor, PipeConfig config) {
  const uint32_t b = block_log2(mode);
  if (!is_xor_mode(mode) || b == 0 || config.pipes_log2 > 6) return 0;
  const int32_t lp = static_cast<int32_t>(config.pipes_log2);
  int32_t bank_bits = static_cast<int32_t>(b) - 8 - lp - 2;
  bank_bits = bank_bits < 0 ? 0 : bank_bits;
  bank_bits = bank_bits > 4 ? 4 : bank_bits;
  const uint64_t pipe_mask = (uint64_t{1} << lp) - 1;
  const uint64_t bank_mask = ((uint64_t{1} << bank_bits) - 1) << (lp + 2);
  return ((uint64_t{pipe_bank_xor} & (pipe_mask | bank_mask)) << 8) & ((uint64_t{1} << b) - 1);
}

Optional<uint64_t> element_address(const Surface& surface, const LevelLayout& level, uint32_t x, uint32_t y, uint32_t slice,
                                   uint32_t sample) {
  if (!mode_allowed(surface.mode, surface.type, 0) || surface.elem_log2 > 4) [[unlikely]] return {};
  if (sample >> surface.samples_log2 != 0 || x >= level.pitch || (level.height != 0 && y >= level.height)) [[unlikely]] return {};
  if (surface.mode == SwizzleMode::kLinear) {
    if (surface.samples_log2 != 0) [[unlikely]] return {};
    uint64_t address = level.level_offset;
    uint64_t element = 0;
    if (!mul_add_to(&address, slice, level.slice_size) || !mul_add_to(&element, y, level.pitch) || !add_to(&element, x)) [[unlikely]] {
      return {};
    }
    if (element > (~uint64_t{0} >> surface.elem_log2) || !add_to(&address, element << surface.elem_log2)) [[unlikely]] return {};
    return address;
  }
  const Optional<BlockExtent> extent = block_extent(surface.mode, surface.type, surface.elem_log2, surface.samples_log2);
  const Optional<AddressEquation> equation =
      swizzle_equation(surface.mode, surface.type, surface.elem_log2, surface.samples_log2, surface.config);
  if (!extent.has_value() || !equation.has_value()) [[unlikely]] return {};
  const BlockExtent e = extent.value();
  if ((level.pitch & ((1u << e.width_log2) - 1)) != 0) [[unlikely]] return {};
  if (level.in_tail && surface.samples_log2 != 0) [[unlikely]] return {};
  const bool thick = is_thick(surface.mode, surface.type);
  uint32_t xx = x, yy = y, zz = slice;
  if (level.in_tail) {
    if (__builtin_add_overflow(xx, level.tail_x, &xx) || __builtin_add_overflow(yy, level.tail_y, &yy) ||
        __builtin_add_overflow(zz, level.tail_z, &zz)) [[unlikely]] {
      return {};
    }
  }
  const uint64_t slice_id = thick ? slice >> e.depth_log2 : slice;
  const uint64_t blocks_per_row = level.pitch >> e.width_log2;
  uint64_t block_index = xx >> e.width_log2;
  if (!mul_add_to(&block_index, yy >> e.height_log2, blocks_per_row)) [[unlikely]] return {};
  const uint32_t b = block_log2(surface.mode);
  if (block_index > (~uint64_t{0} >> b)) [[unlikely]] return {};
  const uint64_t in_block = equation.value().evaluate(xx, yy, zz, sample) ^ pipe_bank_xor_term(surface.mode, surface.pipe_bank_xor, surface.config);
  uint64_t address = level.level_offset;
  if (!mul_add_to(&address, slice_id, level.slice_size) || !add_to(&address, block_index << b) || !add_to(&address, in_block)) [[unlikely]] {
    return {};
  }
  return address;
}

// --- DCC and HTILE ---------------------------------------------------------------------------------------------------------------

Optional<uint32_t> dcc_row(SwizzleMode mode, uint32_t elem_log2, bool pipe_aligned, PipeConfig config) {
  if ((mode != SwizzleMode::k64KB_R_X && mode != SwizzleMode::k256KB_R_X) || elem_log2 > 4 || !config_in_range(config)) [[unlikely]] {
    return {};
  }
  if (!pipe_aligned) return elem_log2;
  const int32_t lp = static_cast<int32_t>(config.pipes_log2), lk = static_cast<int32_t>(config.packers_log2);
  const int32_t e = static_cast<int32_t>(elem_log2);
  const int32_t row = lk < 2 ? 5 + e + 5 * lp : 5 + e + 20 + 15 * (lk - 2) + 5 * (lp - lk);
  if (row < 5 || row >= 80) [[unlikely]] return {};
  if (!label_matches(tables::kDccRowLabels[row], config, 1u << elem_log2, true)) [[unlikely]] return {};
  return static_cast<uint32_t>(row);
}

Optional<AddressEquation> dcc_equation(SwizzleMode mode, uint32_t elem_log2, bool pipe_aligned, PipeConfig config) {
  const Optional<uint32_t> row = dcc_row(mode, elem_log2, pipe_aligned, config);
  if (!row.has_value()) [[unlikely]] return {};
  const uint8_t id = mode == SwizzleMode::k64KB_R_X ? tables::kDcc64KRows[row.value()] : tables::kDcc256KRows[row.value()];
  return AddressEquation(ArrayView<const uint16_t>(tables::kDccEquations[id], 17));
}

Optional<uint64_t> dcc_key_address(SwizzleMode mode, uint32_t elem_log2, bool pipe_aligned, PipeConfig config, const DccKeyPlace& place,
                                   uint32_t x, uint32_t y) {
  const Optional<AddressEquation> equation = dcc_equation(mode, elem_log2, pipe_aligned, config);
  if (!equation.has_value() || place.meta_block_log2 > 20) [[unlikely]] return {};
  const uint64_t block_mask = (uint64_t{1} << place.meta_block_log2) - 1;
  const uint64_t pipe_xor = ((uint64_t{place.pipe_xor_bits} & ((uint64_t{1} << config.pipes_log2) - 1)) << 8) & block_mask;
  const uint64_t key = (equation.value().evaluate(x, y, place.slice, 0) >> 1) ^ pipe_xor;
  if (place.block_index > (~uint64_t{0} >> place.meta_block_log2)) [[unlikely]] return {};
  uint64_t address = 0;
  if (!mul_add_to(&address, place.slice, place.slice_size) || !add_to(&address, place.block_index << place.meta_block_log2) ||
      !add_to(&address, key)) [[unlikely]] {
    return {};
  }
  return address;
}

Optional<uint32_t> htile_row(uint32_t samples_log2, bool pipe_aligned, PipeConfig config) {
  if (samples_log2 > 3 || !config_in_range(config)) [[unlikely]] return {};
  if (!pipe_aligned) return samples_log2;
  const uint32_t lp = config.pipes_log2, lk = config.packers_log2;
  const uint32_t row = 4 + 4 * lp + (lk >= 2 ? 12 * (lk - 1) : 0) + samples_log2;
  if (row >= 80) [[unlikely]] return {};
  if (!label_matches(tables::kHtileRowLabels[row], config, 1u << samples_log2, true)) [[unlikely]] return {};
  return row;
}

Optional<AddressEquation> htile_equation(uint32_t samples_log2, bool pipe_aligned, PipeConfig config) {
  const Optional<uint32_t> row = htile_row(samples_log2, pipe_aligned, config);
  if (!row.has_value()) [[unlikely]] return {};
  return AddressEquation(ArrayView<const uint16_t>(tables::kHtileEquations[tables::kHtileRows[row.value()]], 18));
}

Optional<uint64_t> htile_offset(uint32_t samples_log2, bool pipe_aligned, PipeConfig config, uint32_t x, uint32_t y, uint32_t z) {
  const Optional<AddressEquation> equation = htile_equation(samples_log2, pipe_aligned, config);
  if (!equation.has_value()) [[unlikely]] return {};
  return equation.value().evaluate(x, y, z, 0) >> 1;
}

// --- DCC control -----------------------------------------------------------------------------------------------------------------

bool dcc_image_store_allowed(const ChipInfo& chip, const DccSettings& s) {
  const bool form128 = !s.independent_64b && s.independent_128b && s.max_compressed == DccBlock::k128B;
  const bool form64 = s.independent_64b && s.independent_128b && s.max_compressed == DccBlock::k64B;
  const bool form256 = !s.independent_64b && s.independent_128b && s.max_compressed == DccBlock::k256B && chip.level != Level::kGfx11;
  return form128 | form64 | form256;
}

uint32_t min_compressed_block_bytes(const ChipInfo& chip) { return !chip.apu || chip.chip == Chip::kStrixHalo ? 32 : 64; }

uint32_t cb_fdcc_control(const ChipInfo& chip, const DccSettings& settings, bool dcc_enabled, uint32_t samples_log2) {
  using R = reg::render::CbColor0FdccControl;
  constexpr uint32_t kMaxUncompressed256B = 2, kMin32B = 0, kMin64B = 1;
  uint32_t value = R::kMaxUncompressedBlockSize.place(kMaxUncompressed256B) |
                   R::kMinCompressedBlockSize.place(min_compressed_block_bytes(chip) == 32 ? kMin32B : kMin64B) |
                   R::kMaxCompressedBlockSize.place(static_cast<uint32_t>(settings.max_compressed)) |
                   R::kIndependent64bBlocks.place(settings.independent_64b) | R::kIndependent128bBlocks.place(settings.independent_128b);
  if (dcc_enabled) value |= R::kDisableConstantEncodeReg.place(1) | R::kFdccEnable.place(1);
  if (chip.gc >= ip_version(11, 0, 4)) {
    value |= R::kEnableMaxCompFragOverride.place(1) | R::kMaxCompFrags.place(samples_log2 >= 2 ? 1 : 0);
  }
  return value;
}

// --- Modifiers -------------------------------------------------------------------------------------------------------------------
namespace {
namespace mod {
constexpr uint32_t kTileVersionShift = 0, kTileShift = 8, kDcc = 13, kRetile = 14, kPipeAlign = 15, kIndependent64 = 16,
                   kIndependent128 = 17, kMaxBlockShift = 18, kPipeXorShift = 21, kPackersShift = 27;
// Every bit a GFX11 modifier may set below the vendor byte.
constexpr uint64_t kKnownBits = 0xFFull | (0x1Full << 8) | (0x7Full << 13) | (0x7ull << 21) | (0x7ull << 27);
}  // namespace mod

uint64_t gfx11_modifier(SwizzleMode tile, PipeConfig config, bool dcc, bool retile, bool pipe_align, DccSettings settings) {
  Modifier m;
  m.tile = tile;
  m.tile_version = kTileVersionGfx11;
  m.pipe_xor_bits = modifier_pipe_xor_bits(tile, config);
  m.packers_log2 = config.packers_log2;
  m.dcc = dcc;
  m.dcc_retile = retile;
  m.dcc_pipe_align = pipe_align;
  m.dcc_settings = settings;
  return encode_modifier(m);
}
}  // namespace

uint64_t encode_modifier(const Modifier& m) {
  if (m.tile == SwizzleMode::kLinear) return kModifierLinear;
  uint64_t v = kModifierVendorAmd | uint64_t{m.tile_version & 0xFF} << mod::kTileVersionShift | uint64_t{raw(m.tile)} << mod::kTileShift |
               uint64_t{m.pipe_xor_bits & 7} << mod::kPipeXorShift | uint64_t{m.packers_log2 & 7} << mod::kPackersShift;
  if (m.dcc) {
    v |= uint64_t{1} << mod::kDcc | uint64_t{m.dcc_retile} << mod::kRetile | uint64_t{m.dcc_pipe_align} << mod::kPipeAlign |
         uint64_t{m.dcc_settings.independent_64b} << mod::kIndependent64 | uint64_t{m.dcc_settings.independent_128b} << mod::kIndependent128 |
         uint64_t{static_cast<uint32_t>(m.dcc_settings.max_compressed)} << mod::kMaxBlockShift;
  }
  return v;
}

Optional<Modifier> decode_modifier(uint64_t value) {
  Modifier m;
  if (value == kModifierLinear) {
    m.tile = SwizzleMode::kLinear;
    return m;
  }
  if ((value >> 56) != 0x02 || (value & ~(uint64_t{0xFF} << 56) & ~mod::kKnownBits) != 0) [[unlikely]] return {};
  m.tile_version = value & 0xFF;
  if (m.tile_version != kTileVersionGfx9 && m.tile_version != kTileVersionGfx11) [[unlikely]] return {};
  const Optional<SwizzleMode> tile = swizzle_mode((value >> mod::kTileShift) & 0x1F);
  if (!tile.has_value() || tile.value() == SwizzleMode::kLinear) [[unlikely]] return {};
  m.tile = tile.value();
  m.dcc = (value >> mod::kDcc) & 1;
  const uint32_t block = (value >> mod::kMaxBlockShift) & 3;
  const uint64_t dcc_detail = value & (uint64_t{0x7F} << mod::kRetile);
  if (block == 3 || (!m.dcc && dcc_detail != 0)) [[unlikely]] return {};
  m.dcc_retile = (value >> mod::kRetile) & 1;
  m.dcc_pipe_align = (value >> mod::kPipeAlign) & 1;
  m.dcc_settings.independent_64b = (value >> mod::kIndependent64) & 1;
  m.dcc_settings.independent_128b = (value >> mod::kIndependent128) & 1;
  m.dcc_settings.max_compressed = static_cast<DccBlock>(block);
  if (!m.dcc) m.dcc_settings = DccSettings{false, false, DccBlock::k64B};
  m.pipe_xor_bits = (value >> mod::kPipeXorShift) & 7;
  m.packers_log2 = (value >> mod::kPackersShift) & 7;
  return m;
}

uint32_t modifier_pipe_xor_bits(SwizzleMode mode, PipeConfig config) {
  const uint32_t b = block_log2(mode);
  if (b < 8) return 0;
  const uint32_t limit = b - 8;
  return config.pipes_log2 < limit ? config.pipes_log2 : limit;
}

uint32_t supported_modifiers(const ChipInfo& chip, PipeConfig config, ArrayView<uint64_t> out) {
  uint64_t list[kMaxModifiers] = {};
  uint32_t n = 0;
  const auto add_rx = [&](SwizzleMode mode) {
    if (chip.level != Level::kGfx11) list[n++] = gfx11_modifier(mode, config, true, false, true, DccSettings{false, true, DccBlock::k256B});
    list[n++] = gfx11_modifier(mode, config, true, false, true, DccSettings{false, true, DccBlock::k128B});
    list[n++] = gfx11_modifier(mode, config, true, true, false, DccSettings{false, true, DccBlock::k128B});
    list[n++] = gfx11_modifier(mode, config, true, true, false, DccSettings{true, true, DccBlock::k64B});
    list[n++] = gfx11_modifier(mode, config, false, false, false, DccSettings{});
  };
  // 256KB_R_X first when there are more than 16 pipes; never on the APUs (the display cannot scan it out).
  const bool big_first = config.pipes_log2 > 4;
  if (!chip.apu && big_first) add_rx(SwizzleMode::k256KB_R_X);
  add_rx(SwizzleMode::k64KB_R_X);
  if (!chip.apu && !big_first) add_rx(SwizzleMode::k256KB_R_X);
  list[n++] = gfx11_modifier(SwizzleMode::k4KB_D_X, config, false, false, false, DccSettings{});
  Modifier plain;
  plain.tile = SwizzleMode::k64KB_D;
  plain.tile_version = kTileVersionGfx9;
  list[n++] = encode_modifier(plain);
  list[n++] = kModifierLinear;
  uint32_t written = 0;
  for (uint32_t i = 0; i < n && i < out.size(); ++i) {
    out[i] = list[i];
    ++written;
  }
  return written;
}

bool modifier_importable(uint64_t value, bool single_plane) {
  const Optional<Modifier> decoded = decode_modifier(value);
  if (!decoded.has_value()) [[unlikely]] return false;
  const Modifier& m = decoded.value();
  if (m.tile == SwizzleMode::kLinear) return true;
  const uint32_t bit = 1u << raw(m.tile);
  constexpr uint32_t kPlainModes = 0xCC440440u, kDccModes = 0x88000000u;
  if (m.tile_version == kTileVersionGfx9 && is_xor_mode(m.tile)) return false;
  if (m.dcc) return single_plane && (bit & kDccModes) != 0;
  return (bit & kPlainModes) != 0;
}

}  // namespace hardware::amd_navi3x::surface
