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

// The memory of an Adreno A7xx (docs/Hardware/Qualcomm/AdrenoA7xx.md section 9):
//
//   AdrenoA7xxGpuMemory  9.1 and 9.2: the kernel (global) address space in TTBR1 of the GPU's context bank, from max(16 MiB, the aperture
//                        start), and the per-process spaces in TTBR0 from 4 GiB (the first one puts the bank into split mode; later ones are
//                        switched by the CP with CP_SMMU_TABLE_UPDATE, AdrenoA7xxSubmit). It is the adreno_gmu::IAdrenoGmuGpuMemory the kernel
//                        buffers, the SQE image and the power-up list are allocated from: each buffer is zeroed device memory of whole pages,
//                        mapped privileged, read-only or ordinary. The UCHE trap base (0x1fffffffff000) lies outside both spaces, so it is
//                        never mapped (initialize() refuses an input size for which it would not).
//   AdrenoA7xxGmuMemory  9.3: the GMU's own 2 GiB space (0 to 0x80000000) through TTBR0 of the GMU stream's context bank: every mapping at the
//                        exact GMU address adreno_gmu::AdrenoGmuBuffers asks for, write-combined (non-cacheable) or privileged for the GMU.
//
// The context banks belong to the system SMMU: its driver sets up the stream matching and gives this unit the bank's register window (an
// integration request in docs/Hardware/Status/Qualcomm/AdrenoA7xx.md). The GPU bank is programmed by adreno_cs::AdrenoCsContextBank; the GMU bank
// with the same register layout (5.6 of AdrenoCommandStream.md) for one TTBR0 table.
//
// Locking: both classes lock themselves (a kernel::Mutex): buffers may be allocated and released from any thread, never from an interrupt
// handler (allocation and the TLB flush wait). Lock order: this object, then the address space, then the context bank.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/PageTableBuilder.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSmmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuSecureWorld.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::adreno_a7xx {

// Section 9.1 and 17 (UCHE_TRAP_BASE).
inline constexpr uint64_t kUcheTrapBase = 0x1fffffffff000ull;
inline constexpr uint64_t kGpuPage = 4096;

// What the system SMMU hands over for the GPU's stream (section 4.3, 9.2).
struct GpuSmmuConfig {
  uint32_t ias = 48;            // the input address size of TTBR0 and TTBR1 (bit 48 selects TTBR1)
  bool coherent_walk = false;   // the walker snoops the CPU caches
  bool split = true;            // split TTBR0/TTBR1 tables; false: per-process spaces are 4 GiB (section 9.1)
};

enum class MemoryStatus : uint8_t {
  Ok,
  NoMemory,      // a page table or a buffer could not be allocated
  BadConfig,     // an input size the format cannot walk, or one that would put the trap base inside a space
  NotReady,      // initialize() was not called or failed
  NotAttached,   // no context bank attached yet
  BankTimeout,   // the context bank's TLB flush did not complete
};
const char* memory_status_name(MemoryStatus status);

class AdrenoA7xxGpuMemory final : public adreno_gmu::IAdrenoGmuGpuMemory {
 public:
  AdrenoA7xxGpuMemory(allocators::IAllocator& allocator, const GpuSmmuConfig& config);
  ~AdrenoA7xxGpuMemory();
  AdrenoA7xxGpuMemory(const AdrenoA7xxGpuMemory&) = delete;
  AdrenoA7xxGpuMemory& operator=(const AdrenoA7xxGpuMemory&) = delete;

  // Allocates the kernel table.
  [[nodiscard]] MemoryStatus initialize();
  // Section 9.2: programs `bank` for the kernel table (TTBR1, TTBR0 walks off until the first process) and makes it the TLB every unmap
  // flushes. The bank must outlive this object or be detached first.
  [[nodiscard]] MemoryStatus attach(adreno_cs::AdrenoCsContextBank& bank, adreno_cs::FaultMode mode = adreno_cs::FaultMode::LinuxStall);
  void detach();
  bool attached() const { return bank_ != nullptr; }

  // A per-process space (section 9.1): from 4 GiB to the end of TTBR0 (4 GiB long without split tables). `user_managed`: the VM_BIND mode.
  // The first one is written into TTBR0 and puts the bank into split mode. Needs attach().
  [[nodiscard]] MemoryStatus create_process_space(bool user_managed, UniquePointer<adreno_cs::AdrenoCsAddressSpace>* out);
  // The PRR page for NULL mappings of later process spaces (section 17 HAS_PRR); 0: none.
  void set_prr_page(uint64_t physical) { prr_page_ = physical; }

