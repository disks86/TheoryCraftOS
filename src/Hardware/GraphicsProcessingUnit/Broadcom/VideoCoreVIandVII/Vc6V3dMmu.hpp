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

// The V3D MMU (docs/Hardware/Broadcom/VideoCoreVIandVII.md sections 5.3, 7.3, 9 and 14.3): the page-table entry format, the address space
// every buffer of the device lives in (one flat table of 1M 32-bit entries for the 4 GiB GPU space, a scratch page for faulting accesses, an
// allocator of GPU addresses that never hands out page 0), and the register sequences: bring-up, the cache and TLB flush, the widths of
// MMU_DEBUG_INFO, and taking a fault.
//
// Threading: none of these classes locks. The device serializes the address space (map/unmap allocate and must not run under a spin lock or in
// an interrupt routine); take_fault() only touches registers and may run in the fast interrupt routine.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/PageTableBuilder.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dRegisters.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::vc6_v3d {

inline constexpr uint32_t kPageShift = 12;
inline constexpr uint64_t kPageBytes = uint64_t{1} << kPageShift;
inline constexpr uint32_t kPageCount = 1u << 20;                       // 4 GiB / 4 KiB
inline constexpr uint64_t kTableBytes = uint64_t{kPageCount} * 4;      // 4 MiB
inline constexpr uint64_t kBigPageBytes = 64 * 1024;
inline constexpr uint64_t kSuperPageBytes = 1024 * 1024;
inline constexpr uint64_t kGpuSpaceBytes = uint64_t{1} << 32;
inline constexpr uint32_t kPteMaxPhysicalBits = 36;                    // 24-bit page frame numbers (section 4, "DMA addressing")
inline constexpr uint64_t kMmuTimeoutUs = 100'000;                     // section 9.3: Linux gives up after 100 ms
inline constexpr uint64_t kMmuPollUs = 10;

// Section 9.2. Flags of a leaf (the `flags` of PageTableBuilder::map): the PTE bits above the page frame number.
inline constexpr uint64_t kMapWriteable = reg::kPteWriteable;
inline constexpr uint64_t kMapBigPage = reg::kPteBigpage;
inline constexpr uint64_t kMapSuperPage = reg::kPteSuperpage;

class Vc6V3dPageFormat final : public driver::IPageTableFormat {
 public:
  constexpr Vc6V3dPageFormat() = default;
  uint64_t table_entry(uint64_t table_bus_address, uint32_t level) const override;   // one level: never called
  uint64_t leaf_entry(uint64_t physical, uint64_t flags, uint32_t level) const override;
  bool present(uint64_t entry, uint32_t level) const override;
  bool is_block(uint64_t entry, uint32_t level) const override;
  uint64_t table_address(uint64_t entry, uint32_t level) const override;
  uint64_t leaf_address(uint64_t entry, uint32_t level) const override;
  void entries_written(ConstByteView entries, bool fresh) const override;   // cleaned to memory: the walker does not see the CPU's caches
  static driver::PageTableShape shape();
};

enum class MmuStatus : uint8_t { Ok, CacheFlushTimeout, TlbClearTimeout, Dead };
const char* mmu_status_name(MmuStatus status);

// MMU_DEBUG_INFO (section 5.3): address widths in bits, limited by the page-table format (32 virtual, 36 physical).
struct MmuWidths {
  uint32_t version = 0;
  uint32_t va_bits = 32;
  uint32_t pa_bits = 32;
};

// One MMU fault as section 14.3 reports it.
struct MmuFault {
  reg::AxiClient client = reg::AxiClient::Unknown;
  uint32_t axi_id = 0;
  uint64_t address = 0;          // MMU_VIO_ADDR << (va_bits - 32)
  bool write_violation = false;  // hub MMU_WRV
  bool page_invalid = false;     // hub MMU_PTI
  bool cap_exceeded = false;     // hub MMU_CAP
  uint32_t control = 0;          // MMU_CTL as read (its latched status bits)
};

const char* axi_client_name(reg::AxiClient client);
// The client behind MMU_VIO_ID: the 4.x table for 4.1 and 4.2, the 7.1 table for 7.1; 3.3 has no published table (Unknown).
reg::AxiClient axi_client(uint32_t axi_id, uint32_t version);

class Vc6V3dMmu {
 public:
  Vc6V3dMmu(driver::IRegisterSpace& hub, driver::ITimeSource& time, uint32_t version) : hub_(hub), time_(time), version_(version) {}

