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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKiq.hpp"

namespace hardware::amd_core {

namespace {
constexpr uint32_t kFenceWords = 5;   // WRITE_DATA of the sequence to memory
constexpr uint32_t kPollStepUs = 10;
}  // namespace

template <class Emit>
KiqStatus AmdCoreKiq::run(uint32_t words, bool can_sleep, Emit&& emit) {
  if (!ring_.ready()) [[unlikely]] return KiqStatus::kNotReady;
  if (can_sleep) {
    lock_.lock();
  } else if (!lock_.try_lock()) [[unlikely]] {
    return KiqStatus::kBusy;
  }
  const Optional<uint64_t> sequence = fences_.next();
  uint32_t start = 0;
  if (!sequence || ring_.begin(words + kFenceWords, &start) != RingError::kNone) [[unlikely]] {
    lock_.unlock();
    return KiqStatus::kNoRoom;
  }
  AmdCorePm4Writer w(ring_.words(), start, words + kFenceWords, generation_);
  emit(w);
  w.kiq_fence(ring_.slot_address(ring_.fence_slot()), static_cast<uint32_t>(sequence.value()), false, 0);
  if (!w.ok()) [[unlikely]] {
    ring_.undo();
    lock_.unlock();
    return KiqStatus::kBadRequest;
  }
  ring_.commit(w.written());
  lock_.unlock();
  return wait(sequence.value(), can_sleep);
}

KiqStatus AmdCoreKiq::wait(uint64_t sequence, bool can_sleep) {
  if (fences_.wait(sequence, kPollUs, kPollStepUs) == driver::FenceStatus::Done) return KiqStatus::kOk;
  if (!can_sleep) [[unlikely]] return KiqStatus::kTimeout;
  for (uint32_t retry = 0; retry < kRetries; ++retry) {
    time_.delay_us(kSleepUs);
    fences_.process();
    if (fences_.signalled(sequence)) return KiqStatus::kOk;
  }
  return KiqStatus::kTimeout;
}

KiqStatus AmdCoreKiq::read_register(uint32_t reg, uint32_t* value, bool can_sleep) {
  AmdCoreWriteback& wb = ring_.writeback();
  const Optional<uint32_t> slot = wb.allocate();
  if (!slot) [[unlikely]] return KiqStatus::kNoWriteback;
  const uint64_t address = wb.gpu_address(slot.value());
  const KiqStatus status = run(6, can_sleep, [&](AmdCorePm4Writer& w) { w.copy_register_to_memory(reg, address); });
  if (status == KiqStatus::kOk) *value = wb.read(slot.value());
  // A request that timed out may still be carried out later: its slot is not handed out again.
  if (status != KiqStatus::kTimeout) wb.free(slot.value());
  return status;
}

KiqStatus AmdCoreKiq::write_register(uint32_t reg, uint32_t value, bool can_sleep) {
  return run(5, can_sleep, [&](AmdCorePm4Writer& w) { w.write_register(reg, value, CpEngine::kMe, true, true); });
}

KiqStatus AmdCoreKiq::write_then_wait(uint32_t write_reg, uint32_t wait_reg, uint32_t reference, uint32_t mask, bool can_sleep) {
  return run(kWriteWaitWords, can_sleep, [&](AmdCorePm4Writer& w) { w.write_then_wait(write_reg, wait_reg, reference, mask); });
}

KiqStatus AmdCoreKiq::invalidate_tlbs(uint32_t pasid, uint32_t flush_type, bool all_hub, bool can_sleep) {
  return run(2, can_sleep, [&](AmdCorePm4Writer& w) { w.invalidate_tlbs(pasid, flush_type, all_hub); });
}

KiqStatus AmdCoreKiq::set_resources(uint64_t queue_mask, uint64_t cleaner_shader_address) {
  return run(8, true, [&](AmdCorePm4Writer& w) { w.set_resources(queue_mask, cleaner_shader_address); });
}

KiqStatus AmdCoreKiq::map_queue(const MapQueue& queue) {
  return run(7, true, [&](AmdCorePm4Writer& w) { w.map_queues(queue); });
}

KiqStatus AmdCoreKiq::unmap_queue(const UnmapQueue& queue) {
  return run(6, true, [&](AmdCorePm4Writer& w) { w.unmap_queues(queue); });
}

KiqStatus AmdCoreKiq::query_status(uint32_t doorbell_slot, KiqEngine engine, uint64_t fence_address, uint64_t fence_value) {
  return run(7, true, [&](AmdCorePm4Writer& w) { w.query_status(doorbell_slot, engine, fence_address, fence_value); });
}

}  // namespace hardware::amd_core
