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

#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuFragmentPayload.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuMessageCode.hpp"

namespace hardware::intel_eu {

namespace {

namespace pt = payload_tables;

constexpr uint32_t kMaxPolygons = 8;
constexpr uint32_t kXe2ComponentsPerRegister = 5, kXe2ComponentBytes = 12;
constexpr uint32_t kVectorX = 0x10101010u;   // V(0, 1, 0, 1, 0, 1, 0, 1): element i in bits 4i+3:4i
constexpr uint32_t kVectorY = 0x11001100u;   // V(0, 0, 1, 1, 0, 0, 1, 1)
constexpr Region kRowRegion{8, 8, 1};

struct Cursor {
  uint32_t next = 0;
  bool overflow = false;
  PayloadBlock take(uint32_t count) {
    PayloadBlock b;
    b.first = static_cast<uint16_t>(next);
    if (count > kMaxPayloadRegisters || next > kMaxPayloadRegisters) [[unlikely]] {
      overflow = true;
      return b;
    }
    b.count = static_cast<uint16_t>(count);
    next += count;
    return b;
  }
  Optional<uint16_t> total() const {
    if (overflow || next > kMaxPayloadRegisters) [[unlikely]]
      return {};
    return static_cast<uint16_t>(next);
  }
};

// The setup data's three floats: byte offsets of delta 1, delta 2 and the constant term within one component.
struct SetupBytes {
  uint8_t delta1, delta2, constant;
};
SetupBytes setup_bytes(Generation g) { return g >= Generation::Xe2 ? SetupBytes{4, 8, 0} : SetupBytes{0, 4, 12}; }

Operand setup_scalar(const SetupLocation& s, uint8_t offset) { return grf(s.reg, static_cast<uint8_t>(s.byte + offset), Type::F, kScalarRegion); }

bool word_destination(const Operand& o) { return o.file == RegFile::Grf && !o.indirect && (o.type == Type::UW || o.type == Type::W); }

bool float_destination(const Operand& o) { return o.file == RegFile::Grf && !o.indirect && o.type == Type::F && o.hstride == 1; }

}  // namespace

Optional<FragmentPayload> fragment_payload(Generation g, const FragmentPayloadRequest& r) {
  const bool xe2 = g >= Generation::Xe2;
  if (g < Generation::Gen6 || !(r.simd == 16 || r.simd == 32 || (r.simd == 8 && !xe2))) [[unlikely]]
    return {};
  if ((r.barycentric_modes >> kBarycentricModes) != 0 || (r.input_coverage && g == Generation::Gen6)) [[unlikely]]
    return {};
  const bool per_polygon = r.depth_w_coefficients || r.perspective_planes || r.linear_planes;
  if ((per_polygon || r.sample_offsets) && g < Generation::Gen9) [[unlikely]]
    return {};
  if (r.polygons == 0 || r.polygons > kMaxPolygons || (r.polygons > 1 && g < Generation::Gen12)) [[unlikely]]
    return {};
  if (r.polygons > 1 && r.inputs != 0 && !xe2) [[unlikely]]
    return {};
  if (r.constant_registers > kMaxPayloadRegisters || r.inputs > kMaxPayloadRegisters) [[unlikely]]
    return {};
  const uint32_t halves = r.simd == 32 ? 2u : 1u;
  const uint32_t channels = r.simd == 8 ? 8u : 16u;                  // per half
  const uint32_t per8 = xe2 ? 1u : channels / 8u;                     // "1 register per 8 channels" in this generation's registers
  const uint32_t bary = 2u * per8;

  FragmentPayload p;
  Cursor c;
  p.header = c.take(1);
  if (xe2) {
    p.subspans[0] = p.header;                                         // the upper half of the group's header register
    if (halves == 2) p.subspans[1] = c.take(1);
  } else {
    for (uint32_t h = 0; h < halves; ++h) p.subspans[h] = c.take(1);
  }
  for (uint32_t h = 0; h < halves; ++h) {
    for (uint32_t m = 0; m < kBarycentricModes; ++m)
      if (r.barycentric_modes & (1u << m)) p.barycentric[m][h] = c.take(bary);
    if (r.source_depth) p.source_depth[h] = c.take(per8);
    if (r.source_w) p.source_w[h] = c.take(per8);
    if (xe2) {
      if (r.input_coverage) p.input_coverage[h] = c.take(1);
      // Once, in the first group: the positions as one SIMD32 byte vector, then the sample offsets.
      if (h == 0 && r.sample_positions) p.sample_positions[0] = c.take(1);
      if (h == 0 && r.sample_offsets) p.sample_offsets = c.take(1);
    } else {
      if (r.sample_positions) p.sample_positions[h] = c.take(1);
      if (r.input_coverage) p.input_coverage[h] = c.take(per8);
    }
  }
  if (xe2) {
    // One block per polygon serves the depth and W coefficients and the perspective planes.
    if (r.depth_w_coefficients || r.perspective_planes) {
      const PayloadBlock shared = c.take(r.polygons);
      if (r.depth_w_coefficients) p.depth_w_coefficients = shared;
      if (r.perspective_planes) p.perspective_planes = shared;
    }
    if (r.linear_planes) p.linear_planes = c.take(r.polygons);
  } else {
    if (r.depth_w_coefficients) p.depth_w_coefficients = c.take(r.polygons);
    if (r.perspective_planes) p.perspective_planes = c.take(r.polygons);
    if (r.linear_planes) p.linear_planes = c.take(r.polygons);
    if (r.sample_offsets) p.sample_offsets = c.take(1);
  }
  p.constants = c.take(r.constant_registers);
  const uint32_t setup = xe2 ? (4u * r.inputs + kXe2ComponentsPerRegister - 1u) / kXe2ComponentsPerRegister * r.polygons : 2u * r.inputs;
  p.setup = c.take(setup);
  const Optional<uint16_t> total = c.total();
  if (!total.has_value()) [[unlikely]]
    return {};
  p.total = total.value();
  return p;
}

Optional<SetupLocation> fragment_setup_location(Generation g, const FragmentPayloadRequest& r, const FragmentPayload& p, uint32_t input,
                                                uint32_t component, uint32_t polygon) {
  if (input >= r.inputs || component > 3 || polygon >= r.polygons) [[unlikely]]
    return {};
  SetupLocation s;
  if (g >= Generation::Xe2) {
    const uint32_t k = 4u * input + component;
    s.reg = static_cast<uint16_t>(p.setup.first + (k / kXe2ComponentsPerRegister) * r.polygons + polygon);
    s.byte = static_cast<uint8_t>(kXe2ComponentBytes * (k % kXe2ComponentsPerRegister));
  } else {
    if (polygon != 0) [[unlikely]]
      return {};
    s.reg = static_cast<uint16_t>(p.setup.first + 2u * input + component / 2u);
    s.byte = static_cast<uint8_t>(16u * (component % 2u));
  }
  if (s.reg >= p.setup.end()) [[unlikely]]
    return {};
  return s;
}

Optional<PayloadField> subspan_field(Generation g, SubspanField field, uint8_t reg) {
  if (g < Generation::Gen4) [[unlikely]]
    return {};
  const bool xe2 = g >= Generation::Xe2;
  switch (field) {
    case SubspanField::SampleIds: return PayloadField{reg, static_cast<uint8_t>(xe2 ? 8 : 0), 0, 16};
    case SubspanField::CoarsePixelSizeX:
    case SubspanField::CoarsePixelSizeY:
      if (g < Generation::Gen11 || xe2) [[unlikely]]
        return {};
      return PayloadField{reg, 0, static_cast<uint8_t>(field == SubspanField::CoarsePixelSizeX ? 0 : 8), 8};
    case SubspanField::BackFacing:
      if (g < Generation::Gen6) [[unlikely]]
        return {};
      if (g < Generation::Gen12) return PayloadField{0, 0, 15, 1};
      return xe2 ? PayloadField{reg, 9, 11, 1} : PayloadField{reg, 1, 15, 1};
    case SubspanField::RenderTargetArrayIndex:
      if (g < Generation::Gen12) [[unlikely]]
        return {};
      return xe2 ? PayloadField{reg, 9, 0, 11} : PayloadField{reg, 1, 16, 11};
    case SubspanField::PixelMask: return PayloadField{reg, static_cast<uint8_t>(xe2 ? 15 : 7), 0, 16};
  }
  return {};
}

Optional<uint32_t> subspan_x_word(Generation g, uint32_t subspan) {
  if (subspan > 3) [[unlikely]]
    return {};
  return (g >= Generation::Xe2 ? 20u : 4u) + 2u * subspan;
}

Optional<InstructionSequence> pixel_position_code(const DeviceTraits& device, uint8_t subspan_register, uint32_t pair, const Operand& x,
                                                  const Operand& y) {
  const Generation g = device.generation;
  if (g >= Generation::Gen12_5 || pair > 1) [[unlikely]]
    return {};
  if (!word_destination(x) || !word_destination(y)) [[unlikely]]
    return {};
  const uint32_t xword = subspan_x_word(g, 2 * pair).value();
  InstructionSequence s;
  for (uint32_t axis = 0; axis < 2; ++axis) {
    Instruction inst;
    inst.op = Mnemonic::Add;
    inst.exec_size = 8;
    inst.dst = axis == 0 ? x : y;
    inst.dst.hstride = 1;
    inst.src[0] = grf(subspan_register, static_cast<uint8_t>(2u * (xword + axis)), Type::UW, Region{2, 4, 0});
    inst.src[1] = immediate(Type::V, axis == 0 ? kVectorX : kVectorY);
    if (!s.push(if_encodable(device, inst))) [[unlikely]]
      return {};
  }
  return s;
}

Optional<InstructionSequence> interpolate_code(const DeviceTraits& device, const Operand& dst, const SetupLocation& setup, uint16_t bary_register) {
  const Generation g = device.generation;
  if (g == Generation::Gen4 || !float_destination(dst) || (setup.byte % 4u) != 0) [[unlikely]]
    return {};
  const uint8_t exec = static_cast<uint8_t>(register_channels(g));   // one register of floats per barycentric coordinate
  const SetupBytes b = setup_bytes(g);
  InstructionSequence s;
  if (g <= Generation::Gen9) {
    // PLN reads delta 1 (.0), delta 2 (.1) and the constant (.3) from a scalar source 0, b1 and b2 from two registers.
    Instruction pln;
    pln.op = Mnemonic::Pln;
    pln.exec_size = exec;
    pln.dst = dst;
    pln.src[0] = setup_scalar(setup, 0);
    pln.src[1] = grf(bary_register, 0, Type::F, kRowRegion);
    if (!s.push(if_encodable(device, pln))) [[unlikely]]
      return {};
    return s;
  }
  // MAD dst = src0 + src1 x src2: first the constant plus b1 x delta 1, then that plus b2 x delta 2.
  for (uint32_t step = 0; step < 2; ++step) {
    Instruction mad;
    mad.op = Mnemonic::Mad;
    mad.exec_size = exec;
    mad.dst = dst;
    Operand acc = dst;
    acc.region = kRowRegion;
    mad.src[0] = step == 0 ? setup_scalar(setup, b.constant) : acc;
    // Xe3P source 1 is a full vector <1;1,0> or a scalar (11.2.2): the same row of floats.
    mad.src[1] = grf(static_cast<uint16_t>(bary_register + step), 0, Type::F, g >= Generation::Xe3P ? Region{1, 1, 0} : kRowRegion);
    mad.src[2] = setup_scalar(setup, step == 0 ? b.delta1 : b.delta2);
    if (!s.push(if_encodable(device, mad))) [[unlikely]]
      return {};
  }
  return s;
}

Optional<Instruction> flat_input_code(const DeviceTraits& device, const Operand& dst, const SetupLocation& setup) {
  const Generation g = device.generation;
  if (!float_destination(dst) || (setup.byte % 4u) != 0) [[unlikely]]
    return {};
  Instruction mov;
  mov.op = Mnemonic::Mov;
  mov.exec_size = static_cast<uint8_t>(register_channels(g));
  mov.dst = dst;
  mov.src[0] = setup_scalar(setup, setup_bytes(g).constant);
  return if_encodable(device, mov);
}

uint8_t iz_index(const Gen4DepthState& s) {
  return static_cast<uint8_t>(uint32_t(s.kill_or_alpha_test) | uint32_t(s.computed_depth) << 1 | uint32_t(s.depth_write) << 2 |
                              uint32_t(s.depth_test) << 3 | uint32_t(s.stencil_write) << 4 | uint32_t(s.stencil_test) << 5);
}

const IzEntry& iz_entry(uint8_t index) { return pt::kIzTable[index & 0x3Fu]; }

Optional<Gen4FragmentPayload> gen4_fragment_payload(Generation g, const Gen4FragmentRequest& r) {
  if (g > Generation::Gen5 || static_cast<uint8_t>(r.line_aa) > 2 || r.constant_registers > kMaxPayloadRegisters ||
      r.inputs > kMaxPayloadRegisters) [[unlikely]]
    return {};
  const IzEntry& iz = iz_entry(iz_index(r.depth));
  // Statistics with the kill bit in promoted mode also bring the source depth, which then goes to the render target.
  const bool stats_depth = r.statistics && r.depth.kill_or_alpha_test && iz.mode == IzMode::Promoted;
  const bool source_depth = iz.source_depth_in_payload || r.reads_source_depth || stats_depth;
  const bool aa = iz.dest_stencil_in_payload || r.line_aa != LineAntialiasing::Off;
  Gen4FragmentPayload p;
  Cursor c;
  p.header = c.take(1);
  p.subspans = c.take(1);
  if (source_depth) p.source_depth = c.take(2);
  if (aa) p.aa_dest_stencil = c.take(1);
  if (iz.dest_depth_in_payload) p.dest_depth = c.take(2);
  p.constants = c.take(r.constant_registers);
  p.setup = c.take(2u * r.inputs);
  const Optional<uint16_t> total = c.total();
  if (!total.has_value()) [[unlikely]]
    return {};
  p.total = total.value();
  p.source_depth_to_rt = iz.source_depth_to_rt || stats_depth;
  // The register is sent unconditionally when it holds the destination stencil; only a register that is there for line antialiasing alone
  // is chosen at run time (r1.6 bit 26). The document does not name the stencil case; the reference compiler (Mesa) decides so.
  p.runtime_aa_select = r.line_aa == LineAntialiasing::Sometimes && !iz.dest_stencil_in_payload;
  return p;
}

}  // namespace hardware::intel_eu
