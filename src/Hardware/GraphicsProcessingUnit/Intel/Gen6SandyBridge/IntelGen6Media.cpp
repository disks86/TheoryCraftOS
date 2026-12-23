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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Media.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6StateTables.hpp"

namespace hardware::intel_gen6 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

namespace {

// Dword 1 bits 7:4 of MEDIA_VFE_STATE (4.2): the stack size, which the generated table (Mesa's description) does not name.
constexpr cmd::Field kVfeStackSize{1, 4, 4};

constexpr bool aligned(uint32_t value, uint32_t alignment) { return (value & (alignment - 1u)) == 0; }

bool deltas_valid(const MediaScoreboard& s) {
  bool ok = true;
  for (uint32_t i = 0; i < kMediaScoreboardDependencies; ++i)
    ok &= (s.delta_x[i] >= -8) & (s.delta_x[i] <= 7) & (s.delta_y[i] >= -8) & (s.delta_y[i] <= 7);
  return ok;
}

}  // namespace

bool MediaScoreboard::operator==(const MediaScoreboard& o) const {
  bool same = enable == o.enable && non_stalling == o.non_stalling && mask == o.mask;
  for (uint32_t i = 0; i < kMediaScoreboardDependencies; ++i) same &= (delta_x[i] == o.delta_x[i]) & (delta_y[i] == o.delta_y[i]);
  return same;
}

bool MediaVfe::same_except_scoreboard(const MediaVfe& o) const {
  return scratch_base == o.scratch_base && scratch_kib == o.scratch_kib && stack_size == o.stack_size && max_threads == o.max_threads &&
         urb_entries == o.urb_entries && urb_entry_size == o.urb_entry_size && curbe_size == o.curbe_size &&
         reset_gateway_timer == o.reset_gateway_timer && bypass_gateway == o.bypass_gateway && fast_preempt == o.fast_preempt;
}

// ---------------------------------------------------------------- MEDIA_VFE_STATE

bool media_vfe_valid(const TierLimits& limits, const MediaVfe& v) {
  if (!aligned(v.scratch_base, 1024) || v.scratch_kib > kMediaMaxScratchKib || (v.scratch_kib == 0 && v.scratch_base != 0)) [[unlikely]]
    return false;
  if (v.stack_size > kMediaMaxStackSize) [[unlikely]] return false;
  if (v.max_threads == 0 || v.max_threads > limits.hardware_threads()) [[unlikely]] return false;
  if (v.urb_entries > kMediaMaxUrbEntries || v.urb_entry_size > 0xFFFFu || v.curbe_size > 0xFFFFu) [[unlikely]] return false;
  if (!deltas_valid(v.scoreboard)) [[unlikely]] return false;
  // entry size * entries + CURBE + 32 <= URB registers; every term is at most 16 bits wide, so the sum cannot wrap in 64 bits.
  const uint64_t need = uint64_t{v.urb_entry_size} * v.urb_entries + v.curbe_size + kMediaUrbReservedRegisters;
  return need <= media_urb_registers(limits);
}

MemStatus emit_media_vfe_state(IntelMemCommandWriter& w, const TierLimits& limits, const MediaVfe& v) {
  namespace s = cmd::media_vfe_state;
  if (!media_vfe_valid(limits, v)) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(s::kHeader, s::kDwords, s::kBias);
  p.set_offset(s::kScratchSpaceBasePointer, v.scratch_base);
  p.set(kVfeStackSize, v.stack_size);
  p.set(s::kPerThreadScratchSpace, v.scratch_kib == 0 ? 0u : v.scratch_kib - 1u);
  p.set(s::kMaximumNumberOfThreads, v.max_threads - 1u);
  p.set(s::kNumberOfUrbEntries, v.urb_entries);
  p.set_if(v.reset_gateway_timer, s::kResetGatewayTimer);
  p.set_if(v.bypass_gateway, s::kBypassGatewayControl);
  p.set_if(v.fast_preempt, s::kFastPreempt);
  p.set(s::kUrbEntryAllocationSize, v.urb_entry_size);
  p.set(s::kCurbeAllocationSize, v.curbe_size);
  const MediaScoreboard& sb = v.scoreboard;
  p.set_if(sb.enable, s::kScoreboardEnable);
  p.set_if(sb.non_stalling, s::kScoreboardType);
  p.set(s::kScoreboardMask, sb.mask);
  // Dependency n: X in bits 8n+3:8n, Y in bits 8n+7:8n+4 of dword 6 (n < 4) or 7.
  for (uint32_t n = 0; n < kMediaScoreboardDependencies; ++n) {
    const uint32_t dword = 6u + n / 4u, shift = (n % 4u) * 8u;
    p.set_signed(cmd::Field{static_cast<uint8_t>(dword), static_cast<uint8_t>(shift), 4}, sb.delta_x[n]);
    p.set_signed(cmd::Field{static_cast<uint8_t>(dword), static_cast<uint8_t>(shift + 4u), 4}, sb.delta_y[n]);
  }
  return p.emit(w);
}

// ---------------------------------------------------------------- CURBE and descriptors

