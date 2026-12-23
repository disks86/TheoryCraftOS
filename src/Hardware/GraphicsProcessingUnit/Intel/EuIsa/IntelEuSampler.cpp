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

#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSampler.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuMessageCode.hpp"

namespace hardware::intel_eu {

namespace {

namespace e = enums;

// Message types per generation range (Opcodes companion, "Sampler message types" of both eras).
bool gen5_type(uint8_t t) {
  return t <= e::kGfx5SamplerMessageSampleLd || t == e::kGfx5SamplerMessageLod || t == e::kGfx5SamplerMessageSampleResinfo;
}
bool gen7_type(uint8_t t) {
  return t == e::kGfx7SamplerMessageSampleGather4 || t == e::kGfx7SamplerMessageSampleGather4C || t == e::kGfx7SamplerMessageSampleGather4Po ||
         t == e::kGfx7SamplerMessageSampleGather4PoC || t == e::kGfx7SamplerMessageSampleLdMcs || t == e::kGfx7SamplerMessageSampleLd2dms ||
         t == e::kGfx7SamplerMessageSampleLd2dss;
}
bool gen9_type(uint8_t t) {
  return t == e::kSamplerMessageSampleLz || t == e::kSamplerMessageSampleCLz || t == e::kSamplerMessageSampleLdLz ||
         t == e::kSamplerMessageSampleLd2dmsW;
}
bool xe2_type(uint8_t t) {
  switch (t) {
    case e::kXe2SamplerMessageSampleGather4L: case e::kXe2SamplerMessageSampleGather4B: case e::kXe2SamplerMessageSampleGather4I:
    case e::kXe2SamplerMessageSampleCompareMlod: case e::kXe2SamplerMessageSampleGather4IC: case e::kXe2SamplerMessageSampleGather4LC:
    case e::kXe2SamplerMessageSamplePo: case e::kXe2SamplerMessageSamplePoBias: case e::kXe2SamplerMessageSamplePoLod:
    case e::kXe2SamplerMessageSamplePoCompare: case e::kXe2SamplerMessageSamplePoDerivs: case e::kXe2SamplerMessageSamplePoLodCompare:
    case e::kXe2SamplerMessageSampleGather4Po: case e::kXe2SamplerMessageSampleGather4PoL: case e::kXe2SamplerMessageSampleGather4PoB:
    case e::kXe2SamplerMessageSampleGather4PoI: case e::kXe2SamplerMessageSampleGather4PoC: case e::kXe2SamplerMessageSamplePoDC:
    case e::kXe2SamplerMessageSampleGather4PoIC: case e::kXe2SamplerMessageSampleGather4PoLC: case e::kXe2SamplerMessageSamplePoLz:
    case e::kXe2SamplerMessageSamplePoCLz:
      return true;
    default:
      return false;
  }
}

bool signed4(int8_t v) { return v >= -8 && v <= 7; }
uint32_t nibble(int8_t v) { return static_cast<uint32_t>(static_cast<uint8_t>(v)) & 0xFu; }
int8_t from_nibble(uint64_t v) {
  const int32_t n = static_cast<int32_t>(v & 0xFu);
  return static_cast<int8_t>(n >= 8 ? n - 16 : n);
}

// Whether a payload row applies to the request (the "Used" column).
bool row_applies(Generation g, SamplerUse use, const SamplerPayloadRequest& r) {
  const bool xe2 = g >= Generation::Xe2;
  switch (use) {
    case SamplerUse::All: return true;
    case SamplerUse::BeforeXe2: return !xe2;
    case SamplerUse::Xe2AndLater: return xe2;
    case SamplerUse::Xe2CubeArray: return xe2 && r.cube_array;
    case SamplerUse::Xe2NotCubeArray: return xe2 && !r.cube_array;
    case SamplerUse::BeforeXe2OrNotCubeArray: return !xe2 || !r.cube_array;
    case SamplerUse::BeforeGen125: return g < Generation::Gen12_5;
    case SamplerUse::Gen125AndLater: return g >= Generation::Gen12_5;
    case SamplerUse::BeforeXe2OrNot2DArray: return !xe2 || !r.array_2d;
    case SamplerUse::Xe2_2DArray: return xe2 && r.array_2d;
  }
  return false;
}

struct SlotWriter {
  SamplerPayload& p;
  bool ok = true;
  void put(SamplerParam param) {
    if (p.count >= kSamplerMaxSlots) [[unlikely]] {
      ok = false;
      return;
    }
    p.slots[p.count++] = SamplerSlot{param, false};
  }
  void pad() {
    if (p.count >= kSamplerMaxSlots) [[unlikely]] {
      ok = false;
      return;
    }
    p.slots[p.count++] = SamplerSlot{SamplerParam::U, true};
  }
  // Pads (or fills with the coordinates) up to `slots` slots.
  void pad_to(uint32_t slots) {
    while (ok && p.count < slots) pad();
  }
};

constexpr SamplerParam kCoords[3] = {SamplerParam::U, SamplerParam::V, SamplerParam::R};
constexpr SamplerParam kDx[3] = {SamplerParam::Dudx, SamplerParam::Dvdx, SamplerParam::Drdx};
constexpr SamplerParam kDy[3] = {SamplerParam::Dudy, SamplerParam::Dvdy, SamplerParam::Drdy};

// Gen4 (11.11.2 "Payloads before Gen9"): coordinates, padded to three when a LOD, bias or reference follows and for a SIMD8 plain
// sample; sample_d gradients dudx, dvdx (at least two slots), then dudy, dvdy; then LOD or bias; then the reference, an empty slot
// before it for a SIMD8 compare without bias.
bool gen4_layout(const SamplerPayloadRequest& r, uint32_t coords, SlotWriter& w) {
  const uint8_t t = r.type;
  const bool simd8 = r.simd == SamplerSimd::Simd8;
  if (t == e::kGfx5SamplerMessageSampleResinfo) {
    w.put(SamplerParam::Lod);
    return true;
  }
  const bool lod = t == e::kGfx5SamplerMessageSampleLod || t == e::kGfx5SamplerMessageSampleLodCompare || t == e::kGfx5SamplerMessageSampleLd;
  const bool bias = t == e::kGfx5SamplerMessageSampleBias || t == e::kGfx5SamplerMessageSampleBiasCompare;
  const bool ref = t == e::kGfx5SamplerMessageSampleCompare || t == e::kGfx5SamplerMessageSampleBiasCompare ||
                   t == e::kGfx5SamplerMessageSampleLodCompare;
  const bool derivs = t == e::kGfx5SamplerMessageSampleDerivs;
  if (!(t == e::kGfx5SamplerMessageSample || lod || bias || ref || derivs)) [[unlikely]]
    return false;
  for (uint32_t i = 0; i < coords; ++i) w.put(kCoords[i]);
  if (lod || bias || ref || (simd8 && t == e::kGfx5SamplerMessageSample)) w.pad_to(3);
  if (derivs) {
    const uint32_t n = coords < 2 ? 2 : coords;
    for (uint32_t i = 0; i < n; ++i) i < coords ? w.put(kDx[i]) : w.pad();
    for (uint32_t i = 0; i < n; ++i) i < coords ? w.put(kDy[i]) : w.pad();
  }
  if (lod) w.put(SamplerParam::Lod);
  if (bias) w.put(SamplerParam::Bias);
  // A SIMD8 compare is the bias-compare message with an empty bias slot.
  if (ref && simd8 && t == e::kGfx5SamplerMessageSampleCompare) w.pad();
  if (ref) w.put(SamplerParam::Ref);
  return true;
}

// Gen5 and Gen6: coordinates u, v, r and a fixed fourth slot; the reference in slot 4; then LOD or bias; sample_d gradients interleaved per
// coordinate after the coordinates; ld with the LOD in slot 3 and, multisampled, the sample index after it; resinfo the LOD alone.
bool gen5_layout(const SamplerPayloadRequest& r, uint32_t coords, SlotWriter& w) {
  const uint8_t t = r.type;
  switch (t) {
    case e::kGfx5SamplerMessageSampleResinfo:
      w.put(SamplerParam::Lod);
      return true;
    case e::kGfx6SamplerMessageSampleSampleinfo:
      return true;
    case e::kGfx5SamplerMessageSampleLd:
      for (uint32_t i = 0; i < coords; ++i) w.put(kCoords[i]);
      w.pad_to(3);
      w.put(SamplerParam::Lod);
      if (r.multisample) w.put(SamplerParam::Si);
      return true;
    default:
      break;
  }
  if (r.multisample) [[unlikely]]
    return false;
  const bool lod = t == e::kGfx5SamplerMessageSampleLod || t == e::kGfx5SamplerMessageSampleLodCompare;
  const bool bias = t == e::kGfx5SamplerMessageSampleBias || t == e::kGfx5SamplerMessageSampleBiasCompare;
  const bool ref = t == e::kGfx5SamplerMessageSampleCompare || t == e::kGfx5SamplerMessageSampleBiasCompare ||
                   t == e::kGfx5SamplerMessageSampleLodCompare;
  const bool derivs = t == e::kGfx5SamplerMessageSampleDerivs;
  if (!(t == e::kGfx5SamplerMessageSample || lod || bias || ref || derivs)) [[unlikely]]
    return false;
  for (uint32_t i = 0; i < coords; ++i) w.put(kCoords[i]);
  if (lod || bias || ref || derivs) w.pad_to(4);
  if (ref) w.put(SamplerParam::Ref);
  if (lod) w.put(SamplerParam::Lod);
  if (bias) w.put(SamplerParam::Bias);
  if (derivs) {
    for (uint32_t i = 0; i < coords; ++i) {
      w.put(kDx[i]);
      w.put(kDy[i]);
    }
  }
  return true;
}

}  // namespace

uint32_t sampler_simd_channels(SamplerSimd simd) {
  switch (simd) {
    case SamplerSimd::Simd4x2: return 8;
    case SamplerSimd::Simd8: return 8;
    case SamplerSimd::Simd16: return 16;
    case SamplerSimd::Simd32: return 32;
  }
  return 8;
}

Optional<uint8_t> sampler_simd_mode(Generation g, SamplerSimd simd, bool half_payload) {
  if (g <= Generation::G45) [[unlikely]]
    return {};
  if (half_payload && g < Generation::Gen11) [[unlikely]]
    return {};
  if (g >= Generation::Xe2) {
    if (simd == SamplerSimd::Simd16) return static_cast<uint8_t>(half_payload ? e::kXe2SamplerSimdModeSimd16h : e::kXe2SamplerSimdModeSimd16);
    if (simd == SamplerSimd::Simd32) return static_cast<uint8_t>(half_payload ? e::kXe2SamplerSimdModeSimd32h : e::kXe2SamplerSimdModeSimd32);
    return {};
  }
  switch (simd) {
    case SamplerSimd::Simd4x2:
      if (g > Generation::Gen9 || half_payload) [[unlikely]]
        return {};
      return static_cast<uint8_t>(e::kElkSamplerSimdModeSimd4x2);
    case SamplerSimd::Simd8:
      return static_cast<uint8_t>(half_payload ? e::kGfx11SamplerSimdModeSimd8h : e::kSamplerSimdModeSimd8);
    case SamplerSimd::Simd16:
      return static_cast<uint8_t>(half_payload ? e::kGfx11SamplerSimdModeSimd16h : e::kSamplerSimdModeSimd16);
    case SamplerSimd::Simd32:
      return {};
  }
  return {};
}

bool sampler_message_exists(Generation g, uint8_t type) {
  if (gen5_type(type)) return true;
  if (type == e::kGfx6SamplerMessageSampleSampleinfo) return g >= Generation::Gen6;
  if (gen7_type(type)) return g >= Generation::Gen7;
  if (type == e::kHswSamplerMessageSampleDerivCompare) return g >= Generation::Gen7_5;
  if (gen9_type(type)) return g >= Generation::Gen9;
  if (type == e::kXe3SamplerMessageSamplePoBiasCompare) return g >= Generation::Xe3;
  if (xe2_type(type)) return g >= Generation::Xe2;
  return false;
}

Optional<uint8_t> gen4_sampler_message_type(uint8_t type, SamplerSimd simd) {
  switch (simd) {
    case SamplerSimd::Simd8:
      switch (type) {
        case e::kGfx5SamplerMessageSample: return static_cast<uint8_t>(e::kElkSamplerMessageSimd8Sample);
        case e::kGfx5SamplerMessageSampleDerivs: return static_cast<uint8_t>(e::kElkSamplerMessageSimd8SampleGradients);
        // A SIMD8 compare is the bias-compare message with a zero bias (11.11.2, Gen4 payload).
        case e::kGfx5SamplerMessageSampleCompare:
        case e::kGfx5SamplerMessageSampleBiasCompare: return static_cast<uint8_t>(e::kElkSamplerMessageSimd8SampleBiasCompare);
        case e::kGfx5SamplerMessageSampleLodCompare: return static_cast<uint8_t>(e::kElkSamplerMessageSimd8SampleLodCompare);
        case e::kGfx5SamplerMessageSampleLd: return static_cast<uint8_t>(e::kElkSamplerMessageSimd8Ld);
        default: return {};
      }
    case SamplerSimd::Simd16:
      switch (type) {
        case e::kGfx5SamplerMessageSample: return static_cast<uint8_t>(e::kElkSamplerMessageSimd16Sample);
        case e::kGfx5SamplerMessageSampleBias: return static_cast<uint8_t>(e::kElkSamplerMessageSimd16SampleBias);
        case e::kGfx5SamplerMessageSampleLod: return static_cast<uint8_t>(e::kElkSamplerMessageSimd16SampleLod);
        case e::kGfx5SamplerMessageSampleCompare: return static_cast<uint8_t>(e::kElkSamplerMessageSimd16SampleCompare);
        case e::kGfx5SamplerMessageSampleResinfo: return static_cast<uint8_t>(e::kElkSamplerMessageSimd16Resinfo);
        case e::kGfx5SamplerMessageSampleLd: return static_cast<uint8_t>(e::kElkSamplerMessageSimd16Ld);
        default: return {};
      }
    case SamplerSimd::Simd4x2:
      switch (type) {
        case e::kGfx5SamplerMessageSampleLod: return static_cast<uint8_t>(e::kElkSamplerMessageSimd4x2SampleLod);
        case e::kGfx5SamplerMessageSampleDerivs: return static_cast<uint8_t>(e::kElkSamplerMessageSimd4x2SampleGradients);
        case e::kGfx5SamplerMessageSampleCompare: return static_cast<uint8_t>(e::kElkSamplerMessageSimd4x2SampleCompare);
        case e::kGfx5SamplerMessageSampleLodCompare: return static_cast<uint8_t>(e::kElkSamplerMessageSimd4x2SampleLodCompare);
        case e::kGfx5SamplerMessageSampleResinfo: return static_cast<uint8_t>(e::kElkSamplerMessageSimd4x2Resinfo);
        case e::kGfx5SamplerMessageSampleLd: return static_cast<uint8_t>(e::kElkSamplerMessageSimd4x2Ld);
        default: return {};
      }
    case SamplerSimd::Simd32:
      return {};
  }
  return {};
}

Optional<Descriptor> sampler_descriptor(Generation g, const SamplerMessage& m) {
  if (m.sampler_index > 15) [[unlikely]]
    return {};
  Descriptor d;
  d.mlen = m.mlen;
  d.rlen = m.rlen;
  uint32_t fc = m.binding_table_index | (uint32_t(m.sampler_index) << 8);
  if (g <= Generation::G45) {
    // Gen4 always sends a header (the implied move of r0); the descriptor has no bit for it.
    if (!m.header || m.half_payload || m.half_return) [[unlikely]]
      return {};
    const Optional<uint8_t> t = gen4_sampler_message_type(m.type, m.simd);
    if (!t.has_value()) [[unlikely]]
      return {};
    if (g == Generation::Gen4) {
      const uint8_t rf = m.gen4_return_format;
      if (rf != e::kElkSamplerReturnFormatFloat32 && rf != e::kElkSamplerReturnFormatUint32 && rf != e::kElkSamplerReturnFormatSint32)
          [[unlikely]]
        return {};
      fc |= (uint32_t(rf) << 12) | (uint32_t(t.value()) << 14);
    } else {
      if (m.gen4_return_format != 0) [[unlikely]]
        return {};
      fc |= uint32_t(t.value()) << 12;
    }
    d.function_control = fc;
    return d;
  }
  if (m.gen4_return_format != 0 || !sampler_message_exists(g, m.type) || (m.half_return && g < Generation::Gen8)) [[unlikely]]
    return {};
  const Optional<uint8_t> mode = sampler_simd_mode(g, m.simd, m.half_payload);
  if (!mode.has_value()) [[unlikely]]
    return {};
  d.header_present = m.header;
  if (g <= Generation::Gen6) {
    fc |= (uint32_t(m.type) << 12) | (uint32_t(mode.value() & 3u) << 16);
  } else {
    fc |= (uint32_t(m.type & 0x1Fu) << 12) | (uint32_t(mode.value() & 3u) << 17);
  }
  d.function_control = fc;
  // Bit 29: SIMD mode bit 2; bit 30: 16-bit return format; bit 31 (Xe2 and later): message type bit 5.
  d.high_bits = static_cast<uint8_t>(((mode.value() >> 2) & 1u) | (m.half_return ? 2u : 0u) | (((m.type >> 5) & 1u) << 2));
  return d;
}

SamplerDescriptorFields parse_sampler_descriptor(Generation g, uint32_t desc) {
  SamplerDescriptorFields f;
  const Descriptor d = parse_descriptor(g, desc);
  f.mlen = d.mlen;
  f.rlen = d.rlen;
  f.header = d.header_present || g <= Generation::G45;
  f.binding_table_index = static_cast<uint8_t>(desc & 0xFFu);
  f.sampler_index = static_cast<uint8_t>((desc >> 8) & 0xFu);
  if (g == Generation::Gen4) {
    f.return_format = static_cast<uint8_t>((desc >> 12) & 3u);
    f.type_field = static_cast<uint8_t>((desc >> 14) & 3u);
    return f;
  }
  if (g == Generation::G45) {
    f.type_field = static_cast<uint8_t>((desc >> 12) & 0xFu);
    return f;
  }
  if (g <= Generation::Gen6) {
    f.type_field = static_cast<uint8_t>((desc >> 12) & 0xFu);
    f.simd_field = static_cast<uint8_t>((desc >> 16) & 3u);
    return f;
  }
  f.type_field = static_cast<uint8_t>((desc >> 12) & 0x1Fu);
  f.simd_field = static_cast<uint8_t>((desc >> 17) & 3u);
  if (g >= Generation::Gen9) f.simd_field |= static_cast<uint8_t>(((desc >> 29) & 1u) << 2);
  if (g >= Generation::Gen8) f.return_format = static_cast<uint8_t>((desc >> 30) & 1u);
  if (g >= Generation::Xe2) f.type_field |= static_cast<uint8_t>(((desc >> 31) & 1u) << 5);
  return f;
}

Optional<uint32_t> sampler_header_dw2(const SamplerHeaderControl& c) {
  if (!signed4(c.offset_u) || !signed4(c.offset_v) || !signed4(c.offset_r) || c.write_disable > 0xFu || c.write_disable == 0xFu ||
      c.gather_component > 3) [[unlikely]]
    return {};
  // Bits 3:0 R offset, 7:4 V offset, 11:8 U offset, 15:12 channel write disables, 17:16 gather4 component, 23 pixel null mask.
  return nibble(c.offset_r) | (nibble(c.offset_v) << 4) | (nibble(c.offset_u) << 8) | (uint32_t(c.write_disable) << 12) |
         (uint32_t(c.gather_component) << 16) | (c.pixel_null_mask ? 1u << 23 : 0u);
}

SamplerStateOffset sampler_state_offset(uint32_t sampler_index) {
  SamplerStateOffset o;
  o.descriptor_index = static_cast<uint8_t>(sampler_index & 0xFu);
  // 16 sampler states of 16 bytes per group of 16 indices.
  o.pointer_add = (sampler_index / 16u) * 16u * 16u;
  return o;
}

Optional<InstructionSequence> sampler_header_code(const DeviceTraits& device, const SamplerHeaderRequest& r) {
  const Generation g = device.generation;
  const Optional<uint32_t> dw2 = sampler_header_dw2(r.control);
  const bool bindless = r.bindless_sampler_offset != 0;
  if (!dw2.has_value() || r.sampler_index > 0xFFFFu || (bindless && ((r.bindless_sampler_offset & 31u) != 0 || r.sampler_index != 0)) ||
      (r.from_zeros && g < Generation::Gen11)) [[unlikely]]
    return {};
  const Operand r0_3 = grf(0, r0::kSamplerStateDword * 4, Type::UD, kScalarRegion);
  InstructionSequence s;
  bool ok = s.push(r.from_zeros ? zero_header(device, r.header) : copy_r0_header(device, r.header));
  ok = ok && s.push(set_header_dword(device, r.header, 2, dw2.value()));
  const SamplerStateOffset off = sampler_state_offset(r.sampler_index);
  if (bindless) {
    ok = ok && s.push(set_header_dword(device, r.header, r0::kSamplerStateDword, r.bindless_sampler_offset));
  } else if (off.pointer_add != 0) {
    if (g >= Generation::Gen11) {
      // From Gen11 the low 5 bits of r0.3 hold other data: mask them before the arithmetic.
      ok = ok && s.push(header_scalar_op(device, Mnemonic::And, r.header, r0::kSamplerStateDword, r0_3,
                                         immediate(Type::UD, r0::kSamplerStatePointerMask)));
      ok = ok && s.push(header_scalar_op(device, Mnemonic::Add, r.header, r0::kSamplerStateDword,
                                         header_dword_source(r.header, r0::kSamplerStateDword), immediate(Type::UD, off.pointer_add)));
    } else {
      ok = ok && s.push(header_scalar_op(device, Mnemonic::Add, r.header, r0::kSamplerStateDword, r0_3,
                                         immediate(Type::UD, off.pointer_add)));
    }
  } else if (r.from_zeros) {
    ok = ok && s.push(header_scalar_op(device, Mnemonic::Mov, r.header, r0::kSamplerStateDword, r0_3, null_operand()));
  }
  if (!ok) [[unlikely]]
    return {};
  return s;
}

Optional<InstructionSequence> sampler_dynamic_state_pointer_code(const DeviceTraits& device, const Operand& header, const Operand& index,
                                                                const Operand& temp) {
  if (!is_grf_scalar(index) || !is_grf_scalar(temp)) [[unlikely]]
    return {};
  const Operand t = scalar_source(temp);
  InstructionSequence s;
  bool ok = s.push(scalar_op(device, Mnemonic::And, temp, scalar_source(index), immediate(Type::UD, 0xF0u)));
  ok = ok && s.push(scalar_op(device, Mnemonic::Shl, temp, t, immediate(Type::UD, 4u)));
  ok = ok && s.push(header_scalar_op(device, Mnemonic::Add, header, r0::kSamplerStateDword,
                                     grf(0, r0::kSamplerStateDword * 4, Type::UD, kScalarRegion), t));
  if (!ok) [[unlikely]]
    return {};
  return s;
}

Optional<InstructionSequence> sampler_dynamic_descriptor_code(const DeviceTraits& device, uint32_t static_desc, const Operand& surface,
                                                             const Operand& sampler, const Operand& temp) {
  // The register descriptor exists from Gen7; the indices replace bits 11:0, which the static part must leave 0.
  if (device.generation < Generation::Gen7 || (static_desc & 0xFFFu) != 0 || !is_grf_scalar(surface) || !is_grf_scalar(sampler) ||
      !is_grf_scalar(temp)) [[unlikely]]
    return {};
  const Operand t = scalar_source(temp);
  InstructionSequence s;
  bool ok = s.push(scalar_op(device, Mnemonic::Shl, temp, scalar_source(sampler), immediate(Type::UD, 8u)));
  ok = ok && s.push(scalar_op(device, Mnemonic::Or, temp, t, scalar_source(surface)));
  ok = ok && s.push(scalar_op(device, Mnemonic::And, temp, t, immediate(Type::UD, 0xFFFu)));
  ok = ok && s.push(scalar_op(device, Mnemonic::Or, a0_descriptor_destination(), t, immediate(Type::UD, static_desc)));
  if (!ok) [[unlikely]]
    return {};
  return s;
}

Optional<uint32_t> sampler_bindless_ex_desc(Generation g, uint32_t offset) {
  if (g < Generation::Gen9 || (offset & 63u) != 0 || offset >= (1u << 26)) [[unlikely]]
    return {};
  return (offset >> 6) << 12;
}

Optional<uint32_t> sampler_bindless_exbso_value(Generation g, uint32_t offset) {
  if (g < Generation::Gen12_5 || (offset & 63u) != 0) [[unlikely]]
    return {};
  return offset;
}

uint32_t sampler_vector_registers(Generation g, SamplerSimd simd, uint32_t bytes_per_channel) {
  const uint32_t bytes = sampler_simd_channels(simd) * bytes_per_channel;
  const uint32_t reg = grf_bytes(g);
  const uint32_t n = (bytes + reg - 1) / reg;
  return n ? n : 1;
}

Optional<SamplerPayload> sampler_payload(Generation g, const SamplerPayloadRequest& r) {
  // The vec4 (4x2) layout is not in the document; other widths must exist on the generation (Gen4 and G45 have no SIMD mode field: their
  // message table decides below).
  if (r.simd == SamplerSimd::Simd4x2 || (g > Generation::G45 && !sampler_simd_mode(g, r.simd, r.half_payload).has_value())) [[unlikely]]
    return {};
  if (!sampler_message_exists(g, r.type)) [[unlikely]]
    return {};
  SamplerPayload p;
  p.registers_per_slot = static_cast<uint8_t>(sampler_vector_registers(g, r.simd, r.half_payload ? 2u : 4u));
  SlotWriter w{p};
  if (g <= Generation::Gen6) {
    // Gen4 to Gen6: `parameters` is the coordinate count; Gen4 always sends a header.
    if (r.parameters < 1 || r.parameters > 3 || (g <= Generation::G45 && !r.header) ||
        (r.type == e::kGfx6SamplerMessageSampleSampleinfo && !r.header)) [[unlikely]]
      return {};
    if (g <= Generation::G45 && (r.multisample || !gen4_sampler_message_type(r.type, r.simd).has_value())) [[unlikely]]
      return {};
    const bool laid = g <= Generation::G45 ? gen4_layout(r, r.parameters, w) : gen5_layout(r, r.parameters, w);
    if (!laid || !w.ok) [[unlikely]]
      return {};
  } else if (g <= Generation::Gen8 && r.type == e::kGfx5SamplerMessageSampleLd) {
    // Gen7 and Gen8 ld: u, lod, v, r (the LOD second, unlike Gen9).
    if (r.parameters < 2 || r.parameters > 4 || r.multisample) [[unlikely]]
      return {};
    const SamplerParam order[4] = {SamplerParam::U, SamplerParam::Lod, SamplerParam::V, SamplerParam::R};
    for (uint32_t i = 0; i < r.parameters; ++i) w.put(order[i]);
  } else {
    if (r.multisample) [[unlikely]]
      return {};
    const SamplerPayloadRow* row = nullptr;
    for (const SamplerPayloadRow& candidate : kSamplerPayloadRows) {
      if (candidate.type == r.type && row_applies(g, candidate.use, r)) {
        row = &candidate;
        break;
      }
    }
    if (row == nullptr) [[unlikely]]
      return {};
    // The first optional parameter: everything before it is required.
    uint32_t required = row->count;
    for (uint32_t i = 0; i < row->count; ++i) {
      if ((row->optional_mask >> i) & 1u) {
        required = i;
        break;
      }
    }
    const uint32_t sent = r.parameters == 0 ? row->count : r.parameters;
    if (sent < required || sent > row->count || (sent == 0 && !r.header)) [[unlikely]]
      return {};
    for (uint32_t i = 0; i < sent; ++i) w.put(row->params[i]);
  }
  if (!w.ok) [[unlikely]]
    return {};
  const uint32_t mlen = (r.header ? 1u : 0u) + uint32_t(p.count) * p.registers_per_slot;
  if (mlen == 0 || mlen > 0xFFu) [[unlikely]]
    return {};
  p.mlen = static_cast<uint8_t>(mlen);
  return p;
}

Optional<uint8_t> sampler_response_length(Generation g, SamplerSimd simd, bool half_return, uint8_t write_disable, bool residency) {
  if (write_disable > 0xFu) [[unlikely]]
    return {};
  const uint32_t channels = 4u - static_cast<uint32_t>(__builtin_popcount(write_disable));
  if (channels == 0) [[unlikely]]
    return {};
  uint32_t rlen = simd == SamplerSimd::Simd4x2 ? 1u : channels * sampler_vector_registers(g, simd, half_return ? 2u : 4u);
  rlen += residency ? 1u : 0u;
  const uint32_t limit = g <= Generation::G45 ? kMaxResponseLengthGen4 : kMaxResponseLength;
  if (rlen > limit) [[unlikely]]
    return {};
  return static_cast<uint8_t>(rlen);
}

Optional<uint64_t> sampler_descriptor64(Generation g, const SamplerDescriptor64& d) {
  if (!has_sendg(g) || d.type > 63 || d.cache_control > 15 || d.surface_index > 31 || d.sampler_index > 7 || !signed4(d.offset_r) ||
      !signed4(d.offset_v) || !signed4(d.offset_u)) [[unlikely]]
    return {};
  uint64_t mask_bits;
  if (d.gather4) {
    if (d.gather_component > 3) [[unlikely]]
      return {};
    mask_bits = uint64_t(d.gather_component) << 9;
  } else {
    if (d.write_mask == 0 || d.write_mask > 15) [[unlikely]]
      return {};
    mask_bits = uint64_t(d.write_mask) << 7;
  }
  return uint64_t(d.type) | (d.lsc_surface ? 1ull << 6 : 0) | mask_bits | (d.half_payload ? 1ull << 14 : 0) |
         (d.half_return ? 1ull << 15 : 0) | (uint64_t(d.cache_control) << 16) | (d.null_page_feedback ? 1ull << 20 : 0) |
         (d.residency_feedback ? 1ull << 21 : 0) | (uint64_t(d.surface_index) << 22) | (uint64_t(d.sampler_index) << 27) |
         (uint64_t(nibble(d.offset_r)) << 30) | (uint64_t(nibble(d.offset_v)) << 34) | (uint64_t(nibble(d.offset_u)) << 38);
}

Optional<SamplerDescriptor64> parse_sampler_descriptor64(uint64_t desc, bool gather4) {
  // Bits 13:11 and everything above 41 are not sampler fields; with gather4 bits 8:7 are unused.
  if ((desc >> 42) != 0 || ((desc >> 11) & 7u) != 0 || (gather4 && ((desc >> 7) & 3u) != 0)) [[unlikely]]
    return {};
  SamplerDescriptor64 d;
  d.type = static_cast<uint8_t>(desc & 0x3Fu);
  d.lsc_surface = (desc >> 6) & 1u;
  d.gather4 = gather4;
  if (gather4) {
    d.gather_component = static_cast<uint8_t>((desc >> 9) & 3u);
  } else {
    d.write_mask = static_cast<uint8_t>((desc >> 7) & 0xFu);
    if (d.write_mask == 0) [[unlikely]]
      return {};
  }
  d.half_payload = (desc >> 14) & 1u;
  d.half_return = (desc >> 15) & 1u;
  d.cache_control = static_cast<uint8_t>((desc >> 16) & 0xFu);
  d.null_page_feedback = (desc >> 20) & 1u;
  d.residency_feedback = (desc >> 21) & 1u;
  d.surface_index = static_cast<uint8_t>((desc >> 22) & 0x1Fu);
  d.sampler_index = static_cast<uint8_t>((desc >> 27) & 7u);
  d.offset_r = from_nibble(desc >> 30);
  d.offset_v = from_nibble(desc >> 34);
  d.offset_u = from_nibble(desc >> 38);
  return d;
}

}  // namespace hardware::intel_eu
