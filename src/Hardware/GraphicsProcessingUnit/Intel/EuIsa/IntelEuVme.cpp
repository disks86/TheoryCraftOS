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

#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuVme.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuMessageCode.hpp"

namespace hardware::intel_eu {

namespace {

namespace e = enums;
namespace mt = media_tables;
using Op = VmeOperation;
using Stream = VmeStreamMode;

constexpr uint32_t kRegisterBytes = 32;          // Gen6 to Gen9
constexpr uint32_t kWordsPerRegister = 16;
constexpr uint32_t kTypeShift = 13;              // bits 14:13
constexpr uint32_t kQpShift = 8;                 // Gen7: bits 12:8
constexpr uint32_t kStreamShift = 15;            // IME: bits 16:15
constexpr uint32_t kMaxQp = 51;
constexpr uint32_t kDispatchIdDword = 5, kDispatchIdMask = 0xFFu;   // universal M0 byte 20, r0 byte 20
constexpr uint32_t kMaxStartRegisters = InstructionSequence::kCapacity - 1;

bool stream_in(Stream s) { return s == Stream::StreamIn || s == Stream::Both; }
bool stream_out(Stream s) { return s == Stream::StreamOut || s == Stream::Both; }

uint32_t field_mask(uint32_t width) { return width >= 32 ? 0xFFFFFFFFu : (1u << width) - 1u; }

uint32_t load_le(ConstByteView bytes, uint32_t offset, uint32_t size) {
  uint32_t v = 0;
  for (uint32_t i = 0; i < size; ++i) v |= uint32_t(bytes[offset + i]) << (8 * i);
  return v;
}

void store_le(ByteView bytes, uint32_t offset, uint32_t size, uint32_t v) {
  for (uint32_t i = 0; i < size; ++i) bytes[offset + i] = static_cast<uint8_t>(v >> (8 * i));
}

// The Gen7 QP index of bits 12:8: QP bits 5:3 in 10:8, QP bits 2:1 in 12:11.
uint32_t qp_index(uint32_t qp) { return ((qp >> 3) & 7u) | (((qp >> 1) & 3u) << 3); }

// Message and response lengths.
struct Lengths {
  uint8_t mlen, rlen;
};

Optional<Lengths> lengths(Generation g, const VmeMessage& m) {
  if (g == Generation::Gen6 || g == Generation::Gen7) {
    const uint8_t mlen = g == Generation::Gen6 ? 4 : 5;
    if (m.op == Op::Intra) return Lengths{mlen, 1};
    if (m.op == Op::Mixed) return Lengths{mlen, static_cast<uint8_t>(g == Generation::Gen6 ? 4 : 6)};
    return {};
  }
  const Optional<uint32_t> uni = vme_universal_registers(g);
  if (!uni.has_value()) [[unlikely]]
    return {};
  const uint8_t u = static_cast<uint8_t>(uni.value());
  switch (m.op) {
    case Op::Ime: {
      const uint8_t in = stream_in(m.stream) ? (m.dual_record ? 6 : 4) : 2;
      const uint8_t out = stream_out(m.stream) ? (m.dual_record ? 11 : 9) : 7;
      return Lengths{static_cast<uint8_t>(u + in), out};
    }
    case Op::Sic:
    case Op::Fbr:
      return Lengths{static_cast<uint8_t>(u + 4), 7};
    case Op::Idm:
      if (g < Generation::Gen8) [[unlikely]]
        return {};
      return Lengths{static_cast<uint8_t>(u + 1), 16};
    default:
      return {};
  }
}

const mt::VmeFieldRow* block_rows(VmeBlock block, uint32_t* count) {
  switch (block) {
    case VmeBlock::UniInput: *count = mt::kVmeUniInputCount; return mt::kVmeUniInput;
    case VmeBlock::ImeInput: *count = mt::kVmeImeInputCount; return mt::kVmeImeInput;
    case VmeBlock::SicInput: *count = mt::kVmeSicInputCount; return mt::kVmeSicInput;
    case VmeBlock::FbrInput: *count = mt::kVmeFbrInputCount; return mt::kVmeFbrInput;
    case VmeBlock::IdmInput: *count = mt::kVmeIdmInputCount; return mt::kVmeIdmInput;
    case VmeBlock::UniOutput: *count = mt::kVmeUniOutputCount; return mt::kVmeUniOutput;
    case VmeBlock::ImeOutput: *count = mt::kVmeImeOutputCount; return mt::kVmeImeOutput;
    case VmeBlock::IdmOutput: *count = mt::kVmeIdmOutputCount; return mt::kVmeIdmOutput;
  }
  *count = 0;
  return nullptr;
}

// The column of the generated tables: Gen9, Gen8, Gen7.5.
Optional<uint32_t> column(Generation g) {
  if (g == Generation::Gen9) return 0u;
  if (g == Generation::Gen8) return 1u;
  if (g == Generation::Gen7_5) return 2u;
  return {};
}

// Byte offset in the image of an array element, or of part `p` of a scalar field.
uint32_t array_offset(const VmeLocation& l, uint32_t element) {
  return (l.part[0].reg + element / kWordsPerRegister) * kRegisterBytes + (element % kWordsPerRegister) * 2u;
}
uint32_t part_offset(const mt::VmePart& p) { return p.reg * kRegisterBytes + p.byte; }

bool element_ok(const VmeLocation& l, uint32_t element) {
  return l.array_registers ? element < l.array_registers * kWordsPerRegister : element == 0;
}

}  // namespace

Optional<VmeRoute> vme_route(Generation g, const VmeMessage& m) {
  if (g < Generation::Gen6 || g > Generation::Gen9 || static_cast<uint8_t>(m.stream) > 3) [[unlikely]]
    return {};
  if (m.op != Op::Ime && (m.stream != Stream::None || m.dual_record)) [[unlikely]]
    return {};
  const bool gen7_qp = g == Generation::Gen7 && (m.op == Op::Intra || m.op == Op::Mixed);
  if (m.qp > kMaxQp || (!gen7_qp && m.qp != 0)) [[unlikely]]
    return {};
  if (!lengths(g, m).has_value()) [[unlikely]]
    return {};
  VmeRoute r;
  const uint8_t vme = static_cast<uint8_t>(e::kElkSfidVme), cre = static_cast<uint8_t>(e::kHswSfidCre);
  switch (m.op) {
    case Op::Intra: r = {vme, 2}; break;
    case Op::Inter: r = {vme, 1}; break;
    case Op::Mixed: r = {vme, 3}; break;
    case Op::Ime: r = {vme, 2}; break;
    case Op::Sic: r = {cre, 1}; break;
    case Op::Fbr: r = {cre, 3}; break;
    case Op::Idm: r = {vme, 0}; break;
  }
  return r;
}

Optional<Descriptor> vme_descriptor(Generation g, const VmeMessage& m) {
  const Optional<VmeRoute> r = vme_route(g, m);
  const Optional<Lengths> len = lengths(g, m);
  if (!r.has_value() || !len.has_value()) [[unlikely]]
    return {};
  Descriptor d;
  d.mlen = len.value().mlen;
  d.rlen = len.value().rlen;
  d.header_present = true;
  uint32_t fc = uint32_t(m.binding_table_index) | (uint32_t(r.value().message_type) << kTypeShift);
  if (g == Generation::Gen7) fc |= qp_index(m.qp) << kQpShift;
  if (m.op == Op::Ime) fc |= uint32_t(m.stream) << kStreamShift;
  d.function_control = fc;
  if (!make_descriptor(g, d).has_value()) [[unlikely]]
    return {};
  return d;
}

Optional<VmeMessage> parse_vme_descriptor(Generation g, uint8_t sfid, uint32_t desc) {
  if (g < Generation::Gen6 || g > Generation::Gen9) [[unlikely]]
    return {};
  const Descriptor d = parse_descriptor(g, desc);
  const uint32_t fc = d.function_control;
  const uint32_t type = (fc >> kTypeShift) & 3u;
  VmeMessage m;
  m.binding_table_index = static_cast<uint8_t>(fc & 0xFFu);
  const bool legacy = g <= Generation::Gen7;
  if (sfid == e::kElkSfidVme) {
    if (legacy) {
      if (type == 0) [[unlikely]]
        return {};
      m.op = type == 1 ? Op::Inter : (type == 2 ? Op::Intra : Op::Mixed);
    } else if (type == 2) {
      m.op = Op::Ime;
    } else if (type == 0) {
      m.op = Op::Idm;
    } else [[unlikely]] {
      return {};
    }
  } else if (sfid == e::kHswSfidCre && !legacy) {
    if (type != 1 && type != 3) [[unlikely]]
      return {};
    m.op = type == 1 ? Op::Sic : Op::Fbr;
  } else [[unlikely]] {
    return {};
  }
  if (g == Generation::Gen7) {
    const uint32_t index = (fc >> kQpShift) & 0x1Fu;
    const uint32_t qp = (index & 7u) * 8u + ((index >> 3) & 3u) * 2u;
    if (qp > kMaxQp) [[unlikely]]
      return {};
    m.qp = static_cast<uint8_t>(qp);
  }
  if (m.op == Op::Ime) {
    m.stream = static_cast<Stream>((fc >> kStreamShift) & 3u);
    const Optional<uint32_t> uni = vme_universal_registers(g);
    const bool long_in = stream_in(m.stream) && uni.has_value() && d.mlen == uni.value() + 6u;
    const bool long_out = stream_out(m.stream) && d.rlen == 11;
    m.dual_record = long_in || long_out;
  }
  const Optional<Descriptor> again = vme_descriptor(g, m);
  if (!again.has_value() || !(again.value() == d)) [[unlikely]]
    return {};
  return m;
}

Optional<uint32_t> vme_universal_registers(Generation g) {
  if (g == Generation::Gen7_5) return 3u;
  if (g == Generation::Gen8 || g == Generation::Gen9) return 4u;
  return {};
}

Optional<uint32_t> vme_block_first_register(Generation g, const VmeMessage& m, VmeBlock block) {
  if (!vme_block_registers(g, m, block).has_value()) [[unlikely]]
    return {};
  const bool input = block == VmeBlock::ImeInput || block == VmeBlock::SicInput || block == VmeBlock::FbrInput || block == VmeBlock::IdmInput;
  return input ? vme_universal_registers(g).value() : 0u;
}

Optional<uint32_t> vme_block_registers(Generation g, const VmeMessage& m, VmeBlock block) {
  const Optional<uint32_t> uni = vme_universal_registers(g);
  const Optional<Lengths> len = lengths(g, m);
  if (!uni.has_value() || !len.has_value() || !vme_route(g, m).has_value()) [[unlikely]]
    return {};
  const uint32_t in = len.value().mlen - uni.value();
  switch (block) {
    case VmeBlock::UniInput: return uni.value();
    case VmeBlock::ImeInput: if (m.op == Op::Ime) return in; break;
    case VmeBlock::SicInput: if (m.op == Op::Sic) return in; break;
    case VmeBlock::FbrInput: if (m.op == Op::Fbr) return in; break;
    case VmeBlock::IdmInput: if (m.op == Op::Idm) return in; break;
    case VmeBlock::UniOutput: if (m.op != Op::Idm) return 7u; break;
    case VmeBlock::ImeOutput: if (m.op == Op::Ime) return len.value().rlen; break;
    case VmeBlock::IdmOutput: if (m.op == Op::Idm) return len.value().rlen; break;
  }
  return {};
}

Optional<VmeLocation> vme_field_location(Generation g, VmeBlock block, uint16_t field) {
  uint32_t count = 0;
  const mt::VmeFieldRow* rows = block_rows(block, &count);
  const Optional<uint32_t> col = column(g);
  if (rows == nullptr || field >= count || !col.has_value()) [[unlikely]]
    return {};
  const VmeLocation& l = rows[field].where[col.value()];
  if (l.parts == 0) return {};
  return l;
}

const char* vme_field_name(VmeBlock block, uint16_t field) {
  uint32_t count = 0;
  const mt::VmeFieldRow* rows = block_rows(block, &count);
  if (rows == nullptr || field >= count) [[unlikely]]
    return "";
  return rows[field].name;
}

uint32_t vme_field_count(VmeBlock block) {
  uint32_t count = 0;
  (void)block_rows(block, &count);
  return count;
}

Optional<uint32_t> vme_read_field(Generation g, VmeBlock block, uint16_t field, ConstByteView image, uint32_t element) {
  const Optional<VmeLocation> loc = vme_field_location(g, block, field);
  if (!loc.has_value() || !element_ok(loc.value(), element)) [[unlikely]]
    return {};
  const VmeLocation& l = loc.value();
  if (l.array_registers) {
    const uint32_t at = array_offset(l, element);
    if (at + 2u > image.size()) [[unlikely]]
      return {};
    return load_le(image, at, 2);
  }
  uint32_t value = 0;
  for (uint32_t i = 0; i < l.parts; ++i) {
    const mt::VmePart& p = l.part[i];
    if (part_offset(p) + p.bytes > image.size()) [[unlikely]]
      return {};
    value |= ((load_le(image, part_offset(p), p.bytes) >> p.low) & field_mask(p.width)) << p.value_low;
  }
  return value;
}

bool vme_write_field(Generation g, VmeBlock block, uint16_t field, ByteView image, uint32_t value, uint32_t element) {
  const Optional<VmeLocation> loc = vme_field_location(g, block, field);
  if (!loc.has_value() || !element_ok(loc.value(), element)) [[unlikely]]
    return false;
  const VmeLocation& l = loc.value();
  if (l.array_registers) {
    const uint32_t at = array_offset(l, element);
    if (at + 2u > image.size() || value > 0xFFFFu) [[unlikely]]
      return false;
    store_le(image, at, 2, value);
    return true;
  }
  uint32_t width = 0;
  for (uint32_t i = 0; i < l.parts; ++i) {
    width += l.part[i].width;
    if (part_offset(l.part[i]) + l.part[i].bytes > image.size()) [[unlikely]]
      return false;
  }
  if ((value & ~field_mask(width)) != 0) [[unlikely]]
    return false;
  for (uint32_t i = 0; i < l.parts; ++i) {
    const mt::VmePart& p = l.part[i];
    const uint32_t mask = field_mask(p.width) << p.low;
    const uint32_t old = load_le(image, part_offset(p), p.bytes);
    store_le(image, part_offset(p), p.bytes, (old & ~mask) | (((value >> p.value_low) << p.low) & mask));
  }
  return true;
}

Optional<InstructionSequence> vme_field_code(const DeviceTraits& device, VmeBlock block, uint16_t field, const Operand& block_base,
                                            const Operand& value, uint32_t element) {
  const Generation g = device.generation;
  const Optional<VmeLocation> loc = vme_field_location(g, block, field);
  if (!loc.has_value() || loc.value().array_registers != 0 || element != 0 || block_base.file != RegFile::Grf ||
      !header_register_ok(g, block_base)) [[unlikely]]
    return {};
  const VmeLocation& l = loc.value();
  if (value.file != RegFile::Immediate || (value.type != Type::UD && value.type != Type::D) || value.imm > 0xFFFFFFFFu) [[unlikely]]
    return {};
  uint32_t width = 0;
  for (uint32_t i = 0; i < l.parts; ++i) width += l.part[i].width;
  const uint32_t v = static_cast<uint32_t>(value.imm);
  if ((v & ~field_mask(width)) != 0) [[unlikely]]
    return {};
  const uint32_t channels = register_channels(g);
  InstructionSequence s;
  for (uint32_t i = 0; i < l.parts; ++i) {
    const mt::VmePart& p = l.part[i];
    const uint32_t dword = part_offset(p) / 4u;
    const uint32_t shift = (p.byte % 4u) * 8u + p.low;   // a part never crosses its doubleword (its element is naturally aligned)
    Operand reg = block_base;
    reg.nr = static_cast<uint16_t>(block_base.nr + dword / channels);
    const uint32_t sub = dword % channels;
    const uint32_t mask = field_mask(p.width) << shift;
    const uint32_t bits = ((v >> p.value_low) << shift) & mask;
    if (!s.push(header_scalar_op(device, Mnemonic::And, reg, sub, header_dword_source(reg, sub), immediate(Type::UD, ~mask & 0xFFFFFFFFu))))
      [[unlikely]]
      return {};
    if (bits != 0 && !s.push(header_scalar_op(device, Mnemonic::Or, reg, sub, header_dword_source(reg, sub), immediate(Type::UD, bits))))
      [[unlikely]]
      return {};
  }
  return s;
}

Optional<InstructionSequence> vme_message_start_code(const DeviceTraits& device, const Operand& message_base, uint32_t registers) {
  const Generation g = device.generation;
  if (g < Generation::Gen6 || g > Generation::Gen9 || registers == 0 || registers > kMaxStartRegisters ||
      !header_register_ok(g, message_base)) [[unlikely]]
    return {};
  InstructionSequence s;
  for (uint32_t r = 0; r < registers; ++r) {
    Operand reg = message_base;
    reg.nr = static_cast<uint16_t>(message_base.nr + r);
    if (!s.push(zero_register(device, reg))) [[unlikely]]
      return {};
  }
  if (!s.push(header_scalar_op(device, Mnemonic::And, message_base, kDispatchIdDword, header_dword_source(grf(0, 0, Type::UD), kDispatchIdDword),
                               immediate(Type::UD, kDispatchIdMask)))) [[unlikely]]
    return {};
  return s;
}

Optional<Instruction> build_vme_send(const DeviceTraits& device, const VmeSend& send) {
  const Generation g = device.generation;
  const Optional<VmeRoute> r = vme_route(g, send.message);
  const Optional<Descriptor> desc = vme_descriptor(g, send.message);
  if (!r.has_value() || !desc.has_value() || send.response.file != RegFile::Grf) [[unlikely]]
    return {};
  SendRequest req;
  req.sfid = r.value().sfid;
  req.desc = desc.value();
  req.payload.src0 = send.payload;
  req.response = send.response;
  req.exec_size = send.exec_size;
  req.no_mask = true;
  return build_send(device, req);
}

Optional<VmeLegacyResult> parse_vme_legacy_result(Generation g, ConstByteView wb0) {
  if ((g != Generation::Gen6 && g != Generation::Gen7) || wb0.size() < kRegisterBytes) [[unlikely]]
    return {};
  VmeLegacyResult res;
  const uint32_t dw0 = load_le(wb0, 0, 4);
  res.inter_shape = static_cast<uint8_t>(dw0 & 3u);
  res.intra = (dw0 & (1u << 13)) != 0;
  const uint32_t word1 = load_le(wb0, 2, 2);
  res.many_vectors = (word1 & (1u << (g == Generation::Gen6 ? 4 : 5))) != 0;
  res.inter_distortion = load_le(wb0, 8, 4);
  res.intra_distortion = static_cast<uint16_t>(load_le(wb0, 12, 2));
  for (uint32_t i = 0; i < 3; ++i) res.intra_modes[i] = load_le(wb0, 16 + 4 * i, 4);
  return res;
}

VmeVector vme_gen6_vector(uint8_t x, uint8_t y, uint8_t window_left, uint8_t window_top) {
  VmeVector v;
  v.x = static_cast<int16_t>(int32_t(x) - 4 * int32_t(window_left));
  v.y = static_cast<int16_t>(int32_t(y) - 4 * int32_t(window_top));
  return v;
}

}  // namespace hardware::intel_eu
