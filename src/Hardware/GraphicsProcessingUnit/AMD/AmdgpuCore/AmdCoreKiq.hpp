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

// The kernel interface queue (docs/Hardware/AMD/AmdgpuCore.md 6.8, 9.7, 10.7) of GC 9, 10 and the GC 11/12 parts without the unified MES:
// register reads (COPY_DATA into a write-back slot), writes (WRITE_DATA without address increment) and "write then wait" through the CP,
// the flush by PASID (INVALIDATE_TLBS), and the queue-management packets (SET_RESOURCES, MAP_QUEUES, UNMAP_QUEUES, QUERY_STATUS). Every
// request ends with a KIQ fence (WRITE_DATA of the sequence) that is polled for 5 ms, then, where sleeping is allowed, re-checked after
// 5 ms sleeps up to 1000 times; from an interrupt routine or during reset (can_sleep false) the request fails instead.
//
// Locking: the KIQ's own mutex covers the ring reservation and the packets (try_lock when the caller cannot sleep); the wait for the fence
// runs outside it. Each register read takes its own write-back slot.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_core {

enum class KiqStatus : uint8_t { kOk, kBusy, kNoRoom, kTimeout, kNoWriteback, kBadRequest, kNotReady };

class AmdCoreKiq {
 public:
  static constexpr uint32_t kPollUs = 5000;
  static constexpr uint32_t kSleepUs = 5000;
  static constexpr uint32_t kRetries = 1000;
  static constexpr uint32_t kWriteWaitWords = 32;   // 6.8: ring space of a write-then-wait

  // `ring` is the KIQ ring (type kKiq, initialized), `fences` the fence sequence on its fence slot.
  AmdCoreKiq(AmdCoreRing& ring, AmdCoreFences& fences, CpGeneration generation, driver::ITimeSource& time)
      : ring_(ring), fences_(fences), generation_(generation), time_(time) {}
  AmdCoreKiq(const AmdCoreKiq&) = delete;
  AmdCoreKiq& operator=(const AmdCoreKiq&) = delete;

  [[nodiscard]] KiqStatus read_register(uint32_t reg, uint32_t* value, bool can_sleep = true);
  [[nodiscard]] KiqStatus write_register(uint32_t reg, uint32_t value, bool can_sleep = true);
  [[nodiscard]] KiqStatus write_then_wait(uint32_t write_reg, uint32_t wait_reg, uint32_t reference, uint32_t mask, bool can_sleep = true);
  [[nodiscard]] KiqStatus invalidate_tlbs(uint32_t pasid, uint32_t flush_type, bool all_hub, bool can_sleep = true);
  [[nodiscard]] KiqStatus set_resources(uint64_t queue_mask, uint64_t cleaner_shader_address);
  [[nodiscard]] KiqStatus map_queue(const MapQueue& queue);
  [[nodiscard]] KiqStatus unmap_queue(const UnmapQueue& queue);
  // QUERY_STATUS writes `fence_value` to `fence_address` (8-byte aligned) once the KIQ processed everything before it.
  [[nodiscard]] KiqStatus query_status(uint32_t doorbell_slot, KiqEngine engine, uint64_t fence_address, uint64_t fence_value);

 private:
  template <class Emit>
  [[nodiscard]] KiqStatus run(uint32_t words, bool can_sleep, Emit&& emit);
  [[nodiscard]] KiqStatus wait(uint64_t sequence, bool can_sleep);

  AmdCoreRing& ring_;
  AmdCoreFences& fences_;
  CpGeneration generation_;
  driver::ITimeSource& time_;
  kernel::Mutex lock_;
};

}  // namespace hardware::amd_core
