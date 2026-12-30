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

// ------------------------------------------------------------------------------------------------------------------- 2D thin (9.8)

namespace {

// The smallest power of two at least `value` (value 1 .. 2^31).
constexpr uint32_t pow2_ceil(uint32_t value) { return value <= 1 ? 1u : 1u << (32 - __builtin_clz(value - 1)); }
// ceil(a / b) for b > 0.
constexpr uint32_t div_ceil(uint32_t a, uint32_t b) { return a / b + (a % b != 0); }

}  // namespace

uint32_t macro_field_code(uint32_t value) { return value == 0 ? 0 : log2_floor(value); }
uint32_t bank_count_code(uint32_t banks) { return banks < 2 ? 0 : log2_floor(banks) - 1; }

Optional<Tiled2dLayout> tiled_2d_thin_layout(const TileMode& mode, const uint32_t (&macro_modes)[16], uint16_t macro_written,
                                             const Tiled2dInput& in) {
  if (mode.array_mode != ArrayMode::Tiled2dThin1 || in.width == 0 || in.height == 0 || in.width > 16384 || in.height > 16384 ||
      !power_of_two(in.bits_per_element) || in.bits_per_element < 8 || in.bits_per_element > 128 || !power_of_two(in.samples) ||
      in.samples > 16 || (in.fmask && in.samples != 1) || (in.row_size_bytes != 1024 && in.row_size_bytes != 2048 && in.row_size_bytes != 4096) ||
      mode.pipes == 0) [[unlikely]] {
    return {};
  }
  // The macro index the hardware derives (from the selection value for an FMASK), and the tile bytes the surface's own element gives.
  MacroIndexInput index_input{in.macro_bits != 0 ? in.macro_bits : in.bits_per_element, in.samples, in.fmask, in.row_size_bytes};
  const Optional<uint32_t> index = macro_tile_mode_index(mode, index_input);
  const Optional<uint32_t> tile_bytes = macro_tile_bytes(mode, MacroIndexInput{in.bits_per_element, in.samples, in.fmask, in.row_size_bytes});
  if (!index.has_value() || !tile_bytes.has_value() || ((macro_written >> index.value()) & 1u) == 0) [[unlikely]] return {};
  Tiled2dLayout layout;
  layout.macro_index = index.value();
  layout.tile_bytes = tile_bytes.value();
  layout.pipes = mode.pipes;
  layout.macro = decode_macro_tile_mode(macro_modes[layout.macro_index]);
  const uint32_t tile_1x = in.bits_per_element * 64 / 8;
  const uint32_t split = mode.micro_tile_mode == MicroTileMode::Depth ? mode.tile_split_bytes
                                                                       : (mode.sample_split * tile_1x > 256 ? mode.sample_split * tile_1x : 256);
  layout.tile_split_bytes = split < in.row_size_bytes ? split : in.row_size_bytes;
  const MacroTileMode& m = layout.macro;
  // The adjustments 9.8 allows; any that would change the table's entry refuses the surface (see the header).
  const uint32_t tile_width_bytes = layout.tile_bytes * m.bank_width;   // at most 4096 * 8
  const uint32_t min_bank_height = tile_width_bytes >= 256 ? 1u : pow2_ceil(div_ceil(256, tile_width_bytes));
  if (m.bank_height < min_bank_height) [[unlikely]] return {};
  if (in.samples == 1) {
    const uint32_t pipe_row_bytes = tile_width_bytes * layout.pipes;
    const uint32_t min_aspect = pipe_row_bytes >= 256 ? 1u : pow2_ceil(div_ceil(256, pipe_row_bytes));
    if (m.macro_aspect < min_aspect) [[unlikely]] return {};
  }
  if (uint64_t{tile_width_bytes} * m.bank_height > in.row_size_bytes) {
    const bool height_fixed = in.depth && in.bits_per_element >= 64;
    if (m.bank_width > 1 || (!height_fixed && m.bank_height > min_bank_height)) [[unlikely]] return {};
  }
  const Optional<MacroTileSize> size = macro_tile_size(m, layout.pipes);
  if (!size.has_value() || size->height == 0) [[unlikely]] return {};
  layout.macro_size = size.value();
  layout.pitch = div_ceil(in.width, size->width) * size->width;
  layout.height = div_ceil(in.height, size->height) * size->height;
  layout.base_alignment = uint64_t{layout.pipes} * m.bank_width * m.banks * m.bank_height * layout.tile_bytes;
  layout.bytes = uint64_t{layout.pitch} * layout.height * in.bits_per_element / 8 * in.samples;
  return layout;
}

