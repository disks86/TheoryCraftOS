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

#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuMedia.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuMessageCode.hpp"

namespace hardware::intel_eu {

namespace {

namespace e = enums;
using Path = MediaReadPath;

constexpr uint32_t kBlockBytes = 256, kRegisterBytes = 32;   // the media block limit, in the 32-byte registers of Gen4 to Gen12.0
constexpr uint32_t kGen4CacheShift = 14, kGen4CommitBit = 1u << 15;

constexpr uint8_t kFieldBits[4] = {0b000, 0b100, 0b110, 0b111};   // Surface, Frame, TopField, BottomField

bool has_media_block(Generation g) { return g <= Generation::Gen12; }
bool gen4_to_5(Generation g) { return g <= Generation::Gen5; }

// The type field's position: Gen4 13:12 (read) / 14:12 (write); G45 and Gen5 13:11 / 14:12; Gen6 16:13; Gen7 and later 17:14 or 18:14.
uint32_t type_shift(Generation g, bool write) {
  if (gen4_to_5(g)) return (write || g == Generation::Gen4) ? 12u : 11u;
  return g == Generation::Gen6 ? 13u : 14u;
}

}  // namespace

Optional<uint32_t> media_block_pitch(uint32_t width) {
  if (width == 0 || width > 64) [[unlikely]]
    return {};
  uint32_t pitch = 4;
  while (pitch < width) pitch <<= 1;
  return pitch;
}

Optional<uint32_t> media_block_max_height(uint32_t width) {
  const Optional<uint32_t> pitch = media_block_pitch(width);
  if (!pitch.has_value()) [[unlikely]]
    return {};
  return kBlockBytes / pitch.value();
}

Optional<uint32_t> media_block_registers(uint32_t width, uint32_t height) {
  const Optional<uint32_t> pitch = media_block_pitch(width);
  const Optional<uint32_t> max = media_block_max_height(width);
  if (!pitch.has_value() || !max.has_value() || height == 0 || height > max.value()) [[unlikely]]
    return {};
  return (height * pitch.value() + kRegisterBytes - 1) / kRegisterBytes;
}

Optional<MediaBlockRoute> media_block_route(Generation g, const MediaBlockMessage& m) {
  if (!has_media_block(g) || static_cast<uint8_t>(m.field) > 3 || static_cast<uint8_t>(m.path) > 3) [[unlikely]]
    return {};
  if (!media_block_registers(m.width, m.height).has_value() || (gen4_to_5(g) && m.width > 32)) [[unlikely]]
    return {};
  // Gen4 to Gen5: write offsets and widths in multiples of 4 bytes; Gen4 reads too.
  if (gen4_to_5(g) && (m.write || g == Generation::Gen4) && (m.width & 3u) != 0) [[unlikely]]
    return {};
  if (m.commit && !(m.write && gen4_to_5(g))) [[unlikely]]
    return {};
  if (m.write && m.path != Path::SamplerCache) [[unlikely]]   // the default; writes name no path
    return {};
  MediaBlockRoute r;
  const uint8_t dc1 = static_cast<uint8_t>(e::kSfidHdc1);
  if (m.write) {
    r.sfid = g <= Generation::Gen7 ? static_cast<uint8_t>(e::kElkSfidDataportWrite) : dc1;
    r.message_type = static_cast<uint8_t>(gen4_to_5(g) ? e::kElkDataportWriteMessageMediaBlockWrite : e::kGfx6DataportWriteMessageMediaBlockWrite);
    return r;
  }
  switch (m.path) {
    case Path::RenderCache:
      if (!gen4_to_5(g)) [[unlikely]]
        return {};
      break;
    case Path::SamplerCacheFieldMode:
      // Gen5 only, and only for a read whose vertical line stride is 1 (or the surface state's).
      if (g != Generation::Gen5 || m.field == MediaFieldAccess::Frame) [[unlikely]]
        return {};
      break;
    case Path::SamplerCache:
      if (g >= Generation::Gen9) [[unlikely]]
        return {};
      break;
    case Path::DataCache1:
      if (g < Generation::Gen7_5) [[unlikely]]
        return {};
      break;
  }
  r.sfid = m.path == Path::DataCache1 ? dc1 : static_cast<uint8_t>(e::kElkSfidDataportRead);
  r.message_type = static_cast<uint8_t>(g == Generation::Gen4 ? e::kElkDataportReadMessageMediaBlockRead
                                                              : e::kG45DataportReadMessageMediaBlockRead);   // 2 on Gen4, 4 from G45
  return r;
}

Optional<Descriptor> media_block_descriptor(Generation g, const MediaBlockMessage& m) {
  const Optional<MediaBlockRoute> r = media_block_route(g, m);
  if (!r.has_value()) [[unlikely]]
    return {};
  const uint32_t regs = media_block_registers(m.width, m.height).value();
  Descriptor d;
  d.header_present = g >= Generation::Gen5;
  d.mlen = static_cast<uint8_t>(m.write ? 1 + regs : 1);
  d.rlen = static_cast<uint8_t>(m.write ? (m.commit ? 1 : 0) : regs);
  uint32_t fc = m.binding_table_index | (uint32_t(kFieldBits[static_cast<uint8_t>(m.field)]) << 8) |
                (uint32_t(r.value().message_type) << type_shift(g, m.write));
  if (gen4_to_5(g)) {
    if (m.write) {
      fc |= m.commit ? kGen4CommitBit : 0u;
    } else {
      const uint32_t cache = m.path == Path::RenderCache ? e::kElkDataportReadTargetRenderCache
                                                         : (m.path == Path::SamplerCache ? e::kElkDataportReadTargetSamplerCache : 3u);
      fc |= cache << kGen4CacheShift;
    }
  }
  d.function_control = fc;
  if (!make_descriptor(g, d).has_value()) [[unlikely]]
    return {};
  return d;
}

Optional<MediaBlockMessage> parse_media_block_descriptor(Generation g, uint8_t sfid, uint32_t desc) {
  if (!has_media_block(g)) [[unlikely]]
    return {};
  const Descriptor d = parse_descriptor(g, desc);
  MediaBlockMessage m;
  m.binding_table_index = static_cast<uint8_t>(d.function_control & 0xFFu);
  const uint32_t field = (d.function_control >> 8) & 7u;
  bool field_found = false;
  for (uint32_t i = 0; i < 4; ++i) {
    if (kFieldBits[i] == field) {
      m.field = static_cast<MediaFieldAccess>(i);
      field_found = true;
    }
  }
  if (!field_found) [[unlikely]]
    return {};
  // Read or write by SFID (data cache 1 carries both: by type).
  if (sfid == e::kSfidHdc1) {
    const uint32_t type = (d.function_control >> 14) & 0x1Fu;
    m.write = type == e::kGfx6DataportWriteMessageMediaBlockWrite;
    if (!m.write) m.path = Path::DataCache1;
  } else if (sfid == e::kElkSfidDataportWrite) {
    m.write = true;
  } else if (sfid == e::kElkSfidDataportRead) {
    if (gen4_to_5(g)) {
      const uint32_t cache = (d.function_control >> kGen4CacheShift) & 3u;
      if (cache == 0) [[unlikely]]
        return {};
      m.path = cache == 1 ? Path::RenderCache : (cache == 2 ? Path::SamplerCache : Path::SamplerCacheFieldMode);
    }
  } else {
    return {};
  }
  if (m.write && gen4_to_5(g)) m.commit = (d.function_control & kGen4CommitBit) != 0;
  const uint32_t regs = m.write ? (d.mlen > 1 ? d.mlen - 1u : 0u) : d.rlen;
  if (regs == 0 || regs > 8) [[unlikely]]
    return {};
  m.width = 16;
  m.height = static_cast<uint8_t>(2 * regs - 1);
  const Optional<Descriptor> again = media_block_descriptor(g, m);
  const Optional<MediaBlockRoute> r = media_block_route(g, m);
  if (!again.has_value() || !r.has_value() || !(again.value() == d) || r.value().sfid != sfid) [[unlikely]]
    return {};
  return m;
}

Optional<uint32_t> media_block_header_dw2(const MediaBlockMessage& m) {
  if (!media_block_registers(m.width, m.height).has_value()) [[unlikely]]
    return {};
  return (uint32_t(m.width) - 1u) | ((uint32_t(m.height) - 1u) << 16);
}

Optional<InstructionSequence> media_block_header_code(const DeviceTraits& device, const MediaBlockMessage& m, const Operand& header,
                                                      const Operand& x, const Operand& y) {
  const Generation g = device.generation;
  const Optional<uint32_t> dw2 = media_block_header_dw2(m);
  if (!media_block_route(g, m).has_value() || !dw2.has_value()) [[unlikely]]
    return {};
  if (m.write && x.file == RegFile::Immediate && (x.imm & 3u) != 0) [[unlikely]]
    return {};
  InstructionSequence s;
  if (!s.push(copy_r0_header(device, header)) || !s.push(set_header_dword_from(device, header, 0, x)) ||
      !s.push(set_header_dword_from(device, header, 1, y)) || !s.push(set_header_dword(device, header, 2, dw2.value()))) [[unlikely]]
    return {};
  return s;
}

Optional<Instruction> build_media_block_send(const DeviceTraits& device, const MediaBlockSend& send) {
  const Generation g = device.generation;
  const Optional<MediaBlockRoute> r = media_block_route(g, send.message);
  const Optional<Descriptor> desc = media_block_descriptor(g, send.message);
  if (!r.has_value() || !desc.has_value()) [[unlikely]]
    return {};
  const bool has_response = !(send.response.file == RegFile::Arf && send.response.nr == arf::kNull);
  if (has_response != (desc.value().rlen != 0)) [[unlikely]]
    return {};
  SendRequest req;
  req.sfid = r.value().sfid;
  req.desc = desc.value();
  req.payload.src0 = send.payload;
  req.response = send.response;
  req.exec_size = send.exec_size;
  req.no_mask = true;
  req.base_mrf = send.base_mrf;
  return build_send(device, req);
}

}  // namespace hardware::intel_eu
