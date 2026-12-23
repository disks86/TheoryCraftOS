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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaPlacement.hpp"

namespace hardware::nv_isa {
namespace {

// `value` rounded up to `alignment` (a power of two); false on overflow.
[[nodiscard]] bool align_up(uint64_t value, uint64_t alignment, uint64_t* out) {
  if (value > ~uint64_t{0} - (alignment - 1)) [[unlikely]] return false;
  *out = (value + alignment - 1) & ~(alignment - 1);
  return true;
}

bool turing_or_later(const Generation& generation) { return generation.sm >= 73; }

}  // namespace

ProgramPlacement program_placement(const Generation& generation, ShaderStage stage) {
  ProgramPlacement placement;
  placement.header_bytes = program_header_bytes(generation, stage);
  if (generation.encoder == Encoder::Nv50) {
    placement.code_alignment = placement.header_alignment = 8;
  } else if (generation.framing == Framing::None) {
    // Fermi: the program start, header included, 0x40-aligned. The 0x50-byte header leaves the code 0x10 off a 0x40 boundary, which Fermi
    // accepts (it has no scheduling words to keep aligned).
    placement.header_alignment = 0x40;
    placement.code_alignment = placement.header_bytes == 0 ? 0x40 : 0x10;
  } else if (!turing_or_later(generation)) {
    placement.code_alignment = 0x80;
    placement.header_alignment = placement.header_bytes == 0 ? 0x80 : 0x10;   // 0x30 into a 0x80 block
  } else {
    placement.code_alignment = placement.header_alignment = 0x80;
  }
  return placement;
}

bool place_program(const Generation& generation, ShaderStage stage, uint64_t cursor, uint64_t code_bytes, ProgramLayout* out) {
  const ProgramPlacement placement = program_placement(generation, stage);
  ProgramLayout layout;
  if (generation.encoder != Encoder::Nv50 && generation.framing == Framing::None) {
    // Fermi aligns the start of the whole program.
    if (!align_up(cursor, 0x40, &layout.header_offset)) [[unlikely]] return false;
    layout.code_offset = layout.header_offset + placement.header_bytes;
  } else {
    // Align the first instruction and put the header right before it.
    if (cursor > ~uint64_t{0} - placement.header_bytes) [[unlikely]] return false;
    if (!align_up(cursor + placement.header_bytes, placement.code_alignment, &layout.code_offset)) [[unlikely]] return false;
    layout.header_offset = layout.code_offset - placement.header_bytes;
  }
  if (layout.code_offset > ~uint64_t{0} - code_bytes) [[unlikely]] return false;
  layout.end = layout.code_offset + code_bytes;
  *out = layout;
  return true;
}

bool codegen_program_start(bool graphics, uint64_t allocation_address, uint32_t* offset_in_allocation) {
  if ((allocation_address & 0x3f) != 0) [[unlikely]] return false;
  if (graphics) {
    const uint64_t phase = allocation_address & 0xff;
    *offset_in_allocation = (phase == 0x40 || phase == 0xc0) ? 0x70u : 0x30u;
  } else {
    *offset_in_allocation = (allocation_address & 0x40) != 0 ? 0x40u : 0u;
  }
  return true;
}

uint32_t constant_data_alignment(const Generation& generation) { return turing_or_later(generation) ? 64u : 256u; }

bool appended_data_offset(const Generation& generation, uint64_t code_end, uint64_t* out) {
  return align_up(code_end, constant_data_alignment(generation), out);
}

bool class_shader_address(const Generation& generation, uint64_t code_segment_base, uint64_t program_address, uint64_t* out) {
  if (generation.sm >= 70) {
    *out = program_address;
    return true;
  }
  if (program_address < code_segment_base || program_address - code_segment_base > 0xffffffffull) [[unlikely]] return false;
  *out = program_address - code_segment_base;
  return true;
}

bool apply_relocations(ArrayView<uint32_t> code, ArrayView<const Relocation> relocations, const RelocationBases& bases) {
  for (const Relocation& r : relocations) {
    if (r.word >= code.size() || r.shift >= 64 || r.shift <= -64 || static_cast<uint8_t>(r.base) > static_cast<uint8_t>(RelocationBase::Data))
        [[unlikely]]
      return false;
  }
  for (const Relocation& r : relocations) {
    const uint64_t base = r.base == RelocationBase::Code ? bases.code : r.base == RelocationBase::Library ? bases.library : bases.data;
    const uint64_t value = base + r.offset;   // wraps modulo 2^64 like the 64-bit sum it models; the mask keeps 32 bits
    const uint64_t shifted = r.shift >= 0 ? value << r.shift : value >> -r.shift;
    code[r.word] = (code[r.word] & ~r.mask) | (static_cast<uint32_t>(shifted) & r.mask);
  }
  return true;
}

bool local_memory_low_size(uint32_t bytes, uint32_t* out) {
  if (bytes > kLocalMemoryLowMax) [[unlikely]] return false;
  *out = (bytes + 15) & ~15u;
  return true;
}

bool crs_size(const Generation& generation, uint32_t depth, uint32_t* out) {
  if (generation.sm >= 70 || generation.encoder == Encoder::Nv50) {
    *out = 0;
    return true;
  }
  const uint32_t bytes = crs_bytes_for_depth(depth);
  if (bytes > kCrsMax) [[unlikely]] return false;
  *out = bytes;
  return true;
}

bool workgroup_shared_memory(const SmResources& resources, uint32_t bytes, uint32_t* out) {
  uint64_t rounded = 0;
  if (!align_up(bytes, kSharedMemoryGranularity, &rounded)) [[unlikely]] return false;
  uint32_t largest = 0;
  for (const uint16_t kib : resources.shared_configurations) largest = kib > largest ? kib : largest;
  if (resources.max_workgroup_shared_kib != 0 && resources.max_workgroup_shared_kib < largest) largest = resources.max_workgroup_shared_kib;
  if (rounded > uint64_t{largest} * 1024) [[unlikely]] return false;
  *out = static_cast<uint32_t>(rounded);
  return true;
}

bool isbe_shared_memory(uint32_t bytes, uint32_t* out) {
  uint64_t rounded = 0;
  if (!align_up(bytes, kIsbeLineBytes, &rounded) || rounded > 0xffffffffull) [[unlikely]] return false;
  *out = static_cast<uint32_t>(rounded);
  return true;
}

bool select_shared_configuration(const SmResources& resources, uint32_t bytes, uint32_t* kib) {
  uint32_t best = 0;
  bool found = false;
  for (const uint16_t config : resources.shared_configurations) {
    if (uint64_t{config} * 1024 < bytes) continue;
    if (!found || config < best) best = config;
    found = true;
  }
  if (!found) [[unlikely]] return false;
  *kib = best;
  return true;
}

}  // namespace hardware::nv_isa