  adreno_cs::VaRange kernel_range() const { return kernel_.range(); }
  adreno_cs::VaRange process_range() const;
  // The kernel table's TTBR value (ASID 0): the "global page table" of the preemption SMMU-info records (section 10.6).
  uint64_t kernel_ttbr() const { return kernel_.ttbr(0); }
  const adreno_cs::AdrenoCsAddressSpace& kernel_space() const { return kernel_; }
  uint32_t live_buffers() const;
  const GpuSmmuConfig& config() const { return config_; }

  // adreno_gmu::IAdrenoGmuGpuMemory. Every buffer is whole zeroed pages; the host view is `bytes` long.
  [[nodiscard]] bool allocate_read_only(uint64_t bytes, adreno_gmu::GpuBuffer* out) override;
  [[nodiscard]] bool allocate_writable(uint64_t bytes, bool privileged, adreno_gmu::GpuBuffer* out) override;
  void release(const adreno_gmu::GpuBuffer& buffer) override;

  // A buffer with explicit kMap* flags (adreno_cs::kMapReadOnly, kMapPrivileged, kMapCachedCoherent).
  [[nodiscard]] bool allocate(uint64_t bytes, uint32_t flags, adreno_gmu::GpuBuffer* out);

 private:
  struct Allocation {
    driver::DmaBuffer memory;
    uint64_t gpu_address = 0;
  };
  allocators::IAllocator& allocator_;
  GpuSmmuConfig config_;
  adreno_cs::AdrenoCsAddressSpace kernel_;
  mutable kernel::Mutex mutex_;
  Hive<Allocation> allocations_;
  adreno_cs::AdrenoCsContextBank* bank_ = nullptr;
  uint64_t prr_page_ = 0;
  bool ready_ = false;
};

class AdrenoA7xxGmuMemory final : public adreno_gmu::IAdrenoGmuMemory {
 public:
  static constexpr uint32_t kIas = 32;
  static constexpr uint64_t kSpaceEnd = 0x80000000ull;   // section 9.3: 0 to 0x80000000

  AdrenoA7xxGmuMemory(allocators::IAllocator& allocator, bool coherent_walk);
  ~AdrenoA7xxGmuMemory();
  AdrenoA7xxGmuMemory(const AdrenoA7xxGmuMemory&) = delete;
  AdrenoA7xxGmuMemory& operator=(const AdrenoA7xxGmuMemory&) = delete;

  [[nodiscard]] MemoryStatus initialize();
  // Programs the GMU stream's context bank for the table: MAIR0/1, TTBR0 = the table (ASID 0), TTBR1 = 0, TCR with T0SZ 32 and TTBR1 walks
  // off, CONTEXTIDR 0, SCTLR (M, CFIE: faults are reported, not stalled), then a whole-context TLB flush. Unmaps flush through it afterwards.
  [[nodiscard]] MemoryStatus attach(driver::IRegisterSpace& bank, driver::ITimeSource& time);
  void detach();
  uint64_t root() const { return builder_.root(); }
  uint32_t live_mappings() const;
  Optional<uint64_t> translate(uint32_t gmu_address) const;
  // The leaf entry of `gmu_address` (tests).
  [[nodiscard]] bool entry_for(uint32_t gmu_address, uint64_t* entry) const;

  // adreno_gmu::IAdrenoGmuMemory.
  [[nodiscard]] bool map(uint32_t gmu_address, uint32_t bytes, Access access, Mapping* out) override;
  void unmap(const Mapping& mapping) override;

 private:
  struct Region {
    driver::DmaBuffer memory;
    uint32_t gmu_address = 0, bytes = 0;
  };
  bool overlaps_locked(uint64_t start, uint64_t bytes) const;
  allocators::IAllocator& allocator_;
  bool coherent_walk_;
  adreno_cs::AdrenoCsLpaeFormat format_;
  driver::PageTableBuilder builder_;
  mutable kernel::Mutex mutex_;
  Hive<Region> regions_;
  UniquePointer<adreno_cs::AdrenoCsContextBank> bank_;
};

}  // namespace hardware::adreno_a7xx
