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

// One Gen2/Gen3 render engine brought up and kept running (docs/Hardware/Intel/Gen3.md 7, 9.6, 14, 15.2, 15.4): the initialization sequence
// of section 7 (steps 3 to 17) with its buffer allocations, the GGTT address space, submission with ring-space waits, completion and the
// software hang check with reset and recovery, suspend and resume (the resume subset of 7), and the orderly shutdown.
//
// Steps 1 and 2 (finding the devices, mapping the BARs, the DMA limit) belong to the device instance (IntelGen3Instance), which hands the
// mapped spaces in as DeviceParts.
//
// Locking: `submit_mutex_` serializes everything that writes the ring or the engine (submit, recovery, suspend, resume, shutdown) and the
// GGTT allocators; `poll_mutex_` serializes the interrupt work (poll()), which never sleeps. wait() holds neither while it sleeps. Order:
// submit_mutex_ before poll_mutex_.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Clocks.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Engine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Gtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Interrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Reset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Tiling.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::intel_gen3 {

// Maps a physical window the device needs after the BARs (the Gen3 flush page of 9.2), uncached. Null when it cannot be mapped. The window
// lives as long as the source.
class IIntelGen3Windows {
 public:
  virtual driver::IRegisterSpace* map(uint64_t physical, uint64_t bytes) = 0;

 protected:
  constexpr IIntelGen3Windows() = default;
  ~IIntelGen3Windows() = default;
};

struct DeviceParts {
  Chip chip;
  driver::IRegisterSpace* mmio = nullptr;              // MMADR
  driver::IRegisterSpace* gtt_table = nullptr;         // GTTADR (Gen3); MMADR on Gen2
  uint64_t gtt_table_offset = 0;                       // Gen2: 0x10000
  driver::IRegisterSpace* bridge = nullptr;            // 0:0.0 configuration space
  driver::IRegisterSpace* bridge_function1 = nullptr;  // 0:0.1 (85x)
  driver::IRegisterSpace* device_config = nullptr;     // 0:2.0 configuration space
  uint64_t aperture_bytes = 0;                         // the size of GMADR (Gen3)
  bool vtd_active = false;
  allocators::IAllocator* allocator = nullptr;
  driver::ITimeSource* time = nullptr;
  IIntelGen3BusSpace* bus_space = nullptr;             // may be null (integration request 3)
  IIntelGen3Windows* windows = nullptr;
  IIntelGen3DisplayInterrupts* display_interrupts = nullptr;   // may be null (no display code bound)
  IIntelGen3DisplayReset* display_reset = nullptr;
  IIntelGen3FenceOwner* fence_owner = nullptr;          // the memory manager; null: no fence is ever stolen
};
// Whether every part the device cannot run without is there (the optional ones are marked above).
bool device_parts_complete(const DeviceParts& parts);

// The step of section 7 that failed (for the instance's status text).
enum class DeviceStep : uint8_t {
  None, Memory, Mchbar, FlushPage, Gtt, GttEnable, Fences, ClockGating, Allocation, RingStart, FirstRequest, Resume,
};
const char* device_step_name(DeviceStep step);

class IntelGen3Device final : private IIntelGen3FenceOwner, private IIntelGen3Completion {
 public:
  static constexpr uint32_t kRingBytes = 16 * 1024;              // 7 step 14
  static constexpr uint64_t kFirstRequestTimeoutUs = 1'000'000;  // the self-test request of step 17 (the document gives no limit)
  static constexpr uint64_t kHangTimeoutUs = 2'000'000;          // 14.3 gives no value: see the status file
  static constexpr uint64_t kWaitPollUs = 100;
  static constexpr uint32_t kGuiltyRemembered = 16;

  explicit IntelGen3Device(const DeviceParts& parts);   // device_parts_complete(parts) must hold
  ~IntelGen3Device() { shutdown(); }
  IntelGen3Device(const IntelGen3Device&) = delete;
  IntelGen3Device& operator=(const IntelGen3Device&) = delete;

  // Section 7 steps 3 to 17. On failure everything done is undone and failed_step() names the step.
  [[nodiscard]] Status initialize();
  // The ring drained and stopped, interrupts off, every buffer unbound and freed, the flush page and the MCHBAR window given back. The
  // GTT stays enabled with the firmware's framebuffer entries as they were (the display may still scan out through them).
  void shutdown();
  // 15.4: waits up to `drain_timeout_us` for the ring to drain, stops it and masks interrupts. Timeout leaves the device running.
  [[nodiscard]] Status suspend(uint64_t drain_timeout_us);
  // 15.4 / 7 resume subset: steps 6 and 9 to 16, every GTT entry and every fence in use rewritten. The ring restarts empty.
  [[nodiscard]] Status resume();

  // One request (10.3), waiting up to `timeout_us` for ring space. Dead after a failed recovery.
  [[nodiscard]] Status submit(const BatchSubmit& batch, uint32_t* seqno, uint64_t timeout_us = 1'000'000);
  // Waits until request `seqno` completed, polling the interrupt work and the hang check. Ok, Timeout, Invalid when a hang recovery
  // abandoned the request, Dead when the device is lost.
  [[nodiscard]] Status wait(uint32_t seqno, uint64_t timeout_us);
  bool passed(uint32_t seqno) const { return engine_.passed(seqno); }
  // The interrupt work (14.2), from the fast routine of a shared INTx line or from the wait loops when there is none. True when the
  // interrupt was this device's.
  bool poll();

