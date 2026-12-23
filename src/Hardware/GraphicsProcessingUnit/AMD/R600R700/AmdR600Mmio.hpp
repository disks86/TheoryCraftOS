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

// Register access of an R600/R700 (docs/Hardware/AMD/R600R700.md sections 4, 6 and 7.3): the register BAR with the MM_INDEX/MM_DATA
// fallback above the mapped size, the PCIe port, RCU and UVD context index/data pairs, the RS780/RS880 memory-controller pair, the
// golden-register tables, and the idle waits of 6.5.
//
// Direct accesses and the MM_INDEX path, and the RCU and UVD context pairs, are those of the RadeonKmsCore unit
// (amd_radeon::AmdRadeonRegisterAccess, the same protocol). The PCIe port pair and the RS780 memory-controller pair are done here,
// because this document's protocol differs from that unit's general one: the PCIe port index is masked to 8 bits and the data is read
// back after a write (6.2), and a memory-controller read ends by writing the index with the address field cleared (6.4). Golden tables
// are applied here too: their value is ORed in unmasked (7.3).
//
// Locking: each pair has its own kernel::Mutex, held from the index write to the last data access. Everything here runs in threads;
// the interrupt routine reads its status registers with read32() below 0x10000, which takes no lock.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisterAccess.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_r600 {

// One golden-register entry (7.3): reg = (reg & ~mask) | value, or a plain write of the value when the mask is all ones.
struct AmdR600GoldenEntry {
  uint32_t reg;
  uint32_t mask;
  uint32_t value;
};

// Section 7.3: the tables a chip uses, in order (empty for R6xx).
struct AmdR600GoldenPlan {
  ArrayView<const AmdR600GoldenEntry> tables[4];
  uint32_t count = 0;
};
AmdR600GoldenPlan golden_plan(const AmdR600Chip& chip);

// The default driver timeout of the waits of 6.5 (100 ms in Linux), polled every microsecond.
inline constexpr uint64_t kDefaultTimeoutUs = 100'000;

class AmdR600Mmio {
 public:
  // `space` is BAR 2; it must outlive this object.
  AmdR600Mmio(driver::IRegisterSpace& space, const AmdR600Chip& chip, driver::ITimeSource& time);
  AmdR600Mmio(const AmdR600Mmio&) = delete;
  AmdR600Mmio& operator=(const AmdR600Mmio&) = delete;

  // Section 4: BAR 2 covers at least 64 KiB.
  bool valid() const { return access_.valid(); }
  const AmdR600Chip& chip() const { return chip_; }
  driver::ITimeSource& time() { return time_; }
  amd_radeon::AmdRadeonRegisterAccess& radeon() { return access_; }
  driver::IRegisterSpace& space() { return access_.space(); }

  // 6.1 / section 4: below the mapped size directly, beyond it through MM_INDEX/MM_DATA.
  uint32_t read(uint32_t reg) { return access_.read(reg); }
  void write(uint32_t reg, uint32_t value) { access_.write(reg, value); }
  uint32_t update(uint32_t reg, uint32_t mask, uint32_t value) { return access_.update(reg, mask, value); }
  void set_bits(uint32_t reg, uint32_t bits) { (void)access_.update(reg, bits, bits); }
  void clear_bits(uint32_t reg, uint32_t bits) { (void)access_.update(reg, bits, 0); }

  // 6.2: PCIE_PORT_INDEX 0x38 = index & 0xFF, read back; then PCIE_PORT_DATA 0x3C read, or written and read back.
  uint32_t pcie_port_read(uint32_t index);
  void pcie_port_write(uint32_t index, uint32_t value);
  uint32_t pcie_port_update(uint32_t index, uint32_t mask, uint32_t value);
  // 6.3: RCU (index & 0x1FFF) and UVD context (index & 0x1FF) registers.
  uint32_t rcu_read(uint32_t index) { return access_.indexed_read(amd_radeon::IndexSpace::Rcu, index); }
  void rcu_write(uint32_t index, uint32_t value) { access_.indexed_write(amd_radeon::IndexSpace::Rcu, index, value); }
  uint32_t uvd_context_read(uint32_t index) { return access_.indexed_read(amd_radeon::IndexSpace::UvdContext, index); }
  void uvd_context_write(uint32_t index, uint32_t value) { access_.indexed_write(amd_radeon::IndexSpace::UvdContext, index, value); }
  // 6.4: the RS780/RS880 memory controller (MC_INDEX 0x28F8, address bits 8:0, write enable bit 9; MC_DATA 0x28FC). On other chips
  // the memory-controller registers are plain MMIO and these are not used: they answer all-ones / do nothing and count a miss.
  uint32_t mc_read(uint32_t index);
  void mc_write(uint32_t index, uint32_t value);
  uint32_t mc_misses() const { return __atomic_load_n(&mc_misses_, __ATOMIC_RELAXED); }

  // 7.3.
  void apply_golden(ArrayView<const AmdR600GoldenEntry> table);
  void apply_golden_registers();   // every table of golden_plan(chip), in order

  // 6.5: the waits, polled every microsecond. False when the condition did not come within `timeout_us`.
  [[nodiscard]] bool wait_mc_idle(uint64_t timeout_us = kDefaultTimeoutUs);
  [[nodiscard]] bool wait_gui_idle(uint64_t timeout_us = kDefaultTimeoutUs);
  // A read used only to post earlier writes (6.1).
  void posting_read(uint32_t reg) { (void)read(reg); }

  static constexpr uint32_t kMcBusyMask = 0x3F00;   // SRBM_STATUS bits 13:8

 private:
  amd_radeon::AmdRadeonRegisterAccess access_;
  AmdR600Chip chip_;
  driver::ITimeSource& time_;
  kernel::Mutex pcie_lock_;
  kernel::Mutex mc_lock_;
  uint32_t mc_misses_ = 0;
};

}  // namespace hardware::amd_r600
