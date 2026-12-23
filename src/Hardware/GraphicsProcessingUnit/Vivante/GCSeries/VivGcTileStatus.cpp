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

#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcTileStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"

namespace hardware::viv_gc {

namespace {

using namespace reg;

constexpr uint32_t kPattern2Bit = 0x55555555;
constexpr uint32_t kPattern4Bit = 0x11111111;
constexpr uint32_t kPatternDec400 = 0xFFFFFFFF;
constexpr uint32_t kTsAlignPerPipe = 256;
constexpr uint32_t kMaxCompressionFormat = 0xF;
constexpr uint32_t kTilePixels = 16;   // AUTO_DISABLE counts 4x4 tiles

bool refuse(VivGcCommandWriter& w) {
  w.fail();
  return false;
}

bool is_emulated_128(FormatEmulation e) {
  return e == FormatEmulation::As128BitR32G32Float || e == FormatEmulation::As128BitR32G32Uint || e == FormatEmulation::As128BitR32G32Sint;
}

bool target_valid(const VivGc3dCaps& caps, const VivGcTsTarget& t) {
  if (t.compressed && t.compression_format >= kMaxCompressionFormat) return false;   // 0xF is COMPRESSION_FORMAT_NONE
  if (t.fast_clear && !caps.has(MesaFeature::FastClear)) return false;
  if (t.auto_disable && !caps.has(MesaFeature::AutoDisable)) return false;
  if (t.mode == TsMode::Mode256B && !caps.has(MesaFeature::Cache128b256bperline) && !caps.has(MesaFeature::SmallMsaa)) return false;
  return true;
}

uint32_t auto_disable_count(const VivGcTsTarget& t) { return static_cast<uint32_t>(uint64_t{t.padded_width} * t.padded_height / kTilePixels); }

}  // namespace

uint32_t ts_bits_per_entry(const VivGc3dCaps& caps) {
  return !caps.has(MesaFeature::Has2bitpertile) || caps.has(MesaFeature::Cache128b256bperline) ? 4 : 2;
}

uint32_t ts_covered_bytes(const VivGc3dCaps& caps, uint32_t samples, TsMode mode) {
  if (caps.has(MesaFeature::Cache128b256bperline)) return mode == TsMode::Mode256B ? 256 : 128;
  return caps.has(MesaFeature::SmallMsaa) && samples > 1 ? 256 : 64;
}

uint32_t ts_clear_pattern(const VivGc3dCaps& caps) {
  if (caps.has(MesaFeature::Dec400)) return kPatternDec400;
  return ts_bits_per_entry(caps) == 2 ? kPattern2Bit : kPattern4Bit;
}

Optional<uint64_t> ts_size(const VivGc3dCaps& caps, uint64_t layer_size, uint32_t covered_bytes, uint32_t bits_per_entry) {
  if (bits_per_entry == 0 || covered_bytes == 0) [[unlikely]] return {};
  const uint64_t per_byte = uint64_t{covered_bytes} * 8 / bits_per_entry;   // surface bytes per TS byte
  if (per_byte == 0) [[unlikely]] return {};
  const uint64_t raw = layer_size / per_byte + (layer_size % per_byte != 0);
  const uint64_t align = uint64_t{kTsAlignPerPipe} * (caps.pixel_pipes == 0 ? 1 : caps.pixel_pipes);
  if (raw > UINT64_MAX - (align - 1)) [[unlikely]] return {};
  const uint64_t size = (raw + align - 1) / align * align;
  if (size > UINT32_MAX) [[unlikely]] return {};
  return size;
}

bool image_wants_ts(const VivGc3dCaps& caps, const VivGcTsImage& image) {
  if (!caps.has(MesaFeature::FastClear) || image.format >= kFormatCount) return false;
  if (image.layers != 1 || !image.is_2d) return false;
  if (is_emulated_128(kFormats[image.format].emulation)) return false;
  const bool blt = caps.has(MesaFeature::BltEngine);
  if (!blt && image.bpp != 2 && image.bpp != 4) return false;   // the RS tiles 16- and 32-bpp formats only
  if (blt && !caps.blt_8bpp_fc_fix && image.bpp == 1 && image.samples > 1) return false;
  if (image.ts_modifier == TsModifier::None && image.has_modifier) return false;   // a modifier without TS keeps the image plain
  return true;
}

Optional<VivGcTsPlan> plan_tile_status(const VivGc3dCaps& caps, const VivGcTsImage& image) {
  if (!image_wants_ts(caps, image)) return {};
  VivGcTsPlan plan;
  // Compression: V4 cores for images without a modifier or with the DEC400 modifier; older cores only for MSAA images without one.
  const FormatCode& code = kFormats[image.format].ts;
  const bool codec = code.present && (code.needs == kNoFeature || caps.has(code.needs));
  const bool want = caps.has(MesaFeature::V4Compression) ? (!image.has_modifier || image.dec400_modifier)
                                                         : (image.samples > 1 && !image.has_modifier);
  plan.compressed = codec && want;
  plan.compression_format = plan.compressed ? code.code : kCompressionFormatNone;

  if (image.ts_modifier == TsModifier::Ts128) {
    plan.mode = TsMode::Mode128B;
  } else if (image.ts_modifier == TsModifier::Ts256) {
    if (!caps.has(MesaFeature::Cache128b256bperline)) [[unlikely]] return {};
    plan.mode = TsMode::Mode256B;
  } else if (caps.has(MesaFeature::Cache128b256bperline)) {
    const bool layout_ok = image.tiling != Tiling::Linear || image.stride % 256 == 0;
    plan.mode = plan.compressed && layout_ok ? TsMode::Mode256B : TsMode::Mode128B;
  } else if (caps.has(MesaFeature::SmallMsaa) && plan.compressed && image.samples > 1) {
    plan.mode = TsMode::Mode256B;
  }
  plan.bits_per_entry = ts_bits_per_entry(caps);
  plan.covered_bytes = ts_covered_bytes(caps, image.samples, plan.mode);
  const Optional<uint64_t> size = ts_size(caps, image.layer_size, plan.covered_bytes, plan.bits_per_entry);
  if (!size.has_value()) [[unlikely]] return {};
  plan.size = *size;
  plan.clear_pattern = ts_clear_pattern(caps);
  return plan;
}

bool emit_tile_status(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcTsState& s) {
  const uint64_t targets = s.colors.size();
  if (targets > 8) [[unlikely]] return refuse(w);
  for (const VivGcTsTarget& t : s.colors) {
    if (!target_valid(caps, t)) [[unlikely]] return refuse(w);
  }
  if (s.depth && (!target_valid(caps, *s.depth) || (s.depth_bits != 16 && s.depth_bits != 24))) [[unlikely]] return refuse(w);

  uint32_t mem = 0, pe_mem = 0;
  if (targets > 0 && s.colors[0].status_base != 0) {
    const VivGcTsTarget& c = s.colors[0];
    mem |= (c.fast_clear ? kTsMemConfig_ColorFastClear.mask() : 0) | (c.bpp64 ? kTsMemConfig_64bppFormat.mask() : 0) |
           (c.auto_disable ? kTsMemConfig_ColorAutoDisable.mask() : 0);
    if (c.compressed) mem |= kTsMemConfig_ColorCompression.mask() | kTsMemConfig_ColorCompressionFormat.place(c.compression_format);
    pe_mem |= kPeMemConfig_ColorTsMode.place(uint32_t(c.mode));
  }
  if (s.depth) {
    const VivGcTsTarget& d = *s.depth;
    if (d.status_base != 0) {
      mem |= (d.fast_clear ? kTsMemConfig_DepthFastClear.mask() : 0) | (d.auto_disable ? kTsMemConfig_DepthAutoDisable.mask() : 0);
      if (d.compressed) {
        mem |= kTsMemConfig_DepthCompression.mask();
        if (d.compression_format == kCompressionFormatD24s8) mem |= kTsMemConfig_StencilEnable.mask();
      }
      pe_mem |= kPeMemConfig_DepthTsMode.place(uint32_t(d.mode));
    }
    if (s.depth_bits == 16) mem |= kTsMemConfig_Depth16bpp.mask();
  }

  w.load_state(kTsMemConfig, mem);
  if (targets > 0 && s.colors[0].status_base != 0) {
    const VivGcTsTarget& c = s.colors[0];
    w.load_state(kTsColorStatusBase, c.status_base);
    w.load_state(kTsColorSurfaceBase, c.surface_base);
    w.load_state(kTsColorClearValue, static_cast<uint32_t>(c.clear_value));
    w.load_state(kTsColorClearValueExt, static_cast<uint32_t>(c.clear_value >> 32));
    if (c.auto_disable) w.load_state(kTsColorAutoDisableCount, auto_disable_count(c));
  }
  if (s.depth && s.depth->status_base != 0) {
    const VivGcTsTarget& d = *s.depth;
    w.load_state(kTsDepthStatusBase, d.status_base);
    w.load_state(kTsDepthSurfaceBase, d.surface_base);
    w.load_state(kTsDepthClearValue, static_cast<uint32_t>(d.clear_value));
    if (d.auto_disable) w.load_state(kTsDepthAutoDisableCount, auto_disable_count(d));
  }
  // Targets 1-7 at their own index (index 0 is unused, as by the vendor driver).
  for (uint32_t i = 1; i < targets; ++i) {
    const VivGcTsTarget& t = s.colors[i];
    uint32_t config = 0;
    if (t.status_base != 0) {
      config = (t.fast_clear ? kTsRtConfig_Enable.mask() : 0) | (t.auto_disable ? kTsRtConfig_ColorAutoDisable.mask() : 0) |
               (t.bpp64 ? kTsRtConfig_64bppFormat.mask() : 0);
      if (t.compressed) config |= kTsRtConfig_Compression.mask() | kTsRtConfig_CompressionFormat.place(t.compression_format);
    }
    w.load_state(kTsRtConfig.at(i), config);
    w.load_state(kTsRtStatusBase.at(i), t.status_base);
    w.load_state(kTsRtSurfaceBase.at(i), t.surface_base);
    w.load_state(kTsRtClearValue.at(i), static_cast<uint32_t>(t.clear_value));
    w.load_state(kTsRtClearValue2.at(i), static_cast<uint32_t>(t.clear_value >> 32));
    if (t.status_base != 0 && t.auto_disable) w.load_state(kTsRtColorAutoDisableCount.at(i), auto_disable_count(t));
  }
  if (caps.halti_at_least(3)) w.load_state(kPeMemConfig, pe_mem);
  return w.ok();
}

}  // namespace hardware::viv_gc
