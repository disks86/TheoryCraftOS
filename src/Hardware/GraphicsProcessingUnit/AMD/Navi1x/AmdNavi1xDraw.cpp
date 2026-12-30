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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePacketTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xStateRegisters.hpp"

namespace hardware::amd_navi1x {

namespace {

namespace g10 = amd_core::packet::pm4_gfx10;
using amd_core::AmdCorePm4Writer;
namespace pm4 = amd_core::pm4;

static_assert(g10::set_uconfig_reg_index::kOpcode == 0x7A && g10::index_base::kOpcode == 0x26 &&
                  g10::index_buffer_size::kOpcode == 0x13 && g10::num_instances::kOpcode == 0x2F && g10::set_base::kOpcode == 0x11,
              "11.9 per-draw state opcodes");
static_assert(g10::draw_index_auto::kOpcode == 0x2D && g10::draw_index_2::kOpcode == 0x27 && g10::draw_index_offset_2::kOpcode == 0x35 &&
                  g10::draw_indirect::kOpcode == 0x24 && g10::draw_index_indirect::kOpcode == 0x25 &&
                  g10::draw_indirect_multi::kOpcode == 0x2C && g10::draw_index_indirect_multi::kOpcode == 0x38,
              "11.9 draw opcodes");
static_assert(g10::dispatch_direct::kOpcode == 0x15 && g10::dispatch_indirect::kOpcode == 0x16, "11.9 dispatch opcodes");
static_assert(st::kVgtPrimitiveType == 0x030908 && st::kVgtIndexType == 0x03090C, "11.9 registers");

constexpr uint64_t kAddressLimit = uint64_t{1} << 48;
constexpr uint32_t kShEnd = st::kShBase + 0x1000;

// Checks the request and the room for `words` words; refuses the writer otherwise. True: write the packet.
bool begin(AmdCorePm4Writer& writer, bool valid, uint32_t words) {
  if (!writer.ok()) [[unlikely]] return false;
  if (!valid || writer.room() < words) [[unlikely]] {
    writer.refuse();
    return false;
  }
  return true;
}

uint32_t header(uint8_t opcode, uint32_t words, bool compute, PacketOptions options) {
  return pm4::type3_header(opcode, words - 2, compute, options.predicate);
}

uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

// A register byte offset in the SH range as the dword offset from 0xB000 the indirect packets take; 0 stays 0 (none).
bool sh_register(uint32_t byte_offset, bool required, uint32_t* out) {
  if (byte_offset == 0) {
    *out = 0;
    return !required;
  }
  if (byte_offset < st::kShBase || byte_offset >= kShEnd || byte_offset % 4 != 0) [[unlikely]] return false;
  *out = (byte_offset - st::kShBase) / 4;
  return true;
}

void uconfig_index(AmdCorePm4Writer& writer, uint32_t reg, uint32_t index, uint32_t value, bool valid, uint32_t me_feature_version) {
  if (me_feature_version < kUconfigRegIndexFeature) {
    if (!valid) [[unlikely]] {
      writer.refuse();
      return;
    }
    writer.set_register(pm4::RegisterSpace::kUconfig, st::dword_index(reg), value);
    return;
  }
  if (!begin(writer, valid, kUconfigIndexWords)) [[unlikely]] return;
  writer.word(header(g10::set_uconfig_reg_index::kOpcode, kUconfigIndexWords, false, {}));
  writer.word((st::dword_index(reg) - st::dword_index(st::kUconfigBase)) | index << 28);
  writer.word(value);
}

}  // namespace

// --- per-draw state ---------------------------------------------------------------------------------------------------------------------

bool primitive_type_valid(uint32_t prim_type) {
  namespace p = st::en::VgtDiPrimType;
  const bool unused = prim_type == p::kDiPtUnused1 || prim_type == p::kDiPtUnused3 || prim_type == p::kDiPtUnused4;
  return prim_type >= p::kDiPtPointlist && prim_type <= p::kDiPtPolygon && !unused;
}

void emit_primitive_type(AmdCorePm4Writer& writer, uint32_t prim_type, uint32_t me_feature_version) {
  uconfig_index(writer, st::kVgtPrimitiveType, kPrimitiveTypeIndex, st::kVgtPrimitiveType_PrimType.place(prim_type),
                primitive_type_valid(prim_type), me_feature_version);
}

void emit_index_type(AmdCorePm4Writer& writer, uint32_t index_type, uint32_t me_feature_version) {
  uconfig_index(writer, st::kVgtIndexType, kIndexTypeIndex, index_type, index_type <= st::en::VgtIndexTypeMode::kVgtIndex8,
                me_feature_version);
}

void emit_index_base(AmdCorePm4Writer& writer, uint64_t address) {
  if (!begin(writer, address < kAddressLimit && address % 2 == 0, kIndexBaseWords)) [[unlikely]] return;
  writer.word(header(g10::index_base::kOpcode, kIndexBaseWords, false, {}));
  writer.word(lo(address));
  writer.word(hi(address));
}

void emit_index_buffer_size(AmdCorePm4Writer& writer, uint32_t indices) {
  if (!begin(writer, true, kIndexBufferSizeWords)) [[unlikely]] return;
  writer.word(header(g10::index_buffer_size::kOpcode, kIndexBufferSizeWords, false, {}));
  writer.word(indices);
}

void emit_num_instances(AmdCorePm4Writer& writer, uint32_t instances) {
  if (!begin(writer, true, kNumInstancesWords)) [[unlikely]] return;
  writer.word(header(g10::num_instances::kOpcode, kNumInstancesWords, false, {}));
  writer.word(instances);
}

void emit_indirect_base(AmdCorePm4Writer& writer, uint64_t address, bool compute) {
  if (!begin(writer, address < kAddressLimit && address % 4 == 0, kSetBaseWords)) [[unlikely]] return;
  writer.word(header(g10::set_base::kOpcode, kSetBaseWords, compute, {}));
  writer.word(kSetBaseIndirect);
  writer.word(lo(address));
  writer.word(hi(address));
}

// --- initiators -----------------------------------------------------------------------------------------------------------------------

uint32_t indexed_draw_initiator(bool not_eop) {
  return st::kVgtDrawInitiator_SourceSelect.place(st::en::VgtDiSourceSelect::kDiSrcSelDma) | st::kVgtDrawInitiator_NotEop.place(not_eop);
}

uint32_t auto_draw_initiator(bool use_opaque) {
  return st::kVgtDrawInitiator_SourceSelect.place(st::en::VgtDiSourceSelect::kDiSrcSelAutoIndex) |
         st::kVgtDrawInitiator_UseOpaque.place(use_opaque);
}

uint32_t dispatch_initiator(const DispatchInitiator& i) {
  return st::kComputeDispatchInitiator_ComputeShaderEn.place(1) | st::kComputeDispatchInitiator_CsW32En.place(i.wave32) |
         st::kComputeDispatchInitiator_ForceStartAt000.place(!i.base_offset) |
         st::kComputeDispatchInitiator_PartialTgEn.place(i.partial_last_group) |
         st::kComputeDispatchInitiator_UseThreadDimensions.place(i.thread_dimensions);
}

// --- draws ----------------------------------------------------------------------------------------------------------------------------

void emit_draw_index_auto(AmdCorePm4Writer& writer, uint32_t vertex_count, bool use_opaque, PacketOptions options) {
  if (!begin(writer, true, kDrawIndexAutoWords)) [[unlikely]] return;
  writer.word(header(g10::draw_index_auto::kOpcode, kDrawIndexAutoWords, false, options));
  writer.word(vertex_count);
  writer.word(auto_draw_initiator(use_opaque));
}

void emit_draw_index_2(AmdCorePm4Writer& writer, uint32_t max_indices, uint64_t address, uint32_t index_count, bool not_eop,
                       PacketOptions options) {
  if (!begin(writer, address < kAddressLimit && address % 2 == 0, kDrawIndex2Words)) [[unlikely]] return;
  writer.word(header(g10::draw_index_2::kOpcode, kDrawIndex2Words, false, options));
  writer.word(max_indices);
  writer.word(lo(address));
  writer.word(hi(address));
  writer.word(index_count);
  writer.word(indexed_draw_initiator(not_eop));
}

void emit_draw_index_offset_2(AmdCorePm4Writer& writer, uint32_t max_indices, uint32_t offset, uint32_t index_count, bool not_eop,
                              PacketOptions options) {
  if (!begin(writer, true, kDrawIndexOffset2Words)) [[unlikely]] return;
  writer.word(header(g10::draw_index_offset_2::kOpcode, kDrawIndexOffset2Words, false, options));
  writer.word(max_indices);
  writer.word(offset);
  writer.word(index_count);
  writer.word(indexed_draw_initiator(not_eop));
}

void emit_draw_indirect(AmdCorePm4Writer& writer, bool indexed, uint32_t data_offset, const IndirectDrawRegisters& registers,
                        PacketOptions options) {
  uint32_t base_vertex = 0, start_instance = 0;
  const bool valid = data_offset % 4 == 0 && registers.draw_id == 0 && sh_register(registers.base_vertex, true, &base_vertex) &&
                     sh_register(registers.start_instance, false, &start_instance);
  if (!begin(writer, valid, kDrawIndirectWords)) [[unlikely]] return;
  const uint8_t opcode = indexed ? g10::draw_index_indirect::kOpcode : g10::draw_indirect::kOpcode;
  writer.word(header(opcode, kDrawIndirectWords, false, options));
  writer.word(data_offset);
  writer.word(base_vertex);
  writer.word(start_instance);
  writer.word(indexed ? indexed_draw_initiator(false) : auto_draw_initiator(false));
}

void emit_draw_indirect_multi(AmdCorePm4Writer& writer, const MultiDrawIndirect& draw, const IndirectDrawRegisters& registers,
                              PacketOptions options) {
  const uint32_t record = draw.indexed ? sizeof(DrawIndexedIndirectArgs) : sizeof(DrawIndirectArgs);
  uint32_t base_vertex = 0, start_instance = 0, draw_id = 0;
  const bool valid = draw.data_offset % 4 == 0 && draw.stride % 4 == 0 && draw.stride >= record && draw.count_address % 4 == 0 &&
                     draw.count_address < kAddressLimit && sh_register(registers.base_vertex, true, &base_vertex) &&
                     sh_register(registers.start_instance, false, &start_instance) && sh_register(registers.draw_id, false, &draw_id);
  if (!begin(writer, valid, kDrawIndirectMultiWords)) [[unlikely]] return;
  const uint8_t opcode = draw.indexed ? g10::draw_index_indirect_multi::kOpcode : g10::draw_indirect_multi::kOpcode;
  const uint32_t flags = (draw.count_address != 0 ? kMultiDrawCountIndirect : 0) | (registers.draw_id != 0 ? kMultiDrawIndexEnable : 0);
  writer.word(header(opcode, kDrawIndirectMultiWords, false, options));
  writer.word(draw.data_offset);
  writer.word(base_vertex);
  writer.word(start_instance);
  writer.word(draw_id | flags);
  writer.word(draw.max_draws);
  writer.word(lo(draw.count_address));
  writer.word(hi(draw.count_address));
  writer.word(draw.stride);
  writer.word(draw.indexed ? indexed_draw_initiator(false) : auto_draw_initiator(false));
}

// --- dispatches -----------------------------------------------------------------------------------------------------------------------

void emit_dispatch_direct(AmdCorePm4Writer& writer, uint32_t x, uint32_t y, uint32_t z, const DispatchInitiator& initiator,
                          PacketOptions options) {
  if (!begin(writer, true, kDispatchDirectWords)) [[unlikely]] return;
  writer.word(header(g10::dispatch_direct::kOpcode, kDispatchDirectWords, true, options));
  writer.word(x);
  writer.word(y);
  writer.word(z);
  writer.word(dispatch_initiator(initiator));
}

void emit_dispatch_indirect(AmdCorePm4Writer& writer, DispatchQueue queue, uint64_t location, const DispatchInitiator& initiator,
                            PacketOptions options) {
  const bool gfx = queue == DispatchQueue::kGraphics;
  const uint32_t words = gfx ? kDispatchIndirectGfxWords : kDispatchIndirectComputeWords;
  const bool valid = location % 4 == 0 && (gfx ? location <= 0xFFFFFFFFull : location < kAddressLimit);
  if (!begin(writer, valid, words)) [[unlikely]] return;
  writer.word(header(g10::dispatch_indirect::kOpcode, words, true, options));
  writer.word(lo(location));
  if (!gfx) writer.word(hi(location));
  writer.word(dispatch_initiator(initiator));
}

}  // namespace hardware::amd_navi1x
