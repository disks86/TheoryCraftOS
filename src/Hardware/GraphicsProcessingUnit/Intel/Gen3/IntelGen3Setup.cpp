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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Setup.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Registers.hpp"

namespace hardware::intel_gen3 {

Status clear_fences(const Chip& chip, driver::IRegisterSpace& mmio) {
  bool dead = false;
  for (uint32_t i = 0; i < chip.fence_count(); ++i) {
    mmio.write32(reg::fence(i), 0);
    dead |= mmio.read32(reg::fence(i)) == 0xFFFFFFFFu;
  }
  return dead ? Status::Dead : Status::Ok;
}

uint32_t clear_error_state(const Chip& chip, driver::IRegisterSpace& mmio) {
  if (chip.gen3()) mmio.write32(reg::kPgtblEr, 0);
  mmio.write32(reg::kIpeir, 0);
  mmio.write32(reg::kEir, 0);
  const uint32_t stuck = mmio.read32(reg::kEir);
  if (stuck != 0) {
    mmio.write32(reg::kEmr, mmio.read32(reg::kEmr) | stuck);
    mmio.write32(reg::kIir, reg::kIrqMasterError);
  }
  return stuck;
}

void idle_unused_rings(const Chip& chip, driver::IRegisterSpace& mmio) {
  uint32_t bases[kMaxUnusedRings] = {};
  const uint32_t count = chip.unused_rings(bases);
  for (uint32_t i = 0; i < count; ++i) {
    mmio.write32(bases[i] + 0x3c, 0);   // CTL
    mmio.write32(bases[i] + 0x34, 0);   // HEAD
    mmio.write32(bases[i] + 0x30, 0);   // TAIL
    mmio.write32(bases[i] + 0x38, 0);   // START
  }
}

Status apply_clock_gating(const Chip& chip, driver::IRegisterSpace& mmio) {
  if (chip.gen3()) {
    const uint32_t state = mmio.read32(reg::kDState);
    if (state == 0xFFFFFFFFu) [[unlikely]] return Status::Dead;
    mmio.write32(reg::kDState, state | reg::kDStatePllD3Off | reg::kDStateGfxClockGating | reg::kDStateDotClockGating);
    if (chip.is(ChipClass::Pineview)) mmio.write32(reg::kEcoskpd, reg::masked_set(reg::kEcoGatingCxOnly));
    mmio.write32(reg::kEcoskpd, reg::masked_clear(reg::kEcoFlipDone));
    mmio.write32(reg::kInstpm, reg::masked_set(reg::kInstpmAgpBusyInterrupt));
    mmio.write32(reg::kMiArbState, reg::masked_set(reg::kArbRenderInLowPower));
    mmio.write32(reg::kMiArbState, reg::masked_set(reg::kArbDisplayTrickleFeedDisable));
    return Status::Ok;
  }
  if (chip.is(ChipClass::I85x) || chip.is(ChipClass::I865)) {
    mmio.write32(reg::kRenclkGateD1, 0x00000001);
    mmio.write32(reg::kMiState, (3u << 16) | reg::kMiStateAgpBusyInterrupt);   // bit 1 set, bit 0 clear
    mmio.write32(reg::kMemMode, reg::masked_set(reg::kMemModeTrickleFeedA));
    mmio.write32(reg::kScpd0, reg::masked_set(reg::kScpd0FbcIgnore3d));
    return Status::Ok;
  }
  // i830, 845G
  mmio.write32(reg::kMemMode, reg::masked_set(reg::kMemModeTrickleFeedA | reg::kMemModeTrickleFeedB));
  return Status::Ok;
}

}  // namespace hardware::intel_gen3
