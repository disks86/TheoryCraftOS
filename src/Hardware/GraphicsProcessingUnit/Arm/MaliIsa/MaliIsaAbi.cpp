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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaAbi.hpp"

namespace hardware::mali_isa::abi {

namespace {

constexpr uint8_t kNoRegister = 0xFF;

struct PreloadRow {
  Stage stage;
  Preload value;
  uint8_t bifrost;    // v6, v7
  uint8_t valhall;    // v9 to v14
};

// Section 11.1.
constexpr PreloadRow kPreloads[] = {
    {Stage::Vertex, Preload::PositionResultPointer, 58, kNoRegister},
    {Stage::Vertex, Preload::InternalVertexIndex, kNoRegister, 59},
    {Stage::Vertex, Preload::VertexId, 61, 60},
    {Stage::Vertex, Preload::InstanceId, 62, 61},
    {Stage::Vertex, Preload::DrawId, kNoRegister, 62},
    {Stage::Vertex, Preload::ViewId, kNoRegister, 63},
    {Stage::Fragment, Preload::PrimitiveId, 57, 57},
    {Stage::Fragment, Preload::PrimitiveFlags, 58, 58},
    {Stage::Fragment, Preload::PixelPosition, 59, 59},
    {Stage::Fragment, Preload::Coverage, 60, 60},
    {Stage::Fragment, Preload::SampleInfo, 61, 61},
    {Stage::Fragment, Preload::FrameArgument, 62, 62},
    {Stage::Compute, Preload::LocalIdXY, 55, 55},
    {Stage::Compute, Preload::LocalIdZ, 56, 56},
    {Stage::Compute, Preload::WorkgroupIdX, 57, 57},
    {Stage::Compute, Preload::WorkgroupIdY, 58, 58},
    {Stage::Compute, Preload::WorkgroupIdZ, 59, 59},
    {Stage::Compute, Preload::GlobalIdX, 60, 60},
    {Stage::Compute, Preload::GlobalIdY, 61, 61},
    {Stage::Compute, Preload::GlobalIdZ, 62, 62},
};

// The registers each stage preloads on v9 to v14 (bit n for rn), 64-bit values with both halves.
uint64_t valhall_stage_registers(Stage stage) {
  uint64_t m = 0;
  for (const PreloadRow& row : kPreloads) {
    if (row.stage != stage || row.valhall == kNoRegister) continue;
    for (uint8_t k = 0; k < preload_width(row.value); ++k) m |= uint64_t{1} << (row.valhall + k);
  }
  return m;
}

}  // namespace

uint8_t preload_width(Preload value) { return value == Preload::PositionResultPointer || value == Preload::FrameArgument ? 2 : 1; }

Optional<uint8_t> preload_register(Stage stage, Preload value, uint8_t arch) {
  const uint8_t major = arch >> 4;
  if (major < 6 || major == 8 || major >= 15) return {};
  for (const PreloadRow& row : kPreloads) {
    if (row.stage != stage || row.value != value) continue;
    const uint8_t r = major <= 7 ? row.bifrost : row.valhall;
    if (r == kNoRegister) return {};
    return Optional<uint8_t>(r);
  }
  return {};
}

Optional<uint32_t> bifrost_preload_bits(Stage stage, uint64_t registers) {
  uint32_t bits = 0;
  for (uint32_t r = 0; r < 64; ++r) {
    if (((registers >> r) & 1) == 0) continue;
    uint32_t bit = 0;
    switch (stage) {
      case Stage::Compute:
        if (r < 55 || r > 62) return {};
        bit = r - 48;   // r55 to r62: bits 7 to 14
        break;
      case Stage::Vertex:
        if (r != 58 && r != 59 && r != 61 && r != 62) return {};
        bit = r - 48;   // 10, 11, 13, 14
        break;
      case Stage::Fragment:
        if (r == 60) bit = 7;   // the coverage
        else if (r == 57 || r == 58 || r == 59 || r == 61) bit = r - 48;
        else return {};
        break;
    }
    bits |= 1u << bit;
  }
  return Optional<uint32_t>(bits);
}

Optional<uint16_t> valhall_preload_mask(Stage stage, uint64_t registers) {
  if (stage == Stage::Fragment) registers |= (uint64_t{1} << 60) | (uint64_t{1} << 61);
  if ((registers & ~valhall_stage_registers(stage)) != 0) return {};
  return Optional<uint16_t>(static_cast<uint16_t>(registers >> 48));
}

Optional<uint8_t> v15_register_count_field(uint32_t registers) {
  if (registers > 128) return {};
  uint32_t rounded = (registers + 15) & ~15u;
  rounded = rounded < 16 ? 16 : rounded;
  return Optional<uint8_t>(static_cast<uint8_t>(rounded / 8 - 1));
}

Optional<uint32_t> v15_registers_from_field(uint8_t field) {
  if (field > 15 || (field & 1) == 0) return {};
  return Optional<uint32_t>((uint32_t{field} + 1) * 8);
}

Optional<uint64_t> v15_program_pointer(uint64_t address, uint32_t registers) {
  const Optional<uint8_t> field = v15_register_count_field(registers);
  if ((address & 31) != 0 || !field.has_value()) return {};
  return Optional<uint64_t>(address | field.value());
}

uint32_t v15_resident_threads(uint32_t register_file, uint32_t registers, uint32_t granularity, uint32_t max_threads) {
  const Optional<uint8_t> field = v15_register_count_field(registers);
  if (!field.has_value()) return 0;
  const uint32_t rounded = v15_registers_from_field(field.value()).value();
  uint32_t threads = register_file / rounded;
  if (granularity > 1) threads -= threads % granularity;
  return threads < max_threads ? threads : max_threads;
}

Optional<uint32_t> fau_uniform_slots(uint32_t words) {
  if (words > kFauSlots * 2) return {};
  return Optional<uint32_t>((words + 1) / 2);
}

bool MessagePreload::operator==(const MessagePreload& o) const {
  if (type != o.type) return false;
  switch (type) {
    case MessagePreloadType::Disabled: return true;
    case MessagePreloadType::LdVar: return varying_index == o.varying_index && format == o.format && components == o.components;
    case MessagePreloadType::VarTex:
      return varying_index == o.varying_index && format == o.format && texture_index == o.texture_index && skip == o.skip && zero_lod == o.zero_lod;
  }
  return false;
}

Optional<uint16_t> pack_message_preload(const MessagePreload& p) {
  const uint32_t format = static_cast<uint32_t>(p.format);
  switch (p.type) {
    case MessagePreloadType::Disabled:
      return uint16_t{0};
    case MessagePreloadType::LdVar:
      if (p.varying_index > 31 || format > 1 || p.components < 1 || p.components > 4) [[unlikely]] return {};
      return static_cast<uint16_t>(1u | uint32_t{p.varying_index} << 4 | format << 9 | uint32_t{p.components - 1u} << 11);
    case MessagePreloadType::VarTex:
      if (p.varying_index > 7 || p.texture_index > 3 || format > 1) [[unlikely]] return {};
      return static_cast<uint16_t>(2u | uint32_t{p.varying_index} << 4 | uint32_t{p.texture_index} << 7 | format << 9 | (p.skip ? 1u << 14 : 0u) |
                                   (p.zero_lod ? 1u << 15 : 0u));
  }
  return {};
}

Optional<MessagePreload> unpack_message_preload(uint16_t bits) {
  MessagePreload p;
  const uint32_t type = bits & 15u;
  const uint32_t format = (bits >> 9) & 3u;
  switch (type) {
    case 0:
      if (bits != 0) [[unlikely]] return {};
      return p;
    case 1:
      if ((bits & 0xE000u) != 0 || format > 1) [[unlikely]] return {};
      p.type = MessagePreloadType::LdVar;
      p.varying_index = static_cast<uint8_t>((bits >> 4) & 31u);
      p.format = static_cast<PreloadFormat>(format);
      p.components = static_cast<uint8_t>(((bits >> 11) & 3u) + 1);
      return p;
    case 2:
      if ((bits & 0x3800u) != 0 || format > 1) [[unlikely]] return {};
      p.type = MessagePreloadType::VarTex;
      p.varying_index = static_cast<uint8_t>((bits >> 4) & 7u);
      p.texture_index = static_cast<uint8_t>((bits >> 7) & 3u);
      p.format = static_cast<PreloadFormat>(format);
      p.skip = (bits & 0x4000u) != 0;
      p.zero_lod = (bits & 0x8000u) != 0;
      return p;
    default:
      return {};
  }
}

Optional<MessagePreload> message_preload_for(const VaryingMessage& m, uint8_t arch) {
  if ((arch >> 4) != 7 || m.update != VaryingUpdate::Store || m.register_format > 1) [[unlikely]] return {};
  const bool at_sample = m.sample == VaryingSample::Center || (!m.texture && m.sample == VaryingSample::Sample && m.sample_source_r61);
  if (!at_sample) return {};
  MessagePreload p;
  p.type = m.texture ? MessagePreloadType::VarTex : MessagePreloadType::LdVar;
  p.varying_index = m.varying_index;
  p.format = static_cast<PreloadFormat>(m.register_format);
  p.components = m.texture ? 1 : m.components;
  p.texture_index = m.texture ? m.image_index : 0;
  p.skip = m.texture && m.skip;
  p.zero_lod = m.texture && m.zero_lod;
  if (!pack_message_preload(p).has_value()) [[unlikely]] return {};
  return p;
}

}  // namespace hardware::mali_isa::abi
