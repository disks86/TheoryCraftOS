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

// The MMU of a Bifrost GPU (docs/Hardware/Arm/MaliBifrost.md section 9): the two page-table formats, the values of TRANSTAB, MEMATTR and TRANSCFG, the
// lock region, and the command sequences on one address space's registers.
//
//   MaliLpaeFormat format(coherent);                           // or MaliAarch64Format
//   driver::PageTableBuilder tables(allocator, format);
//   if (!tables.initialize(MaliLpaeFormat::shape())) ...
//   tables.map(va, pa, bytes, map_flag::kRead | map_flag::kWrite | map_flag::kCached);
//   MaliBifrostMmuHw mmu(registers, time);
//   const AsSetup setup = lpae_setup(tables.root(), coherent);
//   if (mmu.enable(as, setup) != MmuStatus::Ok) -> the MMU hung: reset the GPU
//   if (mmu.flush_range(as, va, bytes, reg::kAsCommandFlushPt) != MmuStatus::Ok) ...
//
// Who serializes what: one lock (the device's MMU lock, section 6 "Locking") is held around every command sequence of every address space; the
// interrupt routine of the "mmu" line reads and clears only the MMU_INT registers and the fault registers, which no sequence here writes.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PageTableBuilder.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostRegisters.hpp"

namespace hardware::mali_bifrost {

// The flags a mapping is made with (the `flags` of PageTableBuilder::map). Linux maps every buffer read, write and cached; executable is per buffer.
namespace map_flag {
inline constexpr uint64_t kRead = 1u << 0, kWrite = 1u << 1, kExecute = 1u << 2, kCached = 1u << 3;
inline constexpr uint64_t kDefault = kRead | kWrite | kCached;
}  // namespace map_flag

inline constexpr uint64_t kPageBytes = 4096;
inline constexpr uint64_t kBlockBytes = uint64_t{2} << 20;   // a level-2 block (2 MiB)

// --- Mali LPAE (section 9 "Mali LPAE page-table format"): four levels of 512 eight-byte entries from level 0 whatever the VA width, 48-bit input,
// 40-bit output. A leaf has bits 1:0 = 1 at every level (level 3 too); a table entry 3.
namespace lpae {
inline constexpr uint64_t kLeaf = 1, kTable = 3, kTypeMask = 3;
inline constexpr uint32_t kAttrIndexShift = 2;
inline constexpr uint64_t kRead = 1u << 6, kWrite = 1u << 7;
inline constexpr uint64_t kShareOuter = uint64_t{2} << 8;
inline constexpr uint64_t kExecuteNever = uint64_t{3} << 53;
inline constexpr uint64_t kAddressMask = 0x0000FFFFFFFFF000ull;   // bits 47:12
inline constexpr uint64_t kOutputLimit = uint64_t{1} << 40;
inline constexpr uint32_t kAttrNonCached = 0, kAttrCached = 1;
// MEMATTR: byte 0 = 0x88 (non-cached mappings), byte 1 = 0x8D (cached), byte 2 = 0x88.
inline constexpr uint64_t kMemattr = 0x0000000000888D88ull;
}  // namespace lpae

class MaliLpaeFormat final : public driver::IPageTableFormat {
 public:
  // `coherent`: the page-table walk sees the CPU's caches; otherwise every entry written is cleaned to memory.
  explicit MaliLpaeFormat(bool coherent = false) : coherent_(coherent) {}
  static driver::PageTableShape shape();
  uint64_t table_entry(uint64_t table_bus_address, uint32_t level) const override;
  uint64_t leaf_entry(uint64_t physical, uint64_t flags, uint32_t level) const override;
  bool present(uint64_t entry, uint32_t level) const override;
  bool is_block(uint64_t entry, uint32_t level) const override;
  uint64_t table_address(uint64_t entry, uint32_t level) const override;
  uint64_t leaf_address(uint64_t entry, uint32_t level) const override;
  void entries_written(ConstByteView entries, bool fresh) const override;
  bool coherent() const { return coherent_; }

 private:
  bool coherent_;
};

// --- The AArch64 4K stage-1 format (section 9 "AArch64 4K format"; the descriptor bits are the Arm architecture's): table entries and level-3 pages
// have bits 1:0 = 3, level-1 and level-2 blocks 1.
namespace aarch64 {
inline constexpr uint64_t kValid = 1, kTable = 3, kPage = 3, kBlock = 1, kTypeMask = 3;
inline constexpr uint32_t kAttrIndexShift = 2;
inline constexpr uint64_t kApUnprivileged = 1u << 6;   // AP[1]: the GPU's accesses are not privileged
inline constexpr uint64_t kApReadOnly = 1u << 7;       // AP[2]
inline constexpr uint64_t kShareOuter = uint64_t{2} << 8;
inline constexpr uint64_t kAccessFlag = 1u << 10;
inline constexpr uint64_t kPrivilegedExecuteNever = uint64_t{1} << 53, kUnprivilegedExecuteNever = uint64_t{1} << 54;
inline constexpr uint64_t kAddressMask = 0x0000FFFFFFFFF000ull;
inline constexpr uint64_t kOutputLimit = uint64_t{1} << 48;
// The MAIR the unit maps with: attribute 0 normal non-cacheable (0x44), attribute 1 normal write-back read/write-allocate (0xFF), matching the LPAE
// indices (0 non-cached, 1 cached).
inline constexpr uint64_t kMair = 0x000000000000FF44ull;
}  // namespace aarch64

class MaliAarch64Format final : public driver::IPageTableFormat {
 public:
  explicit MaliAarch64Format(bool coherent = false) : coherent_(coherent) {}
  // Four levels of 9 bits from level 0: a 48-bit input space.
  static driver::PageTableShape shape();
  uint64_t table_entry(uint64_t table_bus_address, uint32_t level) const override;
  uint64_t leaf_entry(uint64_t physical, uint64_t flags, uint32_t level) const override;
  bool present(uint64_t entry, uint32_t level) const override;
  bool is_block(uint64_t entry, uint32_t level) const override;
  uint64_t table_address(uint64_t entry, uint32_t level) const override;
  uint64_t leaf_address(uint64_t entry, uint32_t level) const override;
  void entries_written(ConstByteView entries, bool fresh) const override;

