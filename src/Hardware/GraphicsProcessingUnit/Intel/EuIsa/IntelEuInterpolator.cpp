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

#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuInterpolator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuMessageCode.hpp"

namespace hardware::intel_eu {

namespace {

namespace e = enums;

constexpr uint32_t kSlotGroupBit = 1u << 11, kLinearBit = 1u << 14, kCoarseBit = 1u << 15, kSimd16Bit = 1u << 16;
constexpr uint32_t kTypeShift = 12, kDataMask = 0xFFu;
constexpr uint32_t kDefinedBits = kDataMask | kSlotGroupBit | (3u << kTypeShift) | kLinearBit | kCoarseBit | kSimd16Bit;

bool has_interpolator(Generation g) { return g >= Generation::Gen7 && g <= Generation::Xe3; }

// Registers of one vector of `channels` doublewords.
uint8_t vector_registers(Generation g, uint8_t channels) {
  const uint32_t bytes = uint32_t(channels) * 4u;
  return static_cast<uint8_t>((bytes + grf_bytes(g) - 1u) / grf_bytes(g));
}

Optional<uint8_t> message_data(const PixelInterpolatorMessage& m) {
  if (m.dynamic_data) {
    if (m.x_offset != 0 || m.y_offset != 0 || m.sample_index != 0 || m.location == PiLocation::Centroid ||
        m.location == PiLocation::PerSlotOffset) [[unlikely]]
      return {};
    return uint8_t(0);
  }
  switch (m.location) {
    case PiLocation::SharedOffset:
      if (m.sample_index != 0) [[unlikely]]
        return {};
      return pi_shared_offset_data(m.x_offset, m.y_offset);
    case PiLocation::SamplePosition:
      if (m.x_offset != 0 || m.y_offset != 0) [[unlikely]]
        return {};
      return pi_sample_data(m.sample_index);
    case PiLocation::Centroid: case PiLocation::PerSlotOffset:
      if (m.x_offset != 0 || m.y_offset != 0 || m.sample_index != 0) [[unlikely]]
        return {};
      return uint8_t(0);
  }
  return {};
}

int8_t sign_extend4(uint32_t v) { return static_cast<int8_t>(static_cast<int32_t>((v & 0xFu) ^ 0x8u) - 8); }

}  // namespace

Optional<uint8_t> pi_shared_offset_data(int32_t x_sixteenths, int32_t y_sixteenths) {
  if (x_sixteenths < -8 || x_sixteenths > 7 || y_sixteenths < -8 || y_sixteenths > 7) [[unlikely]]
    return {};
  return static_cast<uint8_t>((uint32_t(x_sixteenths) & 0xFu) | ((uint32_t(y_sixteenths) & 0xFu) << 4));
}

Optional<uint8_t> pi_sample_data(uint32_t sample_index) {
  if (sample_index > 15) [[unlikely]]
    return {};
  return static_cast<uint8_t>(sample_index << 4);
}

Optional<Descriptor> pixel_interpolator_descriptor(Generation g, const PixelInterpolatorMessage& m) {
  if (!has_interpolator(g) || (m.channels != 8 && m.channels != 16) || (m.coarse && g < Generation::Gen11) ||
      static_cast<uint8_t>(m.location) > 3) [[unlikely]]
    return {};
  const Optional<uint8_t> data = message_data(m);
  if (!data.has_value()) [[unlikely]]
    return {};
  const uint8_t vec = vector_registers(g, m.channels);
  Descriptor d;
  d.mlen = m.location == PiLocation::PerSlotOffset ? static_cast<uint8_t>(2 * vec) : 1;
  d.rlen = static_cast<uint8_t>(2 * vec);
  d.function_control = data.value() | (m.high_slot_group ? kSlotGroupBit : 0u) | (uint32_t(m.location) << kTypeShift) |
                       (m.linear ? kLinearBit : 0u) | (m.coarse ? kCoarseBit : 0u) | (m.channels == 16 ? kSimd16Bit : 0u);
  return d;
}

Optional<PixelInterpolatorMessage> parse_pixel_interpolator_descriptor(Generation g, uint32_t desc) {
  if (!has_interpolator(g)) [[unlikely]]
    return {};
  const Descriptor d = parse_descriptor(g, desc);
  const uint32_t fc = d.function_control;
  if ((fc & ~kDefinedBits) != 0 || d.header_present || d.high_bits != 0) [[unlikely]]
    return {};
  PixelInterpolatorMessage m;
  m.location = static_cast<PiLocation>((fc >> kTypeShift) & 3u);
  m.linear = (fc & kLinearBit) != 0;
  m.coarse = (fc & kCoarseBit) != 0;
  m.channels = (fc & kSimd16Bit) ? 16 : 8;
  m.high_slot_group = (fc & kSlotGroupBit) != 0;
  const uint32_t data = fc & kDataMask;
  if (m.location == PiLocation::SharedOffset) {
    m.x_offset = sign_extend4(data);
    m.y_offset = sign_extend4(data >> 4);
  } else if (m.location == PiLocation::SamplePosition) {
    if ((data & 0xFu) != 0) [[unlikely]]
      return {};
    m.sample_index = static_cast<uint8_t>(data >> 4);
  } else if (data != 0) [[unlikely]] {
    return {};
  }
  const Optional<Descriptor> again = pixel_interpolator_descriptor(g, m);
  if (!again.has_value() || again.value().mlen != d.mlen || again.value().rlen != d.rlen) [[unlikely]]
    return {};
  return m;
}

Optional<InstructionSequence> pixel_interpolator_dynamic_code(const DeviceTraits& device, uint32_t static_desc, const Operand& data,
                                                              const Operand& temp) {
  if (!has_interpolator(device.generation) || (static_desc & kDataMask) != 0 || !is_grf_scalar(data) || !is_grf_scalar(temp)) [[unlikely]]
    return {};
  InstructionSequence s;
  if (!s.push(scalar_op(device, Mnemonic::And, temp, scalar_source(data), immediate(Type::UD, kDataMask))) ||
      !s.push(scalar_op(device, Mnemonic::Or, a0_descriptor_destination(), scalar_source(temp), immediate(Type::UD, static_desc)))) [[unlikely]]
    return {};
  return s;
}

Optional<Instruction> build_pixel_interpolator_send(const DeviceTraits& device, const PixelInterpolatorSend& send) {
  const Generation g = device.generation;
  if (send.register_descriptor != send.message.dynamic_data) [[unlikely]]
    return {};
  const Optional<Descriptor> desc = pixel_interpolator_descriptor(g, send.message);
  if (!desc.has_value()) [[unlikely]]
    return {};
  SendRequest req;
  req.sfid = static_cast<uint8_t>(e::kSfidPixelInterpolator);
  req.desc = desc.value();
  req.payload.src0 = send.payload;
  req.response = send.response;
  req.exec_size = send.message.channels;
  Optional<Instruction> inst = build_send(device, req);
  if (!inst.has_value() || !send.register_descriptor) return inst;
  // The run-time descriptor: a0.0 holds the whole value, the immediate field is 0.
  Instruction r = inst.value();
  r.send.desc_is_reg = true;
  r.send.desc = 0;
  return if_encodable(device, r);
}

}  // namespace hardware::intel_eu
