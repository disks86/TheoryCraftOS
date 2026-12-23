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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xKiq.hpp"

namespace hardware::amd_navi1x {

namespace {
using amd_core::AmdCorePm4Writer;
using amd_core::CpEngine;
using amd_core::CpGeneration;
using amd_core::RingError;
constexpr uint32_t kWriteWords = 5;         // WRITE_DATA to a register
constexpr uint32_t kFenceWords = 5 + 5;     // WRITE_DATA to memory, and CPC_INT_STATUS when interrupting
constexpr uint32_t kPollStepUs = 10;
constexpr uint32_t kCpcIntStatus = reg::gc::kCpcIntCntl / 4 + 1;   // CPC_INT_STATUS follows CPC_INT_CNTL (0x1E55)
static_assert(kCpcIntStatus == reg::gc::kSegmentBases[0] + 0x1E55, "CPC_INT_STATUS, segment 0 word 0x1E55");
}  // namespace

void emit_register_write(AmdCorePm4Writer& w, RingKind kind, uint32_t reg, uint32_t value) {
  switch (kind) {
    case RingKind::kGfx: w.write_register(reg, value, CpEngine::kPfp, true, false); return;
    case RingKind::kCompute: w.write_register(reg, value, CpEngine::kMe, true, false); return;
    case RingKind::kKiq: w.write_register(reg, value, CpEngine::kMe, false, true); return;
  }
}

void emit_write_then_wait(AmdCorePm4Writer& w, RingKind kind, const CpFirmware& fw, uint32_t write_reg, uint32_t wait_reg, uint32_t reference,
                          uint32_t mask) {
  const CpEngine engine = kind == RingKind::kGfx ? CpEngine::kPfp : CpEngine::kMe;
  if (write_wait_combined(fw)) {
    w.write_then_wait(write_reg, wait_reg, reference, mask, kWaitInterval, engine);
    return;
  }
  // The separate wait compares against the masked reference: the written value (a TLB request) has bits outside the wait mask.
  emit_register_write(w, kind, write_reg, reference);
  w.wait_register(wait_reg, reference & mask, mask, amd_core::WaitFunction::kEqual, kWaitInterval, engine);
}

template <class Emit>
KiqStatus AmdNavi1xKiq::run(uint32_t words, bool can_sleep, Emit&& emit) {
  if (!ring_.ready()) [[unlikely]] return KiqStatus::kNotReady;
  if (can_sleep) {
    lock_.lock();
  } else if (!lock_.try_lock()) [[unlikely]] {
    return KiqStatus::kBusy;
  }
  const uint32_t fence_words = interrupt_ ? kFenceWords : kFenceWords - kWriteWords;
  const Optional<uint64_t> sequence = fences_.next();
  uint32_t start = 0;
  if (!sequence || ring_.begin(words + fence_words, &start) != RingError::kNone) [[unlikely]] {
    lock_.unlock();
    return KiqStatus::kNoRoom;
  }
  AmdCorePm4Writer w(ring_.words(), start, words + fence_words, CpGeneration::kGfx10);
  emit(w);
  const uint32_t value = static_cast<uint32_t>(sequence.value());
  w.write_memory(ring_.slot_address(ring_.fence_slot()), ArrayView<const uint32_t>(&value, 1));
  if (interrupt_) emit_register_write(w, RingKind::kKiq, kCpcIntStatus, kCpcIntStatusValue);
  if (!w.ok()) [[unlikely]] {
    ring_.undo();
    lock_.unlock();
    return KiqStatus::kBadRequest;
  }
  ring_.commit(w.written());
  lock_.unlock();
  return wait(sequence.value(), can_sleep);
}

KiqStatus AmdNavi1xKiq::wait(uint64_t sequence, bool can_sleep) {
  if (fences_.wait(sequence, amd_core::AmdCoreKiq::kPollUs, kPollStepUs) == driver::FenceStatus::Done) return KiqStatus::kOk;
  if (!can_sleep) [[unlikely]] return KiqStatus::kTimeout;
  for (uint32_t retry = 0; retry < amd_core::AmdCoreKiq::kRetries; ++retry) {
    time_.delay_us(amd_core::AmdCoreKiq::kSleepUs);
    fences_.process();
    if (fences_.signalled(sequence)) return KiqStatus::kOk;
  }
  return KiqStatus::kTimeout;
}

KiqStatus AmdNavi1xKiq::read_register(uint32_t reg, uint32_t* value, bool can_sleep) {
  amd_core::AmdCoreWriteback& wb = ring_.writeback();
  const Optional<uint32_t> slot = wb.allocate();
  if (!slot) [[unlikely]] return KiqStatus::kNoWriteback;
  const uint64_t address = wb.gpu_address(slot.value());
  const KiqStatus status = run(6, can_sleep, [&](AmdCorePm4Writer& w) { w.copy_register_to_memory(reg, address); });
  if (status == KiqStatus::kOk) *value = wb.read(slot.value());
  // A request that timed out may still be carried out later: its slot is not handed out again.
  if (status != KiqStatus::kTimeout) wb.free(slot.value());
  return status;
}

KiqStatus AmdNavi1xKiq::write_register(uint32_t reg, uint32_t value, bool can_sleep) {
  return run(kWriteWords, can_sleep, [&](AmdCorePm4Writer& w) { emit_register_write(w, RingKind::kKiq, reg, value); });
}

KiqStatus AmdNavi1xKiq::write_then_wait(uint32_t write_reg, uint32_t wait_reg, uint32_t reference, uint32_t mask, bool can_sleep) {
  return run(write_then_wait_words(firmware_), can_sleep, [&](AmdCorePm4Writer& w) {
    emit_write_then_wait(w, RingKind::kKiq, firmware_, write_reg, wait_reg, reference, mask);
  });
}

// 10.5 SET_RESOURCES as GC 10 sends it: word 1 is VMID_MASK 0 | QUEUE_TYPE 0 alone. amd_core's writer adds UNMAP_LATENCY 0xA, which
// AmdgpuCore.md gives for the later generations; Navi1x.md does not.
void emit_set_resources(AmdCorePm4Writer& w, uint64_t queue_mask, uint64_t cleaner_shader_address) {
  if ((cleaner_shader_address & 0xFF) != 0) [[unlikely]] {
    w.refuse();
    return;
  }
  const uint64_t cleaner = cleaner_shader_address >> 8;
  w.word(amd_core::pm4::type3_header(amd_core::packet::pm4_gfx10::set_resources::kOpcode, 6));
  w.word(0);
  w.word(static_cast<uint32_t>(queue_mask));
  w.word(static_cast<uint32_t>(queue_mask >> 32));
  w.word(static_cast<uint32_t>(cleaner));
  w.word(static_cast<uint32_t>(cleaner >> 32));
  w.word(0);
  w.word(0);
}

KiqStatus AmdNavi1xKiq::set_resources(uint64_t queue_mask, uint64_t cleaner_shader_address) {
  return run(8, true, [&](AmdCorePm4Writer& w) { emit_set_resources(w, queue_mask, cleaner_shader_address); });
}

KiqStatus AmdNavi1xKiq::map_queue(const amd_core::MapQueue& queue) {
  // 10.5: the ME field is 0 for compute ME 1 and 1 for ME 2; a graphics queue has 0. The caller names the micro engine itself.
  amd_core::MapQueue encoded = queue;
  if (queue.engine == amd_core::KiqEngine::kCompute) {
    if (queue.me != 1 && queue.me != 2) [[unlikely]] return KiqStatus::kBadRequest;
    encoded.me = queue.me - 1;
  } else if (queue.engine == amd_core::KiqEngine::kGfx) {
    if (queue.me != 0) [[unlikely]] return KiqStatus::kBadRequest;
  } else [[unlikely]] {
    return KiqStatus::kBadRequest;   // no MES on GC 10.1
  }
  return run(7, true, [&](AmdCorePm4Writer& w) { w.map_queues(encoded); });
}

KiqStatus AmdNavi1xKiq::unmap_queue(const amd_core::UnmapQueue& queue) {
  return run(6, true, [&](AmdCorePm4Writer& w) { w.unmap_queues(queue); });
}

KiqStatus AmdNavi1xKiq::query_status(uint32_t doorbell_slot, amd_core::KiqEngine engine, uint64_t fence_address, uint64_t fence_value) {
  return run(7, true, [&](AmdCorePm4Writer& w) { w.query_status(doorbell_slot, engine, fence_address, fence_value); });
}

KiqStatus AmdNavi1xKiq::invalidate_tlbs(uint32_t pasid, uint32_t flush_type, bool all_hub, bool can_sleep) {
  return run(2, can_sleep, [&](AmdCorePm4Writer& w) { w.invalidate_tlbs(pasid, flush_type, all_hub); });
}

amd_core::RingTestResult ring_test(amd_core::AmdCoreRing& ring, AmdNavi1xGc& gc) {
  return amd_core::ring_test_pm4(ring, gc.mmio(), CpGeneration::kGfx10, reg::gc::kScratchReg0 / 4, false);
}

}  // namespace hardware::amd_navi1x