Optional<FmaskElement> fmask_element(uint32_t samples, uint32_t fragments, bool resolved) {
  const bool samples_ok = samples == 2 || samples == 4 || samples == 8 || samples == 16;
  const bool fragments_ok = fragments == 1 || fragments == 2 || fragments == 4 || fragments == 8;
  if (!samples_ok || !fragments_ok || fragments > samples || (fragments == samples && samples == 16))
      [[unlikely]] {
    return {};
  }
  if (fragments == samples) {   // normal MSAA: 2, 4, 8
    if (resolved) return FmaskElement{samples == 8 ? 32u : 8u, 1};
    return samples == 2 ? FmaskElement{1, 8} : samples == 4 ? FmaskElement{2, 4} : FmaskElement{4, 8};
  }
  // EQAA (fewer fragments than samples).
  if (resolved) {
    switch (fragments) {
      case 1: return FmaskElement{samples == 16 ? 16u : 8u, 1};
      case 2: return FmaskElement{samples * 2, 1};
      case 4: return FmaskElement{samples * 4, 1};
      default: return FmaskElement{64, 1};
    }
  }
  switch (fragments) {
    case 1: return FmaskElement{1, samples == 16 ? 16u : 8u};
    case 2: return FmaskElement{2, samples};
    default: return FmaskElement{4, samples};   // 4 fragments, and 8 (16 samples only)
  }
}

Optional<uint32_t> fmask_macro_bits(uint32_t samples, uint32_t fragments) {
  if (!fmask_element(samples, fragments, false).has_value()) [[unlikely]] return {};
  uint32_t bits = log2_floor(fragments) + (samples > fragments ? 1u : 0u);
  bits = bits == 3 ? 4 : bits;
  const uint32_t value = bits * samples;
  return value > 8 ? value : 8u;
}

Optional<FmaskLayout> fmask_layout(const TileMode& mode, const uint32_t (&macro_modes)[16], uint16_t macro_written, uint32_t width,
                                   uint32_t height, uint32_t samples, uint32_t fragments, uint32_t row_size_bytes) {
  const Optional<FmaskElement> element = fmask_element(samples, fragments, false);
  const Optional<uint32_t> macro_bits = fmask_macro_bits(samples, fragments);
  if (!element.has_value() || !macro_bits.has_value()) [[unlikely]] return {};
  // Laid out at its bits per pixel (bits per element times its samples, the same bytes) with one sample: the FMASK's own tile split
  // never splits a pixel's bits (at most 64 bits a pixel, a 512-byte micro tile).
  Tiled2dInput in;
  in.width = width;
  in.height = height;
  in.bits_per_element = element->bits_per_pixel();
  in.samples = 1;
  in.fmask = true;
  in.macro_bits = macro_bits.value();
  in.row_size_bytes = row_size_bytes;
  const Optional<Tiled2dLayout> surface = tiled_2d_thin_layout(mode, macro_modes, macro_written, in);
  if (!surface.has_value()) [[unlikely]] return {};
  FmaskLayout layout;
  layout.surface = surface.value();
  layout.element = element.value();
  const uint64_t tiles = uint64_t{layout.surface.pitch} * layout.surface.height / 64;
  if (tiles == 0 || tiles > (uint64_t{1} << 22) || layout.surface.pitch / 8 > 2048) [[unlikely]] return {};   // the 22-bit and 11-bit fields
  layout.slice_tile_max = static_cast<uint32_t>(tiles - 1);
  layout.pitch_tile_max = layout.surface.pitch / 8 - 1;
  return layout;
}

Optional<CmaskLayout> cmask_layout(uint32_t pitch, uint32_t height, uint32_t chip_pipes) {
  uint32_t cl_width = 0, cl_height = 0;
  switch (chip_pipes) {
    case 2: cl_width = 32, cl_height = 16; break;
    case 4: cl_width = 32, cl_height = 32; break;
    case 8: cl_width = 64, cl_height = 32; break;
    case 16: cl_width = 64, cl_height = 64; break;
    default: return {};
  }
  if (pitch == 0 || height == 0 || pitch > 16384 || height > 16384) [[unlikely]] return {};
  CmaskLayout layout;
  layout.pitch = div_ceil(pitch, 8 * cl_width) * 8 * cl_width;
  layout.height = div_ceil(height, 8 * cl_height) * 8 * cl_height;
  const uint64_t alignment = uint64_t{chip_pipes} * 256;
  const uint64_t raw = uint64_t{layout.pitch} * layout.height / 128;
  layout.slice_bytes = (raw + alignment - 1) / alignment * alignment;
  layout.base_alignment = alignment > 256 ? alignment : 256;
  const uint64_t tile_max = layout.slice_bytes / 128;
  if (tile_max == 0 || tile_max > (uint64_t{1} << 14)) [[unlikely]] return {};
  layout.slice_tile_max = static_cast<uint32_t>(tile_max - 1);
  return layout;
}

}  // namespace hardware::amd_polaris
