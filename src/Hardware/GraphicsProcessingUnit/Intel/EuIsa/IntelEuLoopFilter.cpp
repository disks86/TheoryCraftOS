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

#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuLoopFilter.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuMessageCode.hpp"

namespace hardware::intel_eu {

namespace {

namespace e = enums;
namespace mt = media_tables;

constexpr uint32_t kTypeShift = 11;              // bits 13:11 on G45 and Gen5
constexpr uint32_t kCacheShift = 14;             // bits 15:14
constexpr uint32_t kIgnoredBits = 0x7u << 8;     // bits 10:8 (12:8 in the PRM; 12:11 are the type's on these generations)
constexpr uint32_t kRecordAlignment = 16;

bool has_loop_filter_read(Generation g) { return g == Generation::G45 || g == Generation::Gen5; }

uint32_t function_control(uint8_t bti) {
  return uint32_t(bti) | (uint32_t(e::kG45DataportReadMessageAvcLoopFilterRead) << kTypeShift) |
         (uint32_t(e::kElkDataportReadTargetRenderCache) << kCacheShift);
}

uint32_t load_le(ConstByteView bytes, uint32_t offset, uint32_t size) {
  uint32_t v = 0;
  for (uint32_t i = 0; i < size; ++i) v |= uint32_t(bytes[offset + i]) << (8 * i);
  return v;
}

void store_le(ByteView bytes, uint32_t offset, uint32_t size, uint32_t v) {
  for (uint32_t i = 0; i < size; ++i) bytes[offset + i] = static_cast<uint8_t>(v >> (8 * i));
}

uint32_t field_mask(uint32_t width) { return width >= 32 ? 0xFFFFFFFFu : (1u << width) - 1u; }

}  // namespace

Optional<Descriptor> loop_filter_descriptor(Generation g, uint8_t binding_table_index) {
  if (!has_loop_filter_read(g)) [[unlikely]]
    return {};
  Descriptor d;
  d.mlen = 1;
  d.rlen = kLoopFilterResponseRegisters;
  d.header_present = g == Generation::Gen5;
  d.function_control = function_control(binding_table_index);
  if (!make_descriptor(g, d).has_value()) [[unlikely]]
    return {};
  return d;
}

Optional<uint8_t> parse_loop_filter_descriptor(Generation g, uint8_t sfid, uint32_t desc) {
  if (!has_loop_filter_read(g) || sfid != e::kElkSfidDataportRead) [[unlikely]]
    return {};
  const Descriptor d = parse_descriptor(g, desc);
  const uint8_t bti = static_cast<uint8_t>(d.function_control & 0xFFu);
  const Optional<Descriptor> want = loop_filter_descriptor(g, bti);
  if (!want.has_value()) [[unlikely]]
    return {};
  Descriptor seen = d;
  seen.function_control &= ~kIgnoredBits;
  if (!(seen == want.value())) [[unlikely]]
    return {};
  return bti;
}

Optional<InstructionSequence> loop_filter_header_code(const DeviceTraits& device, const Operand& header, const Operand& offset) {
  if (!has_loop_filter_read(device.generation)) [[unlikely]]
    return {};
  if (offset.file == RegFile::Immediate && (offset.imm % kRecordAlignment) != 0) [[unlikely]]
    return {};
  InstructionSequence s;
  if (!s.push(copy_r0_header(device, header)) || !s.push(set_header_dword_from(device, header, 2, offset))) [[unlikely]]
    return {};
  return s;
}

Optional<Instruction> build_loop_filter_send(const DeviceTraits& device, const LoopFilterSend& send) {
  const Optional<Descriptor> desc = loop_filter_descriptor(device.generation, send.binding_table_index);
  if (!desc.has_value() || send.response.file != RegFile::Grf) [[unlikely]]
    return {};
  SendRequest req;
  req.sfid = static_cast<uint8_t>(e::kElkSfidDataportRead);
  req.desc = desc.value();
  req.payload.src0 = send.payload;
  req.response = send.response;
  req.exec_size = send.exec_size;
  req.no_mask = true;
  req.base_mrf = send.base_mrf;
  return build_send(device, req);
}

MediaBlockMessage loop_filter_expanded_block(uint8_t binding_table_index) {
  MediaBlockMessage m;
  m.write = false;
  m.binding_table_index = binding_table_index;
  m.width = 16;
  m.height = 16;
  m.path = MediaReadPath::SamplerCache;
  return m;
}

Optional<LoopFilterRecordBits> loop_filter_record_field(LoopFilterRecord field) {
  const uint32_t i = static_cast<uint32_t>(field);
  if (i >= mt::kLoopFilterRecordFieldCount) [[unlikely]]
    return {};
  const mt::LoopFilterRecordField& f = mt::kLoopFilterRecordFields[i];
  return LoopFilterRecordBits{f.dword, f.high, f.low};
}

Optional<LoopFilterResponseBytes> loop_filter_response_field(LoopFilterResponse field) {
  const uint32_t i = static_cast<uint32_t>(field);
  if (i >= mt::kLoopFilterResponseFieldCount) [[unlikely]]
    return {};
  const mt::LoopFilterResponseField& f = mt::kLoopFilterResponseFields[i];
  return LoopFilterResponseBytes{f.byte, f.size};
}

Optional<uint32_t> loop_filter_record_get(ConstByteView record, LoopFilterRecord field) {
  const Optional<LoopFilterRecordBits> f = loop_filter_record_field(field);
  if (!f.has_value() || record.size() < kLoopFilterRecordBytes) [[unlikely]]
    return {};
  const LoopFilterRecordBits b = f.value();
  return (load_le(record, b.dword * 4u, 4) >> b.low) & field_mask(b.high - b.low + 1u);
}

bool loop_filter_record_set(ByteView record, LoopFilterRecord field, uint32_t value) {
  const Optional<LoopFilterRecordBits> f = loop_filter_record_field(field);
  if (!f.has_value() || record.size() < kLoopFilterRecordBytes) [[unlikely]]
    return false;
  const LoopFilterRecordBits b = f.value();
  const uint32_t mask = field_mask(b.high - b.low + 1u);
  if ((value & ~mask) != 0) [[unlikely]]
    return false;
  const uint32_t old = load_le(record, b.dword * 4u, 4);
  store_le(record, b.dword * 4u, 4, (old & ~(mask << b.low)) | (value << b.low));
  return true;
}

bool loop_filter_record_reserved_clear(ConstByteView record) {
  if (record.size() < kLoopFilterRecordBytes) [[unlikely]]
    return false;
  // The used bits of every doubleword, from the generated table; whatever is left is reserved.
  uint32_t used[16] = {};
  for (const mt::LoopFilterRecordField& f : mt::kLoopFilterRecordFields) used[f.dword] |= field_mask(f.high - f.low + 1u) << f.low;
  uint32_t stray = 0;
  for (uint32_t dw = 0; dw < 16; ++dw) stray |= load_le(record, dw * 4u, 4) & ~used[dw];
  return stray == 0;
}

Optional<uint32_t> loop_filter_response_get(ConstByteView response, LoopFilterResponse field) {
  const Optional<LoopFilterResponseBytes> f = loop_filter_response_field(field);
  if (!f.has_value() || response.size() < kLoopFilterResponseBytes) [[unlikely]]
    return {};
  return load_le(response, f.value().byte, f.value().size);
}

bool loop_filter_response_set(ByteView response, LoopFilterResponse field, uint32_t value) {
  const Optional<LoopFilterResponseBytes> f = loop_filter_response_field(field);
  if (!f.has_value() || response.size() < kLoopFilterResponseBytes) [[unlikely]]
    return false;
  if ((value & ~field_mask(8u * f.value().size)) != 0) [[unlikely]]
    return false;
  store_le(response, f.value().byte, f.value().size, value);
  return true;
}

}  // namespace hardware::intel_eu
