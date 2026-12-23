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

#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRing.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcFrontEnds.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"

namespace hardware::viv_gc {

namespace {

// Room for what the galcore options add to a block (BLT event bracket and cluster mask, extra event states, SNAP_PAGES, L2 idle flush,
// the commit stamp fence out in its BLT form).
constexpr uint32_t kOptionUnits = 8 + kBltFenceOutUnits;
constexpr uint32_t kExtraEventState = 0x0400;   // galcore's dummy state for cores without back-to-back events
constexpr uint32_t kExtraEventWrites = 5;

constexpr uint32_t flush(reg::Field field) { return field.mask(); }

// The ring's barrier between the two words of a WAIT -> LINK patch: the compiler keeps the order, and the cache maintenance (which ends
// in the architecture's full barrier) makes the first word visible to the FE before the second is written.
void publish(ArrayView<uint32_t> word) {
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  driver::dma_clean(word.cast<uint8_t>());
}

// The two words of a patch are stored atomically (a reader spinning on the WAIT must never see half a word), the header with release
// order so that everything written before it (the block it links to) is ordered before it on the CPU side as well.
void store_word(ArrayView<uint32_t> words, uint32_t index, uint32_t value, bool release) {
  uint32_t& word = words[index];
  if (release) {
    __atomic_store_n(&word, value, __ATOMIC_RELEASE);
  } else {
    __atomic_store_n(&word, value, __ATOMIC_RELAXED);
  }
}

// The shader of the flop reset (section 7): two img_load.u8, one dp2x8, one img_store.u8.
constexpr uint32_t kFlopShader[VivGcFlopReset::kShaderWords] = {
    0x78011779, 0x39000804, 0x00A90050, 0x00000000, 0x78021779, 0x39000804, 0x00A90050, 0x00000000,
    0xB8017145, 0x390018FC, 0x01C90140, 0x40390028, 0x380007BA, 0x39001804, 0x00A90050, 0x00390018,
};

}  // namespace

// --- PPU flop reset -----------------------------------------------------------------------------------------------------------------------

bool VivGcFlopReset::prepare(ByteView memory, uint32_t gpu_address) {
  prepared_ = false;
  if (memory.size() < kBytes || (gpu_address & 63) != 0 || (driver::dma_bus_address(memory.data()) & 63) != 0) [[unlikely]] return false;
  ByteView buffers = memory.first(kBytes);
  buffers.fill(0);
  for (uint32_t& word : buffers.subview(kInputOffset, kImageBytes).cast<uint32_t>()) word = 0x01010101;
  ArrayView<uint32_t> shader = buffers.subview(kShaderOffset, kShaderWords * 4).cast<uint32_t>();
  (void)shader.copy_from(ArrayView<const uint32_t>(kFlopShader));
  driver::dma_clean(buffers);
  gpu_address_ = gpu_address;
  prepared_ = true;
  return true;
}

void VivGcFlopReset::emit(VivGcCommandWriter& writer) const {
  const uint32_t input = gpu_address_ + kInputOffset, output = gpu_address_ + kOutputOffset, shader = gpu_address_ + kShaderOffset;
  // 1.
  writer.load_state(reg::kGlApiMode, reg::kGlApiMode_Opencl.mask());
  writer.semaphore_stall(cmd::Unit::Fe, cmd::Unit::Pe);
  // 2, 3. Two image descriptors as uniforms; the fifth word of each LOAD_STATE only fills the 64-bit slot and is 0xFFFFFFFF.
  const uint32_t images[2] = {input, output};
  for (uint32_t i = 0; i < 2; ++i) {
    const uint32_t first = writer.position();
    ArrayView<uint32_t> values = writer.load_states_reserve(reg::kShHalti5Uniforms.at(i * 4), 4);
    if (values.empty()) [[unlikely]] return;
    values[0] = images[i];
    values[1] = 64;
    values[2] = 64u | (6u << 16);
    values[3] = kImageFormat;
    writer.put(first + 5, 0xFFFFFFFFu);
  }
  // 4.
  writer.load_state(reg::kClConfig, reg::kClConfig_Dimensions.place(2) | reg::kClConfig_ValueOrder.place(3));
  writer.load_state(reg::kVsIcacheInvalidate, 0x1F);
  writer.load_state(reg::kPsVaryingNumComponents.at(0), 0);
  writer.load_state(reg::kPsTempRegisterControl, 3);
  writer.load_state(reg::kPsSamplerBase, 0);
  writer.load_state(reg::kPsUniformBase, 0);
  writer.load_state(reg::kPsNewrangeLow, 0);
  writer.load_state(reg::kPsHalti5RangeHigh, kShaderWords * 4 / 16);   // PS_NEWRANGE_HIGH of the Linux database: 0x1090
  writer.load_state(reg::kPsInstAddr, shader);
  writer.load_state(reg::kShConfig, reg::kShConfig_RtneRounding.mask());
  writer.load_state(reg::kVsIcacheControl, reg::kVsIcacheControl_Enable.mask());
  writer.load_state(reg::kPsIcacheCount, 3);
  writer.load_state(reg::kPsInputCount, 0x1F01);
  writer.load_state(reg::kVsHalti5Unk008a0, 0);
  writer.load_state(reg::kPaVsOutputCount, 0);
  writer.load_state(reg::kGlVaryingTotalComponents, 0);
  writer.load_state(reg::kPsControlExt, 0);
  writer.load_state(reg::kVsOutputCount, 1);
  writer.load_state(reg::kGlHalti5ShSpecials, 0);
  writer.load_state(reg::kPsIcachePrefetch, 0);
  writer.load_state(reg::kClUnk00924, 0);
  writer.load_state(reg::kClThreadAllocation, 1);
  writer.load_state(reg::kClGlobalWorkOffsetX, 0);
  writer.load_state(reg::kClGlobalWorkOffsetY, 0);
  writer.load_state(reg::kClGlobalWorkOffsetZ, 0);
  // 5.
  static constexpr uint32_t kWorkgroup[9] = {0xF, 5, 0xFFFFFFFF, 0, 0, 0x3FF, 0, 4, 1};
  writer.load_states(reg::kClWorkgroupCountX, ArrayView<const uint32_t>(kWorkgroup));
  // 6.
  writer.load_state(reg::kClKicker, kKickerValue);
  // 7.
  writer.load_state(reg::kGlFlushCache, flush(reg::kGlFlushCache_ShaderL1) | flush(reg::kGlFlushCache_Unk10) | flush(reg::kGlFlushCache_Unk11));
}

// --- Ring ---------------------------------------------------------------------------------------------------------------------------------

VivGcCommandWriter VivGcRing::reserve(uint32_t units, uint32_t* offset) {
  const uint32_t bytes = units * 8;
  if (bytes > kBytes) [[unlikely]] return VivGcCommandWriter();
  uint32_t at = used_;
  if (bytes > kBytes - at) at = 0;   // the FE never reads past the last LINK: nothing to skip
  *offset = at;
  return VivGcCommandWriter(memory_.subview(at / 4, bytes / 4));
}

void VivGcRing::commit(const VivGcCommandWriter& writer, uint32_t offset) {
  driver::dma_clean(writer.written().cast<uint8_t>());
  used_ = offset + writer.bytes();
}

void VivGcRing::emit_idle_loop(VivGcCommandWriter& writer, uint32_t block_offset) {
  pending_wait_ = block_offset + writer.bytes();
  writer.wait(wait_cycles_);
  if (options_.idle_l2_flush) writer.load_state(reg::kGlFlushCache, flush(reg::kGlFlushCache_ShaderL2));
  writer.link(idle_loop_units(), gpu_address_ + pending_wait_);
}

void VivGcRing::emit_event(VivGcCommandWriter& writer, uint32_t event) const {
  if (options_.blt_events && identity_.has_blt_engine()) {
    writer.load_state(reg::kBltEnable, 1);
    if (options_.blt_cluster_mask != 0) writer.load_state(reg::kBltMultiClusterUnk14338, options_.blt_cluster_mask & 0xFFu);
    writer.load_state(reg::kGlEvent, reg::kGlEvent_EventId.place(event) | reg::kGlEvent_FromBlt.mask());
    writer.load_state(reg::kBltEnable, 0);
    return;
  }
  writer.load_state(reg::kGlEvent, reg::kGlEvent_EventId.place(event) | reg::kGlEvent_FromPe.mask());
  if (options_.extra_event_states) {
    static constexpr uint32_t kZeros[kExtraEventWrites] = {};
    writer.load_states(kExtraEventState, ArrayView<const uint32_t>(kZeros));
  }
}

void VivGcRing::emit_blt_bracket(VivGcCommandWriter& writer) const {
  writer.load_state(reg::kBltEnable, 1);
  writer.semaphore_stall(cmd::Unit::Fe, cmd::Unit::Blt);
  writer.load_state(reg::kBltEnable, 0);
}

void VivGcRing::emit_blt_resolve(VivGcCommandWriter& writer) const {
  writer.load_state(reg::kBltEnable, 1);
  writer.load_state(reg::kBltSetCommand, 1);
  writer.load_state(reg::kBltEnable, 0);
}

void VivGcRing::patch_wait_to_link(uint32_t prefetch_units, uint32_t target) {
  ArrayView<uint32_t> wait = memory_.subview(last_wait_ / 4, 2);
  store_word(wait, 1, target, false);
  publish(wait.subview(1, 1));
  store_word(wait, 0, cmd::header(cmd::Opcode::Link) | (prefetch_units & 0xFFFFu), true);
  publish(wait.subview(0, 1));
}

void VivGcRing::patch_wait_to_end() {
  ArrayView<uint32_t> wait = memory_.subview(last_wait_ / 4, 2);
  store_word(wait, 1, 0, false);
  publish(wait.subview(1, 1));
  store_word(wait, 0, cmd::header(cmd::Opcode::End), true);
  publish(wait.subview(0, 1));
}

bool VivGcRing::setup(uint32_t wait_cycles, const VivGcFlopReset* flop_reset) {
  ready_ = false;
  if (memory_.size() != kWords || (gpu_address_ & 7) != 0 || wait_cycles > 0xFFFF) [[unlikely]] return false;
  if (options_.commit_stamp_address != 0 && (!identity_.has(kMinor11_Fence64bit) || (options_.commit_stamp_address & 7) != 0)) [[unlikely]]
    return false;
  wait_cycles_ = wait_cycles;
  used_ = 0;
  pipe_ = Pipe::None;
  VivGcCommandWriter writer(memory_);
  if (flop_reset) {
    if (!flop_reset->prepared()) [[unlikely]] return false;
    flop_reset->emit(writer);
  }
  emit_idle_loop(writer, 0);
  if (!writer.ok()) [[unlikely]] return false;
  commit(writer, 0);
  setup_bytes_ = writer.bytes();
  last_wait_ = pending_wait_;
  ready_ = true;
  return true;
}

bool VivGcRing::start(VivGcHardware& hardware) {
  if (!ready_) [[unlikely]] return false;
  return hardware.start_fe(gpu_address_, start_prefetch());
}

bool VivGcRing::submit(const VivGcSubmission& s) {
  const uint64_t buffer_units = s.buffer.size() / 2;
  const bool pipe_ok = (s.pipe == Pipe::ThreeD && identity_.pipe_3d()) || (s.pipe == Pipe::TwoD && identity_.pipe_2d());
  if (!ready_ || !pipe_ok || s.event >= kEventCount || s.buffer.size() < 2 || (s.buffer.size() & 1) != 0 || buffer_units > 0xFFFF ||
      (s.buffer_gpu & 7) != 0) [[unlikely]]
    return false;
  const bool fence_wait = s.fence_wait.address != 0;
  if (fence_wait && (!identity_.has(kMinor11_Fence64bit) || (s.fence_wait.address & 7) != 0)) [[unlikely]] return false;

  // 1. The prologue: MMU flush, pipe switch, fence wait, LINK to the buffer.
  const bool switch_pipe = s.pipe != pipe_;
  const bool has_prologue = switch_pipe || fence_wait || s.flush.kind != VivGcMmuFlush::Kind::None;
  uint32_t prologue_offset = 0;
  uint32_t prologue_units = 0;
  if (has_prologue) {
    VivGcCommandWriter writer =
        reserve(1 + VivGcMmu::kV2FlushUnits + kPipeSwitchUnits + VivGcMmu::kPtaLoadUnits + kWaitFenceUnits, &prologue_offset);
    if (s.flush.kind == VivGcMmuFlush::Kind::V1) {
      VivGcMmu::emit_v1_flush(writer);
    } else if (s.flush.kind == VivGcMmuFlush::Kind::V2) {
      VivGcMmu::emit_v2_flush(writer, identity_.security, s.flush.switch_context, s.flush.pta_index, s.flush.mtlb);
    }
    if (switch_pipe) {
      // Flush what the old pipe wrote (nothing when none was selected since the reset), wait for it, then select.
      const uint32_t old_flush = pipe_ == Pipe::TwoD    ? flush(reg::kGlFlushCache_Pe2d)
                                 : pipe_ == Pipe::ThreeD ? flush(reg::kGlFlushCache_Depth) | flush(reg::kGlFlushCache_Color)
                                                         : 0u;
      writer.load_state(reg::kGlFlushCache, old_flush);
      writer.semaphore_stall(cmd::Unit::Fe, cmd::Unit::Pe);
      writer.load_state(reg::kGlPipeSelect, reg::kGlPipeSelect_Pipe.place(static_cast<uint32_t>(s.pipe)));
    }
    if (fence_wait) emit_wait_fence(writer, s.fence_wait.address, s.fence_wait.value, wait_cycles_);
    writer.link(static_cast<uint32_t>(buffer_units), s.buffer_gpu);
    if (!writer.ok()) [[unlikely]] return false;
    commit(writer, prologue_offset);
    prologue_units = writer.position() / 2;
  }

  // 2, 4. The return block.
  const bool blt = identity_.has_blt_engine();
  uint32_t return_offset = 0;
  VivGcCommandWriter ret = reserve((blt ? kReturnUnitsBlt : kReturnUnits) + kOptionUnits, &return_offset);
  if (s.pipe == Pipe::TwoD) {
    ret.load_state(reg::kGlFlushCache, flush(reg::kGlFlushCache_Pe2d));
  } else {
    ret.load_state(reg::kGlFlushCache, flush(reg::kGlFlushCache_Depth) | flush(reg::kGlFlushCache_Color) | flush(reg::kGlFlushCache_ShaderL1));
    ret.load_state(reg::kTsFlushCache, reg::kTsFlushCache_Flush.mask());
    if (blt) emit_blt_resolve(ret);
  }
  if (options_.snap_pages) ret.snap_pages();
  ret.semaphore_stall(cmd::Unit::Fe, cmd::Unit::Pe);
  if (blt) emit_blt_bracket(ret);
  const uint64_t stamp = commit_stamp_ + 1;
  if (options_.commit_stamp_address != 0) {
    if (options_.blt_events && blt) {
      emit_blt_fence_out(ret, options_.commit_stamp_address, stamp);
    } else {
      emit_fence_out(ret, options_.commit_stamp_address, stamp);
    }
  }
  emit_event(ret, s.event);
  emit_idle_loop(ret, return_offset);
  if (!ret.ok()) [[unlikely]] return false;

  // 3. The buffer's last 8 bytes: LINK back to the return block.
  VivGcCommandWriter tail(s.buffer.last(2));
  tail.link(ret.position() / 2, gpu_address_ + return_offset);
  if (!tail.ok()) [[unlikely]] return false;
  driver::dma_clean(s.buffer.cast<uint8_t>());
  commit(ret, return_offset);

  // 5. Splice: the FE spinning on the last WAIT jumps to the prologue or straight to the buffer.
  if (has_prologue) {
    patch_wait_to_link(prologue_units, gpu_address_ + prologue_offset);
  } else {
    patch_wait_to_link(static_cast<uint32_t>(buffer_units), s.buffer_gpu);
  }
  last_wait_ = pending_wait_;
  pipe_ = s.pipe;
  if (options_.commit_stamp_address != 0) commit_stamp_ = stamp;
  return true;
}

bool VivGcRing::sync_point(uint32_t event) {
  if (!ready_ || event >= kEventCount) [[unlikely]] return false;
  uint32_t offset = 0;
  VivGcCommandWriter writer = reserve(kSyncPointUnits + kOptionUnits, &offset);
  writer.load_state(reg::kGlEvent, reg::kGlEvent_EventId.place(event) | reg::kGlEvent_FromPe.mask());
  if (options_.extra_event_states) {
    static constexpr uint32_t kZeros[kExtraEventWrites] = {};
    writer.load_states(kExtraEventState, ArrayView<const uint32_t>(kZeros));
  }
  writer.end();
  emit_idle_loop(writer, offset);
  if (!writer.ok()) [[unlikely]] return false;
  commit(writer, offset);
  patch_wait_to_link(writer.position() / 2, gpu_address_ + offset);
  last_wait_ = pending_wait_;
  return true;
}

bool VivGcRing::restart_after_sync_point(VivGcHardware& hardware) {
  if (!ready_) [[unlikely]] return false;
  const uint32_t dma = hardware.read_fe(reg::kFeDmaAddress);
  return hardware.start_fe(sync_point_restart_address(dma), idle_loop_units());
}

bool VivGcRing::stop(VivGcHardware& hardware) {
  if (ready_) {
    if (pipe_ == Pipe::None) {
      patch_wait_to_end();   // nothing selected, nothing to flush
    } else {
      const bool blt = identity_.has_blt_engine();
      uint32_t offset = 0;
      VivGcCommandWriter writer = reserve((blt ? kStopUnitsBlt : kStopUnits) + kOptionUnits, &offset);
      writer.semaphore_stall(cmd::Unit::Fe, cmd::Unit::Pe);
      if (blt) emit_blt_bracket(writer);
      if (pipe_ == Pipe::ThreeD) {
        writer.load_state(reg::kGlFlushCache, flush(reg::kGlFlushCache_Depth) | flush(reg::kGlFlushCache_Color) | flush(reg::kGlFlushCache_Texture) |
                                                  flush(reg::kGlFlushCache_Texturevs) | flush(reg::kGlFlushCache_ShaderL2));
        writer.load_state(reg::kTsFlushCache, reg::kTsFlushCache_Flush.mask());
        if (blt) emit_blt_resolve(writer);
      } else {
        writer.load_state(reg::kGlFlushCache, flush(reg::kGlFlushCache_Pe2d));
      }
      if (options_.snap_pages) writer.snap_pages();
      writer.semaphore_stall(cmd::Unit::Fe, cmd::Unit::Pe);
      if (blt) emit_blt_bracket(writer);
      writer.end();
      if (!writer.ok()) [[unlikely]] {
        patch_wait_to_end();   // cannot happen with a 4 KiB ring; ending without the flush is still a stop
      } else {
        commit(writer, offset);
        patch_wait_to_link(writer.position() / 2, gpu_address_ + offset);
      }
    }
    ready_ = false;
  }
  return hardware.wait_idle(kStopTimeoutUs, kStopPollUs);
}

}  // namespace hardware::viv_gc