MemStatus emit_media_curbe_load(IntelMemCommandWriter& w, uint32_t bytes, uint32_t offset, uint32_t curbe_registers) {
  namespace s = cmd::media_curbe_load;
  if (bytes == 0 || !aligned(bytes, 32) || bytes / 32u > curbe_registers || !aligned(offset, 32)) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(s::kHeader, s::kDwords, s::kBias);
  p.set(s::kCurbeTotalDataLength, bytes);
  p.set(s::kCurbeDataStartAddress, offset);
  return p.emit(w);
}

MemStatus emit_media_descriptor_load(IntelMemCommandWriter& w, uint32_t count, uint32_t offset) {
  namespace s = cmd::media_interface_descriptor_load;
  if (count == 0 || count > kMediaMaxDescriptors || !aligned(offset, 32)) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(s::kHeader, s::kDwords, s::kBias);
  p.set(s::kInterfaceDescriptorTotalLength, count * kMediaDescriptorBytes);
  p.set_offset(s::kInterfaceDescriptorDataStartAddress, offset);
  return p.emit(w);
}

Packet media_interface_descriptor(const MediaInterfaceDescriptor& d) {
  namespace s = state::interface_descriptor_data;
  Packet p = Packet::structure(s::kDwords);
  if (d.sampler_count > kMediaMaxSamplers || d.binding_table_entries > kMediaMaxBindingEntries || d.barrier_id >= kMediaMaxBarriers)
      [[unlikely]] {
    p.spoil();
    return p;
  }
  p.set_offset(s::kKernelStartPointer, d.kernel_offset);
  p.set_if(d.software_exception, s::kSoftwareExceptionEnable);
  p.set_if(d.mask_stack_exception, s::kMaskStackExceptionEnable);
  p.set_if(d.illegal_opcode_exception, s::kIllegalOpcodeExceptionEnable);
  p.set_if(d.alternate_float, s::kFloatingPointMode, s::kFloatingPointMode_Alternate);
  p.set_if(d.high_priority, s::kThreadPriority, s::kThreadPriority_HighPriority);
  p.set_if(d.single_program_flow, s::kSingleProgramFlow);
  p.set_offset(s::kSamplerStatePointer, d.sampler_offset);
  p.set(s::kSamplerCount, (d.sampler_count + 3u) / 4u);   // 0 none, 1 = 1 to 4, ..., 4 = 13 to 16
  p.set_offset(s::kBindingTablePointer, d.binding_table_offset);
  p.set(s::kBindingTableEntryCount, d.binding_table_entries);
  p.set(s::kConstantUrbEntryReadLength, d.curbe_read_length);
  p.set(s::kConstantUrbEntryReadOffset, d.curbe_read_offset);
  p.set(s::kBarrierId, d.barrier_id);
  return p;
}

Optional<uint32_t> write_media_descriptors(StateBuffer& state, ArrayView<const MediaInterfaceDescriptor> descriptors) {
  if (descriptors.size() == 0 || descriptors.size() > kMediaMaxDescriptors) [[unlikely]] return {};
  const uint32_t mark = state.mark();
  uint32_t first = 0;
  for (uint32_t i = 0; i < descriptors.size(); ++i) {   // the index places each descriptor
    const Optional<uint32_t> at = state.write(media_interface_descriptor(descriptors[i]), kMediaDescriptorBytes);
    // Descriptors are 32 bytes and 32-byte aligned, so each follows the one before without a gap (the load reads them as one array).
    if (!at || (i != 0 && *at != first + i * kMediaDescriptorBytes)) [[unlikely]] {
      state.rollback(mark);
      return {};
    }
    if (i == 0) first = *at;
  }
  return first;
}

// ---------------------------------------------------------------- MEDIA_OBJECT, MEDIA_STATE_FLUSH

