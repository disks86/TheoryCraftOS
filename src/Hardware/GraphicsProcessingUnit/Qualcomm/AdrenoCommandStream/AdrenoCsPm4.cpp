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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsPm4.hpp"

namespace hardware::adreno_cs {

const char* header_error_name(HeaderError error) {
  static constexpr const char* kNames[] = {"none", "wrong type for the generation", "type-1 header", "bad type-2 filler", "reserved bits set", "bad parity",
                                           "bad top nibble"};
  const uint8_t index = static_cast<uint8_t>(error);
  return index < 7 ? kNames[index] : "unknown";
}

namespace {

PacketHeader invalid(uint32_t word, HeaderError error) {
  PacketHeader header;
  header.word = word;
  header.error = error;
  return header;
}

// A2xx to A4xx: the top two bits give the type.
PacketHeader decode_old(uint32_t word) {
  PacketHeader header;
  header.word = word;
  switch (word >> 30) {
    case 0:
      header.type = PacketType::Type0;
      header.count = ((word >> 16) & 0x3FFFu) + 1;
      header.same_register = (word & (1u << 15)) != 0;
      header.reg = word & 0x7FFFu;
      return header;
    case 1:
      return invalid(word, HeaderError::Type1);
    case 2:
      if (word != kPkt2) [[unlikely]] return invalid(word, HeaderError::BadFiller);
      header.type = PacketType::Type2;
      return header;
    default:
      if ((word & 0x80FEu) != 0) [[unlikely]] return invalid(word, HeaderError::ReservedBits);
      header.type = PacketType::Type3;
      header.count = ((word >> 16) & 0x3FFFu) + 1;
      header.opcode = static_cast<uint8_t>((word >> 8) & 0x7Fu);
      header.predicate = (word & 1u) != 0;
      return header;
  }
}

// A5xx and later: top nibble 4 or 7, parity bits checked.
PacketHeader decode_new(uint32_t word) {
  PacketHeader header;
  header.word = word;
  const uint32_t nibble = word >> 28;
  if (nibble == 4) {
    if ((word & (1u << 26)) != 0) [[unlikely]] return invalid(word, HeaderError::ReservedBits);
    const uint32_t reg = (word >> 8) & 0x3FFFFu;
    const uint32_t count = word & 0x7Fu;
    if (((word >> 27) & 1u) != odd_parity(reg) || ((word >> 7) & 1u) != odd_parity(count)) [[unlikely]] return invalid(word, HeaderError::BadParity);
    header.type = PacketType::Type4;
    header.reg = reg;
    header.count = count;
    return header;
  }
  if (nibble == 7) {
    if ((word & 0x0F004000u) != 0) [[unlikely]] return invalid(word, HeaderError::ReservedBits);
    const uint32_t opcode = (word >> 16) & 0x7Fu;
    const uint32_t count = word & 0x3FFFu;
    if (((word >> 23) & 1u) != odd_parity(opcode) || ((word >> 15) & 1u) != odd_parity(count)) [[unlikely]] return invalid(word, HeaderError::BadParity);
    header.type = PacketType::Type7;
    header.opcode = static_cast<uint8_t>(opcode);
    header.count = count;
    return header;
  }
  // Anything else. A type-0/2/3 header (top bits 00, 10, 11) is a header of the older generations: say so, since that is the likely mistake.
  const uint32_t top = word >> 30;
  return invalid(word, top == 0 || top == 2 || top == 3 ? HeaderError::WrongGeneration : HeaderError::BadTopNibble);
}

}  // namespace

PacketHeader decode_header(Generation generation, uint32_t word) {
  if (uses_pkt4_pkt7(generation)) return decode_new(word);
  // Older CPs: top nibbles 0100 and 0111 both read as type 1, which is refused; name a recognisable type-4/7 header as a generation mistake.
  PacketHeader header = decode_old(word);
  if (header.error == HeaderError::Type1 && decode_new(word).ok()) header.error = HeaderError::WrongGeneration;
  return header;
}

const OpcodeInfo* opcode_info(Generation generation, uint8_t opcode) {
  const uint8_t number = generation_number(generation);
  // The table is sorted by opcode: find the first entry of the number, then the first one valid for the generation.
  uint32_t low = 0, high = kOpcodeCount;
  while (low < high) {
    const uint32_t middle = (low + high) / 2;
    if (kOpcodes[middle].opcode < opcode) low = middle + 1;
    else high = middle;
  }
  for (uint32_t i = low; i < kOpcodeCount && kOpcodes[i].opcode == opcode; ++i) {
    if (number >= kOpcodes[i].first && number <= kOpcodes[i].last) return &kOpcodes[i];
  }
  return nullptr;
}

const char* opcode_name(Generation generation, uint8_t opcode) {
  const OpcodeInfo* info = opcode_info(generation, opcode);
  return info ? info->name : nullptr;
}

const char* event_name(Generation generation, uint8_t event) {
  const uint8_t number = generation_number(generation);
  for (const EventInfo& info : kEvents) {
    if (info.value == event && number >= info.first && number <= info.last) return info.name;
  }
  return nullptr;
}

namespace {
void append_hex(FixedString<128>& out, uint64_t value) {
  (void)out.append("0x");
  uint32_t digits = 1;
  while (digits < 16 && (value >> (4 * digits)) != 0) ++digits;
  for (uint32_t i = digits; i-- > 0;) (void)out.push_back("0123456789abcdef"[(value >> (4 * i)) & 0xF]);
}
}  // namespace

void format_header(Generation generation, const PacketHeader& header, FixedString<128>& out) {
  out.clear();
  if (!header.ok()) {
    (void)out.append("INVALID ");
    append_hex(out, header.word);
    (void)out.append(": ");
    (void)out.append(header_error_name(header.error));
    return;
  }
  switch (header.type) {
    case PacketType::Type2:
      (void)out.append("FILLER");
      return;
    case PacketType::Type0:
    case PacketType::Type4:
      (void)out.append("WRITE ");
      append_hex(out, header.reg);
      (void)out.append(" x");
      (void)out.append_uint(header.count);
      if (header.same_register) (void)out.append(" (same register)");
      return;
    case PacketType::Type3:
    case PacketType::Type7: {
      const char* name = opcode_name(generation, header.opcode);
      (void)out.append(name ? name : "UNKNOWN_OPCODE");
      (void)out.append(" (");
      append_hex(out, header.opcode);
      (void)out.append(") count ");
      (void)out.append_uint(header.count);
      if (header.predicate) (void)out.append(" predicated");
      return;
    }
    case PacketType::Invalid:
      break;
  }
  (void)out.append("INVALID");
}

}  // namespace hardware::adreno_cs