  MmuWidths read_widths();
  // Section 7.3: base, control with every fault group's ABORT and INT, the illegal-address redirect, the cache enable, then a flush (9.3).
  [[nodiscard]] MmuStatus enable(uint64_t table_bus, uint64_t scratch_bus);
  // Section 9.3: the MMU cache flush, then the TLB clear, each waited for (100 ms).
  [[nodiscard]] MmuStatus flush();
  // Section 14.3 step 3: reads the faulting client and address and writes MMU_CTL back with its own value to clear the latched fault.
  // `hub_status` is the hub INT_STS value that reported it. Register accesses only: safe in the fast interrupt routine.
  MmuFault take_fault(uint32_t hub_status, uint32_t va_bits);
  // Turns translation off (MMU_CTL = 0, MMUC_CONTROL = 0): used when the device is let go.
  void disable();

 private:
  driver::IRegisterSpace& hub_;
  driver::ITimeSource& time_;
  uint32_t version_;
};

// The single GPU address space of the device (section 9.1): the table, the scratch page and the address allocator.
class Vc6V3dAddressSpace {
 public:
  static constexpr uint32_t kMaxMappings = 2048;

  enum class MapError : uint8_t { None, NotReady, BadRange, OutOfAddresses, OutOfMemory, BeyondPhysicalLimit };

  explicit Vc6V3dAddressSpace(allocators::IAllocator& allocator) : allocator_(allocator), tables_(allocator, format_) {}
  Vc6V3dAddressSpace(const Vc6V3dAddressSpace&) = delete;
  Vc6V3dAddressSpace& operator=(const Vc6V3dAddressSpace&) = delete;
  ~Vc6V3dAddressSpace() { shutdown(); }

  // Section 7.1 steps 4-5: the scratch page and the 4 MiB table, both below the 36-bit limit, and the allocator over pages 1 to 1048575. False
  // (nothing kept) when memory runs out or lies beyond the limit.
  [[nodiscard]] bool initialize();
  void shutdown();
  bool ready() const { return tables_.ready() && scratch_.valid(); }

  uint64_t table_bus() const { return tables_.root(); }
  uint64_t scratch_bus() const { return scratch_.bus(); }

  // Section 7.1 step 7: the physical width the MMU emits (30 + PA_WIDTH bits, at most 36). Memory above it is refused.
  void set_physical_bits(uint32_t bits) { physical_bits_ = bits < kPteMaxPhysicalBits ? bits : kPteMaxPhysicalBits; }
  uint32_t physical_bits() const { return physical_bits_; }
  // Section 9.2/9.4: big (64 KiB) and super (1 MiB) pages, used where the physical memory and the GPU address are both aligned. Off by default as in
  // Linux (its `super_pages` parameter); with it on, buffers of 1 MiB or more are placed 1 MiB aligned and of 64 KiB or more 64 KiB aligned.
  void set_large_pages(bool on) { large_pages_ = on; }
  bool large_pages() const { return large_pages_; }

  // Maps `bytes` (rounded up to whole pages) of physically contiguous memory at `physical` at a new GPU address. The caller flushes the MMU.
  [[nodiscard]] MapError map(uint64_t physical, uint64_t bytes, bool writeable, uint32_t* gpu_address);
  // Unmaps the mapping that starts at `gpu_address` and gives its addresses back. False if no mapping starts there. The caller flushes the MMU.
  [[nodiscard]] bool unmap(uint32_t gpu_address);

  Optional<uint64_t> translate(uint32_t gpu_address) const { return tables_.translate(gpu_address); }
  // The raw entry of the page that holds `gpu_address` (0 when unmapped).
  uint32_t entry(uint32_t gpu_address) const;
  uint32_t mapping_count() const { return mappings_; }

 private:
  [[nodiscard]] bool map_run(uint64_t gpu, uint64_t physical, uint64_t bytes, uint64_t flags);

  allocators::IAllocator& allocator_;
  Vc6V3dPageFormat format_;
  driver::PageTableBuilder tables_;
  driver::DmaBuffer scratch_;
  RangeAllocator<kMaxMappings> addresses_;
  uint32_t physical_bits_ = kPteMaxPhysicalBits;
  uint32_t mappings_ = 0;
  bool large_pages_ = false;
};

const char* map_error_name(Vc6V3dAddressSpace::MapError error);

}  // namespace hardware::vc6_v3d
