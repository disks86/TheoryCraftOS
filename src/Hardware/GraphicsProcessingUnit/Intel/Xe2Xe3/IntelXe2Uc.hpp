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

// What the wave 1 GuC library (IntelUc) takes from the device, built on this unit's parts (docs/Hardware/Intel/Xe2Xe3.md 8, 9.2):
//
//   - IntelXe2UcGgtt: the IUcGgtt of GuCHuC.md 7.2. Every block is device-reachable system memory (DmaBuffer) mapped page by page
//     into a range of this unit's GGTT (IntelXe2Ggtt) with the write-back PAT index, the GGTT invalidated after every change (9.2);
//     the GSC's load buffer (UcMemoryPlace::Stolen) comes from the stolen-memory carve-out given as IXe2StolenMemory. "Device-local"
//     blocks are system memory too (see the status file: the GuC reaches both through the GGTT; no local-memory manager exists yet).
//   - IntelXe2UcForcewake: IUcForcewake over every well of one GT (IntelXe2Forcewake).
//
// Threading: allocate() and release() take one mutex; cpu_wrote() and device_wrote() only do cache maintenance on the caller's range.
// Not for interrupt context (the GGTT invalidation may wait for the GuC).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFrequency.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Forcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Ggtt.hpp"
#include "Kernel/Sync.hpp"
#include "Allocators/IAllocator.hpp"

namespace hardware::intel_xe2 {

// The graphics stolen memory (9.1) as the kernel's memory manager hands it out: a CPU mapping of a range and its address as a GGTT
// entry takes it (the DSM physical address on integrated parts).
struct Xe2StolenBlock {
  ByteView cpu;
  uint64_t address = 0;   // 4 KiB aligned
  uint64_t cookie = 0;
};
class IXe2StolenMemory {
 public:
  [[nodiscard]] virtual bool allocate(uint64_t bytes, Xe2StolenBlock* out) = 0;
  virtual void release(const Xe2StolenBlock& block) = 0;
  // Whether a GGTT entry for this memory has the device-memory bit (discrete parts: stolen lies in local memory).
  virtual bool device_memory() const = 0;

 protected:
  ~IXe2StolenMemory() = default;
};

class IntelXe2UcGgtt final : public intel_uc::IUcGgtt {
 public:
  static constexpr uint32_t kBlocks = 64;

  // `tlb`: the GuC path of the GGTT invalidation (may be null: MMIO only). `stolen` may be null: Stolen blocks are then refused.
  IntelXe2UcGgtt(IntelXe2Ggtt& ggtt, allocators::IAllocator& allocator, uint32_t write_back_pat, IXe2GucTlb* tlb,
                 IXe2StolenMemory* stolen)
      : ggtt_(ggtt), allocator_(allocator), pat_(write_back_pat), tlb_(tlb), stolen_(stolen) {}
  IntelXe2UcGgtt(const IntelXe2UcGgtt&) = delete;
  IntelXe2UcGgtt& operator=(const IntelXe2UcGgtt&) = delete;

  bool allocate(uint64_t bytes, intel_uc::UcMemoryPlace place, intel_uc::UcGgttBlock* out) override;
  void release(const intel_uc::UcGgttBlock& block) override;
  void cpu_wrote(ConstByteView range) override { driver::dma_clean(range); }
  void device_wrote(ConstByteView range) override { driver::dma_invalidate(range); }

  // The device is wedged: the GGTT invalidation is no longer attempted (9.2).
  void set_wedged(bool wedged) { __atomic_store_n(&wedged_, wedged, __ATOMIC_RELEASE); }
  uint32_t live() const;
  // The CPU view of `bytes` at a GGTT address inside one live block; empty otherwise (diagnostics and the host test's GuC model).
  ByteView at(uint64_t ggtt, uint64_t bytes) const;

 private:
  struct Block {
    driver::DmaBuffer memory;   // system memory blocks
    Xe2StolenBlock stolen;      // stolen blocks
    bool is_stolen = false;
    bool live = false;
    bool busy = false;   // being set up or taken down (the lock is not held meanwhile)
    uint64_t ggtt = 0;
    ByteView cpu;
  };

  void give_up(Block& block);

  IntelXe2Ggtt& ggtt_;
  allocators::IAllocator& allocator_;
  const uint32_t pat_;
  IXe2GucTlb* const tlb_;
  IXe2StolenMemory* const stolen_;
  mutable kernel::Mutex mutex_;
  Block blocks_[kBlocks];
  bool wedged_ = false;
};

class IntelXe2UcForcewake final : public intel_uc::IUcForcewake {
 public:
  IntelXe2UcForcewake(IntelXe2Forcewake& forcewake, Gt gt) : forcewake_(forcewake), gt_(gt) {}
  bool get_all() override { return forcewake_.get_all(gt_) == ForcewakeStatus::Ok; }
  void put_all() override { forcewake_.put_all(gt_); }

 private:
  IntelXe2Forcewake& forcewake_;
  const Gt gt_;
};

}  // namespace hardware::intel_xe2
