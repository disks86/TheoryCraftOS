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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"

namespace hardware::amd_r600 {
namespace {

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Golden.inc"

constexpr uint32_t kPcieIndexMask = 0xFF;
constexpr uint32_t kMcAddressMask = r6::kMcIndex_McIndAddr.mask();   // bits 8:0
constexpr uint32_t kMcWriteEnable = r6::kMcIndex_McIndWrEn.mask();   // bit 9
constexpr uint32_t kMcIndexParkAfterWrite = 0x7F;                     // 6.4: what the write ends with

}  // namespace

AmdR600GoldenPlan golden_plan(const AmdR600Chip& chip) {
  AmdR600GoldenPlan plan;
  auto add = [&plan](ArrayView<const AmdR600GoldenEntry> table) { plan.tables[plan.count++] = table; };
  switch (chip.family()) {
    case Family::RV770:
      add(kR7xxGoldenRegisters);
      add(kR7xxGoldenDynGprRegisters);
      if (chip.rv770ce()) add(kRv770ceGoldenRegisters);
      else add(kRv770GoldenRegisters);
      add(kRv770MgcgInit);
      break;
    case Family::RV730:
      add(kR7xxGoldenRegisters);
      add(kR7xxGoldenDynGprRegisters);
      add(kRv730GoldenRegisters);
      add(kRv730MgcgInit);
      break;
    case Family::RV710:
      add(kR7xxGoldenRegisters);
      add(kR7xxGoldenDynGprRegisters);
      add(kRv710GoldenRegisters);
      add(kRv710MgcgInit);
      break;
    case Family::RV740:
      add(kRv740GoldenRegisters);
      add(kRv740MgcgInit);
      break;
    default: break;   // R6xx has no golden tables
  }
  return plan;
}

AmdR600Mmio::AmdR600Mmio(driver::IRegisterSpace& space, const AmdR600Chip& chip, driver::ITimeSource& time)
    : access_(space, chip.radeon(), time), chip_(chip), time_(time) {}

uint32_t AmdR600Mmio::pcie_port_read(uint32_t index) {
  driver::IRegisterSpace& bar = access_.space();
  kernel::ScopedMutex guard(pcie_lock_);
  bar.write32(r6::kPciePortIndex, index & kPcieIndexMask);
  (void)bar.read32(r6::kPciePortIndex);
  return bar.read32(r6::kPciePortData);
}

void AmdR600Mmio::pcie_port_write(uint32_t index, uint32_t value) {
  driver::IRegisterSpace& bar = access_.space();
  kernel::ScopedMutex guard(pcie_lock_);
  bar.write32(r6::kPciePortIndex, index & kPcieIndexMask);
  (void)bar.read32(r6::kPciePortIndex);
  bar.write32(r6::kPciePortData, value);
  (void)bar.read32(r6::kPciePortData);
}

uint32_t AmdR600Mmio::pcie_port_update(uint32_t index, uint32_t mask, uint32_t value) {
  driver::IRegisterSpace& bar = access_.space();
  kernel::ScopedMutex guard(pcie_lock_);
  bar.write32(r6::kPciePortIndex, index & kPcieIndexMask);
  (void)bar.read32(r6::kPciePortIndex);
  const uint32_t old = bar.read32(r6::kPciePortData);
  bar.write32(r6::kPciePortData, (old & ~mask) | (value & mask));
  (void)bar.read32(r6::kPciePortData);
  return old;
}

uint32_t AmdR600Mmio::mc_read(uint32_t index) {
  if (!chip_.igp() || !(chip_.is(Family::RS780) || chip_.is(Family::RS880))) [[unlikely]] {
    __atomic_fetch_add(&mc_misses_, 1, __ATOMIC_RELAXED);
    return 0xFFFFFFFFu;
  }
  driver::IRegisterSpace& bar = access_.space();
  kernel::ScopedMutex guard(mc_lock_);
  bar.write32(r6::kMcIndex, index & kMcAddressMask);
  const uint32_t value = bar.read32(r6::kMcData);
  bar.write32(r6::kMcIndex, 0);   // the address field cleared
  return value;
}

void AmdR600Mmio::mc_write(uint32_t index, uint32_t value) {
  if (!chip_.igp() || !(chip_.is(Family::RS780) || chip_.is(Family::RS880))) [[unlikely]] {
    __atomic_fetch_add(&mc_misses_, 1, __ATOMIC_RELAXED);
    return;
  }
  driver::IRegisterSpace& bar = access_.space();
  kernel::ScopedMutex guard(mc_lock_);
  bar.write32(r6::kMcIndex, (index & kMcAddressMask) | kMcWriteEnable);
  bar.write32(r6::kMcData, value);
  bar.write32(r6::kMcIndex, kMcIndexParkAfterWrite);
}

void AmdR600Mmio::apply_golden(ArrayView<const AmdR600GoldenEntry> table) {
  for (const AmdR600GoldenEntry& entry : table) {
    if (entry.mask == 0xFFFFFFFFu) {
      write(entry.reg, entry.value);
      continue;
    }
    write(entry.reg, (read(entry.reg) & ~entry.mask) | entry.value);   // the value is not masked (7.3)
  }
}

void AmdR600Mmio::apply_golden_registers() {
  const AmdR600GoldenPlan plan = golden_plan(chip_);
  for (uint32_t i = 0; i < plan.count; ++i) apply_golden(plan.tables[i]);
}

bool AmdR600Mmio::wait_mc_idle(uint64_t timeout_us) {
  driver::IRegisterSpace& bar = access_.space();
  return bar.poll32(r6::kSrbmStatus, kMcBusyMask, 0, time_, timeout_us, 1);
}

bool AmdR600Mmio::wait_gui_idle(uint64_t timeout_us) {
  driver::IRegisterSpace& bar = access_.space();
  return bar.poll32(r6::kGrbmStatus, r6::kGrbmStatus_GuiActive.mask(), 0, time_, timeout_us, 1);
}

}  // namespace hardware::amd_r600
