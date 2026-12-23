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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxTexture.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRaster.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegisters.hpp"

namespace hardware::adreno_a3xx {

using adreno_cs::StreamWriter;
using adreno_cs::WriterError;
namespace pe = pkt_enums;

namespace {

constexpr uint32_t kNoMipLodMax = 8;          // 0.125 in 6 fraction bits
constexpr uint32_t kLodMax = 0x3ff;           // 10 bits, 6 fraction bits: up to 15.984
constexpr int32_t kBiasMin = -1024, kBiasMax = 1023;   // 11-bit signed, 6 fraction bits

uint32_t load_state_0(uint32_t dst_off, uint32_t block, uint32_t units) {
  return pkt::kLoadState_0_DstOff.place(dst_off) | pkt::kLoadState_0_StateSrc.place(pe::adreno_state_src::kSsDirect) |
         pkt::kLoadState_0_StateBlock.place(block) | pkt::kLoadState_0_NumUnit.place(units);
}

constexpr bool power_of_two(uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }

void put16(ByteView entry, uint32_t offset, uint16_t value) {
  entry[offset] = static_cast<uint8_t>(value);
  entry[offset + 1] = static_cast<uint8_t>(value >> 8);
}
void put32(ByteView entry, uint32_t offset, uint32_t value) {
  for (uint32_t i = 0; i < 4; ++i) entry[offset + i] = static_cast<uint8_t>(value >> (8 * i));
}

}  // namespace

const char* texture_error_name(TextureError error) {
  static constexpr const char* kNames[] = {"none", "bad argument", "bad format", "mirror-clamp on a non-power-of-two texture", "too large"};
  const uint32_t i = static_cast<uint32_t>(error);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "?";
}

// --- sampler ---

TextureError encode_sampler(const SamplerDesc& s, bool pot, uint32_t (&out)[kSamplerDwords]) {
  out[0] = out[1] = 0;
  const Wrap wraps[] = {s.wrap_s, s.wrap_t, s.wrap_r};
  for (const Wrap w : wraps) {
    if (static_cast<uint32_t>(w) > 4) [[unlikely]] return TextureError::BadArgument;
    // 16: mirror-clamp works only on power-of-two textures; the substitute Mesa uses is not documented, so it is refused.
    if (w == Wrap::MirrorClamp && !pot) [[unlikely]] return TextureError::MirrorClampNpot;
  }
  if (s.max_anisotropy == 0 || s.max_anisotropy > 16 || s.compare_func > 7 || static_cast<uint32_t>(s.min_filter) > 1 ||
      static_cast<uint32_t>(s.mag_filter) > 1 || static_cast<uint32_t>(s.mip_filter) > 2) [[unlikely]]
    return TextureError::BadArgument;
  const uint32_t aniso = 31u - static_cast<uint32_t>(__builtin_clz(s.max_anisotropy));   // log2, rounded down
  // Anisotropic filtering replaces the linear filters when more than 1x is asked for.
  const auto filter = [aniso](Filter f) {
    return aniso && f == Filter::Linear ? enums::a3xx_tex_filter::kA3xxTexAniso : static_cast<uint32_t>(f);
  };
  out[0] = reg::kTexSamp0_MipfilterLinear.place(s.mip_filter == MipFilter::Linear) | reg::kTexSamp0_XyMag.place(filter(s.mag_filter)) |
           reg::kTexSamp0_XyMin.place(filter(s.min_filter)) | reg::kTexSamp0_WrapS.place(static_cast<uint32_t>(s.wrap_s)) |
           reg::kTexSamp0_WrapT.place(static_cast<uint32_t>(s.wrap_t)) | reg::kTexSamp0_WrapR.place(static_cast<uint32_t>(s.wrap_r)) |
           reg::kTexSamp0_Aniso.place(aniso) | reg::kTexSamp0_CompareFunc.place(s.compare ? s.compare_func : 0u) |
           reg::kTexSamp0_Cubemapseamlessfiltoff.place(!s.seamless_cube) | reg::kTexSamp0_UnnormCoords.place(s.unnormalized);
  uint32_t min_lod = float_to_ufixed(s.min_lod, 6, kLodMax);
  uint32_t max_lod = float_to_ufixed(s.max_lod, 6, kLodMax);
  if (s.mip_filter == MipFilter::None) {
    // Only the base level: both LODs at most 0.125.
    min_lod = min_lod > kNoMipLodMax ? kNoMipLodMax : min_lod;
    max_lod = max_lod > kNoMipLodMax ? kNoMipLodMax : max_lod;
  }
  const uint32_t bias = float_to_sfixed(s.lod_bias, 6, kBiasMin, kBiasMax);
  out[1] = reg::kTexSamp1_LodBias.place(bias) | reg::kTexSamp1_MaxLod.place(max_lod) | reg::kTexSamp1_MinLod.place(min_lod);
  return TextureError::None;
}

// --- descriptor ---

bool is_power_of_two_texture(const TextureView& v) {
  if (v.buffer) return power_of_two(v.buffer_bytes);
  return power_of_two(v.width) && power_of_two(v.height) && (v.type != SurfaceType::Tex3D || power_of_two(v.depth));
}

TextureError encode_texture(const TextureView& v, uint32_t slot, uint32_t (&d)[kDescriptorDwords], uint32_t (&mips)[kMipAddressesPerTexture]) {
  for (uint32_t& w : d) w = 0;
  for (uint32_t& m : mips) m = 0;
  const fmt::FormatRow* row = format_row(v.format);
  if (!row || row->texture == fmt::kNone || slot >= kTextureSlotsPerStage) [[unlikely]] return TextureError::BadFormat;
  if (v.format == Format::S8Uint) [[unlikely]] return TextureError::BadFormat;   // stencil texturing is not supported (11.8)
  const bool integer = is_integer(v.format);
  const uint32_t swizzle = texture_swizzle_bits(v.format, v.swizzle);
  const uint32_t index = reg::kTexConst2_Indx.place(kMipAddressesPerTexture * slot);
  if (v.buffer) {
    // One mip entry: the address plus the view offset; width = elements, height 1; no PITCHALIGN.
    if (row->block != 1 || v.address == 0 || v.buffer_offset % kBufferTextureOffsetAlignment != 0 || v.buffer_bytes == 0 ||
        v.buffer_bytes % row->bytes != 0) [[unlikely]]
      return TextureError::BadArgument;
    const uint32_t elements = v.buffer_bytes / row->bytes;
    if (elements > kMaxBufferTextureElements) [[unlikely]] return TextureError::TooLarge;
    if (v.buffer_offset > 0xffffffffu - v.address) [[unlikely]] return TextureError::BadArgument;
    d[0] = reg::kTexConst0_Fmt.place(row->texture) | swizzle | reg::kTexConst0_Noconvert.place(1) |
           reg::kTexConst0_Type.place(enums::a3xx_tex_type::kA3xxTex1d) | reg::kTexConst0_Srgb.place(is_srgb(v.format));
    d[1] = reg::kTexConst1_Width.place(elements) | reg::kTexConst1_Height.place(1);
    d[2] = index | reg::kTexConst2_Pitch.place(v.buffer_bytes);
    mips[0] = v.address + v.buffer_offset;
    return TextureError::None;
  }
  const SurfaceLayout* l = v.layout;
  if (!l || v.address == 0 || v.base_level > v.last_level || v.last_level >= l->level_count || v.layer_count == 0 ||
      v.last_level - v.base_level >= kMipAddressesPerTexture) [[unlikely]]
    return TextureError::BadArgument;
  const LevelLayout& base = l->levels[v.base_level];
  if (v.first_layer >= base.layer_count || v.layer_count > base.layer_count - v.first_layer) [[unlikely]] return TextureError::BadArgument;
  if (!l->pitch_align.has_value() || base.width > kMaxDimension || base.height > kMaxDimension) [[unlikely]] return TextureError::BadArgument;
  const bool array = v.type != SurfaceType::Tex3D && l->array;
  uint32_t type = static_cast<uint32_t>(v.type);
  d[0] = reg::kTexConst0_TileMode.place(v.tiled ? enums::a3xx_tile_mode::kTile4x4 : enums::a3xx_tile_mode::kLinear) |
         reg::kTexConst0_Srgb.place(is_srgb(v.format)) | swizzle | reg::kTexConst0_Miplvls.place(v.last_level - v.base_level) |
         reg::kTexConst0_Fmt.place(row->texture) | reg::kTexConst0_Noconvert.place(integer) | reg::kTexConst0_Type.place(type);
  d[1] = reg::kTexConst1_Height.place(base.height) | reg::kTexConst1_Width.place(base.width) | reg::kTexConst1_Pitchalign.place(l->pitch_align.value());
  d[2] = index | reg::kTexConst2_Pitch.place(base.pitch);
  if (v.type == SurfaceType::Tex3D) {
    const LevelLayout& last = l->levels[v.last_level];
    d[3] = reg::kTexConst3_Depth.place(base.depth) | reg::kTexConst3_Layersz1.place(base.size0 >> 12) | reg::kTexConst3_Layersz2.place(last.size0 >> 12);
  } else if (array) {
    d[3] = reg::kTexConst3_Depth.place(v.layer_count - 1) | reg::kTexConst3_Layersz1.place(base.size0 >> 12);
  }
  for (uint32_t level = v.base_level; level <= v.last_level; ++level) {
    const uint64_t a = l->address(v.address, level, v.first_layer);
    if (a > 0xffffffffull) [[unlikely]] return TextureError::TooLarge;
    mips[level - v.base_level] = static_cast<uint32_t>(a);
  }
  return TextureError::None;
}

// --- loads ---

void emit_textures(StreamWriter& out, ShaderStage stage, const StageTextures& t, bool wait_idle) {
  const uint64_t samplers = t.samplers.size() / kSamplerDwords, textures = t.descriptors.size() / kDescriptorDwords;
  if (t.samplers.size() % kSamplerDwords != 0 || t.descriptors.size() % kDescriptorDwords != 0 || samplers > kTextureSlotsPerStage ||
      textures > kTextureSlotsPerStage || t.mips.size() != textures * kMipAddressesPerTexture) [[unlikely]] {
    out.reject(WriterError::BadArgument);
    return;
  }
  if (wait_idle) out.wait_for_idle();
  const bool fs = stage == ShaderStage::Fragment;
  const uint32_t tex_block = fs ? pe::adreno_state_block::kSbFragTex : pe::adreno_state_block::kSbVertTex;
  const uint32_t mip_block = fs ? pe::adreno_state_block::kSbFragMipaddr : pe::adreno_state_block::kSbVertMipaddr;
  const uint32_t base = fs ? kFragmentTextureBase : 0u;
  if (samplers) {
    const uint32_t head[] = {load_state_0(base, tex_block, static_cast<uint32_t>(samplers)),
                             pkt::kLoadState_1_StateType.place(pe::adreno_state_type::kStShader)};
    out.packet_parts(pkt::kOpLoadState, ArrayView<const uint32_t>(head, 2), t.samplers);
  }
  if (textures) {
    const uint32_t head[] = {load_state_0(base, tex_block, static_cast<uint32_t>(textures)),
                             pkt::kLoadState_1_StateType.place(pe::adreno_state_type::kStConstants)};
    out.packet_parts(pkt::kOpLoadState, ArrayView<const uint32_t>(head, 2), t.descriptors);
    const uint32_t mip_head[] = {load_state_0(base * kMipAddressesPerTexture, mip_block, static_cast<uint32_t>(textures * kMipAddressesPerTexture)),
                                 pkt::kLoadState_1_StateType.place(pe::adreno_state_type::kStConstants)};
    out.packet_parts(pkt::kOpLoadState, ArrayView<const uint32_t>(mip_head, 2), t.mips);
  }
}

// --- border colours ---

bool encode_border_color(Format format, const uint32_t (&color)[4], ByteView entry) {
  const fmt::FormatRow* row = format_row(format);
  if (!row || entry.size() < kBorderColorEntryBytes) [[unlikely]] return false;
  ByteView e = entry.first(kBorderColorEntryBytes);
  e.fill(0);
  const bool integer = is_integer(format);
  for (uint32_t c = 0; c < 4; ++c) {
    const int32_t at = native_component(format, c);
    if (at < 0) continue;   // the format has no such channel
    const uint32_t p = static_cast<uint32_t>(at);
    if (integer) {
      put16(e, 16 + 2 * p, static_cast<uint16_t>(color[c]));   // the low 16 bits (a two's complement value keeps its sign)
      put32(e, 48 + 4 * p, color[c]);
    } else {
      put16(e, 2 * p, float_to_half(color[c]));
      put32(e, 32 + 4 * p, color[c]);
    }
  }
  return true;
}

void emit_border_color_base(StreamWriter& out, uint32_t table_address) {
  if ((table_address & (kBorderColorEntryBytes - 1)) != 0 || table_address == 0) [[unlikely]] {
    out.reject(WriterError::BadArgument);
    return;
  }
  out.write_register(reg::kTpl1TpVsBorderColorBaseAddr, table_address);
  out.write_register(reg::kTpl1TpFsBorderColorBaseAddr, table_address);
}

}  // namespace hardware::adreno_a3xx
