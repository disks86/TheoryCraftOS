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

#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuPayload.hpp"

namespace hardware::intel_eu {

namespace {

constexpr uint32_t kTcsSinglePatchIcpRegisters = 4;     // r1 to r4
constexpr uint32_t kMaxInputVertices = 32;
constexpr uint32_t kMaxGsInputVertices = 6;              // triangles with adjacency
constexpr uint32_t kMaxGen7GsInputRegisters = 24;
constexpr uint32_t kTesCoordinateRegisters = 3;

// Lays blocks out one after the other from r0.
struct Cursor {
  uint32_t next = 0;
  bool overflow = false;
  PayloadBlock take(uint32_t count) {
    PayloadBlock b;
    if (count > kMaxPayloadRegisters || next > 0xFFFFu - count) [[unlikely]] {
      overflow = true;
      return b;
    }
    b.first = static_cast<uint16_t>(next);
    b.count = static_cast<uint16_t>(count);
    next += count;
    return b;
  }
  // The total, or empty when the layout cannot fit a thread's registers.
  Optional<uint16_t> total() const {
    if (overflow || next > kMaxPayloadRegisters) [[unlikely]]
      return {};
    return static_cast<uint16_t>(next);
  }
};

bool simd_ok(Generation g, uint32_t simd) {
  if (simd != 8 && simd != 16 && simd != 32) return false;
  return !(g >= Generation::Xe2 && simd == 8);
}

}  // namespace

// --- Vertex ------------------------------------------------------------------------------------------------------------------------

Optional<VertexPayload> vertex_payload(Generation g, uint32_t constant_registers, uint32_t attributes) {
  if (constant_registers > kMaxPayloadRegisters || attributes > kMaxPayloadRegisters) [[unlikely]]
    return {};
  VertexPayload p;
  Cursor c;
  p.header = c.take(1);
  if (g >= Generation::Gen8) {
    p.urb_handles = c.take(1);
    p.constants = c.take(constant_registers);
  } else {
    // Gen4 and Gen5: an empty push hangs the GPU, so one register of zeros is pushed.
    const bool at_least_one = g <= Generation::Gen5;
    p.constants = c.take(constant_registers == 0 && at_least_one ? 1u : constant_registers);
  }
  if (!p.constants.present()) p.constants.first = static_cast<uint16_t>(c.next);
  p.attributes = c.take(attributes);
  if (!p.attributes.present()) p.attributes.first = static_cast<uint16_t>(c.next);
  const Optional<uint16_t> total = c.total();
  if (!total.has_value()) [[unlikely]]
    return {};
  p.total = total.value();
  return p;
}

Optional<uint32_t> vertex_attribute_register(Generation g, const VertexPayload& p, ArrayView<const uint8_t> element_components, uint32_t element,
                                             uint32_t component) {
  if (g < Generation::Gen8 || element >= element_components.size()) [[unlikely]]
    return {};
  uint32_t before = 0, all = 0;
  for (uint64_t i = 0; i < element_components.size(); ++i) {
    const uint32_t n = element_components[i];
    if (n > 4) [[unlikely]]
      return {};
    before += i < element ? n : 0u;
    all += n;
  }
  if (all != p.attributes.count || component >= element_components[element]) [[unlikely]]
    return {};
  return p.attributes.first + before + component;
}

// --- Tessellation control --------------------------------------------------------------------------------------------------------

Optional<TcsPayload> tcs_payload(Generation g, const TcsPayloadRequest& r) {
  if (r.input_vertices == 0 || r.input_vertices > kMaxInputVertices || r.constant_registers > kMaxPayloadRegisters) [[unlikely]]
    return {};
  TcsPayload p;
  Cursor c;
  p.header = c.take(1);
  if (r.mode == TcsDispatch::SinglePatch) {
    // Gen7 to Gen12; the primitive ID is in r0 DW1, there is no separate register.
    if (g < Generation::Gen7 || g >= Generation::Gen12_5 || r.primitive_id) [[unlikely]]
      return {};
    p.icp_handles = c.take(kTcsSinglePatchIcpRegisters);
  } else if (r.mode == TcsDispatch::MultiPatch8) {
    if (g < Generation::Gen12) [[unlikely]]
      return {};
    p.patch_handles = c.take(1);
    if (r.primitive_id) p.primitive_ids = c.take(1);
    p.icp_handles = c.take(r.input_vertices);
  } else [[unlikely]] {
    return {};
  }
  p.constants = c.take(r.constant_registers);
  if (!p.constants.present()) p.constants.first = static_cast<uint16_t>(c.next);
  const Optional<uint16_t> total = c.total();
  if (!total.has_value()) [[unlikely]]
    return {};
  p.total = total.value();
  return p;
}

Optional<PayloadDword> tcs_icp_handle(const TcsPayloadRequest& r, const TcsPayload& p, uint32_t vertex, uint32_t patch) {
  if (vertex >= r.input_vertices) [[unlikely]]
    return {};
  PayloadDword d;
  if (r.mode == TcsDispatch::MultiPatch8) {
    if (patch >= 8 || vertex >= p.icp_handles.count) [[unlikely]]
      return {};
    d.reg = static_cast<uint16_t>(p.icp_handles.first + vertex);
    d.dword = static_cast<uint8_t>(patch);
    return d;
  }
  if (patch != 0 || p.icp_handles.count != kTcsSinglePatchIcpRegisters) [[unlikely]]
    return {};
  d.reg = static_cast<uint16_t>(p.icp_handles.first + vertex / 8u);
  d.dword = static_cast<uint8_t>(vertex % 8u);
  return d;
}

Optional<PayloadField> tcs_instance_field(Generation g) {
  if (g < Generation::Gen9) [[unlikely]]
    return {};
  if (g == Generation::Gen9) return PayloadField{0, 2, 17, 7};
  if (g <= Generation::Gen12) return PayloadField{0, 2, 16, 7};
  return PayloadField{0, 2, 0, 8};
}

// --- Tessellation evaluation -----------------------------------------------------------------------------------------------------

Optional<TesPayload> tes_payload(Generation g, const TesPayloadRequest& r) {
  if (g < Generation::Gen7 || r.constant_registers > kMaxPayloadRegisters || r.input_registers > kMaxPayloadRegisters ||
      r.input_slots > 2 * kMaxPayloadRegisters) [[unlikely]]
    return {};
  const bool simd8 = g >= Generation::Gen8;
  if ((simd8 && r.input_slots != 0) || (!simd8 && r.input_registers != 0)) [[unlikely]]
    return {};
  TesPayload p;
  Cursor c;
  p.header = c.take(1);
  if (simd8) {
    p.coordinates = c.take(kTesCoordinateRegisters);
    p.urb_handles = c.take(1);
  } else {
    p.urb_handles = c.take(1);
  }
  p.constants = c.take(r.constant_registers);
  if (!p.constants.present()) p.constants.first = static_cast<uint16_t>(c.next);
  p.inputs = c.take(simd8 ? r.input_registers : (r.input_slots + 1u) / 2u);
  if (!p.inputs.present()) p.inputs.first = static_cast<uint16_t>(c.next);
  const Optional<uint16_t> total = c.total();
  if (!total.has_value()) [[unlikely]]
    return {};
  p.total = total.value();
  return p;
}

// --- Geometry ----------------------------------------------------------------------------------------------------------------------

Optional<GsPayload> gs_payload(Generation g, const GsPayloadRequest& r) {
  if (g < Generation::Gen7 || r.input_vertices == 0 || r.input_vertices > kMaxGsInputVertices ||
      r.constant_registers > kMaxPayloadRegisters || r.input_registers > kMaxPayloadRegisters || r.input_slots > 2 * kMaxPayloadRegisters)
      [[unlikely]]
    return {};
  const bool simd8 = g >= Generation::Gen8;
  if (simd8 ? (r.input_slots != 0 || r.dual_object) : (r.input_registers != 0 || !r.vertex_handles)) [[unlikely]]
    return {};
  GsPayload p;
  Cursor c;
  p.header = c.take(1);
  uint32_t inputs = 0;
  if (simd8) {
    p.urb_handles = c.take(1);
    if (r.primitive_id) p.primitive_ids = c.take(1);
    if (r.vertex_handles) p.icp_handles = c.take(r.input_vertices);
    inputs = r.input_registers;
  } else {
    // Gen7 4x2: the output handles are in r0; the vertex inputs are pushed, two slots per register (one in dual-object mode).
    if (r.primitive_id) p.primitive_ids = c.take(1);
    inputs = r.dual_object ? r.input_slots : (r.input_slots + 1u) / 2u;
    if (inputs > kMaxGen7GsInputRegisters) [[unlikely]]
      return {};
  }
  p.constants = c.take(r.constant_registers);
  if (!p.constants.present()) p.constants.first = static_cast<uint16_t>(c.next);
  p.inputs = c.take(inputs);
  if (!p.inputs.present()) p.inputs.first = static_cast<uint16_t>(c.next);
  const Optional<uint16_t> total = c.total();
  if (!total.has_value()) [[unlikely]]
    return {};
  p.total = total.value();
  return p;
}

Optional<PayloadField> gs_urb_handle_field(Generation g) {
  if (g < Generation::Gen8) [[unlikely]]
    return {};
  return PayloadField{1, 0, 0, static_cast<uint8_t>(g >= Generation::Xe2 ? 24 : 16)};
}

Optional<PayloadField> gs_instance_field(Generation g) {
  if (g < Generation::Gen8) [[unlikely]]
    return {};
  return PayloadField{1, 0, 27, 5};
}

// --- Compute, task, mesh, bindless -----------------------------------------------------------------------------------------------

Optional<uint32_t> word_vector_registers(Generation g, uint32_t simd) {
  if (!simd_ok(g, simd)) [[unlikely]]
    return {};
  return (simd * 2u + grf_bytes(g) - 1u) / grf_bytes(g);
}

Optional<ComputePayload> compute_payload(Generation g, const ComputePayloadRequest& r) {
  if (g < Generation::Gen7 || r.constant_registers > kMaxPayloadRegisters) [[unlikely]]
    return {};
  const Optional<uint32_t> words = word_vector_registers(g, r.simd);
  if (!words.has_value()) [[unlikely]]
    return {};
  ComputePayload p;
  Cursor c;
  p.header = c.take(1);
  if (g < Generation::Gen12_5) {
    // The driver pushes the subgroup index and local IDs as constants; the walker has no inline data.
    if (r.local_ids || r.stack_ids) [[unlikely]]
      return {};
  } else {
    if (r.local_ids)
      for (PayloadBlock& b : p.local_id) b = c.take(words.value());
    if (r.stack_ids) p.stack_ids = c.take(words.value());
    p.inline_data = c.take(1);
  }
  p.constants = c.take(r.constant_registers);
  if (!p.constants.present()) p.constants.first = static_cast<uint16_t>(c.next);
  const Optional<uint16_t> total = c.total();
  if (!total.has_value()) [[unlikely]]
    return {};
  p.total = total.value();
  return p;
}

Optional<MeshPayload> mesh_payload(Generation g, MeshStage stage, uint8_t simd, uint32_t constant_registers) {
  const Optional<uint32_t> words = word_vector_registers(g, simd);
  if (g < Generation::Gen12_5 || !words.has_value() || static_cast<uint8_t>(stage) > 1 || constant_registers > kMaxPayloadRegisters) [[unlikely]]
    return {};
  MeshPayload p;
  Cursor c;
  p.header = c.take(1);
  p.local_index = c.take(words.value());
  p.inline_data = c.take(1);
  p.constants = c.take(constant_registers);
  if (!p.constants.present()) p.constants.first = static_cast<uint16_t>(c.next);
  const Optional<uint16_t> total = c.total();
  if (!total.has_value()) [[unlikely]]
    return {};
  p.total = total.value();
  return p;
}

Optional<BindlessPayload> bindless_payload(Generation g, uint8_t simd) {
  const Optional<uint32_t> words = word_vector_registers(g, simd);
  if (g < Generation::Gen12_5 || !words.has_value() || words.value() != 1) [[unlikely]]
    return {};
  BindlessPayload p;
  p.header = {0, 1};
  p.stack_ids = {1, 1};
  p.inline_data = {2, 1};
  p.total = 3;
  return p;
}

Optional<PayloadField> r0_field(Generation g, R0Field field, MeshStage stage) {
  if (g < Generation::Gen12_5 || static_cast<uint8_t>(stage) > 1) [[unlikely]]
    return {};
  const bool xe2 = g >= Generation::Xe2;
  switch (field) {
    case R0Field::WorkgroupIdX: return PayloadField{0, 1, 0, 32};
    case R0Field::WorkgroupIdY: return PayloadField{0, 6, 0, 32};
    case R0Field::WorkgroupIdZ: return PayloadField{0, 7, 0, 32};
    case R0Field::SubgroupId: return PayloadField{0, 2, 0, 8};
    case R0Field::ExtendedParameter0: return PayloadField{0, 3, 0, 32};
    // DW6 bits 15:0; on Xe2 and later the whole doubleword 8 (the first of r0's second 32-byte half).
    case R0Field::OutputUrbOffset: return xe2 ? PayloadField{0, 8, 0, 32} : PayloadField{0, 6, 0, 16};
    case R0Field::TaskUrbEntryOffset:
      if (stage != MeshStage::Mesh) [[unlikely]]
        return {};
      return PayloadField{0, 7, 0, 16};
    case R0Field::TaskUrbSliceId:
      if (stage != MeshStage::Mesh) [[unlikely]]
        return {};
      return PayloadField{0, 7, 16, 8};
    case R0Field::TaskUrbSliceIdValid:
      if (stage != MeshStage::Mesh) [[unlikely]]
        return {};
      return PayloadField{0, 7, 24, 1};
    // Words 13, 8 and 9: DW6 high word, DW4 low and high words.
    case R0Field::NumWorkgroupsX: return PayloadField{0, 6, 16, 16};
    case R0Field::NumWorkgroupsY: return PayloadField{0, 4, 0, 16};
    case R0Field::NumWorkgroupsZ: return PayloadField{0, 4, 16, 16};
    case R0Field::LinearWorkgroupIndex: return PayloadField{0, 1, 0, 32};
    case R0Field::BindlessShaderType: return PayloadField{0, 3, 0, 4};
  }
  return {};
}

// --- VUE header --------------------------------------------------------------------------------------------------------------------

Optional<uint32_t> vue_point_width_fixed(uint32_t bits) {
  constexpr uint32_t kMask = 0x7FFu << 8;
  const uint32_t exponent = (bits >> 23) & 0xFFu;
  if ((bits >> 31) != 0 && (bits & 0x7FFFFFFFu) != 0) [[unlikely]]   // negative (negative zero is zero)
    return {};
  if (exponent == 0xFF) [[unlikely]]                                   // infinity or NaN
    return {};
  if (exponent == 0) return 0u;                                        // zero or denormal: below 2^-126, nothing survives the mask
  // size x 2^11 = mantissa x 2^(exponent - 127 - 23 + 11), the mantissa with its implicit bit; truncated toward zero.
  const uint64_t mantissa = (bits & 0x7FFFFFu) | 0x800000u;
  const int32_t shift = int32_t(exponent) - 139;
  uint64_t fixed;
  if (shift >= 19) fixed = 0;                  // every bit below 19 is zero
  else if (shift >= 0) fixed = mantissa << shift;
  else if (shift > -32) fixed = mantissa >> -shift;
  else fixed = 0;
  return static_cast<uint32_t>(fixed) & kMask;
}

Optional<VueHeader> vue_header_gen4(Generation g, uint32_t point_size_bits, uint8_t clip_flags, bool negative_w_fixup) {
  const Optional<uint32_t> width = vue_point_width_fixed(point_size_bits);
  if (g > Generation::Gen5 || !width.has_value()) [[unlikely]]
    return {};
  // The negative-1/W bug is a Gen4 (965) one; bit 6 shares the position of clip flag 6.
  if (negative_w_fixup && g != Generation::Gen4) [[unlikely]]
    return {};
  VueHeader h;
  h.w = width.value() | clip_flags | (negative_w_fixup ? 1u << 6 : 0u);
  return h;
}

Optional<VueHeader> vue_header_gen6(Generation g, uint32_t render_target_array_index, uint32_t viewport_index, uint32_t point_size_bits) {
  if (g < Generation::Gen6) [[unlikely]]
    return {};
  VueHeader h;
  h.y = render_target_array_index;
  h.z = viewport_index;
  h.w = point_size_bits;
  return h;
}

uint32_t vue_position_slot(Generation g) { return g <= Generation::Gen5 ? 2u : 1u; }

Optional<uint32_t> vue_ndc_slot(Generation g) {
  if (g > Generation::Gen5) [[unlikely]]
    return {};
  return 1u;
}

}  // namespace hardware::intel_eu
