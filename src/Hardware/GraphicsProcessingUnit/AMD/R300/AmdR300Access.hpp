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

// Register access of an R300-R500 Radeon (docs/Hardware/AMD/R300.md section 6): MMIO and the MM index pair, the PLL space with the R300
// A11 erratum, the PCIE space with the chip's index mask, the memory-controller space of every family, and the engine idle waits of
// 6.5 with the standard poll (read, then 1 us wait, at most 100000 times).
//
// Everything but the R420 group's MC pair (0x01F8/0x01FC) goes through RadeonKmsCore's AmdRadeonRegisterAccess, which holds one lock per
// index/data pair; the R420 pair has its own lock here. All of it runs in thread context: the interrupt routine reads its status
// registers with direct accesses (read_direct), which take no lock.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Family.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisterAccess.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_r300 {

// MMIO offsets used by the access layer (R300.md 5.1, 5.3).
namespace mmio {
inline constexpr uint32_t kPcieIndex = 0x0030, kPcieData = 0x0034;
inline constexpr uint32_t kMcStatus = 0x0150;
inline constexpr uint32_t kR420McIndex = 0x01F8, kR420McData = 0x01FC;
inline constexpr uint32_t kRbbmStatus = 0x0E40;
inline constexpr uint32_t kRbbmFifoMask = 0x7F;          // bits 6:0 free command FIFO entries (64 = empty)
inline constexpr uint32_t kRbbmCpBusy = 1u << 16;
inline constexpr uint32_t kRbbmGuiActive = 1u << 31;
}  // namespace mmio

// The result of a wait or a sequence.
enum class Wait : uint8_t { Ok, Timeout };

class AmdR300Access {
 public:
  // The standard poll of 6: 100000 iterations of read, then 1 us.
  static constexpr uint32_t kStandardPolls = 100000;
  static constexpr uint32_t kFifoEmpty = 64;

  // `mmio` is the register BAR (at least 64 KiB); `chip` and `time` outlive this object.
  AmdR300Access(driver::IRegisterSpace& mmio, const AmdR300Chip& chip, driver::ITimeSource& time);
  AmdR300Access(const AmdR300Access&) = delete;
  AmdR300Access& operator=(const AmdR300Access&) = delete;

  bool valid() const { return radeon_.valid(); }
  const AmdR300Chip& chip() const { return chip_; }
  driver::ITimeSource& time() { return time_; }
  amd_radeon::AmdRadeonRegisterAccess& radeon() { return radeon_; }

  // --- 6.1
  uint32_t read(uint32_t reg) { return radeon_.read(reg); }
  void write(uint32_t reg, uint32_t value) { radeon_.write(reg, value); }
  uint32_t update(uint32_t reg, uint32_t mask, uint32_t value) { return radeon_.update(reg, mask, value); }
  void set_bits(uint32_t reg, uint32_t bits) { (void)update(reg, bits, bits); }
  void clear_bits(uint32_t reg, uint32_t bits) { (void)update(reg, bits, 0); }
  // 8-bit accesses inside the aperture (GENMO_WT at 0x03C2, 9.2).
  uint8_t read8(uint32_t reg) { return mmio_.read8(reg); }
  void write8(uint32_t reg, uint8_t value) { mmio_.write8(reg, value); }
  // A direct access with no lock, for the interrupt routine (the offset must be inside the BAR).
  uint32_t read_direct(uint32_t reg) { return mmio_.read32(reg); }
  void write_direct(uint32_t reg, uint32_t value) { mmio_.write32(reg, value); }
  driver::IRegisterSpace& mmio() { return mmio_; }

  // --- 6.2
  uint32_t pll_read(uint32_t reg) { return radeon_.pll_read(reg); }
  void pll_write(uint32_t reg, uint32_t value) { radeon_.pll_write(reg, value); }
  uint32_t pll_update(uint32_t reg, uint32_t mask, uint32_t value) { return radeon_.pll_update(reg, mask, value); }

  // --- 6.3 (index masked with 0xFF before RV515, 0x7FF from RV515; no parking, no read-back)
  uint32_t pcie_read(uint32_t reg) { return radeon_.indexed_read(amd_radeon::IndexSpace::Pcie, reg); }
  void pcie_write(uint32_t reg, uint32_t value) { radeon_.indexed_write(amd_radeon::IndexSpace::Pcie, reg, value); }
  uint32_t pcie_update(uint32_t reg, uint32_t mask, uint32_t value) { return radeon_.indexed_update(amd_radeon::IndexSpace::Pcie, reg, mask, value); }

  // --- 6.4: the chip's MC space. On the R300 group (no indirect space) `reg` is an MMIO offset.
  uint32_t mc_read(uint32_t reg);
  void mc_write(uint32_t reg, uint32_t value);
  uint32_t mc_update(uint32_t reg, uint32_t mask, uint32_t value);

  // --- 6.5
  // The standard poll of `ready`: true as soon as it holds, false after kStandardPolls reads.
  template <typename Ready>
  [[nodiscard]] Wait poll(Ready&& ready) {
    for (uint32_t i = 0; i < kStandardPolls; ++i) {
      if (ready()) return Wait::Ok;
      time_.delay_us(1);
    }
    return Wait::Timeout;
  }
  // The register `reg` (MMIO) masked with `mask` equals `value`.
  [[nodiscard]] Wait poll_register(uint32_t reg, uint32_t mask, uint32_t value);
  // At least `entries` free command FIFO entries (RBBM_STATUS bits 6:0).
  [[nodiscard]] Wait wait_fifo(uint32_t entries);
  // FIFO empty, then GUI_ACTIVE (RBBM_STATUS bit 31) clear.
  [[nodiscard]] Wait wait_gui_idle();
  // CP busy (RBBM_STATUS bit 16) clear.
  [[nodiscard]] Wait wait_cp_idle();
  // The idle bit of the chip's MC status register set (5.3).
  [[nodiscard]] Wait wait_mc_idle();
  // The same with an explicit idle mask on the chip's MC status register (the extra RS400 wait of 7.2).
  [[nodiscard]] Wait wait_mc_idle_mask(uint32_t mask);

 private:
  driver::IRegisterSpace& mmio_;
  AmdR300Chip chip_;
  driver::ITimeSource& time_;
  amd_radeon::AmdRadeonRegisterAccess radeon_;
  kernel::Mutex r420_mc_lock_;
};

}  // namespace hardware::amd_r300