 private:
  bool coherent_;
};

// What enable() writes for an address space.
struct AsSetup {
  uint64_t transtab = 0;
  uint64_t memattr = 0;
  uint64_t transcfg = 0;
};
// Mali LPAE: TRANSTAB = root | READ_INNER | ADRMODE table walk (| SHARE_OUTER when the walk is coherent); MEMATTR 0x888D88; TRANSCFG 0 (LEGACY).
AsSetup lpae_setup(uint64_t root, bool coherent);
// AArch64 4K: TRANSTAB = root; TRANSCFG = ADRMODE 6 | INA_BITS(55 - va_bits) << 6 | PTW_MEMATTR write-back | PTW_RA (| PTW_SH outer when coherent);
// MEMATTR from kMair.
AsSetup aarch64_setup(uint64_t root, uint32_t va_bits, bool coherent);
// The MEMATTR value for a CPU-style MAIR (section 9): each of the eight bytes converted in place.
uint64_t memattr_from_mair(uint64_t mair, bool coherent);
uint8_t memattr_from_mair_byte(uint8_t mair, bool coherent);

// The AS_LOCKADDR value for [start, start + bytes) (section 9 "MMU command sequence"): the smallest naturally aligned power-of-two block of at least
// 32 KiB containing the range, w = max(fls64(start ^ (end - 1)), 15) - 1, start with bits [w-1:0] cleared, | w. The region is capped at 2^48 bytes,
// which covers every address the MMU translates (so "the whole space" is w = 47). `bytes` 0 is taken as 1.
uint64_t lock_region(uint64_t start, uint64_t bytes);

namespace mmu_timing {
inline constexpr uint64_t kIdleIntervalUs = 10, kIdleTimeoutUs = 100'000;   // AS_STATUS bit 0 clear
}

enum class MmuStatus : uint8_t {
  Ok,
  Timeout,   // AS_ACTIVE never cleared: the GPU hung; reset it
};

class MaliBifrostMmuHw {
 public:
  MaliBifrostMmuHw(driver::IRegisterSpace& registers, driver::ITimeSource& time) : registers_(registers), time_(time) {}
  MaliBifrostMmuHw(const MaliBifrostMmuHw&) = delete;
  MaliBifrostMmuHw& operator=(const MaliBifrostMmuHw&) = delete;

  // Waits for AS_STATUS bit 0 (AS_ACTIVE) to read 0, every 10 us for up to 100 ms.
  [[nodiscard]] MmuStatus wait_idle(uint32_t as);
  // LOCK of the range, then `operation` (FLUSH_PT after a page-table change, FLUSH_MEM before the table base changes), each after AS_ACTIVE cleared;
  // the flush ends the lock on Bifrost (no UNLOCK).
  [[nodiscard]] MmuStatus flush_range(uint32_t as, uint64_t start, uint64_t bytes, uint32_t operation);
  // Releases a locked range without flushing: LOCKADDR, then UNLOCK.
  [[nodiscard]] MmuStatus unlock_range(uint32_t as, uint64_t start, uint64_t bytes);
  // Section 9 "Enable an AS": FLUSH_MEM over the whole space, TRANSTAB, MEMATTR, TRANSCFG (LO then HI each), UPDATE, wait.
  [[nodiscard]] MmuStatus enable(uint32_t as, const AsSetup& setup);
  // "Disable an AS": FLUSH_MEM over the whole space, TRANSTAB 0, MEMATTR 0, TRANSCFG UNMAPPED, UPDATE, wait. Jobs still running there fault.
  [[nodiscard]] MmuStatus disable(uint32_t as);

  // The fault registers of an address space (section 14).
  struct Fault {
    uint32_t status = 0;
    uint64_t address = 0;
    uint32_t exception() const { return status & 0xFF; }
    uint32_t access() const { return (status >> 8) & 3; }
    uint32_t source() const { return status >> 16; }
    bool decoder() const { return (status & (1u << 10)) != 0; }
    // A translation fault at any level ((code & 0xF8) == 0xC0): the only kind a growable heap recovers from.
    bool translation() const { return (exception() & 0xF8) == 0xC0; }
  };
  Fault read_fault(uint32_t as);

 private:
  [[nodiscard]] MmuStatus command(uint32_t as, uint32_t value);
  [[nodiscard]] MmuStatus lock(uint32_t as, uint64_t start, uint64_t bytes);
  driver::IRegisterSpace& registers_;
  driver::ITimeSource& time_;
};

}  // namespace hardware::mali_bifrost
