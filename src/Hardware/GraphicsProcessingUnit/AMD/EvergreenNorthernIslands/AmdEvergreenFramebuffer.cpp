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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenFramebuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenStateRegisters.hpp"

namespace hardware::amd_evergreen::framebuffer {

namespace st = reg::st;
using surface::ArrayMode;

namespace {

// The widest channel of each CB_COLOR0_INFO FORMAT code (StateRegisters companion), indexed by the code; 0 = not a format.
constexpr uint8_t kChannelBits[0x31] = {
    0,  8,  4,  3,  0,  16, 16, 8,  6,  6,  5,  4,  5,  32, 32, 16,   // 0x00 - 0x0F
    16, 24, 32, 24, 32, 11, 11, 11, 11, 10, 8,  10, 32, 32, 32, 16,   // 0x10 - 0x1F
    16, 0,  32, 32, 0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,    // 0x20 - 0x2F
    32,                                                               // 0x30 COLOR_32_32_32_FLOAT
};

constexpr uint32_t kLow8Bits = 0xFF;   // the low 8 bits a >> 8 base drops

uint32_t log2_pow2(uint32_t value) { return static_cast<uint32_t>(__builtin_ctz(value)); }
bool is_pow2(uint32_t value) { return value != 0 && (value & (value - 1)) == 0; }

bool fits(const st::Field& field, uint64_t value) { return value <= (field.mask() >> field.shift); }

// Room for `count` more writes; nothing is written when there is not.
bool room(const StateWrites* out, uint32_t count) {
  return !out->overflowed() && count <= StateWrites::kCapacity - out->count();
}

// A surface address (base + offset) that a >> 8 register can hold: 256-byte aligned, inside the MC space, no wrap.
bool surface_address(const AmdEvergreenChip& chip, uint64_t base, uint64_t offset, uint32_t* reg) {
  const uint64_t limit = uint64_t{1} << chip.mc_address_bits();
  if (base >= limit || offset >= limit - base) [[unlikely]] return false;
  const uint64_t address = base + offset;
  if ((address & kLow8Bits) != 0) [[unlikely]] return false;
  *reg = static_cast<uint32_t>(address >> 8);
  return true;
}

bool samples_valid(uint32_t samples, bool cayman) { return is_pow2(samples) && samples <= (cayman ? 16u : 8u); }

uint32_t color_register(uint32_t index, uint32_t offset_in_target) {
  return index < kFullColorTargets ? st::kCbColor0Base + index * kFullTargetStride + offset_in_target
                                   : st::kCbColor8Base + (index - kFullColorTargets) * kShortTargetStride + offset_in_target;
}

struct TileCodes {
  uint32_t banks = 0, split = 0, width = 0, height = 0, aspect = 0;
};
bool tile_codes(const surface::TilingConfig& config, const surface::Tiling2D& tiling, uint32_t split_bytes, TileCodes* out) {
  return surface::num_banks_code(config.banks, &out->banks) && surface::tile_split_code(split_bytes, &out->split) &&
         surface::dimension_code(tiling.bank_width, &out->width) && surface::dimension_code(tiling.bank_height, &out->height) &&
         surface::dimension_code(tiling.macro_aspect, &out->aspect);
}

// The checks every surface target shares: the level, the layer range and the pitch/slice/dimension words.
struct LevelWords {
  const surface::SurfaceLevel* level = nullptr;
  uint32_t pitch_tile_max = 0, height_tile_max = 0, slice_tile_max = 0;
};
FbError level_words(const surface::SurfaceLayout* layout, uint32_t level, uint32_t first_layer, uint32_t last_layer,
                    LevelWords* out) {
  if (layout == nullptr || level >= layout->levels || level >= surface::kMaxLevels) [[unlikely]] return FbError::BadIndex;
  const surface::SurfaceLevel& l = layout->level[level];
  if (first_layer > last_layer || last_layer >= l.layers) [[unlikely]] return FbError::BadArgument;
  if (!fits(st::kCbColor0View_SliceMax, last_layer)) [[unlikely]] return FbError::FieldOverflow;
  if (l.nblk_x < surface::kMicroTile || l.nblk_y == 0 || l.nblk_x % surface::kMicroTile != 0 || l.width == 0 || l.height == 0)
      [[unlikely]] {
    return FbError::BadArgument;
  }
  const uint64_t tiles = uint64_t{l.nblk_x} * l.nblk_y / 64;
  if (tiles == 0) [[unlikely]] return FbError::BadArgument;
  out->level = &l;
  out->pitch_tile_max = l.nblk_x / surface::kMicroTile - 1;
  out->height_tile_max = (l.nblk_y + surface::kMicroTile - 1) / surface::kMicroTile - 1;
  if (!fits(st::kCbColor0Pitch_PitchTileMax, out->pitch_tile_max) || !fits(st::kCbColor0Slice_SliceTileMax, tiles - 1))
      [[unlikely]] {
    return FbError::FieldOverflow;
  }
  out->slice_tile_max = static_cast<uint32_t>(tiles - 1);
  return FbError::Ok;
}

uint32_t pack_sample(int32_t x, int32_t y, uint32_t sample) {
  return ((static_cast<uint32_t>(x) & 0xF) << (8 * sample)) | ((static_cast<uint32_t>(y) & 0xF) << (8 * sample + 4));
}

struct Pattern {
  int8_t xy[16][2];
  uint8_t samples;
};
// 11.4, sample k of the pattern at xy[k].
constexpr Pattern kPattern2 = {{{4, 4}, {-4, -4}, {4, 4}, {-4, -4}}, 4};   // (4,4) (-4,-4) repeated
constexpr Pattern kPattern4 = {{{-2, -6}, {6, -2}, {-6, 2}, {2, 6}}, 4};
constexpr Pattern kPattern8Evergreen = {{{-1, 1}, {1, 5}, {3, -5}, {5, 3}, {-7, -1}, {-3, -7}, {7, -3}, {-5, 7}}, 8};
constexpr Pattern kPattern8Cayman = {{{1, -3}, {-1, 3}, {5, 1}, {-3, -5}, {-5, 5}, {-7, -1}, {3, 7}, {7, -7}}, 8};
constexpr Pattern kPattern16Cayman = {{{1, 1}, {-1, -3}, {-3, 2}, {4, -1}, {-5, -2}, {2, 5}, {5, 3}, {3, -5},
                                       {-2, 6}, {0, -7}, {-4, -6}, {-6, 4}, {-8, 0}, {7, -4}, {6, 7}, {-7, -8}},
                                      16};

}  // namespace

const char* fb_error_name(FbError error) {
  switch (error) {
    case FbError::Ok: return "ok";
    case FbError::BadIndex: return "bad index";
    case FbError::BadArgument: return "bad argument";
    case FbError::Misaligned: return "misaligned address";
    case FbError::FieldOverflow: return "value does not fit its field";
    case FbError::NoMetadata: return "target has no CMASK/FMASK registers";
    case FbError::LinearDepth: return "linear depth surface";
    case FbError::BadSamples: return "unsupported sample count";
    case FbError::Overflow: return "state list full";
  }
  return "unknown";
}

// --- 11.2 ------------------------------------------------------------------------------------------------------------------

uint32_t format_channel_bits(uint32_t format) { return format < sizeof(kChannelBits) ? kChannelBits[format] : 0; }

bool format_is_depth_like(uint32_t format) {
  return format == st::kCbColor0Info_Color824 || format == st::kCbColor0Info_Color824Float ||
         format == st::kCbColor0Info_Color248 || format == st::kCbColor0Info_Color248Float ||
         format == st::kCbColor0Info_ColorX24832Float;
}

bool exports_16bpc(const ColorFormat& format) {
  const uint32_t bits = format_channel_bits(format.format);
  const uint32_t nt = format.number_type;
  const bool normalized =
      nt == st::kCbColor0Info_NumberUnorm || nt == st::kCbColor0Info_NumberSnorm || nt == st::kCbColor0Info_NumberSrgb;
  return bits != 0 && ((normalized && bits <= 11) || (nt == st::kCbColor0Info_NumberFloat && bits <= 16));
}

bool color_info(const ColorFormat& format, ArrayMode mode, bool fmask, bool rat, uint32_t* out) {
  if (format_channel_bits(format.format) == 0 || format.number_type > st::kCbColor0Info_NumberFloat ||
      format.comp_swap > st::kCbColor0Info_SwapAltRev || format.endian > 3) [[unlikely]] {
    return false;
  }
  const uint32_t nt = format.number_type;
  const bool depth_like = format_is_depth_like(format.format);
  const bool bypass = nt == st::kCbColor0Info_NumberUint || nt == st::kCbColor0Info_NumberSint || depth_like || rat;
  const bool clamp = (nt == st::kCbColor0Info_NumberUnorm || nt == st::kCbColor0Info_NumberSnorm ||
                      nt == st::kCbColor0Info_NumberSrgb) & !bypass;
  *out = st::kCbColor0Info_Endian.place(format.endian) | st::kCbColor0Info_Format.place(format.format) |
         st::kCbColor0Info_ArrayMode.place(static_cast<uint32_t>(mode)) | st::kCbColor0Info_NumberType.place(nt) |
         st::kCbColor0Info_CompSwap.place(format.comp_swap) | st::kCbColor0Info_BlendClamp.place(clamp) |
         st::kCbColor0Info_BlendBypass.place(bypass) | st::kCbColor0Info_SimpleFloat.place(1) |
         st::kCbColor0Info_Compression.place(fmask) |
         st::kCbColor0Info_SourceFormat.place(exports_16bpc(format) ? st::kCbColor0Info_Export4c16bpc
                                                                    : st::kCbColor0Info_Export4c32bpc) |
         st::kCbColor0Info_Rat.place(rat);
  return true;
}

FbError build_color_target(const AmdEvergreenChip& chip, const surface::TilingConfig& config, uint32_t index,
                           const ColorTarget& target, StateWrites* out) {
  if (index >= kColorTargets) [[unlikely]] return FbError::BadIndex;
  const bool full = index < kFullColorTargets;
  if (!full && (target.cmask.present || target.fmask.present)) [[unlikely]] return FbError::NoMetadata;
  const bool cayman = chip.cayman_path();
  if (!samples_valid(target.samples, false)) [[unlikely]] return FbError::BadSamples;
  LevelWords lw;
  if (FbError e = level_words(target.layout, target.level, target.first_layer, target.last_layer, &lw); e != FbError::Ok)
      [[unlikely]] {
    return e;
  }
  const surface::SurfaceLevel& level = *lw.level;
  if (!fits(st::kCbColor0Dim_WidthMax, level.width - 1) || !fits(st::kCbColor0Dim_HeightMax, level.height - 1)) [[unlikely]] {
    return FbError::FieldOverflow;
  }
  uint32_t base = 0, cmask = 0, fmask = 0;
  if (!surface_address(chip, target.base, level.offset, &base)) [[unlikely]] return FbError::Misaligned;
  cmask = base;
  fmask = base;
  uint32_t cmask_slice = 0, fmask_slice = lw.slice_tile_max, fmask_bank_height = 0;
  if (target.cmask.present) {
    if (!surface_address(chip, target.cmask.address, 0, &cmask)) [[unlikely]] return FbError::Misaligned;
    if (!fits(st::kCbColor0CmaskSlice_TileMax, target.cmask.slice_tile_max)) [[unlikely]] return FbError::FieldOverflow;
    cmask_slice = target.cmask.slice_tile_max;
  }
  if (target.fmask.present) {
    if (!surface_address(chip, target.fmask.address, 0, &fmask)) [[unlikely]] return FbError::Misaligned;
    if (!fits(st::kCbColor0FmaskSlice_TileMax, target.fmask.slice_tile_max)) [[unlikely]] return FbError::FieldOverflow;
    if (!surface::dimension_code(target.fmask.bank_height, &fmask_bank_height)) [[unlikely]] return FbError::BadArgument;
    fmask_slice = target.fmask.slice_tile_max;
  }
  uint32_t info = 0;
  if (!color_info(target.format, level.mode, target.fmask.present, false, &info)) [[unlikely]] return FbError::BadArgument;
  TileCodes codes;
  if (!tile_codes(config, target.layout->tiling, target.layout->tiling.tile_split, &codes)) [[unlikely]] {
    return FbError::BadArgument;
  }
  const bool linear = level.mode == ArrayMode::LinearGeneral || level.mode == ArrayMode::LinearAligned;
  const uint32_t format = target.format.format;
  const bool wide = format == st::kCbColor0Info_Color32323232 || format == st::kCbColor0Info_Color32323232Float;   // 16 bytes
  const bool non_disp = linear || target.non_displayable || (cayman && wide);
  uint32_t attrib = st::kCbColor0Attrib_NonDispTilingOrder.place(non_disp) | st::kCbColor0Attrib_TileSplit.place(codes.split) |
                    st::kCbColor0Attrib_NumBanks.place(codes.banks) | st::kCbColor0Attrib_BankWidth.place(codes.width) |
                    st::kCbColor0Attrib_BankHeight.place(codes.height) |
                    st::kCbColor0Attrib_MacroTileAspect.place(codes.aspect) |
                    st::kCbColor0Attrib_FmaskBankHeight.place(fmask_bank_height);
  if (cayman) {
    attrib |= st::kCbColor0Attrib_ForceDstAlpha1.place(!target.format.has_alpha);
    if (target.samples > 1) {
      const uint32_t l2 = log2_pow2(target.samples);
      attrib |= st::kCbColor0Attrib_NumSamples.place(l2) | st::kCbColor0Attrib_NumFragments.place(l2);
    }
  }
  const uint32_t view =
      st::kCbColor0View_SliceStart.place(target.first_layer) | st::kCbColor0View_SliceMax.place(target.last_layer);
  const uint32_t dim = st::kCbColor0Dim_WidthMax.place(level.width - 1) | st::kCbColor0Dim_HeightMax.place(level.height - 1);
  if (!room(out, full ? 15 : 7)) [[unlikely]] return FbError::Overflow;
  out->add(color_register(index, 0x00), base);
  out->add(color_register(index, 0x04), st::kCbColor0Pitch_PitchTileMax.place(lw.pitch_tile_max));
  out->add(color_register(index, 0x08), st::kCbColor0Slice_SliceTileMax.place(lw.slice_tile_max));
  out->add(color_register(index, 0x0C), view);
  out->add(color_register(index, 0x10), info);
  out->add(color_register(index, 0x14), attrib);
  out->add(color_register(index, 0x18), dim);
  if (full) {
    out->add(color_register(index, 0x1C), cmask);
    out->add(color_register(index, 0x20), st::kCbColor0CmaskSlice_TileMax.place(cmask_slice));
    out->add(color_register(index, 0x24), fmask);
    out->add(color_register(index, 0x28), st::kCbColor0FmaskSlice_TileMax.place(fmask_slice));
    for (uint32_t i = 0; i < 4; ++i) out->add(color_register(index, 0x2C + 4 * i), target.clear_word[i]);
  }
  return FbError::Ok;
}

FbError build_unused_color_target(uint32_t index, StateWrites* out) {
  if (index >= kColorTargets) [[unlikely]] return FbError::BadIndex;
  if (!room(out, 1)) [[unlikely]] return FbError::Overflow;
  out->add(color_register(index, 0x10), 0);
  return FbError::Ok;
}

uint32_t rat_pitch_elements(const surface::TilingConfig& config, uint32_t elements, uint32_t element_bytes) {
  const uint32_t interleave = element_bytes == 0 ? 0 : config.group_bytes / element_bytes;
  const uint64_t align = interleave > 64 ? interleave : 64;   // a power of two: group bytes and element bytes are
  return static_cast<uint32_t>((uint64_t{elements} + align - 1) & ~(align - 1));
}

FbError build_rat_target(const AmdEvergreenChip& chip, const surface::TilingConfig& config, uint32_t index, const RatTarget& target,
                         StateWrites* out) {
  if (index >= kColorTargets) [[unlikely]] return FbError::BadIndex;
  if (target.elements == 0 || !is_pow2(target.element_bytes) || target.element_bytes > 16 || !is_pow2(config.group_bytes))
      [[unlikely]] {
    return FbError::BadArgument;
  }
  uint32_t base = 0, immediate = 0, info = 0;
  if (!surface_address(chip, target.base, 0, &base) || !surface_address(chip, target.immediate_base, 0, &immediate)) [[unlikely]] {
    return FbError::Misaligned;
  }
  if (!color_info(target.format, ArrayMode::LinearAligned, false, true, &info)) [[unlikely]] return FbError::BadArgument;
  const uint64_t pitch = rat_pitch_elements(config, target.elements, target.element_bytes);
  // The pitch field is 11 bits of pitch / 8 - 1: a RAT is at most 16384 elements wide (see the status file).
  if (pitch == 0 || !fits(st::kCbColor0Pitch_PitchTileMax, pitch / 8 - 1)) [[unlikely]] return FbError::FieldOverflow;
  const uint32_t full = index < kFullColorTargets;
  if (!room(out, full ? 12 : 8)) [[unlikely]] return FbError::Overflow;
  out->add(color_register(index, 0x00), base);
  out->add(color_register(index, 0x04), st::kCbColor0Pitch_PitchTileMax.place(static_cast<uint32_t>(pitch / 8 - 1)));
  out->add(color_register(index, 0x08), st::kCbColor0Slice_SliceTileMax.place(static_cast<uint32_t>(pitch / 64 - 1)));
  out->add(color_register(index, 0x0C), 0);
  out->add(color_register(index, 0x10), info);
  out->add(color_register(index, 0x14), st::kCbColor0Attrib_NonDispTilingOrder.place(1));
  out->add(color_register(index, 0x18), target.elements - 1);   // DIM = elements - 1 across WIDTH_MAX and HEIGHT_MAX
  if (full) {
    out->add(color_register(index, 0x1C), base);
    out->add(color_register(index, 0x20), 0);
    out->add(color_register(index, 0x24), base);   // the FMASK base is the colour base
    out->add(color_register(index, 0x28), st::kCbColor0FmaskSlice_TileMax.place(static_cast<uint32_t>(pitch / 64 - 1)));
  }
  out->add(st::kCbImmed0Base + 4 * index, immediate);
  return FbError::Ok;
}

uint32_t target_mask(uint32_t write_mask, uint32_t bound, uint32_t colour_targets, uint32_t rat_mask) {
  uint32_t nibbles = 0;
  for (uint32_t i = 0; i < kFullColorTargets; ++i) nibbles |= (0u - ((bound >> i) & 1u)) & (0xFu << (4 * i));
  const uint32_t shift = 4 * colour_targets;
  const uint32_t rat = shift < 32 ? rat_mask << shift : 0;
  return (write_mask & nibbles) | rat;
}

uint32_t shader_mask(uint32_t exported) { return target_mask(0xFFFFFFFFu, exported, 0, 0); }

FbError build_target_masks(uint32_t target_mask_value, uint32_t shader_mask_value, StateWrites* out) {
  if (!room(out, 2)) [[unlikely]] return FbError::Overflow;
  out->add(st::kCbTargetMask, target_mask_value);
  out->add(st::kCbShaderMask, shader_mask_value);
  return FbError::Ok;
}

// --- 11.3 ------------------------------------------------------------------------------------------------------------------

FbError build_depth_target(const AmdEvergreenChip& chip, const surface::TilingConfig& config, const DepthTarget& target,
                           StateWrites* out) {
  const bool cayman = chip.cayman_path();
  if (!samples_valid(target.samples, cayman)) [[unlikely]] return FbError::BadSamples;
  const uint32_t fmt = static_cast<uint32_t>(target.format);
  if (fmt < 1 || fmt > 3) [[unlikely]] return FbError::BadArgument;
  LevelWords lw;
  if (FbError e = level_words(target.layout, target.level, target.first_layer, target.last_layer, &lw); e != FbError::Ok)
      [[unlikely]] {
    return e;
  }
  const surface::SurfaceLevel& level = *lw.level;
  if (level.mode != ArrayMode::Tiled1D && level.mode != ArrayMode::Tiled2D) [[unlikely]] return FbError::LinearDepth;
  if (!fits(st::kDbDepthSize_HeightTileMax, lw.height_tile_max)) [[unlikely]] return FbError::FieldOverflow;
  if (target.stencil && !target.layout->has_stencil) [[unlikely]] return FbError::BadArgument;
  uint32_t z_base = 0, s_base = 0, htile = 0;
  if (!surface_address(chip, target.base, level.offset, &z_base)) [[unlikely]] return FbError::Misaligned;
  s_base = z_base;
  if (target.stencil) {
    // The stencil levels' offsets count from the surface base (the stencil plane's offset is already in them).
    if (!surface_address(chip, target.base, target.layout->stencil_level[target.level].offset, &s_base)) [[unlikely]] {
      return FbError::Misaligned;
    }
  }
  if (target.htile && !surface_address(chip, target.htile_base, 0, &htile)) [[unlikely]] return FbError::Misaligned;
  TileCodes codes, stencil_codes;
  if (!tile_codes(config, target.layout->tiling, target.layout->tiling.tile_split, &codes) ||
      !tile_codes(config, target.layout->tiling, target.layout->tiling.stencil_tile_split, &stencil_codes)) [[unlikely]] {
    return FbError::BadArgument;
  }
  if (!fits(st::kDbZInfo_TileSplit, codes.split) || !fits(st::kDbStencilInfo_TileSplit, stencil_codes.split)) [[unlikely]] {
    return FbError::FieldOverflow;
  }
  uint32_t z_info = st::kDbZInfo_Format.place(fmt) | st::kDbZInfo_ArrayMode.place(static_cast<uint32_t>(level.mode)) |
                    st::kDbZInfo_TileSplit.place(codes.split) | st::kDbZInfo_NumBanks.place(codes.banks) |
                    st::kDbZInfo_BankWidth.place(codes.width) | st::kDbZInfo_BankHeight.place(codes.height) |
                    st::kDbZInfo_MacroTileAspect.place(codes.aspect) | st::kDbZInfo_TileSurfaceEnable.place(target.htile);
  if (cayman) z_info |= st::kDbZInfo_NumSamples.place(log2_pow2(target.samples));
  const uint32_t stencil_info =
      target.stencil ? st::kDbStencilInfo_Format.place(st::kDbStencilInfo_Stencil8) |
                           st::kDbStencilInfo_TileSplit.place(stencil_codes.split)
                     : 0;
  const uint32_t htile_surface = target.htile ? st::kDbHtileSurface_HtileWidth.place(1) | st::kDbHtileSurface_HtileHeight.place(1) |
                                                    st::kDbHtileSurface_FullCache.place(1)
                                              : 0;
  if (!room(out, 13)) [[unlikely]] return FbError::Overflow;
  out->add(st::kDbDepthView,
           st::kDbDepthView_SliceStart.place(target.first_layer) | st::kDbDepthView_SliceMax.place(target.last_layer));
  out->add(st::kDbHtileDataBase, htile);
  out->add(st::kDbDepthClear, target.depth_clear);
  out->add(st::kDbZInfo, z_info);
  out->add(st::kDbStencilInfo, stencil_info);
  out->add(st::kDbZReadBase, z_base);
  out->add(st::kDbStencilReadBase, s_base);
  out->add(st::kDbZWriteBase, z_base);
  out->add(st::kDbStencilWriteBase, s_base);
  out->add(st::kDbDepthSize,
           st::kDbDepthSize_PitchTileMax.place(lw.pitch_tile_max) | st::kDbDepthSize_HeightTileMax.place(lw.height_tile_max));
  out->add(st::kDbDepthSlice, st::kDbDepthSlice_SliceTileMax.place(lw.slice_tile_max));
  out->add(st::kDbHtileSurface, htile_surface);
  out->add(st::kDbPreloadControl, 0);
  return FbError::Ok;
}

FbError build_null_depth_target(StateWrites* out) {
  if (!room(out, 5)) [[unlikely]] return FbError::Overflow;
  out->add(st::kDbHtileDataBase, 0);
  out->add(st::kDbZInfo, st::kDbZInfo_Format.place(st::kDbZInfo_ZInvalid));
  out->add(st::kDbStencilInfo, st::kDbStencilInfo_Format.place(st::kDbStencilInfo_StencilInvalid));
  out->add(st::kDbHtileSurface, 0);
  out->add(st::kDbPreloadControl, 0);
  return FbError::Ok;
}

bool db_control_words(const AmdEvergreenChip& chip, const DbControlState& state, DbControlWords* out) {
  if (!samples_valid(state.samples, chip.cayman_path()) || !fits(st::kDbRenderControl_CopySample, state.copy_sample)) [[unlikely]] {
    return false;
  }
  const bool copy = state.depth_copy | state.stencil_copy;
  out->render_control = st::kDbRenderControl_DepthClearEnable.place(state.depth_clear) |
                        st::kDbRenderControl_StencilClearEnable.place(state.stencil_clear) |
                        st::kDbRenderControl_DepthCopyEnable.place(state.depth_copy) |
                        st::kDbRenderControl_StencilCopyEnable.place(state.stencil_copy) |
                        st::kDbRenderControl_CopyCentroid.place(copy & state.copy_centroid) |
                        st::kDbRenderControl_CopySample.place(copy ? state.copy_sample : 0) |
                        st::kDbRenderControl_StencilCompressDisable.place(state.in_place_decompress) |
                        st::kDbRenderControl_DepthCompressDisable.place(state.in_place_decompress);
  if (state.occlusion_query) {
    out->count_control = st::kDbCountControl_PerfectZpassCounts.place(1);
    if (chip.cayman_path()) out->count_control |= st::kDbCountControl_SampleRate.place(log2_pow2(state.samples));
  } else {
    out->count_control = st::kDbCountControl_ZpassIncrementDisable.place(1);
  }
  out->render_override = st::kDbRenderOverride_ForceHisEnable0.place(st::kDbRenderOverride_ForceDisable) |
                         st::kDbRenderOverride_ForceHisEnable1.place(st::kDbRenderOverride_ForceDisable) |
                         st::kDbRenderOverride_NoopCullDisable.place(state.occlusion_query) |
                         st::kDbRenderOverride_ForceShaderZOrder.place(state.alpha_test) |
                         st::kDbRenderOverride_DisablePixelRateTiles.place(state.in_place_decompress);
  return true;
}

FbError build_db_control(const AmdEvergreenChip& chip, const DbControlState& state, StateWrites* out) {
  DbControlWords words;
  if (!db_control_words(chip, state, &words)) [[unlikely]] return FbError::BadArgument;
  if (!room(out, 3)) [[unlikely]] return FbError::Overflow;
  out->add(st::kDbRenderControl, words.render_control);
  out->add(st::kDbCountControl, words.count_control);
  out->add(st::kDbRenderOverride, words.render_override);
  return FbError::Ok;
}

uint32_t poly_offset_units_scale(DepthFormat format) {
  return format == DepthFormat::Z16 ? 4 : format == DepthFormat::Z24 ? 2 : 1;
}

uint32_t poly_offset_db_fmt_cntl(DepthFormat format) {
  const int32_t bits = format == DepthFormat::Z16 ? -16 : format == DepthFormat::Z24 ? -24 : -23;
  return st::kPaSuPolyOffsetDbFmtCntl_PolyOffsetNegNumDbBits.place(static_cast<uint32_t>(bits)) |
         st::kPaSuPolyOffsetDbFmtCntl_PolyOffsetDbIsFloatFmt.place(format == DepthFormat::Z32Float);
}

// --- 11.4 ------------------------------------------------------------------------------------------------------------------

bool sample_pattern(uint32_t samples, bool cayman, uint32_t out[4], uint32_t* dwords) {
  const Pattern* pattern = nullptr;
  if (samples == 2) {
    pattern = &kPattern2;
  } else if (samples == 4) {
    pattern = &kPattern4;
  } else if (samples == 8) {
    pattern = cayman ? &kPattern8Cayman : &kPattern8Evergreen;
  } else if (samples == 16 && cayman) {
    pattern = &kPattern16Cayman;
  } else [[unlikely]] {
    return false;
  }
  const uint32_t count = pattern->samples / 4;
  for (uint32_t d = 0; d < 4; ++d) out[d] = 0;
  for (uint32_t s = 0; s < pattern->samples; ++s) out[s / 4] |= pack_sample(pattern->xy[s][0], pattern->xy[s][1], s % 4);
  *dwords = count;
  return true;
}

uint32_t max_sample_distance(uint32_t samples, bool cayman) {
  switch (samples) {
    case 2: return 4;
    case 4: return 6;
    case 8: return cayman ? 8 : 7;
    case 16: return cayman ? 8 : 0;
    default: return 0;
  }
}

SampleLocation decode_sample(uint32_t dword, uint32_t sample_in_dword) {
  const uint32_t shift = 8 * (sample_in_dword & 3);
  auto sign4 = [](uint32_t nibble) { return static_cast<int32_t>(nibble ^ 8u) - 8; };
  return SampleLocation{sign4((dword >> shift) & 0xF), sign4((dword >> (shift + 4)) & 0xF)};
}

FbError build_msaa_state(const AmdEvergreenChip& chip, const MsaaState& state, StateWrites* out) {
  const bool cayman = chip.cayman_path();
  if (!samples_valid(state.samples, cayman) || !is_pow2(state.ps_iter_samples) || state.ps_iter_samples > state.samples)
      [[unlikely]] {
    return FbError::BadSamples;
  }
  if (state.overrasterization > 7 || (!cayman && state.overrasterization != 0)) [[unlikely]] return FbError::BadArgument;
  const bool msaa = state.samples > 1;
  const uint32_t l2 = log2_pow2(state.samples);
  uint32_t pattern[4] = {0, 0, 0, 0}, dwords = 0;
  if (msaa && !sample_pattern(state.samples, cayman, pattern, &dwords)) [[unlikely]] return FbError::BadSamples;
  const uint32_t mode_cntl_1 = st::kEgR028a4cPaScModeCntl1_ForceEovCntdwnEnable.place(1) |
                               st::kEgR028a4cPaScModeCntl1_ForceEovRezEnable.place(1) |
                               st::kEgR028a4cPaScModeCntl1_PsIterSample.place(state.ps_iter_samples > 1);
  const uint32_t distance = max_sample_distance(state.samples, cayman);
  if (cayman) {
    if (!room(out, 16 + 4)) [[unlikely]] return FbError::Overflow;
    out->add(st::kCmPaScLineCntl, st::kCmPaScLineCntl_LastPixel.place(1) | st::kCmPaScLineCntl_Dx10DiamondTestEna.place(1) |
                                      st::kCmPaScLineCntl_ExpandLineWidth.place(msaa));
    out->add(st::kCmPaScAaConfig, st::kCmPaScAaConfig_MsaaNumSamples.place(l2) | st::kCmPaScAaConfig_MaxSampleDist.place(distance) |
                                      st::kCmPaScAaConfig_MsaaExposedSamples.place(l2));
    // Four pixels of the 2x2 quad, four registers each: register k of a pixel holds samples 4k..4k+3.
    for (uint32_t pixel = 0; pixel < 4; ++pixel) {
      for (uint32_t k = 0; k < 4; ++k) out->add(st::kCmPaScAaSampleLocsPixelX0y00 + 16 * pixel + 4 * k, pattern[k]);
    }
    const uint32_t iter = log2_pow2(state.ps_iter_samples);
    out->add(st::kCmDbEqaa, st::kCmDbEqaa_MaxAnchorSamples.place(l2) | st::kCmDbEqaa_PsIterSamples.place(iter) |
                                st::kCmDbEqaa_MaskExportNumSamples.place(l2) | st::kCmDbEqaa_AlphaToMaskNumSamples.place(l2) |
                                st::kCmDbEqaa_HighQualityIntersections.place(1) |
                                st::kCmDbEqaa_StaticAnchorAssociations.place(1) |
                                st::kCmDbEqaa_OverrasterizationAmount.place(state.overrasterization));
    out->add(st::kPaScModeCntl1, mode_cntl_1);
    return FbError::Ok;
  }
  const uint32_t loc_count = !msaa ? 0 : state.samples == 8 ? 8 : 4;
  if (!room(out, 3 + loc_count)) [[unlikely]] return FbError::Overflow;
  out->add(st::kPaScLineCntl, st::kPaScLineCntl_LastPixel.place(1) | st::kPaScLineCntl_ExpandLineWidth.place(msaa));
  out->add(st::kPaScAaConfig, st::kPaScAaConfig_MsaaNumSamples.place(l2) | st::kPaScAaConfig_MaxSampleDist.place(distance));
  // One entry per pixel quadrant: the single dword for 2x/4x, the dword pair for 8x.
  for (uint32_t i = 0; i < loc_count; ++i) out->add(st::kPaScAaSampleLocs0 + 4 * i, pattern[i % dwords]);
  out->add(st::kPaScModeCntl1, mode_cntl_1);
  return FbError::Ok;
}

// --- 11.5 ------------------------------------------------------------------------------------------------------------------

uint32_t cb_color_control(CbMode mode, uint32_t rop3) {
  return st::kCbColorControl_Mode.place(static_cast<uint32_t>(mode)) | st::kCbColorControl_Rop3.place(rop3);
}

bool cb_blend_control(const BlendTarget& b, uint32_t* out) {
  constexpr uint32_t kMaxFactor = st::kCbBlend0Control_BlendOneMinusConstAlpha;
  constexpr uint32_t kMaxFunc = st::kCbBlend0Control_CombDstMinusSrc;
  if ((b.color_src > kMaxFactor) | (b.color_dst > kMaxFactor) | (b.alpha_src > kMaxFactor) | (b.alpha_dst > kMaxFactor) |
      (b.color_func > kMaxFunc) | (b.alpha_func > kMaxFunc)) [[unlikely]] {
    return false;
  }
  *out = st::kCbBlend0Control_ColorSrcblend.place(b.color_src) | st::kCbBlend0Control_ColorCombFcn.place(b.color_func) |
         st::kCbBlend0Control_ColorDestblend.place(b.color_dst) | st::kCbBlend0Control_AlphaSrcblend.place(b.alpha_src) |
         st::kCbBlend0Control_AlphaCombFcn.place(b.alpha_func) | st::kCbBlend0Control_AlphaDestblend.place(b.alpha_dst) |
         st::kCbBlend0Control_SeparateAlphaBlend.place(b.separate_alpha) | st::kCbBlend0Control_BlendControlEnable.place(b.enable);
  return true;
}

FbError build_blend_state(CbMode mode, uint32_t rop3, const BlendTarget (&targets)[kFullColorTargets], StateWrites* out) {
  if (static_cast<uint32_t>(mode) > static_cast<uint32_t>(CbMode::FmaskDecompress) || rop3 > 0xFF) [[unlikely]] {
    return FbError::BadArgument;
  }
  uint32_t words[kFullColorTargets];
  for (uint32_t i = 0; i < kFullColorTargets; ++i) {
    if (!cb_blend_control(targets[i], &words[i])) [[unlikely]] return FbError::BadArgument;
  }
  if (!room(out, 1 + kFullColorTargets)) [[unlikely]] return FbError::Overflow;
  for (uint32_t i = 0; i < kFullColorTargets; ++i) out->add(st::kCbBlend0Control + 4 * i, words[i]);
  out->add(st::kCbColorControl, cb_color_control(mode, rop3));
  return FbError::Ok;
}

uint32_t db_alpha_to_mask(bool enable, bool dithered) {
  const uint32_t o0 = dithered ? 3 : 2, o1 = dithered ? 1 : 2, o2 = dithered ? 0 : 2, o3 = 2;
  return st::kDbAlphaToMask_AlphaToMaskEnable.place(enable) | st::kDbAlphaToMask_AlphaToMaskOffset0.place(o0) |
         st::kDbAlphaToMask_AlphaToMaskOffset1.place(o1) | st::kDbAlphaToMask_AlphaToMaskOffset2.place(o2) |
         st::kDbAlphaToMask_AlphaToMaskOffset3.place(o3) | st::kDbAlphaToMask_OffsetRound.place(dithered);
}

uint32_t pa_su_point_size(uint32_t diameter_16ths) {
  const uint32_t half = diameter_16ths / 2;   // 12.4 half size
  const uint32_t clamped = half > 0xFFFF ? 0xFFFF : half;
  return st::kPaSuPointSize_Height.place(clamped) | st::kPaSuPointSize_Width.place(clamped);
}

uint32_t pa_su_line_cntl(uint32_t width_16ths) {
  const uint32_t value = width_16ths / 2;     // width x 8
  return st::kPaSuLineCntl_Width.place(value > 0xFFFF ? 0xFFFF : value);
}

uint32_t spi_interp_control_0(bool sprite, bool sprite_top_1, bool flat_shade) {
  uint32_t value = st::kSpiInterpControl0_FlatShadeEna.place(flat_shade);
  if (sprite) {
    value |= st::kSpiInterpControl0_PntSpriteEna.place(1) | st::kSpiInterpControl0_PntSpriteOvrdX.place(2) |
             st::kSpiInterpControl0_PntSpriteOvrdY.place(3) | st::kSpiInterpControl0_PntSpriteOvrdZ.place(0) |
             st::kSpiInterpControl0_PntSpriteOvrdW.place(1) | st::kSpiInterpControl0_PntSpriteTop1.place(sprite_top_1);
  }
  return value;
}

uint32_t pa_su_vtx_cntl_register(const AmdEvergreenChip& chip) {
  return chip.cayman_path() ? st::kCmPaSuVtxCntl : st::kPaSuVtxCntl;
}

uint32_t pa_su_vtx_cntl(bool half_pixel_center) {
  return st::kPaSuVtxCntl_PixCenterHalf.place(half_pixel_center) | st::kPaSuVtxCntl_RoundMode.place(st::kPaSuVtxCntl_XRoundToEven) |
         st::kPaSuVtxCntl_QuantMode.place(st::kPaSuVtxCntl_X1256th);
}

FbError build_raster_state(const AmdEvergreenChip& chip, bool half_pixel_center, uint32_t point_diameter_16ths,
                           uint32_t line_width_16ths, bool sprite, bool sprite_top_1, bool flat_shade, StateWrites* out) {
  if (!room(out, 4)) [[unlikely]] return FbError::Overflow;
  out->add(st::kPaSuPointSize, pa_su_point_size(point_diameter_16ths));
  out->add(st::kPaSuLineCntl, pa_su_line_cntl(line_width_16ths));
  out->add(st::kSpiInterpControl0, spi_interp_control_0(sprite, sprite_top_1, flat_shade));
  out->add(pa_su_vtx_cntl_register(chip), pa_su_vtx_cntl(half_pixel_center));
  return FbError::Ok;
}

Scissor fix_scissor(const AmdEvergreenChip& chip, Scissor s) {
  s.minx = s.minx > kScissorLimit ? kScissorLimit : s.minx;
  s.miny = s.miny > kScissorLimit ? kScissorLimit : s.miny;
  s.maxx = s.maxx > kScissorLimit ? kScissorLimit : s.maxx;
  s.maxy = s.maxy > kScissorLimit ? kScissorLimit : s.maxy;
  // An empty rectangle must be min > max, not 0..0.
  s.minx = s.maxx == 0 ? 1 : s.minx;
  s.miny = s.maxy == 0 ? 1 : s.miny;
  if (chip.cayman_path() && s.maxx == 1 && s.maxy == 1) s.maxx = 2;
  return s;
}

FbError build_viewport_scissor(const AmdEvergreenChip& chip, uint32_t index, const Scissor& scissor, StateWrites* out) {
  if (index >= kViewports) [[unlikely]] return FbError::BadIndex;
  const Scissor s = fix_scissor(chip, scissor);
  if (!room(out, 2)) [[unlikely]] return FbError::Overflow;
  out->add(st::kPaScVportScissor0Tl + 8 * index,
           st::kPaScVportScissor0Tl_TlX.place(s.minx) | st::kPaScVportScissor0Tl_TlY.place(s.miny));
  out->add(st::kPaScVportScissor0Br + 8 * index,
           st::kPaScVportScissor0Br_BrX.place(s.maxx) | st::kPaScVportScissor0Br_BrY.place(s.maxy));
  return FbError::Ok;
}

FbError build_window_scissor(const AmdEvergreenChip& chip, uint32_t width, uint32_t height, StateWrites* out) {
  if (width == 0 || height == 0 || width > kScissorLimit || height > kScissorLimit) [[unlikely]] return FbError::BadArgument;
  const uint32_t br_x = chip.cayman_path() && width == 1 && height == 1 ? 2 : width;
  if (!room(out, 2)) [[unlikely]] return FbError::Overflow;
  out->add(st::kPaScWindowScissorTl, 0);
  out->add(st::kPaScWindowScissorBr, st::kPaScWindowScissorBr_BrX.place(br_x) | st::kPaScWindowScissorBr_BrY.place(height));
  return FbError::Ok;
}

bool AmdEvergreenCliprectWorkaround::applies(uint32_t fb_width, uint32_t fb_height, bool unit_viewport_scissor,
                                             bool window_rectangles) const {
  return cayman_ & !window_rectangles & ((fb_width == 1 && fb_height == 1) | unit_viewport_scissor);
}

FbError AmdEvergreenCliprectWorkaround::update(bool apply, StateWrites* out) {
  const bool want = apply & cayman_;
  if (want == active_) return FbError::Ok;
  // PA_SC_CLIPRECT_n_TL/BR: X in bits 13:0, Y in 29:16 (the R600 layout; the Evergreen companion lists no fields).
  constexpr uint32_t kTl = 1;                 // (1, 0)
  constexpr uint32_t kBr = 2 | (1u << 16);    // (2, 1)
  if (!room(out, want ? 3 : 1)) [[unlikely]] return FbError::Overflow;
  if (want) {
    out->add(st::kPaScCliprectRule, kCliprectRuleOutside0);
    out->add(st::kPaScCliprect0Tl, kTl);
    out->add(st::kPaScCliprect0Br, kBr);
  } else {
    out->add(st::kPaScCliprectRule, kCliprectRuleAll);
  }
  active_ = want;
  return FbError::Ok;
}

}  // namespace hardware::amd_evergreen::framebuffer
