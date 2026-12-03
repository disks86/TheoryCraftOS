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

#include "Kernel/Dxgkrnl/D3d12.hpp"

namespace dxgk {

namespace {

constexpr uint32_t fourcc(char a, char b, char c, char d) { return static_cast<uint32_t>(static_cast<uint8_t>(a)) | static_cast<uint32_t>(static_cast<uint8_t>(b)) << 8 | static_cast<uint32_t>(static_cast<uint8_t>(c)) << 16 | static_cast<uint32_t>(static_cast<uint8_t>(d)) << 24; }

float word_float(uint32_t bits) { return __builtin_bit_cast(float, bits); }

// A reader at `offset` of the blob.
bool reader_at(ConstByteView blob, uint64_t offset, ByteReader* out) {
  ConstByteView rest;
  if (offset > blob.size() || !blob.try_subview(offset, blob.size() - offset, &rest)) [[unlikely]] return false;
  *out = ByteReader(rest);
  return true;
}

// D3D12_TEXTURE_ADDRESS_MODE (1 wrap, 2 mirror, 3 clamp, 4 border, 5 mirror once; the caller has checked the range). A device without the last three gets the nearest
// mode when the texture is bound (Adapter.cpp).
graphics::AddressMode address_of(uint32_t mode) {
  switch (mode) {
    case 1: return graphics::AddressMode::Repeat;
    case 2: return graphics::AddressMode::MirrorRepeat;
    case 4: return graphics::AddressMode::ClampToBorder;
    case 5: return graphics::AddressMode::MirrorOnce;
    default: return graphics::AddressMode::ClampToEdge;
  }
}

}  // namespace

bool d3d12_filter(uint32_t filter, graphics::SamplerDesc* s) {
  // (D3D12_FILTER: bit 0 the mip filter, bit 2 the magnification filter, bit 4 the minification filter - 1 linear -, bit 6 anisotropic - with min and mag linear, and mip linear or,
  // AnisoFilterWithPointMipSupported, point: 0x55 / 0x54 -, bits 7-8 the reduction: 0 standard, 1 comparison, 2 minimum, 3 maximum)
  if (filter & ~0x1D5u) return false;
  const bool anisotropic = (filter & 0x40u) != 0;
  if (anisotropic && (filter & 0x14u) != 0x14u) return false;
  s->filter = (filter & 0x10u) ? graphics::Filter::Linear : graphics::Filter::Nearest;
  s->mag_filter = (filter & 0x04u) ? graphics::Filter::Linear : graphics::Filter::Nearest;
  s->separate_mag = s->mag_filter != s->filter;
  s->mip_filter = (filter & 0x01u) ? graphics::MipFilter::Linear : graphics::MipFilter::Nearest;
  const uint32_t reduction = (filter >> 7) & 3u;
  s->reduction = reduction == 2 ? graphics::SamplerReduction::Minimum : reduction == 3 ? graphics::SamplerReduction::Maximum : graphics::SamplerReduction::Weighted;
  return true;
}

namespace {

NtStatus parse_blob(ConstByteView blob, RootSignatureDesc* out) {
  ByteReader head(blob);
  const uint32_t version = head.le32(), parameter_count = head.le32(), parameters_offset = head.le32(), sampler_count = head.le32(), samplers_offset = head.le32();
  const uint32_t flags = head.le32();
  // (1 is version 1.0, 2 is 1.1 - flags on ranges and root descriptors -, 3 is 1.2: 1.1 with D3D12_SAMPLER_FLAGS after each static sampler)
  if (!head.ok() || version < 1 || version > 3) [[unlikely]] return status::kInvalidParameter;
  if (parameter_count > kMaxRootParameters || sampler_count > kMaxStaticSamplers) [[unlikely]] return status::kInvalidParameter;
  const bool v11 = version >= 2;
  const uint64_t sampler_stride = version == 3 ? 56 : 52;
  out->flags = flags;
  out->parameter_count = parameter_count;
  out->sampler_count = sampler_count;
  uint32_t dwords = 0;
  for (uint32_t i = 0; i < parameter_count; ++i) {
    ByteReader at;
    if (!reader_at(blob, uint64_t{parameters_offset} + uint64_t{i} * 12, &at)) [[unlikely]] return status::kInvalidParameter;
    const uint32_t type = at.le32(), visibility = at.le32(), payload = at.le32();
    if (!at.ok() || type > 4 || visibility > 5) [[unlikely]] return status::kInvalidParameter;
    RootParameter& param = out->parameters[i];
    param.type = static_cast<RootParameterType>(type);
    param.visibility = visibility;
    ByteReader body;
    if (!reader_at(blob, payload, &body)) [[unlikely]] return status::kInvalidParameter;
    if (param.type == RootParameterType::Table) {
      const uint32_t range_count = body.le32(), ranges_offset = body.le32();
      if (!body.ok() || range_count == 0 || range_count > kMaxTableRanges) [[unlikely]] return status::kInvalidParameter;
      param.range_count = range_count;
      const uint32_t stride = v11 ? 24 : 20;
      uint64_t end = 0;
      bool sampler_seen = false, view_seen = false;
      for (uint32_t r = 0; r < range_count; ++r) {
        ByteReader range;
        if (!reader_at(blob, uint64_t{ranges_offset} + uint64_t{r} * stride, &range)) [[unlikely]] return status::kInvalidParameter;
        const uint32_t range_type = range.le32(), count = range.le32(), base = range.le32(), space = range.le32();
        if (v11) range.le32();   // (flags)
        const uint32_t offset = range.le32();
        if (!range.ok() || range_type > 3 || count == 0) [[unlikely]] return status::kInvalidParameter;
        if (end == kUnboundedDescriptors) [[unlikely]] return status::kInvalidParameter;   // (an unbounded range is the last)
        DescriptorRange& dr = param.ranges[r];
        dr.type = static_cast<RangeType>(range_type);
        dr.count = count;
        dr.base_register = base;
        dr.space = space;
        const uint64_t start = offset == 0xFFFFFFFFu ? end : offset;
        if (start > kMaxHeapDescriptors * 256ull) [[unlikely]] return status::kInvalidParameter;
        dr.offset = static_cast<uint32_t>(start);
        end = count == kUnboundedDescriptors ? kUnboundedDescriptors : start + count;
        if (count != kUnboundedDescriptors && end > (1ull << 24)) [[unlikely]] return status::kInvalidParameter;
        (dr.type == RangeType::Sampler ? sampler_seen : view_seen) = true;
      }
      if (sampler_seen && view_seen) [[unlikely]] return status::kInvalidParameter;   // (a table points into one heap)
      param.sampler_table = sampler_seen;
      param.table_size = end == kUnboundedDescriptors ? kUnboundedDescriptors : static_cast<uint32_t>(end);
      dwords += 1;
    } else if (param.type == RootParameterType::Constants) {
      param.shader_register = body.le32();
      param.space = body.le32();
      param.constant_count = body.le32();
      if (!body.ok() || param.constant_count == 0 || param.constant_count > kMaxRootDwords) [[unlikely]] return status::kInvalidParameter;
      dwords += param.constant_count;
    } else {
      param.shader_register = body.le32();
      param.space = body.le32();
      if (v11) body.le32();   // (flags)
      if (!body.ok()) [[unlikely]] return status::kInvalidParameter;
      dwords += 2;
    }
    if (dwords > kMaxRootDwords) [[unlikely]] return status::kInvalidParameter;
  }
  out->dwords = dwords;
  for (uint32_t i = 0; i < sampler_count; ++i) {
    ByteReader at;
    if (!reader_at(blob, uint64_t{samplers_offset} + uint64_t{i} * sampler_stride, &at)) [[unlikely]] return status::kInvalidParameter;
    const uint32_t filter = at.le32(), address_u = at.le32(), address_v = at.le32();
    at.le32();   // (address w)
    const float bias = word_float(at.le32());
    const uint32_t anisotropy = at.le32();
    const uint32_t comparison = at.le32();   // (D3D12_COMPARISON_FUNC: 1 never .. 8 always, 0 none)
    const uint32_t border = at.le32();   // (D3D12_STATIC_BORDER_COLOR: transparent black, opaque black, opaque white; 1.2 also opaque black and white of integers)
    const float min_lod = word_float(at.le32()), max_lod = word_float(at.le32());
    const uint32_t reg = at.le32(), space = at.le32(), visibility = at.le32();
    const uint32_t sampler_flags = version == 3 ? at.le32() : 0;   // (D3D12_SAMPLER_FLAGS: 1 integer border colour, 2 coordinates in texels)
    if (!at.ok() || address_u < 1 || address_u > 5 || address_v < 1 || address_v > 5 || visibility > 5 || comparison > 8 || border > 4) [[unlikely]] return status::kInvalidParameter;
    // (the flags: an integer border colour goes with its flag - D3D12_SAMPLER_FLAG_UINT_BORDER_COLOR - and the flag with it, as the serializer has them; coordinates in texels -
    // D3D12_SAMPLER_FLAG_NON_NORMALIZED_COORDINATES - need a device with kFeature2UnnormalizedCoordinates when a draw uses the sampler)
    if ((sampler_flags & ~3u) || ((border >= 3) != ((sampler_flags & 1u) != 0))) [[unlikely]] return status::kInvalidParameter;
    StaticSampler& s = out->samplers[i];
    if (!d3d12_filter(filter, &s.sampler)) [[unlikely]] return status::kInvalidParameter;
    const bool anisotropic = (filter & 0x40u) != 0;
    if (anisotropic && (anisotropy < 1 || anisotropy > graphics::kMaxAnisotropy)) [[unlikely]] return status::kInvalidParameter;   // (D3D12_MAX_MAXANISOTROPY)
    if (sampler_flags & 2u) {
      // (a non-normalized sampler: min and mag filter alike, point mip filter, no anisotropy or comparison, clamp or border addressing, levels of detail 0 - the rules of Direct3D 12)
      const uint32_t reduction = (filter >> 7) & 3u;
      if (s.sampler.separate_mag || s.sampler.mip_filter != graphics::MipFilter::Nearest || anisotropic || reduction == 1 || (address_u != 3 && address_u != 4) || (address_v != 3 && address_v != 4) ||
          min_lod != 0.0f || max_lod != 0.0f) [[unlikely]]
        return status::kInvalidParameter;
      s.sampler.unnormalized = true;
    }
    s.sampler.address_u = address_of(address_u);
    s.sampler.address_v = address_of(address_v);
    s.sampler.border = border == 1 || border == 3 ? graphics::BorderColor::OpaqueBlack : border == 2 || border == 4 ? graphics::BorderColor::OpaqueWhite : graphics::BorderColor::TransparentBlack;
    if (border == 3 || border == 4) {
      // (the integer colours: an integer texture's channels are the bits of its integers - 0 and 1, not the floats)
      s.sampler.custom_border = true;
      const uint32_t value = border == 4 ? 1u : 0u;
      s.sampler.border_rgba[0] = s.sampler.border_rgba[1] = s.sampler.border_rgba[2] = __builtin_bit_cast(float, value);
      s.sampler.border_rgba[3] = __builtin_bit_cast(float, 1u);
    }
    if (anisotropic) s.sampler.max_anisotropy = static_cast<uint8_t>(anisotropy);   // (the anisotropic filters: plain, comparing, minimum and maximum)
    s.sampler.lod_bias = bias == bias && bias > -100.0f && bias < 100.0f ? bias : 0.0f;
    s.sampler.min_lod = min_lod == min_lod && min_lod > -100.0f && min_lod < 1000.0f ? min_lod : 0.0f;
    s.sampler.max_lod = max_lod == max_lod && max_lod > -100.0f && max_lod < 1000.0f ? max_lod : 1000.0f;
    // (a comparison filter - the reduction bits 7-8 are 1 - compares by the function; the others do not compare: a SampleCmp with one gets nothing to pass)
    if (((filter >> 7) & 3) == 1 && comparison >= 1) s.sampler.compare = static_cast<graphics::CompareOp>(comparison - 1);
    s.shader_register = reg;
    s.space = space;
    s.visibility = visibility;
  }
  return status::kSuccess;
}

}  // namespace

NtStatus parse_root_signature(ConstByteView blob, RootSignatureDesc* out) {
  if (blob.size() < 24 || blob.size() > kMaxRootSignatureBytes) [[unlikely]] return status::kInvalidParameter;
  *out = RootSignatureDesc();
  ByteReader in(blob);
  if (in.le32() == fourcc('D', 'X', 'B', 'C')) [[unlikely]] {
    // A DXBC container: 16 bytes of hash, a version, the size, the chunk count and offsets; the RTS0 chunk is the root signature.
    in.skip(16);
    in.le32();
    in.le32();
    const uint32_t chunks = in.le32();
    if (!in.ok() || chunks > 32) [[unlikely]] return status::kInvalidParameter;
    for (uint32_t c = 0; c < chunks; ++c) {
      const uint32_t offset = in.le32();
      ByteReader chunk;
      if (!in.ok() || !reader_at(blob, offset, &chunk)) [[unlikely]] return status::kInvalidParameter;
      const uint32_t tag = chunk.le32(), size = chunk.le32();
      if (!chunk.ok()) [[unlikely]] return status::kInvalidParameter;
      if (tag != fourcc('R', 'T', 'S', '0')) continue;
      ConstByteView body;
      if (uint64_t{offset} + 8 > blob.size() || !blob.try_subview(uint64_t{offset} + 8, size, &body)) [[unlikely]] return status::kInvalidParameter;
      return parse_blob(body, out);
    }
    return status::kInvalidParameter;
  }
  return parse_blob(blob, out);
}

}  // namespace dxgk
