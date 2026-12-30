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

// The SDMA block of the GC 11 bring-up (Navi3x.md 7.1 step 8) as amd_core::IAmdBlock for AmdCore's sequencer: the kernel queue (queue 0)
// of every SDMA 6 instance (10.7).
//
//   - sw_init: one GTT buffer with an 8 KiB ring per instance (AmdgpuCore.md 10.1 with 1024 dwords per submission and 2 submissions; the
//     document gives no SDMA value, see the GC block);
//   - hw_init: the AmdCore SDMA rings over that memory (doorbell index 0x100 + 10 x instance of 4.1, 64-bit write pointer in bytes, their
//     write-back slots taken now: AmdCore's teardown releases the write-back page between the hardware and the software fini), 10.7 steps
//     2 to 10 for each instance (sdma_start; the firmware is the PSP's, so step 1 does not apply), the NBIO route of the SDMA doorbells
//     with instance 0 (step 8, 15.1: 20 slots per instance), then the ring test of step 11 on each instance. A failure stops every
//     instance again, takes the route back and destroys the rings;
//   - suspend: the queues stopped (10.7 "Stop") and the rings marked not ready; resume: the rings' pointers zeroed and steps 2 to 11 again;
//   - hw_fini: as suspend, the route taken back, the rings destroyed; sw_fini: the ring memory given back.
//   Clock gating of SDMA is part of the GFX clock gating (SDMAn_RLC_CGCG_CTRL, 15.3) and its trap enables of 7.3 step 16 (14.5): the GC
//   block's. SDMA has no power gating of its own on GC 11 (15.3).
//
// Under SR-IOV the host starts SDMA (10.7 "not SR-IOV"): sdma_start answers kNotApplicable, which this block takes as done, and the
// ring tests still run.
//
// Not thread-safe: the device's bring-up thread runs the block with the GC lock rule of AmdNavi3xGc (the SDMA registers are in the GC
// register header and go through the GC block's AmdNavi3xGc).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xIhBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xNbio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSdma.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi3x {

enum class SdmaBlockStatus : uint8_t {
  kOk,
  kBadConfig,     // no doorbell BAR or NBIO, no instance or more than two
  kMemory,        // the ring memory could not be allocated (memory_status)
  kNoWriteback,   // no write-back page yet, or no free slot in it for a ring
  kNoObject,      // a ring object could not be allocated
  kStart,         // sdma_start refused or could not reach a register (sdma_status, failed_instance)
  kRoute,         // the NBIO doorbell route failed (nbio_status)
  kRingTest,      // a ring test failed (sdma_status, failed_instance)
  kNotReady,      // a stage ran out of order
  kReset,         // a queue reset request did not clear, or the engine soft reset failed (sdma_status)
};
const char* sdma_block_status_name(SdmaBlockStatus status);

struct SdmaBlockConfig {
  uint32_t instances = 0;                        // from IP discovery: 2 on the discrete chips, 1 on the APUs
  bool sriov = false;
  uint64_t usec_timeout_us = 100'000;            // the driver-wide timeout (QUEUE_HANG_COUNT, the ring test)
  driver::IRegisterSpace* doorbells = nullptr;   // BAR 2
  AmdNavi3xNbio* nbio = nullptr;
};

class AmdNavi3xSdmaBlock final : public amd_core::IAmdBlock {
 public:
  static constexpr uint32_t kMaxInstances = kMaxSdmaInstances;

  AmdNavi3xSdmaBlock(AmdNavi3xGc& gc, amd_core::AmdCoreMmio& mmio, AmdNavi3xMemory& memory, IIhWritebackSource& writeback,
                     driver::ITimeSource& time, allocators::IAllocator& allocator, const SdmaBlockConfig& config)
      : gc_(gc), mmio_(mmio), memory_(memory), writeback_(writeback), time_(time), allocator_(allocator), config_(config) {}
  ~AmdNavi3xSdmaBlock();
  AmdNavi3xSdmaBlock(const AmdNavi3xSdmaBlock&) = delete;
  AmdNavi3xSdmaBlock& operator=(const AmdNavi3xSdmaBlock&) = delete;

  amd_core::BlockGroup group() const override { return amd_core::BlockGroup::kSdma; }
  [[nodiscard]] bool sw_init() override;
  [[nodiscard]] bool hw_init() override;
  [[nodiscard]] bool late_init() override { return true; }
  void set_clock_gating(bool) override {}   // part of the GFX clock gating (header)
  void set_power_gating(bool) override {}   // none on GC 11 (15.3)
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  void hw_fini() override;
  void sw_fini() override;

  SdmaBlockStatus status() const { return status_; }
  SdmaStatus sdma_status() const { return sdma_status_; }
  NbioStatus nbio_status() const { return nbio_status_; }
  MemoryStatus memory_status() const { return memory_status_; }
  uint32_t failed_instance() const { return failed_instance_; }   // 0xFFFFFFFF: none
  bool running() const { return running_; }
  uint32_t instances() const { return config_.instances; }
  amd_core::AmdCoreRing* ring(uint32_t instance) { return instance < kMaxInstances ? rings_[instance].get() : nullptr; }
  // The CPU words of instance i's ring inside the ring memory (from sw_init on; the ring objects exist from hw_init on).
  ArrayView<uint32_t> ring_memory(uint32_t instance) const;

  // --- Recovery (15.4), on the recovery thread with the kernel ring schedulers stopped.
  // The per-queue reset of instance `instance`'s kernel queue (SDMAn_QUEUE_RESET_REQ, sdma_queue_reset), then the queue started again from
  // an empty ring (its write-back slots taken again, which must give the same fence slot; 10.7 steps 2 to 11). kNotReady when the block
  // does not run, kReset when the reset request did not clear, kStart / kRingTest as hw_init. The ring stays not ready on a failure.
  [[nodiscard]] bool reset_queue(uint32_t instance);
  // The SDMA engine soft reset of 15.4 on `instance` (sdma_soft_reset), then its queue started again as reset_queue() does.
  [[nodiscard]] bool soft_reset(uint32_t instance);
  const GttBuffer& memory() const { return ring_memory_; }
  static uint64_t ring_bytes();

 private:
  [[nodiscard]] bool fail(SdmaBlockStatus status) {
    status_ = status;
    return false;
  }
  [[nodiscard]] bool build_rings(amd_core::AmdCoreWriteback& wb);
  // Steps 2 to 11 on every instance; on a failure everything it started is stopped again.
  [[nodiscard]] bool start_all();
  [[nodiscard]] bool restart_instance(uint32_t instance);
  void stop_all();
  void destroy_rings();

  AmdNavi3xGc& gc_;
  amd_core::AmdCoreMmio& mmio_;
  AmdNavi3xMemory& memory_;
  IIhWritebackSource& writeback_;
  driver::ITimeSource& time_;
  allocators::IAllocator& allocator_;
  const SdmaBlockConfig& config_;
  GttBuffer ring_memory_;
  UniquePointer<amd_core::AmdCoreRing> rings_[kMaxInstances];
  bool sw_done_ = false, hw_done_ = false, running_ = false, routed_ = false;
  SdmaBlockStatus status_ = SdmaBlockStatus::kOk;
  SdmaStatus sdma_status_ = SdmaStatus::kOk;
  NbioStatus nbio_status_ = NbioStatus::kOk;
  MemoryStatus memory_status_ = MemoryStatus::kOk;
  uint32_t failed_instance_ = 0xFFFFFFFFu;
};

}  // namespace hardware::amd_navi3x