MemStatus emit_media_object(IntelMemCommandWriter& w, const MediaObject& o) {
  namespace s = cmd::media_object;
  if (o.inline_data.size() > kMediaObjectMaxInline) [[unlikely]] return MemStatus::BadArgument;
  if (!o.use_scoreboard && (o.scoreboard_x | o.scoreboard_y | o.scoreboard_mask) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (o.indirect_length == 0 && o.indirect_offset != 0) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t dwords = kMediaObjectFixedDwords + o.inline_data.size();
  Packet p = Packet::command(s::kHeader, dwords, s::kBias);
  p.set(s::kInterfaceDescriptorOffset, o.descriptor);
  p.set(s::kIndirectDataLength, o.indirect_length);
  p.set_if(o.use_scoreboard, s::kUseScoreboard, s::kUseScoreboard_UsingScoreboard);
  p.set(s::kIndirectDataStartAddress, o.indirect_offset);
  p.set(s::kScoreboardX, o.scoreboard_x);
  p.set(s::kScoredboardY, o.scoreboard_y);
  p.set(s::kScoreboardMask, o.scoreboard_mask);
  uint32_t index = kMediaObjectFixedDwords;
  for (uint32_t value : o.inline_data) p.set_dword(index++, value);
  return p.emit(w);
}

MemStatus emit_media_state_flush(IntelMemCommandWriter& w, uint16_t barrier_mask, uint8_t thread_count_watermark) {
  namespace s = cmd::media_state_flush;
  Packet p = Packet::command(s::kHeader, s::kDwords, s::kBias);
  p.set(s::kBarrierMask, barrier_mask);
  p.set(s::kThreadCountWatermark, thread_count_watermark);
  return p.emit(w);
}

// ---------------------------------------------------------------- MediaPipeline

MemStatus MediaPipeline::begin(IntelMemCommandWriter& w, const BaseAddresses& bases) {
  if (!base_addresses_valid(bases)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(begin_dwords())) [[unlikely]] return MemStatus::NoSpace;
  // 1. The mandatory flush (it also fences any objects of an earlier group). 2. PIPELINE_SELECT media. 3. STATE_BASE_ADDRESS.
  if (!w.emit(cmd::mi_flush::kHeader)) [[unlikely]] return MemStatus::NoSpace;
  if (!selected_ && !w.emit(cmd::pipeline_select::kHeader | cmd::pipeline_select::kPipelineSelection_Media)) [[unlikely]]
    return MemStatus::NoSpace;
  const MemStatus st = emit_state_base_address(w, bases);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  selected_ = true;
  based_ = true;
  objects_since_fence_ = false;
  fence_ = Fence::Full;
  // New bases: the descriptor and CURBE loads resolved against the old dynamic state base.
  descriptors_ = 0;
  curbe_loaded_ = false;
  return MemStatus::Ok;
}

MemStatus MediaPipeline::set_sip(IntelMemCommandWriter& w, uint32_t sip_offset) {
  namespace s = cmd::state_sip;
  if (!state_allowed()) [[unlikely]] return MemStatus::NotReady;
  if (!aligned(sip_offset, 16)) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(s::kHeader, s::kDwords, s::kBias);
  p.set_offset(s::kSystemInstructionPointer, sip_offset);
  return p.emit(w);
}

MemStatus MediaPipeline::load_vfe(IntelMemCommandWriter& w, const MediaVfe& vfe) {
  if (!based_) [[unlikely]] return MemStatus::NotReady;
  // After objects: MI_FLUSH allows any change; MEDIA_STATE_FLUSH only one of the scoreboard fields.
  const bool scoreboard_only = vfe_loaded_ && vfe_.same_except_scoreboard(vfe);
  if (objects_since_fence_ || (fence_ == Fence::State && !scoreboard_only)) [[unlikely]] return MemStatus::NotReady;
  const MemStatus st = emit_media_vfe_state(w, limits_, vfe);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  vfe_ = vfe;
  vfe_loaded_ = true;
  curbe_loaded_ = false;   // the URB handles were discarded
  return MemStatus::Ok;
}

MemStatus MediaPipeline::load_curbe(IntelMemCommandWriter& w, uint32_t bytes, uint32_t offset) {
  if (!state_allowed() || !vfe_loaded_) [[unlikely]] return MemStatus::NotReady;
  const MemStatus st = emit_media_curbe_load(w, bytes, offset, vfe_.curbe_size);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  curbe_loaded_ = true;
  return MemStatus::Ok;
}

MemStatus MediaPipeline::load_descriptors(IntelMemCommandWriter& w, uint32_t count, uint32_t offset) {
  if (!state_allowed()) [[unlikely]] return MemStatus::NotReady;
  const MemStatus st = emit_media_descriptor_load(w, count, offset);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  descriptors_ = count;
  return MemStatus::Ok;
}

MemStatus MediaPipeline::object(IntelMemCommandWriter& w, const MediaObject& o) {
  if (!based_ || !vfe_loaded_ || descriptors_ == 0) [[unlikely]] return MemStatus::NotReady;
  if (o.descriptor >= descriptors_) [[unlikely]] return MemStatus::BadArgument;
  if (o.use_scoreboard && !vfe_.scoreboard.enable) [[unlikely]] return MemStatus::BadArgument;
  const MemStatus st = emit_media_object(w, o);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  objects_since_fence_ = true;
  return MemStatus::Ok;
}

MemStatus MediaPipeline::flush(IntelMemCommandWriter& w) {
  if (!w.room(kFlushDwords) || !w.emit(cmd::mi_flush::kHeader)) [[unlikely]] return MemStatus::NoSpace;
  objects_since_fence_ = false;
  fence_ = Fence::Full;
  return MemStatus::Ok;
}

MemStatus MediaPipeline::state_flush(IntelMemCommandWriter& w, uint16_t barrier_mask) {
  const MemStatus st = emit_media_state_flush(w, barrier_mask);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // A state flush with no objects before it changes nothing about what may follow: keep a full fence if there was one.
  if (objects_since_fence_) fence_ = Fence::State;
  objects_since_fence_ = false;
  return MemStatus::Ok;
}

void MediaPipeline::context_changed() {
  selected_ = false;
  new_batch();
}

void MediaPipeline::new_batch() {
  based_ = false;
  vfe_loaded_ = false;
  curbe_loaded_ = false;
  descriptors_ = 0;
  objects_since_fence_ = false;
  fence_ = Fence::Full;
}

}  // namespace hardware::intel_gen6
