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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

namespace hardware::nv_maxwell {
namespace {

// PMC_ENABLE may legitimately read all-ones (7.1 writes 0xffffffff to it), so an all-ones value there is only a lost device when
// PMC_BOOT_0, which never reads all-ones on a live chip, does too.
bool lost(driver::IRegisterSpace& bar0, uint32_t pmc_enable) {
  return nvmaxwell_is_dead(pmc_enable) && nvmaxwell_is_dead(bar0.read32(reg::kPmcBoot0));
}

}  // namespace

NvMaxwellStatus nvmaxwell_mc_init(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0) {
  if (nvmaxwell_is_dead(bar0.read32(reg::kPmcBoot0))) [[unlikely]] return NvMaxwellStatus::DeviceLost;
  bar0.write32(reg::kPmcEnable, 0xffffffffu);
  (void)bar0.read32(reg::kPmcEnable);   // section 6: the write must have reached the units
  if (chip.mc == NvMaxwellMc::Gp10b) bar0.write32(reg::kPmcElpgEnable, 0xffffffffu);
  if (chip.mc == NvMaxwellMc::Gk20a) {
    bar0.write32(reg::kPmcIntrMask, 0);
    bar0.write32(reg::kPmcIntrMask + 4, 0);
  } else {
    bar0.write32(reg::kPmcIntrEnClear, 0xffffffffu);
    bar0.write32(reg::kPmcIntrEnClear + 4, 0xffffffffu);
  }
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_pmc_disable(driver::IRegisterSpace& bar0, uint32_t bits) {
  if (bits == 0) [[unlikely]] return NvMaxwellStatus::BadArgument;
  const uint32_t old = bar0.update32(reg::kPmcEnable, bits, 0);
  if (lost(bar0, old)) [[unlikely]] return NvMaxwellStatus::DeviceLost;
  const uint32_t now = bar0.read32(reg::kPmcEnable);
  if (lost(bar0, now)) [[unlikely]] return NvMaxwellStatus::DeviceLost;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_pmc_enable(driver::IRegisterSpace& bar0, uint32_t bits) {
  if (bits == 0) [[unlikely]] return NvMaxwellStatus::BadArgument;
  const uint32_t old = bar0.update32(reg::kPmcEnable, bits, bits);
  if (lost(bar0, old)) [[unlikely]] return NvMaxwellStatus::DeviceLost;
  const uint32_t now = bar0.read32(reg::kPmcEnable);
  if (lost(bar0, now)) [[unlikely]] return NvMaxwellStatus::DeviceLost;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_pmc_reset(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t bits, uint64_t hold_us) {
  NvMaxwellStatus status = nvmaxwell_pmc_disable(bar0, bits);
  if (status != NvMaxwellStatus::Ok) [[unlikely]] return status;
  if (hold_us) time.delay_us(hold_us);
  return nvmaxwell_pmc_enable(bar0, bits);
}

NvMaxwellStatus nvmaxwell_gr_reset_quirk(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  if (chip.id != NvMaxwellChipId::Gp107 && chip.id != NvMaxwellChipId::Gp108) return NvMaxwellStatus::Ok;
  return nvmaxwell_pmc_reset(bar0, time, reg::kEnableGr, kGrResetQuirkUs);
}

void nvmaxwell_msi_rearm(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0) {
  switch (chip.msi_rearm) {
    case NvMaxwellMsiRearm::ConfigByte68: bar0.write8(reg::kMsiRearmByte, 0xff); return;
    case NvMaxwellMsiRearm::ConfigDword704: bar0.write32(reg::kMsiRearmDword, 0); return;
    case NvMaxwellMsiRearm::None: return;
  }
}

// ---- interrupts ----

void NvMaxwellInterrupts::publish_mask(uint32_t leaf) {
  // The allow mask is written whole from the published value, and written again if another thread published a new value meanwhile.
  uint32_t value = __atomic_load_n(&allowed_[leaf], __ATOMIC_ACQUIRE);
  for (;;) {
    bar0_.write32(reg::kPmcIntrMask + 4 * leaf, value);
    const uint32_t again = __atomic_load_n(&allowed_[leaf], __ATOMIC_ACQUIRE);
    if (again == value) return;
    value = again;
  }
}

void NvMaxwellInterrupts::set_pascal(uint32_t leaf) {
  uint32_t value = __atomic_load_n(&allowed_[leaf], __ATOMIC_ACQUIRE);
  bar0_.write32(reg::kPmcIntrEnSet + 4 * leaf, value);
  for (;;) {
    const uint32_t again = __atomic_load_n(&allowed_[leaf], __ATOMIC_ACQUIRE);
    if (again == value) return;
    // A block() ran between the load and the write: take away what it removed, give what it (or an allow()) added.
    if (const uint32_t removed = value & ~again) bar0_.write32(reg::kPmcIntrEnClear + 4 * leaf, removed);
    if (const uint32_t added = again & ~value) bar0_.write32(reg::kPmcIntrEnSet + 4 * leaf, added);
    value = again;
  }
}

void NvMaxwellInterrupts::allow(uint32_t leaf, uint32_t bits) {
  if (leaf >= 2 || bits == 0) [[unlikely]] return;
  (void)__atomic_fetch_or(&allowed_[leaf], bits, __ATOMIC_ACQ_REL);
  if (pascal_) bar0_.write32(reg::kPmcIntrEnSet + 4 * leaf, bits);
  else publish_mask(leaf);
}

void NvMaxwellInterrupts::block(uint32_t leaf, uint32_t bits) {
  if (leaf >= 2 || bits == 0) [[unlikely]] return;
  (void)__atomic_fetch_and(&allowed_[leaf], ~bits, __ATOMIC_ACQ_REL);
  if (pascal_) bar0_.write32(reg::kPmcIntrEnClear + 4 * leaf, bits);
  else publish_mask(leaf);
}

void NvMaxwellInterrupts::arm() {
  if (pascal_) {
    set_pascal(0);
    set_pascal(1);
    return;
  }
  bar0_.write32(reg::kPmcIntrEn, 1);
  bar0_.write32(reg::kPmcIntrEn + 4, 1);
  (void)bar0_.read32(reg::kPmcIntrEn);
}

void NvMaxwellInterrupts::hold_off() {
  if (pascal_) {
    bar0_.write32(reg::kPmcIntrEnClear, 0xffffffffu);
    bar0_.write32(reg::kPmcIntrEnClear + 4, 0xffffffffu);
    return;
  }
  bar0_.write32(reg::kPmcIntrEn, 0);
  bar0_.write32(reg::kPmcIntrEn + 4, 0);
  (void)bar0_.read32(reg::kPmcIntrEn);
}

NvMaxwellPending NvMaxwellInterrupts::begin_service() {
  hold_off();
  NvMaxwellPending pending;
  pending.leaf[0] = bar0_.read32(reg::kPmcIntr);
  pending.leaf[1] = bar0_.read32(reg::kPmcIntr + 4);
  if (nvmaxwell_is_dead(pending.leaf[0]) || nvmaxwell_is_dead(pending.leaf[1])) [[unlikely]] {
    pending.dead = true;
    pending.leaf[0] = pending.leaf[1] = 0;
  }
  return pending;
}

void NvMaxwellInterrupts::end_service() {
  arm();
  nvmaxwell_msi_rearm(chip_, bar0_);
}

NvMaxwellUnitsPending nvmaxwell_decode_pending(const NvMaxwellChip& chip, uint32_t pending, ArrayView<const uint8_t> engine_bits) {
  struct Fixed {
    uint32_t bits;
    NvMaxwellUnit unit;
    bool pascal_only;
  };
  static constexpr Fixed kFixed[] = {
      {reg::kIntrPfifo, NvMaxwellUnit::Pfifo, false},          {reg::kIntrReplayableFault, NvMaxwellUnit::ReplayableFault, true},
      {reg::kIntrTherm, NvMaxwellUnit::Therm, false},          {reg::kIntrPtimer, NvMaxwellUnit::Ptimer, false},
      {reg::kIntrGpioI2c, NvMaxwellUnit::GpioI2c, false},      {reg::kIntrPmu, NvMaxwellUnit::Pmu, false},
      {reg::kIntrLtc, NvMaxwellUnit::Ltc, false},              {reg::kIntrDisp, NvMaxwellUnit::Disp, false},
      {reg::kIntrPfb, NvMaxwellUnit::Pfb, false},              {reg::kIntrPbus, NvMaxwellUnit::Pbus, false},
      {reg::kIntrPrivring, NvMaxwellUnit::Privring, false},    {reg::kIntrSoftware, NvMaxwellUnit::Software, true},
  };
  NvMaxwellUnitsPending out;
  uint32_t claimed = 0;
  const uint64_t engines = engine_bits.size() < 64 ? engine_bits.size() : 64;
  for (uint64_t i = 0; i < engines; ++i) {
    const uint8_t bit = engine_bits[i];
    if (bit > 31) continue;
    const uint32_t mask = 1u << bit;
    claimed |= mask;
    out.engines |= uint64_t{(pending & mask) != 0} << i;
  }
  const bool pascal = chip.is_pascal();
  for (const Fixed& fixed : kFixed) {
    if (fixed.pascal_only && !pascal) continue;
    if (fixed.bits & claimed) continue;   // PTOP's assignment wins over a fixed bit
    claimed |= fixed.bits;
    out.units |= uint32_t{(pending & fixed.bits) != 0} << static_cast<uint32_t>(fixed.unit);
  }
  out.unclaimed = pending & ~claimed;
  return out;
}

}  // namespace hardware::nv_maxwell
