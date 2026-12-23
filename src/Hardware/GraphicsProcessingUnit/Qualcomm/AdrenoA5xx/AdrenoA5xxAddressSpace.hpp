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

// The GPU address space of an A5xx (docs/Hardware/Qualcomm/AdrenoA5xx.md 9 "GPU address space"): one table shared by every process and by the
// kernel's own buffers (no per-process tables, no CP_SMMU_TABLE_UPDATE, CP_CONTEXT_SWITCH_SMMU_INFO = 0), walked by the GPU's SMMU context bank
// through TTBR0, starting at 16 MiB so that the GMEM window (0x00100000) and the trap region stay free.
//
// Built on adreno_cs: AdrenoCsAddressSpace (the LPAE tables on driver::PageTableBuilder, the VA allocator, the TLB flush after every unmap) and
// AdrenoCsContextBank (the bank's registers). The space is adreno_cs's single-table kind, which hands out [16 MiB, 4 GiB - 4 KiB): the A5xx document
// lets the space run to the end of the SMMU aperture, which adreno_cs offers only as the TTBR1 half (whose addresses lie above the A5xx UCHE trap
// base). Status file: open gap and integration request.
//
// Locking: AdrenoCsAddressSpace locks itself; attach()/detach() run while nothing maps (start and stop of the device).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSmmu.hpp"

namespace hardware::adreno_a5xx {

inline constexpr uint64_t kGpuPageBytes = 4096;
inline constexpr uint64_t kGpuVaStart = 16ull << 20;   // max(16 MiB, aperture start): the aperture of a TTBR0 table starts at 0

enum class SpaceStatus : uint8_t { Ok, OutOfMemory, NotReady, BankTimeout, BadArgument };
const char* space_status_name(SpaceStatus status);

class AdrenoA5xxAddressSpace final : public IAdrenoA5xxGpuMap {
 public:
  // `coherent_walk`: the SMMU's table walker snoops the CPU caches (dma-coherent SMMU node), so table entries need no cleaning.
  AdrenoA5xxAddressSpace(allocators::IAllocator& allocator, bool coherent_walk)
      : coherent_walk_(coherent_walk), space_(allocator, adreno_cs::SpaceKind::Single32, 32, coherent_walk) {}
  ~AdrenoA5xxAddressSpace() = default;
  AdrenoA5xxAddressSpace(const AdrenoA5xxAddressSpace&) = delete;
  AdrenoA5xxAddressSpace& operator=(const AdrenoA5xxAddressSpace&) = delete;

  // Allocates the root table. Idempotent once it succeeded.
  [[nodiscard]] SpaceStatus initialize();
  bool ready() const { return space_.ready(); }
  // Programs `bank` for this table (TTBR0, TCR, MAIR, ACTLR, SCTLR with the fault mode, then a TLB flush) and makes every later unmap flush its TLB.
  // On a flush timeout the bank stays programmed but is not used for flushes.
  [[nodiscard]] SpaceStatus attach(adreno_cs::AdrenoCsContextBank& bank, adreno_cs::FaultMode mode = adreno_cs::FaultMode::LinuxStall);
  // Unmaps no longer flush a TLB (the bank is about to be reset or the SMMU powered down).
  void detach();
  bool attached() const { return bank_ != nullptr; }

  // IAdrenoA5xxGpuMap. The buffer must be whole pages at a page-aligned bus address (DmaBuffer rounds to its 4 KiB alignment), so that the GPU
  // never reaches memory beyond it. `flags` are kMapReadOnly / kMapPrivileged (section 9's attributes).
  [[nodiscard]] bool map(const driver::DmaBuffer& buffer, uint32_t flags, uint64_t* iova) override;
  [[nodiscard]] bool unmap(uint64_t iova) override;
  // The status of the last map()/unmap() that failed (for status texts).
  adreno_cs::VmStatus last_error() const { return last_error_; }

  // The table root (TTBR0 without ASID) and a lookup of the physical address behind a GPU address.
  uint64_t root() const { return space_.root(); }
  [[nodiscard]] Optional<uint64_t> translate(uint64_t iova) const { return space_.translate(iova); }
  [[nodiscard]] bool entry_for(uint64_t iova, uint64_t* entry, uint32_t* level) const { return space_.entry_for(iova, entry, level); }
  adreno_cs::VaRange range() const { return space_.range(); }

 private:
  bool coherent_walk_;
  adreno_cs::AdrenoCsAddressSpace space_;
  adreno_cs::AdrenoCsContextBank* bank_ = nullptr;
  adreno_cs::VmStatus last_error_ = adreno_cs::VmStatus::Ok;
};

}  // namespace hardware::adreno_a5xx
