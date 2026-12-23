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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Access.hpp"

namespace hardware::amd_r300 {
namespace {

constexpr uint32_t kR420McIndexMask = 0x7F, kR420McWriteEnable = 1u << 8;

amd_radeon::IndexSpace radeon_mc_space(McSpace space) {
  switch (space) {
    case McSpace::Rs400: return amd_radeon::IndexSpace::McRs400;
    case McSpace::Rs600: return amd_radeon::IndexSpace::McRs600;
    case McSpace::Rs690: return amd_radeon::IndexSpace::McRs690;
    default: return amd_radeon::IndexSpace::McRv515;
  }
}

}  // namespace

AmdR300Access::AmdR300Access(driver::IRegisterSpace& mmio, const AmdR300Chip& chip, driver::ITimeSource& time)
    : mmio_(mmio), chip_(chip), time_(time), radeon_(mmio, chip_.radeon(), time) {
  radeon_.set_pcie_index_mask(chip_.pcie_index_mask());
}

uint32_t AmdR300Access::mc_read(uint32_t reg) {
  switch (chip_.mc_space()) {
    case McSpace::Mmio: return read(reg);
    case McSpace::R420: {
      // 6.4: index & 0x7F into 0x01F8, read 0x01FC. The pair has no other user, so the lock covers both accesses.
      kernel::ScopedMutex guard(r420_mc_lock_);
      mmio_.write32(mmio::kR420McIndex, reg & kR420McIndexMask);
      return mmio_.read32(mmio::kR420McData);
    }
    default: return radeon_.indexed_read(radeon_mc_space(chip_.mc_space()), reg);
  }
}

void AmdR300Access::mc_write(uint32_t reg, uint32_t value) {
  switch (chip_.mc_space()) {
    case McSpace::Mmio: write(reg, value); return;
    case McSpace::R420: {
      kernel::ScopedMutex guard(r420_mc_lock_);
      mmio_.write32(mmio::kR420McIndex, (reg & kR420McIndexMask) | kR420McWriteEnable);
      mmio_.write32(mmio::kR420McData, value);
      return;
    }
    default: radeon_.indexed_write(radeon_mc_space(chip_.mc_space()), reg, value); return;
  }
}

uint32_t AmdR300Access::mc_update(uint32_t reg, uint32_t mask, uint32_t value) {
  switch (chip_.mc_space()) {
    case McSpace::Mmio: return update(reg, mask, value);
    case McSpace::R420: {
      kernel::ScopedMutex guard(r420_mc_lock_);
      mmio_.write32(mmio::kR420McIndex, reg & kR420McIndexMask);
      const uint32_t old = mmio_.read32(mmio::kR420McData);
      mmio_.write32(mmio::kR420McIndex, (reg & kR420McIndexMask) | kR420McWriteEnable);
      mmio_.write32(mmio::kR420McData, (old & ~mask) | (value & mask));
      return old;
    }
    default: return radeon_.indexed_update(radeon_mc_space(chip_.mc_space()), reg, mask, value);
  }
}

Wait AmdR300Access::poll_register(uint32_t reg, uint32_t mask, uint32_t value) {
  return poll([&] { return (read(reg) & mask) == value; });
}

Wait AmdR300Access::wait_fifo(uint32_t entries) {
  return poll([&] { return (read(mmio::kRbbmStatus) & mmio::kRbbmFifoMask) >= entries; });
}

Wait AmdR300Access::wait_gui_idle() {
  if (wait_fifo(kFifoEmpty) != Wait::Ok) [[unlikely]] return Wait::Timeout;
  return poll([&] { return (read(mmio::kRbbmStatus) & mmio::kRbbmGuiActive) == 0; });
}

Wait AmdR300Access::wait_cp_idle() { return poll([&] { return (read(mmio::kRbbmStatus) & mmio::kRbbmCpBusy) == 0; }); }

Wait AmdR300Access::wait_mc_idle() { return wait_mc_idle_mask(chip_.mc_idle_mask()); }

Wait AmdR300Access::wait_mc_idle_mask(uint32_t mask) {
  const uint32_t reg = chip_.mc_status_register();
  if (chip_.mc_status_in_mmio()) return poll([&] { return (read(reg) & mask) != 0; });
  return poll([&] { return (mc_read(reg) & mask) != 0; });
}

}  // namespace hardware::amd_r300