  // GGTT address space (9.2): [0, mappable) through the aperture, [mappable, total) above it. Page 0 and the firmware's framebuffer are
  // never handed out.
  [[nodiscard]] Optional<uint64_t> allocate_ggtt(uint64_t bytes, uint64_t alignment, bool mappable);
  void release_ggtt(uint64_t address);
  // A DMA buffer's pages bound at `ggtt` (cacheable). BadArgument outside the space.
  [[nodiscard]] Status bind_buffer(const driver::DmaBuffer& buffer, uint64_t ggtt);
  // Takes [address, address + bytes) out of the GGTT space for good (the memory manager's reserved low range). False unless all of it
  // is free and inside one part of the space.
  [[nodiscard]] bool reserve_ggtt(uint64_t address, uint64_t bytes);
  // Points `bytes` of entries from `ggtt` back at the scratch page (the binding must be idle on the GPU). BadArgument outside the table.
  [[nodiscard]] Status unbind(uint64_t ggtt, uint64_t bytes);
  // What the two allocators have free.
  uint64_t free_ggtt_bytes() const { return mappable_space_.free_bytes() + (layout_.address_space() > layout_.mappable_bytes() ? upper_space_.free_bytes() : 0); }
  // Where buffers the GPU reads must come from (7 step 2).
  driver::DmaZone dma_zone() const { return chip_.dma_address_bits() > 32 ? driver::DmaZone::Anywhere : driver::DmaZone::Below4G; }
  // The memory manager whose fences may be stolen (IntelGen3Gem); null: none is ever stolen. Set while no fence is held.
  void set_fence_owner(IIntelGen3FenceOwner* owner) { parts_.fence_owner = owner; }
  driver::ITimeSource& time() { return *parts_.time; }
  allocators::IAllocator& allocator() { return *parts_.allocator; }
  driver::IRegisterSpace& device_config() { return *parts_.device_config; }

  const Chip& chip() const { return chip_; }
  const MemoryLayout& memory() const { return layout_; }
  SwizzleModes swizzle() const { return swizzle_; }
  RenderClocks clocks() const { return clocks_; }
  DeviceStep failed_step() const { return failed_; }
  bool lost() const { return load(lost_); }
  uint64_t firmware_first() const { return keep_first_; }
  uint64_t firmware_count() const { return keep_count_; }
  uint32_t recoveries() const { return recoveries_; }
  IntelGen3Engine& engine() { return engine_; }
  IntelGen3Interrupts& interrupts() { return interrupts_; }
  IntelGen3Fences& fences() { return fences_; }
  IntelGen3Gtt& gtt() { return gtt_; }
  uint64_t kernel_batch_ggtt() const { return batch_ggtt_; }
  ByteView kernel_batch() { return batch_.view(); }

 private:
  bool revoke_fence(uint32_t owner) override { return parts_.fence_owner && parts_.fence_owner->revoke_fence(owner); }
  void complete() override {}   // completion is read from the status page by passed()

  [[nodiscard]] Status initialize_locked();
  void shutdown_locked();
  [[nodiscard]] Status reserve_range(uint64_t start, uint64_t end);
  void find_firmware_range();
  [[nodiscard]] Status allocate_buffers();
  [[nodiscard]] Status allocate_bound(driver::DmaBuffer& buffer, uint64_t bytes, bool mappable, uint64_t* ggtt);
  void release_bound(driver::DmaBuffer& buffer, uint64_t* ggtt);
  [[nodiscard]] Status first_request();
  [[nodiscard]] Status restart_hardware(bool resume);
  [[nodiscard]] Status recover_locked();
  bool was_abandoned(uint32_t seqno) const;

  DeviceParts parts_;
  Chip chip_;
  IntelGen3Mchbar mchbar_;
  IntelGen3ChipsetFlush flush_;
  IntelGen3Gtt gtt_;
  IntelGen3Interrupts interrupts_;
  IntelGen3Fences fences_;
  IntelGen3Engine engine_;
  IntelGen3HangCheck hang_check_{kHangTimeoutUs};
  MemoryLayout layout_;
  SwizzleModes swizzle_;
  RenderClocks clocks_;
  RangeAllocator<1024> mappable_space_;
  RangeAllocator<1024> upper_space_;
  driver::DmaBuffer status_, ring_, tlb_scratch_, batch_;
  uint64_t status_ggtt_ = 0, ring_ggtt_ = 0, tlb_ggtt_ = 0, batch_ggtt_ = 0;
  uint64_t keep_first_ = 0, keep_count_ = 0;
  uint32_t guilty_[kGuiltyRemembered] = {};
  uint32_t guilty_count_ = 0;
  uint32_t recoveries_ = 0;
  DeviceStep failed_ = DeviceStep::None;
  bool mchbar_on_ = false, flush_ready_ = false, gtt_ready_ = false, spaces_ready_ = false, hardware_started_ = false;
  // Read by poll() and wait() outside submit_mutex_: accessed atomically.
  bool running_ = false, suspended_ = false;
  bool error_pending_ = false;   // an instruction error was reported: recover at once
  bool lost_ = false;
  static bool load(const bool& flag) { return __atomic_load_n(&flag, __ATOMIC_ACQUIRE); }
  static void store(bool& flag, bool value) { __atomic_store_n(&flag, value, __ATOMIC_RELEASE); }
  kernel::Mutex submit_mutex_;
  kernel::Mutex poll_mutex_;
};

}  // namespace hardware::intel_gen3
