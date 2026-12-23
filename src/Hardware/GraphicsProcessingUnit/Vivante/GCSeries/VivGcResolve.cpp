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

#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcResolve.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"

namespace hardware::viv_gc {

namespace {

using namespace reg;

constexpr uint32_t kField16 = 0xFFFF;
constexpr uint32_t kMaxCompressionFormat = 0xF;   // 0xF is COMPRESSION_FORMAT_NONE
constexpr uint32_t kSwizzleMax = 5;               // 0..3 channels, 4 zero, 5 one
constexpr uint32_t kBltUnk140a0Value = 0x00040004;
constexpr uint32_t kBltUnk1409cValue = 0x00400040;
constexpr uint32_t kBltUnkAllOnes = 0xFFFFFFFF;

bool refuse(VivGcCommandWriter& w) {
  w.fail();
  return false;
}

bool fits(Field f, uint32_t value) { return value <= (f.mask() >> f.shift); }

constexpr bool is_tiled(Tiling t) { return t != Tiling::Linear; }

bool code_usable(const VivGc3dCaps& caps, const FormatCode& code) {
  return code.present && (code.needs == kNoFeature || caps.has(code.needs));
}

// --- RS words.
Optional<uint32_t> rs_stride_word(const VivGc3dCaps& caps, const VivGcRsSurface& s, bool source, bool downsample) {
  // The tiled layouts give the RS the bytes of one row of tiles.
  const uint64_t stride = is_tiled(s.tiling) ? uint64_t{s.stride} * kTileSize : s.stride;
  const Field stride_field = source ? kRsSourceStride_Stride : kRsDestStride_Stride;
  if (stride > (stride_field.mask() >> stride_field.shift)) [[unlikely]] return {};
  uint32_t word = static_cast<uint32_t>(stride);
  if (is_super(s.tiling)) word |= source ? kRsSourceStride_Tiling.mask() : kRsDestStride_Tiling.mask();
  if (is_split(s.tiling)) word |= source ? kRsSourceStride_Multi.mask() : kRsDestStride_Multi.mask();
  const bool cache = caps.has(MesaFeature::Cache128b256bperline);
  if (cache && is_super(s.tiling)) word |= source ? kRsSourceStride_SuperTiledNew.mask() : kRsDestStride_SuperTiledNew.mask();
  if (source) {
    if (cache) {
      word |= kRsSourceStride_TsMode.place(uint32_t(s.ts_mode));
    } else if (downsample && caps.has(MesaFeature::SmallMsaa)) {
      word |= kRsSourceStride_TsMode.place(uint32_t(TsMode::Mode256B));
    }
  }
  return word;
}

bool surface_valid(const VivGc3dCaps& caps, const VivGcRsSurface& s) {
  if (!fits(kRsConfig_SourceFormat, s.format)) return false;
  if (s.format == kRsFormatS8 && !caps.has(MesaFeature::S8)) return false;
  if (is_split(s.tiling) && !rs_dual_pipe(caps)) return false;
  if (s.ts_mode == TsMode::Mode256B && !caps.has(MesaFeature::Cache128b256bperline)) return false;
  return true;
}

// The address of each pipe's part of a surface: the base for both, except pipe 1 of a split layout at half the level.
Optional<uint32_t> pipe_address(const VivGcRsSurface& s, uint32_t pipe) {
  if (pipe == 0 || !is_split(s.tiling)) return s.address;
  const uint64_t half = uint64_t{s.stride} * s.padded_height / 2;
  const uint64_t address = uint64_t{s.address} + half;
  if (address > UINT32_MAX) [[unlikely]] return {};
  return static_cast<uint32_t>(address);
}

// --- BLT words.
uint32_t blt_tiling_code(Tiling t) {
  return t == Tiling::Linear ? kBltTilingLinear : t == Tiling::Tiled ? kBltTilingTiled : kBltTilingSuperTiled;
}

bool blt_image_valid(const VivGc3dCaps& caps, const VivGcBltImage& image) {
  if (is_split(image.tiling)) return false;
  if (image.bpp != 1 && image.bpp != 2 && image.bpp != 4 && image.bpp != 8) return false;
  if (!fits(kBltConfig_SrcEndian, image.endian)) return false;
  for (uint8_t s : image.swizzle) {
    if (s > kSwizzleMax) return false;
  }
  if (image.ts) {
    if (!caps.has(MesaFeature::FastClear)) return false;
    if (image.compressed && image.compression_format >= kMaxCompressionFormat) return false;
    if (image.ts_mode == TsMode::Mode256B && !caps.has(MesaFeature::Cache128b256bperline)) return false;
  }
  return true;
}

uint32_t swizzle_word(const uint8_t swizzle[4], bool dest) {
  if (dest) {
    return kBltSwizzle_DestR.place(swizzle[0]) | kBltSwizzle_DestG.place(swizzle[1]) | kBltSwizzle_DestB.place(swizzle[2]) |
           kBltSwizzle_DestA.place(swizzle[3]);
  }
  return kBltSwizzle_SrcR.place(swizzle[0]) | kBltSwizzle_SrcG.place(swizzle[1]) | kBltSwizzle_SrcB.place(swizzle[2]) |
         kBltSwizzle_SrcA.place(swizzle[3]);
}

constexpr uint8_t kIdentity[4] = {0, 1, 2, 3};

bool rect_valid(uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
  return width != 0 && height != 0 && x <= kField16 && y <= kField16 && width <= kField16 && height <= kField16;
}

void bracket_command(VivGcCommandWriter& w, uint32_t command) {
  w.load_state(kBltSetCommand, kBltSetCommandValue);
  w.load_state(kBltCommand, kBltCommand_Command.place(command));
  w.load_state(kBltSetCommand, kBltSetCommandValue);
}

}  // namespace

bool rs_dual_pipe(const VivGc3dCaps& caps) { return caps.pixel_pipes > 1 && !caps.has(MesaFeature::SingleBuffer); }

Optional<uint32_t> rs_format_of(const VivGc3dCaps& caps, uint32_t format) {
  if (format >= kFormatCount || caps.has(MesaFeature::BltEngine)) return {};
  const FormatCode& code = kFormats[format].rs;
  if (!code_usable(caps, code)) return {};
  return uint32_t{code.code};
}

Optional<uint32_t> rs_clear_format(const VivGc3dCaps& caps, uint32_t bpp) {
  switch (bpp) {
    case 1:
      if (!caps.has(MesaFeature::S8)) return {};
      return kRsFormatS8;
    case 2:
      return kRsFormatA4r4g4b4;
    case 4:
      return kRsFormatA8r8g8b8;
    case 8:
      if (!caps.halti_at_least(2)) return {};
      return kRsFormat64bppClear;
    default:
      return {};
  }
}

bool emit_rs(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcRsOp& op) {
  if (caps.has(MesaFeature::BltEngine)) [[unlikely]] return refuse(w);
  if (op.width == 0 || op.width % kRsWidthAlign != 0 || op.width > kField16) [[unlikely]] return refuse(w);
  if (op.height == 0 || op.height % kRsHeightAlign != 0 || op.height > kField16) [[unlikely]] return refuse(w);
  if (!surface_valid(caps, op.source) || !surface_valid(caps, op.dest)) [[unlikely]] return refuse(w);
  const bool clearing = op.clear_mode != kRsClearControl_Mode_Disabled;
  const bool wide_clear = op.source.format == kRsFormat64bppClear || op.dest.format == kRsFormat64bppClear;
  if (wide_clear && (!caps.halti_at_least(2) || !clearing)) [[unlikely]] return refuse(w);
  if (!fits(kRsExtraConfig_Aa, op.aa) || !fits(kRsExtraConfig_Endian, op.endian) || !fits(kRsClearControl_Mode, op.clear_mode) ||
      !fits(kRsClearControl_Bits, op.clear_bits)) [[unlikely]] {
    return refuse(w);
  }
  if (caps.has(MesaFeature::SingleBuffer) && (is_split(op.source.tiling) || is_split(op.dest.tiling))) [[unlikely]] return refuse(w);

  const bool downsample = op.downsample_x || op.downsample_y;
  const Optional<uint32_t> source_stride = rs_stride_word(caps, op.source, true, downsample);
  const Optional<uint32_t> dest_stride = rs_stride_word(caps, op.dest, false, downsample);
  if (!source_stride.has_value() || !dest_stride.has_value()) [[unlikely]] return refuse(w);

  const uint32_t config = kRsConfig_SourceFormat.place(op.source.format) | (op.downsample_x ? kRsConfig_DownsampleX.mask() : 0) |
                          (op.downsample_y ? kRsConfig_DownsampleY.mask() : 0) |
                          (is_tiled(op.source.tiling) ? kRsConfig_SourceTiled.mask() : 0) |
                          kRsConfig_DestFormat.place(op.dest.format) | (is_tiled(op.dest.tiling) ? kRsConfig_DestTiled.mask() : 0) |
                          (op.swap_rb ? kRsConfig_SwapRb.mask() : 0) | (op.flip ? kRsConfig_Flip.mask() : 0);

  // Dual-pipe mode: each pipe takes half the window when the height allows it (a multiple of 8, 16 when downsampling vertically).
  const uint32_t pipe_height_align = op.downsample_y ? 16 : 8;
  const bool split_window = rs_dual_pipe(caps) && op.height % pipe_height_align == 0;
  const uint32_t window_height = split_window ? op.height / 2 : op.height;
  const uint32_t window = kRsWindowSize_Width.place(op.width) | kRsWindowSize_Height.place(window_height);

  // Every pipe's addresses, before anything is written (pipe 1 of a split layout may not fit 32 bits).
  const bool per_pipe = caps.pixel_pipes > 1 || caps.has(MesaFeature::RsNewBaseaddr);
  const uint32_t pipes = caps.pixel_pipes == 0 ? 1 : caps.pixel_pipes > kRsPipeSourceAddr.count ? kRsPipeSourceAddr.count : caps.pixel_pipes;
  uint32_t source_address[kRsPipeSourceAddr.count] = {};
  uint32_t dest_address[kRsPipeDestAddr.count] = {};
  for (uint32_t p = 0; p < pipes; ++p) {
    const Optional<uint32_t> source = pipe_address(op.source, p);
    const Optional<uint32_t> dest = pipe_address(op.dest, p);
    if (!source.has_value() || !dest.has_value()) [[unlikely]] return refuse(w);
    source_address[p] = *source;
    dest_address[p] = *dest;
  }

  w.load_state(kRsConfig, config);
  w.load_state(kRsSourceStride, *source_stride);
  w.load_state(kRsDestStride, *dest_stride);
  if (per_pipe) {
    for (uint32_t p = 0; p < pipes; ++p) {
      w.load_state(kRsPipeSourceAddr.at(p), source_address[p]);
      w.load_state(kRsPipeDestAddr.at(p), dest_address[p]);
    }
    for (uint32_t p = 0; p < pipes; ++p) {
      const uint32_t y = split_window && p == 1 ? window_height : 0;
      w.load_state(kRsPipeOffset.at(p), kRsPipeOffset_X.place(0) | kRsPipeOffset_Y.place(y));
    }
  } else {
    w.load_state(kRsSourceAddr, op.source.address);
    w.load_state(kRsDestAddr, op.dest.address);
  }
  w.load_state(kRsWindowSize, window);
  w.load_states(kRsDither.at(0), ArrayView<const uint32_t>(op.dither, 2));
  w.load_state(kRsClearControl, kRsClearControl_Bits.place(op.clear_bits) | kRsClearControl_Mode.place(op.clear_mode));
  w.load_states(kRsFillValue.at(0), ArrayView<const uint32_t>(op.fill, 4));
  w.load_state(kRsExtraConfig, kRsExtraConfig_Aa.place(op.aa) | kRsExtraConfig_Endian.place(op.endian));
  const bool single = caps.has(MesaFeature::SingleBuffer);
  const bool bracket = single || op.downsample_one_sample;
  if (bracket) {
    w.load_state(kRsSingleBuffer, (single ? kRsSingleBuffer_Enable.mask() : 0) |
                                      (op.downsample_one_sample ? kRsSingleBuffer_DownsampleOneSample.mask() : 0));
  }
  w.load_state(kRsKicker, kRsKick);
  if (bracket) w.load_state(kRsSingleBuffer, 0);
  return w.ok();
}

bool emit_rs_source_ts(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcRsSourceTs* ts) {
  if (ts) {
    if (!caps.has(MesaFeature::FastClear)) [[unlikely]] return refuse(w);
    if (ts->compressed && ts->compression_format >= kMaxCompressionFormat) [[unlikely]] return refuse(w);
  }
  w.load_state(kTsFlushCache, kTsFlushCache_Flush.mask());
  if (!ts) {
    w.load_state(kTsMemConfig, 0);
    return w.ok();
  }
  uint32_t mem = kTsMemConfig_ColorFastClear.mask() | (ts->bpp64 ? kTsMemConfig_64bppFormat.mask() : 0);
  if (ts->compressed) mem |= kTsMemConfig_ColorCompression.mask() | kTsMemConfig_ColorCompressionFormat.place(ts->compression_format);
  w.load_state(kTsMemConfig, mem);
  w.load_state(kTsColorStatusBase, ts->status_base);
  w.load_state(kTsColorSurfaceBase, ts->surface_base);
  w.load_state(kTsColorClearValue, static_cast<uint32_t>(ts->clear_value));
  w.load_state(kTsColorClearValueExt, static_cast<uint32_t>(ts->clear_value >> 32));
  return w.ok();
}

bool emit_rs_copy(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcRsOp& op, const VivGcRsSourceTs* source_ts) {
  if (op.clear_mode != kRsClearControl_Mode_Disabled || caps.has(MesaFeature::BltEngine)) [[unlikely]] return refuse(w);
  if (!emit_flush_for_resolve(w)) [[unlikely]] return false;
  if (!emit_rs_source_ts(w, caps, source_ts)) [[unlikely]] return false;
  return emit_rs(w, caps, op);
}

bool emit_rs_clear(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcRsClear& clear) {
  const Optional<uint32_t> format = rs_clear_format(caps, clear.bpp);
  if (!format.has_value() || caps.has(MesaFeature::BltEngine)) [[unlikely]] return refuse(w);
  // The surface's own tiling only when the padded size is a multiple of the RS alignment; linear otherwise.
  const bool tiled_clear = clear.padded_width % kRsWidthAlign == 0 && clear.padded_height % kRsHeightAlign == 0;
  VivGcRsOp op;
  op.source.format = op.dest.format = *format;
  op.dest.address = op.source.address = clear.address;
  op.dest.tiling = op.source.tiling = tiled_clear ? clear.tiling : Tiling::Linear;
  op.dest.stride = op.source.stride = clear.stride;
  op.dest.padded_height = op.source.padded_height = clear.padded_height;
  op.width = clear.padded_width;
  op.height = clear.padded_height;
  op.clear_mode = kRsClearControl_Mode_Enabled1;
  op.clear_bits = clear.bits;
  const uint32_t low = static_cast<uint32_t>(clear.value), high = static_cast<uint32_t>(clear.value >> 32);
  op.fill[0] = low;
  op.fill[1] = high;
  op.fill[2] = low;
  op.fill[3] = high;
  if (!emit_flush_for_resolve(w)) [[unlikely]] return false;
  return emit_rs(w, caps, op);
}

bool emit_rs_ts_fill(VivGcCommandWriter& w, const VivGc3dCaps& caps, uint32_t ts_address, uint64_t ts_size, uint32_t pattern) {
  if (!caps.has(MesaFeature::FastClear) || ts_size == 0) [[unlikely]] return refuse(w);
  const uint64_t rows = ts_size / kRsTsFillStride + (ts_size % kRsTsFillStride != 0);
  const uint64_t height = (rows + kRsHeightAlign - 1) / kRsHeightAlign * kRsHeightAlign;
  if (height > kField16) [[unlikely]] return refuse(w);
  VivGcRsOp op;
  op.source.format = op.dest.format = kRsFormatA8r8g8b8;
  op.source.tiling = op.dest.tiling = Tiling::Tiled;
  op.source.stride = op.dest.stride = kRsTsFillStride;
  op.source.address = op.dest.address = ts_address;
  op.width = kRsWidthAlign;
  op.height = static_cast<uint32_t>(height);
  op.clear_mode = kRsClearControl_Mode_Enabled1;
  op.clear_bits = kField16;
  op.fill[0] = pattern;
  if (!emit_flush_for_resolve(w)) [[unlikely]] return false;
  return emit_rs(w, caps, op);
}

bool emit_rs_inplace(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcRsInplace& op) {
  if (!caps.has(MesaFeature::SingleBuffer) || caps.has(MesaFeature::BltEngine)) [[unlikely]] return refuse(w);
  if (op.surface.tiling != Tiling::SuperTiled || op.compressed || op.tile_count == 0) [[unlikely]] return refuse(w);
  if (!surface_valid(caps, op.surface)) [[unlikely]] return refuse(w);
  if (!op.ts_valid) return true;   // nothing marked cleared: an in-place resolve has nothing to fill
  const Optional<uint32_t> stride = rs_stride_word(caps, op.surface, true, false);
  if (!stride.has_value()) [[unlikely]] return refuse(w);
  const uint32_t extra = caps.has(MesaFeature::Cache128b256bperline) ? kRsExtraConfig_TsMode.place(uint32_t(op.surface.ts_mode)) : 0;
  w.load_state(kRsExtraConfig, extra);
  w.load_state(kRsSourceStride, *stride);
  w.load_state(kRsKickerInplace, op.tile_count);
  return w.ok();
}

// --- BLT.

Optional<uint32_t> blt_stride_word(const VivGcBltImage& image, bool dest) {
  const Field stride = dest ? kBltDestStride_Stride : kBltSrcStride_Stride;
  const Field format = dest ? kBltDestStride_Format : kBltSrcStride_Format;
  if (!fits(stride, image.stride) || !fits(format, image.format) || is_split(image.tiling)) [[unlikely]] return {};
  // Downsampling is a property of the source; the destination's stride word has no such bits.
  if (dest && (image.downsample_x || image.downsample_y)) [[unlikely]] return {};
  uint32_t word = stride.place(image.stride) | format.place(image.format) |
                  (dest ? kBltDestStride_Tiling : kBltSrcStride_Tiling).place(blt_tiling_code(image.tiling));
  if (!dest) word |= (image.downsample_x ? kBltSrcStride_DownsampleX.mask() : 0) | (image.downsample_y ? kBltSrcStride_DownsampleY.mask() : 0);
  return word;
}

Optional<uint32_t> blt_config_word(const VivGcBltImage& image, bool dest) {
  if (is_split(image.tiling)) [[unlikely]] return {};
  for (uint8_t s : image.swizzle) {
    if (s > kSwizzleMax) [[unlikely]] return {};
  }
  if (image.compressed && image.compression_format >= kMaxCompressionFormat) [[unlikely]] return {};
  // The source and destination config words share the layout up to bit 18; the 64-bpp flag and FLIP_Y differ.
  const uint32_t compression = image.ts && image.compressed ? image.compression_format : kCompressionFormatNone;
  uint32_t word = (image.ts ? kBltSrcImageConfigTs : 0) | (image.ts && image.compressed ? kBltSrcImageConfigCompression : 0) |
                  ((compression << 4) & kBltSrcImageConfigCompressionFormatMask) | (image.srgb ? kBltSrcImageConfigSrgb : 0) |
                  // The 2-bit channel fields carry the low bits of the swizzle (the hardware field width).
                  ((uint32_t{image.swizzle[0]} << 9) & kBltSrcImageConfigSwizRMask) |
                  ((uint32_t{image.swizzle[1]} << 11) & kBltSrcImageConfigSwizGMask) |
                  ((uint32_t{image.swizzle[2]} << 13) & kBltSrcImageConfigSwizBMask) |
                  ((uint32_t{image.swizzle[3]} << 15) & kBltSrcImageConfigSwizAMask) |
                  ((uint32_t(image.ts_mode) << 17) & kBltSrcImageConfigTsModeMask);
  if (dest) {
    word |= (image.bpp == 8 ? kBltDestImageConfig64bppFormat : 0) | (image.tiling == Tiling::SuperTiled ? kBltDestImageConfigToSuperTiled : 0);
  } else {
    word |= (image.bpp == 8 ? kBltSrcImageConfig64bppFormat : 0) | (image.tiling == Tiling::SuperTiled ? kBltSrcImageConfigFromSuperTiled : 0);
  }
  return word;
}

Optional<uint32_t> blt_format_of(const VivGc3dCaps& caps, uint32_t format) {
  if (format >= kFormatCount || !caps.has(MesaFeature::BltEngine)) return {};
  const FormatCode& code = kFormats[format].blt;
  if (!code_usable(caps, code)) return {};
  return uint32_t{code.code};
}

bool blt_converts(uint32_t source_format, uint32_t dest_format) {
  if (source_format == dest_format) return true;
  auto convertible = [](uint32_t f) {
    return f == kBltFormatA8r8g8b8 || f == kBltFormatX8r8g8b8 || f == kBltFormatA1r5g5b5 || f == kBltFormatA4r4g4b4 ||
           f == kBltFormatR5g6b5 || f == kBltFormatR8g8 || f == kBltFormatR8 || f == kBltFormatA2r10g10b10;
  };
  return convertible(source_format) && convertible(dest_format);
}

bool emit_blt_prepare(VivGcCommandWriter& w, const VivGc3dCaps& caps) {
  if (!caps.has(MesaFeature::BltEngine)) [[unlikely]] return refuse(w);
  w.load_state(kGlFlushCache, kBltFlushAll);
  w.load_state(kTsFlushCache, kTsFlushCache_Flush.mask());
  return w.ok();
}

bool emit_blt_clear(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcBltClear& clear) {
  const VivGcBltImage& d = clear.dest;
  if (!caps.has(MesaFeature::BltEngine) || !blt_image_valid(caps, d)) [[unlikely]] return refuse(w);
  if (!rect_valid(clear.x, clear.y, clear.width, clear.height) || d.downsample_x || d.downsample_y) [[unlikely]] return refuse(w);
  // The clear describes the destination as both source and destination: build the source words from a copy without downsampling.
  const Optional<uint32_t> dest_stride = blt_stride_word(d, true);
  const Optional<uint32_t> source_stride = blt_stride_word(d, false);
  const Optional<uint32_t> dest_config = blt_config_word(d, true);
  const Optional<uint32_t> source_config = blt_config_word(d, false);
  if (!dest_stride.has_value() || !source_stride.has_value() || !dest_config.has_value() || !source_config.has_value()) [[unlikely]] {
    return refuse(w);
  }
  w.load_state(kBltEnable, kBltEnable_Enable.mask());
  w.load_state(kBltConfig, kBltConfig_ClearBpp.place(d.bpp - 1));
  w.load_state(kBltDestStride, *dest_stride);
  w.load_state(kBltDestConfig, *dest_config);
  w.load_state(kBltDestAddr, d.address);
  w.load_state(kBltSrcStride, *source_stride);
  w.load_state(kBltSrcConfig, *source_config);
  w.load_state(kBltSrcAddr, d.address);
  w.load_state(kBltDestPos, kBltDestPos_X.place(clear.x) | kBltDestPos_Y.place(clear.y));
  w.load_state(kBltImageSize, kBltImageSize_Width.place(clear.width) | kBltImageSize_Height.place(clear.height));
  w.load_state(kBltClearColor0, static_cast<uint32_t>(clear.value));
  w.load_state(kBltClearColor1, static_cast<uint32_t>(clear.value >> 32));
  w.load_state(kBltClearBits0, static_cast<uint32_t>(clear.bits));
  w.load_state(kBltClearBits1, static_cast<uint32_t>(clear.bits >> 32));
  if (d.ts) {
    w.load_state(kBltDestTs, d.ts_address);
    w.load_state(kBltSrcTs, d.ts_address);
    w.load_state(kBltDestTsClearValue0, static_cast<uint32_t>(d.ts_clear_value));
    w.load_state(kBltDestTsClearValue1, static_cast<uint32_t>(d.ts_clear_value >> 32));
    w.load_state(kBltSrcTsClearValue0, static_cast<uint32_t>(d.ts_clear_value));
    w.load_state(kBltSrcTsClearValue1, static_cast<uint32_t>(d.ts_clear_value >> 32));
  }
  bracket_command(w, kBltCommand_Command_ClearImage);
  w.load_state(kBltEnable, 0);
  return w.ok();
}

bool emit_blt_clear_finish(VivGcCommandWriter& w, const VivGc3dCaps& caps, bool color_and_depth) {
  if (!caps.has(MesaFeature::BltEngine)) [[unlikely]] return refuse(w);
  if (!emit_stall_ra_blt(w)) [[unlikely]] return false;
  w.load_state(kGlFlushCache, color_and_depth ? kBltFlushAll : kBltFlushColor);
  return w.ok();
}

bool emit_blt_copy(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcBltCopy& copy) {
  const VivGcBltImage& s = copy.source;
  const VivGcBltImage& d = copy.dest;
  if (!caps.has(MesaFeature::BltEngine) || !blt_image_valid(caps, s) || !blt_image_valid(caps, d)) [[unlikely]] return refuse(w);
  if (d.ts) [[unlikely]] return refuse(w);
  if (copy.pure_integer ? s.format != d.format : !blt_converts(s.format, d.format)) [[unlikely]] return refuse(w);
  if (!rect_valid(copy.source_x, copy.source_y, copy.width, copy.height) || !rect_valid(copy.dest_x, copy.dest_y, copy.width, copy.height))
      [[unlikely]] {
    return refuse(w);
  }
  const Optional<uint32_t> source_stride = blt_stride_word(s, false);
  const Optional<uint32_t> source_config = blt_config_word(s, false);
  const Optional<uint32_t> dest_stride = blt_stride_word(d, true);
  const Optional<uint32_t> dest_config = blt_config_word(d, true);
  if (!source_stride.has_value() || !source_config.has_value() || !dest_stride.has_value() || !dest_config.has_value()) [[unlikely]] {
    return refuse(w);
  }
  w.load_state(kBltEnable, kBltEnable_Enable.mask());
  w.load_state(kBltConfig, kBltConfig_SrcEndian.place(s.endian) | kBltConfig_DestEndian.place(d.endian) |
                               (copy.downsample_one_sample ? kBltConfig_DownsampleOneSample.mask() : 0));
  w.load_state(kBltSrcStride, *source_stride);
  w.load_state(kBltSrcConfig, *source_config);
  w.load_state(kBltSwizzle, swizzle_word(s.swizzle, false) | swizzle_word(d.swizzle, true));
  w.load_state(kBltUnk140a0, kBltUnk140a0Value);
  w.load_state(kBltUnk1409c, kBltUnk1409cValue);
  if (s.ts) {
    w.load_state(kBltSrcTs, s.ts_address);
    w.load_state(kBltSrcTsClearValue0, static_cast<uint32_t>(s.ts_clear_value));
    w.load_state(kBltSrcTsClearValue1, static_cast<uint32_t>(s.ts_clear_value >> 32));
  }
  w.load_state(kBltSrcAddr, s.address);
  w.load_state(kBltDestStride, *dest_stride);
  w.load_state(kBltDestConfig, *dest_config | kBltDestImageConfigUnk22 | (copy.flip_y ? kBltDestImageConfigFlipY : 0));
  w.load_state(kBltDestAddr, d.address);
  w.load_state(kBltSrcPos, kBltSrcPos_X.place(copy.source_x) | kBltSrcPos_Y.place(copy.source_y));
  w.load_state(kBltDestPos, kBltDestPos_X.place(copy.dest_x) | kBltDestPos_Y.place(copy.dest_y));
  w.load_state(kBltImageSize, kBltImageSize_Width.place(copy.width) | kBltImageSize_Height.place(copy.height));
  w.load_state(kBltUnk14058, kBltUnkAllOnes);
  w.load_state(kBltUnk1405c, kBltUnkAllOnes);
  bracket_command(w, kBltCommand_Command_CopyImage);
  w.load_state(kBltEnable, 0);
  return w.ok();
}

bool emit_blt_inplace(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcBltInplace& op) {
  if (!caps.has(MesaFeature::BltEngine) || op.tile_count == 0) [[unlikely]] return refuse(w);
  if (op.bpp == 0 || op.bpp > 16 || (op.bpp & (op.bpp - 1)) != 0) [[unlikely]] return refuse(w);
  if (op.ts_mode == TsMode::Mode256B && !caps.has(MesaFeature::Cache128b256bperline)) [[unlikely]] return refuse(w);
  const uint32_t log2_bpp = static_cast<uint32_t>(__builtin_ctz(op.bpp));   // bpp is a non-zero power of two
  w.load_state(kBltEnable, kBltEnable_Enable.mask());
  w.load_state(kBltConfig, kBltConfig_InplaceTsMode.place(uint32_t(op.ts_mode)) | kBltConfig_InplaceBoth.mask() |
                               kBltConfig_InplaceBpp.place(log2_bpp));
  w.load_state(kBltDestTsClearValue0, static_cast<uint32_t>(op.ts_clear_value));
  w.load_state(kBltDestTsClearValue1, static_cast<uint32_t>(op.ts_clear_value >> 32));
  w.load_state(kBltDestAddr, op.address);
  w.load_state(kBltDestTs, op.ts_address);
  w.load_state(kBltInplaceTileCount, op.tile_count);
  bracket_command(w, kBltCommand_Command_Inplace);
  w.load_state(kBltEnable, 0);
  return w.ok();
}

bool emit_blt_gen_mipmaps(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcBltMipmaps& op) {
  const uint64_t n = op.levels.size();
  if (!caps.has(MesaFeature::BltEngine) || n == 0 || n > kBltMaxMipLevels) [[unlikely]] return refuse(w);
  if (!rect_valid(0, 0, op.width, op.height)) [[unlikely]] return refuse(w);
  VivGcBltImage base = op.base;
  for (uint32_t c = 0; c < 4; ++c) base.swizzle[c] = kIdentity[c];
  if (!blt_image_valid(caps, base) || base.downsample_x || base.downsample_y) [[unlikely]] return refuse(w);
  const Optional<uint32_t> source_stride = blt_stride_word(base, false);
  const Optional<uint32_t> source_config = blt_config_word(base, false);
  const Optional<uint32_t> dest_stride = blt_stride_word(base, true);
  const Optional<uint32_t> dest_config = blt_config_word(base, true);
  if (!source_stride.has_value() || !source_config.has_value() || !dest_stride.has_value() || !dest_config.has_value()) [[unlikely]] {
    return refuse(w);
  }
  // 1. Flushes, BLT on.
  w.load_state(kGlFlushCache, kBltFlushAll);
  w.load_state(kTsFlushCache, kTsFlushCache_Flush.mask());
  w.load_state(kBltEnable, kBltEnable_Enable.mask());
  // 2. The base level as source, its TS when valid.
  w.load_state(kBltSrcStride, *source_stride);
  w.load_state(kBltSrcConfig, *source_config);
  if (base.ts) {
    w.load_state(kBltSrcTs, base.ts_address);
    w.load_state(kBltSrcTsClearValue0, static_cast<uint32_t>(base.ts_clear_value));
    w.load_state(kBltSrcTsClearValue1, static_cast<uint32_t>(base.ts_clear_value >> 32));
  }
  w.load_state(kBltSrcAddr, base.address);
  // 3. The same description as destination.
  w.load_state(kBltDestConfig, *dest_config);
  w.load_state(kBltDestStride, *dest_stride);
  // 4. Size and identity swizzles.
  w.load_state(kBltImageSize, kBltImageSize_Width.place(op.width) | kBltImageSize_Height.place(op.height));
  w.load_state(kBltSwizzle, swizzle_word(kIdentity, false) | swizzle_word(kIdentity, true));
  // 5. The generated levels.
  uint32_t i = 0;
  for (const VivGcBltMipLevel& level : op.levels) {
    w.load_state(kBltMipAddr.at(i), level.address);
    w.load_state(kBltMipStride.at(i), level.stride);
    ++i;
  }
  // 6.-7. The count and the command.
  w.load_state(kBltMipmapConfig, kBltMipmapConfig_Num.place(static_cast<uint32_t>(n) + 1) | kBltMipmapConfig_Unk5.mask());
  w.load_state(kBltConfig, 0);
  bracket_command(w, kBltCommand_Command_GenMipmaps);
  w.load_state(kBltEnable, 0);
  // 8. Wait for it.
  return emit_stall_ra_blt(w);
}

bool emit_yuv_tile(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcYuvTile& op) {
  if (!caps.has(MesaFeature::Yuv420Tiler)) [[unlikely]] return refuse(w);
  if (!rect_valid(0, 0, op.width, op.height)) [[unlikely]] return refuse(w);
  // 1. Prepare.
  w.load_state(kGlFlushCache, kGlFlushCache_Color.mask() | kGlFlushCache_Depth.mask());
  w.semaphore_stall(cmd::Unit::Ra, cmd::Unit::Pe);
  w.load_state(kTsFlushCache, kTsFlushCache_Flush.mask());
  w.load_state(kTsMemConfig, 0);
  if (!caps.has(MesaFeature::BltEngine)) {
    // 2. The RS form.
    w.load_state(kYuvConfig, kYuvConfig_SourceFormat.place(kYuvSourceNv12) | kYuvConfig_Enable.mask());
    w.load_state(kYuvWindowSize, kYuvWindowSize_Width.place(op.width) | kYuvWindowSize_Height.place(op.height));
    w.load_state(kYuvYBase, op.y.address);
    w.load_state(kYuvYStride, op.y.stride);
    w.load_state(kYuvUBase, op.uv.address);
    w.load_state(kYuvUStride, op.uv.stride);
    w.load_state(kYuvVBase, op.v.address);
    w.load_state(kYuvVStride, op.v.stride);
    w.load_state(kYuvDestBase, op.dest.address);
    w.load_state(kYuvDestStride, op.dest.stride);
    w.load_state(kRsConfig, 0);
    w.load_state(kRsSourceStride, 0);
    w.load_state(kRsClearControl, 0);
    w.load_state(kRsKicker, kRsYuvKick);
    w.load_state(kYuvConfig, 0);
    return w.ok();
  }
  // 3. The BLT form.
  w.load_state(kBltEnable, kBltEnable_Enable.mask());
  w.load_state(kBltYuvConfig, kBltYuvConfig_SourceFormat.place(kYuvSourceNv12) | kBltYuvConfig_Enable.mask());
  w.load_state(kBltYuvWindowSize, kBltYuvWindowSize_Width.place(op.width) | kBltYuvWindowSize_Height.place(op.height));
  w.load_state(kBltYuvSrcYaddr, op.y.address);
  w.load_state(kBltYuvSrcYstride, op.y.stride);
  w.load_state(kBltYuvSrcUaddr, op.uv.address);
  w.load_state(kBltYuvSrcUstride, op.uv.stride);
  w.load_state(kBltYuvSrcVaddr, op.v.address);
  w.load_state(kBltYuvSrcVstride, op.v.stride);
  w.load_state(kBltYuvDestAddr, op.dest.address);
  w.load_state(kBltYuvDestStride, op.dest.stride);
  bracket_command(w, kBltCommand_Command_YuvTile);
  w.load_state(kBltEnable, 0);
  return emit_stall_ra_blt(w);
}

}  // namespace hardware::viv_gc
