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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisSurface.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisRegisters.hpp"

namespace hardware::amd_polaris {
namespace {

constexpr bool power_of_two(uint64_t value) { return value != 0 && (value & (value - 1)) == 0; }
// floor(log2(value)), value > 0.
constexpr uint32_t log2_floor(uint64_t value) { return 63u - static_cast<uint32_t>(__builtin_clzll(value)); }

// PIPE_CONFIG register value -> pipes (SouthernSeaIslands.md 9.8): 0 P2; 4..7 P4_*; 8..14 P8_*; 16, 17 P16_*.
constexpr uint8_t kPipesOfConfig[32] = {2, 0, 0, 0, 4, 4, 4, 4, 8, 8, 8, 8, 8, 8, 8, 0, 16, 16};

}  // namespace

uint32_t pipes_of_config(uint8_t pipe_config) { return pipe_config < 32 ? kPipesOfConfig[pipe_config] : 0; }

TileMode decode_tile_mode(uint32_t word) {
  TileMode mode;
  mode.array_mode = static_cast<ArrayMode>(reg::kGbTileMode0_ArrayMode.take(word));
  mode.pipe_config = static_cast<uint8_t>(reg::kGbTileMode0_PipeConfig.take(word));
  mode.pipes = pipes_of_config(mode.pipe_config);
  mode.tile_split_bytes = 64u << reg::kGbTileMode0_TileSplit.take(word);
  const uint32_t micro = reg::kGbTileMode0_MicroTileModeNew.take(word);
  // Values 5 to 7 are not defined; they are kept as Display only to give the field a value, and no table of the document uses them.
  mode.micro_tile_mode = micro <= 4 ? static_cast<MicroTileMode>(micro) : MicroTileMode::Display;
  mode.sample_split = 1u << reg::kGbTileMode0_SampleSplit.take(word);
  return mode;
}

MacroTileMode decode_macro_tile_mode(uint32_t word) {
  MacroTileMode macro;
  macro.bank_width = 1u << reg::kGbMacrotileMode0_BankWidth.take(word);
  macro.bank_height = 1u << reg::kGbMacrotileMode0_BankHeight.take(word);
  macro.macro_aspect = 1u << reg::kGbMacrotileMode0_MacroTileAspect.take(word);
  macro.banks = 2u << reg::kGbMacrotileMode0_NumBanks.take(word);
  return macro;
}

Optional<MacroTileSize> macro_tile_size(const MacroTileMode& macro, uint32_t pipes) {
  if (pipes == 0 || pipes > 16 || macro.bank_width == 0 || macro.bank_width > 8 || macro.bank_height == 0 || macro.bank_height > 8 ||
      macro.macro_aspect == 0 || macro.macro_aspect > 8 || macro.banks == 0 || macro.banks > 16) [[unlikely]] {
    return {};
  }
  const uint32_t height_scaled = 8 * macro.bank_height * macro.banks;
  if (height_scaled < macro.macro_aspect) [[unlikely]] return {};
  MacroTileSize size;
  size.width = 8 * macro.bank_width * pipes * macro.macro_aspect;
  size.height = height_scaled / macro.macro_aspect;
  return size;
}

Optional<uint32_t> macro_tile_bytes(const TileMode& mode, const MacroIndexInput& input) {
  if (!array_mode_macro_tiled(mode.array_mode) || input.bits_per_element == 0 || input.bits_per_element > 128 || input.samples == 0 ||
      input.samples > 16 || input.row_size_bytes == 0) [[unlikely]] {
    return {};
  }
  const uint32_t thickness = array_mode_thickness(mode.array_mode);
  const uint32_t tile_bytes_1x = input.bits_per_element * 64 * thickness / 8;   // at most 128 * 64 * 8 / 8 = 65536
  uint32_t tile_split = mode.tile_split_bytes;
  if (mode.micro_tile_mode != MicroTileMode::Depth) {
    const uint32_t split = mode.sample_split * tile_bytes_1x;   // at most 8 * 65536
    tile_split = split > 256 ? split : 256;
  }
  tile_split = tile_split < input.row_size_bytes ? tile_split : input.row_size_bytes;
  const uint32_t wanted = input.fmask ? tile_bytes_1x : input.samples * tile_bytes_1x;
  uint32_t tile_bytes = tile_split < wanted ? tile_split : wanted;
  tile_bytes = tile_bytes > 64 ? tile_bytes : 64;
  return tile_bytes;
}

Optional<uint32_t> macro_tile_mode_index(const TileMode& mode, const MacroIndexInput& input) {
  const Optional<uint32_t> bytes = macro_tile_bytes(mode, input);
  if (!bytes) [[unlikely]] return {};
  const uint32_t index = log2_floor(*bytes / 64) + (array_mode_prt(mode.array_mode) ? 8u : 0u);
  if (index > 15) [[unlikely]] return {};
  return index;
}

uint32_t samples_per_split(uint32_t tile_split_bytes, uint32_t bits_per_element) {
  const uint32_t sample_bytes = bits_per_element * 64 / 8;
  return sample_bytes == 0 ? 0 : tile_split_bytes / sample_bytes;
}

Optional<DccInfo> dcc_info(const DccInput& input) {
  if (!input.macro_tiled || input.surface_bytes == 0 || !power_of_two(input.banks) || input.banks > 16 || !power_of_two(input.pipes) ||
      input.pipes > 16 || !power_of_two(input.pipe_interleave_bytes) || input.pipe_interleave_bytes > 4096 || input.samples == 0 ||
      input.samples > 16) [[unlikely]] {
    return {};
  }
  DccInfo info;
  info.dcc_bytes = input.surface_bytes / 256 + ((input.surface_bytes & 255) != 0);
  info.base_alignment = uint64_t{input.banks} * input.pipes * input.pipe_interleave_bytes;
  const uint64_t pipe_bytes = uint64_t{input.pipes} * input.pipe_interleave_bytes;
  if (info.dcc_bytes % info.base_alignment != 0) {
    info.dcc_bytes = (info.dcc_bytes + pipe_bytes - 1) / pipe_bytes * pipe_bytes;
    info.levels_compressible = false;
  }
  info.fast_clear_bytes = info.dcc_bytes;
  if (input.samples > 1) {
    const uint32_t per_split = samples_per_split(input.tile_split_bytes, input.bits_per_element);
    if (per_split != 0 && per_split < input.samples) {
      const uint64_t share = info.dcc_bytes * per_split / input.samples;
      info.fast_clear_bytes = share % pipe_bytes == 0 ? share : 0;
    }
  }
  return info;
}

Optional<uint32_t> dcc_padded_pitch(const DccPadInput& input) {
  const bool applies = input.dcc_compatible && input.macro_tiled && input.base_level && input.samples > 1 &&
                       input.samples_per_split != 0 && input.samples_per_split < input.samples;
  if (!applies) return input.pitch;
  if (input.pitch == 0 || input.height == 0 || input.pitch_alignment == 0 || input.bits_per_element == 0 ||
      input.bits_per_element > 128 || !power_of_two(input.pipes) || input.pipes > 16 || !power_of_two(input.pipe_interleave_bytes) ||
      input.pipe_interleave_bytes > 4096) [[unlikely]] {
    return {};
  }
  const uint64_t multiple = uint64_t{input.pipes} * input.pipe_interleave_bytes * 256;
  const uint64_t per_row_bits = uint64_t{input.height} * input.bits_per_element * input.samples_per_split;
  constexpr uint64_t kMaxGrowth = uint64_t{1} << 20;
  uint64_t pitch = input.pitch;
  const uint64_t limit = pitch + kMaxGrowth;
  // The split's size, in bits, is pitch * per_row_bits; it must be a multiple of `multiple` bytes. Bounded: a fixed number of steps.
  for (;;) {
    uint64_t split_bits = 0;
    if (__builtin_mul_overflow(pitch, per_row_bits, &split_bits)) [[unlikely]] return {};
    if (split_bits % (multiple * 8) == 0) break;
    pitch += input.pitch_alignment;
    if (pitch > limit || pitch > 0xFFFFFFFFu) [[unlikely]] return {};
  }
  return static_cast<uint32_t>(pitch);
}

DccWorkaround fiji_dcc_pipe_workaround(Chip chip, ArrayMode mode, bool base_level, bool dcc_allowed, uint32_t pitch_alignment) {
  DccWorkaround result{pitch_alignment, dcc_allowed};
  if (chip == Chip::Fiji && base_level && mode == ArrayMode::PrtTiledThin1 && !dcc_allowed) {
    result.pitch_alignment = pitch_alignment > 256 ? pitch_alignment : 256;
    result.dcc_allowed = true;
  }
  return result;
}

Optional<uint64_t> meta_base_alignment(uint64_t gfx7_alignment, uint32_t largest_banks) {
  uint64_t result = 0;
  if (largest_banks == 0 || __builtin_mul_overflow(gfx7_alignment, uint64_t{largest_banks}, &result)) [[unlikely]] return {};
  return result;
}

uint32_t largest_bank_count(const uint32_t (&macro_modes)[16], uint16_t written) {
  uint32_t largest = 0;
  for (uint32_t i = 0; i < 16; ++i) {
    const uint32_t banks = decode_macro_tile_mode(macro_modes[i]).banks;
    const bool counted = ((written >> i) & 1u) != 0 && banks > largest;
    largest = counted ? banks : largest;
  }
  return largest;
}

Optional<uint64_t> metadata_nibble_address(const NibbleInput& input) {
  if (!power_of_two(input.bits_per_element) || input.bits_per_element < 8 || input.bits_per_element > 128 ||
      !power_of_two(input.pipe_interleave_bytes) || input.pipe_interleave_bytes > 4096 || !power_of_two(input.pipes) ||
      input.pipes > 16 || !power_of_two(input.banks) || input.banks > 16 || input.data_address < input.data_base ||
      input.samples_per_split > 16) [[unlikely]] {
    return {};
  }
  const uint32_t interleave_log = log2_floor(input.pipe_interleave_bytes);
  const uint32_t pipe_log = log2_floor(input.pipes);
  const uint32_t bank_log = log2_floor(input.banks);
  const uint32_t channel_bits = interleave_log + pipe_log + bank_log;
  const uint64_t channel_mask = (uint64_t{1} << channel_bits) - 1;
  const uint32_t meta_bits = input.kind == MetadataKind::Htile ? 32u : 4u;
  const uint64_t block_bytes = 64ull * input.bits_per_element / 8;
  // Both bases with their low I+P+B bits cleared.
  const uint64_t data_base = input.data_base & ~channel_mask;
  const uint64_t meta_base = input.metadata_base & ~channel_mask;
  // 1. offset = data - data base + metadata base * block * 8 / M.
  uint64_t scaled_meta = 0;
  if (__builtin_mul_overflow(meta_base, block_bytes * 8 / meta_bits, &scaled_meta)) [[unlikely]] return {};
  uint64_t offset = 0;
  if (__builtin_add_overflow(input.data_address - data_base, scaled_meta, &offset)) [[unlikely]] return {};
  // 2. bank and pipe bits.
  const uint64_t bank = (offset >> (interleave_log + pipe_log)) & (input.banks - 1);
  const uint64_t pipe = (offset >> interleave_log) & (input.pipes - 1);
  // 3. remove bits [I+P+B-1 : I], divide by the block size.
  const uint64_t interleave_mask = (uint64_t{1} << interleave_log) - 1;
  const uint64_t compact = (offset & interleave_mask) | ((offset >> channel_bits) << interleave_log);
  uint64_t index = compact / block_bytes;
  // 4. insert the bank bits at log2(blocks per tile); blocks per tile = 64 * bpp / 8 * samples per split / block = samples per split.
  const uint32_t position = input.samples_per_split == 0 ? 0 : log2_floor(input.samples_per_split);
  const uint64_t low_mask = (uint64_t{1} << position) - 1;
  if ((index >> (63 - position - bank_log)) != 0) [[unlikely]] return {};
  index = (index & low_mask) | (bank << position) | ((index >> position) << (position + bank_log));
  // 5. metadata address in the pipe, in nibbles: index * 2 * M / 8.
  uint64_t nibble = 0;
  if (__builtin_mul_overflow(index, uint64_t{2} * meta_bits / 8, &nibble)) [[unlikely]] return {};
  // 6. insert the pipe bits at I + 1.
  const uint32_t pipe_position = interleave_log + 1;
  if ((nibble >> (63 - pipe_position - pipe_log)) != 0) [[unlikely]] return {};
  const uint64_t pipe_low_mask = (uint64_t{1} << pipe_position) - 1;
  return (nibble & pipe_low_mask) | (pipe << pipe_position) | ((nibble >> pipe_position) << (pipe_position + pipe_log));
}

// ------------------------------------------------------------------------------------------------------------------- 1D thin (9.9)

namespace {

// Index bits 0..5 of a micro-tile element (SouthernSeaIslands.md 9.9): each entry names a coordinate bit, x bit n as n, y bit n as
// 4 + n. Rows: Display 8, 16, 32, 64, 128; Thin / depth (any size); Rotated 8, 16, 32, 64.
constexpr uint8_t X(uint8_t n) { return n; }
constexpr uint8_t Y(uint8_t n) { return static_cast<uint8_t>(4 + n); }
constexpr uint8_t kMicroIndexBits[10][6] = {
    {X(0), X(1), X(2), Y(1), Y(0), Y(2)},   // display 8
    {X(0), X(1), X(2), Y(0), Y(1), Y(2)},   // display 16
    {X(0), X(1), Y(0), X(2), Y(1), Y(2)},   // display 32
    {X(0), Y(0), X(1), X(2), Y(1), Y(2)},   // display 64
    {Y(0), X(0), X(1), X(2), Y(1), Y(2)},   // display 128
    {X(0), Y(0), X(1), Y(1), X(2), Y(2)},   // thin, depth
    {Y(0), Y(1), Y(2), X(1), X(0), X(2)},   // rotated 8
    {Y(0), Y(1), Y(2), X(0), X(1), X(2)},   // rotated 16
    {Y(0), Y(1), X(0), Y(2), X(1), X(2)},   // rotated 32
    {Y(0), X(0), Y(1), X(1), X(2), Y(2)},   // rotated 64
};

// log2(bits / 8) for 8 .. 128 bits, else empty.
Optional<uint32_t> size_class(uint32_t bits_per_element) {
  if (bits_per_element < 8 || bits_per_element > 128 || !power_of_two(bits_per_element)) [[unlikely]] return {};
  return log2_floor(bits_per_element / 8);
}

}  // namespace

Optional<Tiled1dLayout> tiled_1d_thin_layout(uint32_t width, uint32_t height, uint32_t bits_per_element) {
  if (width == 0 || height == 0 || width > 16384 || height > 16384 || !size_class(bits_per_element).has_value()) [[unlikely]] return {};
  Tiled1dLayout layout;
  layout.bits_per_element = bits_per_element;
  layout.pitch = (width + 7) & ~7u;
  layout.height = (height + 7) & ~7u;
  const uint64_t row_bytes = uint64_t{layout.height} * bits_per_element / 8;   // bytes of one column of the slice
  // Each step of 8 adds 8 * height * bytes (a multiple of 64): at most four steps reach a multiple of 256.
  for (uint32_t step = 0; (uint64_t{layout.pitch} * row_bytes) % kTiledBaseAlignment != 0; ++step) {
    if (step >= 4) [[unlikely]] return {};
    layout.pitch += 8;
  }
  layout.slice_bytes = uint64_t{layout.pitch} * row_bytes;
  return layout;
}

Optional<uint32_t> micro_tile_thin_index(MicroTileMode mode, uint32_t bits_per_element, uint32_t x, uint32_t y) {
  const Optional<uint32_t> size = size_class(bits_per_element);
  if (!size.has_value()) [[unlikely]] return {};
  uint32_t row = 0;
  switch (mode) {
    case MicroTileMode::Display: row = size.value(); break;
    case MicroTileMode::Thin:
    case MicroTileMode::Depth: row = 5; break;
    case MicroTileMode::Rotated:
      if (size.value() > 3) [[unlikely]] return {};
      row = 6 + size.value();
      break;
    case MicroTileMode::Thick: return {};
  }
  uint32_t index = 0;
  for (uint32_t k = 0; k < 6; ++k) {
    const uint8_t source = kMicroIndexBits[row][k];
    const uint32_t coordinate = source >= 4 ? y : x;
    index |= ((coordinate >> (source & 3)) & 1u) << k;
  }
  return index;
}

Optional<uint64_t> tiled_1d_thin_offset(const Tiled1dLayout& layout, MicroTileMode mode, uint32_t x, uint32_t y) {
  if (x >= layout.pitch || y >= layout.height) [[unlikely]] return {};
  const Optional<uint32_t> index = micro_tile_thin_index(mode, layout.bits_per_element, x, y);
  if (!index.has_value()) [[unlikely]] return {};
  const uint64_t micro_tile_bytes = 64ull * layout.bits_per_element / 8;
  const uint64_t tile = uint64_t{y / 8} * (layout.pitch / 8) + x / 8;
  return tile * micro_tile_bytes + uint64_t{index.value()} * layout.bits_per_element / 8;
}

}  // namespace hardware::amd_polaris
