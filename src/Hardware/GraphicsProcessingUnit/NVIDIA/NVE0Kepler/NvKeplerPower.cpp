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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerPower.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconPower.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerBoot.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGrInit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerRegisters.hpp"

namespace hardware::nv_kepler {

namespace {

NvKeplerStatus from_falcon(nv_falcon::NvFalconStatus status) {
  switch (status) {
    case nv_falcon::NvFalconStatus::Ok: return NvKeplerStatus::Ok;
    case nv_falcon::NvFalconStatus::DeviceLost: return NvKeplerStatus::DeviceLost;
    case nv_falcon::NvFalconStatus::Timeout: return NvKeplerStatus::Timeout;
    case nv_falcon::NvFalconStatus::Unsupported: return NvKeplerStatus::Unsupported;
    case nv_falcon::NvFalconStatus::BadArgument: return NvKeplerStatus::BadArgument;
    default: return NvKeplerStatus::BadState;
  }
}

}  // namespace

NvKeplerStatus nvk_pgob_disable(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvKeplerChip& chip, NvKeplerPgob* out) {
  if (!out) [[unlikely]] return NvKeplerStatus::BadArgument;
  *out = NvKeplerPgob{};
  const bool gk104_family = chip.die == NvKeplerDie::Gk104 || chip.die == NvKeplerDie::Gk106 || chip.die == NvKeplerDie::Gk107;
  if (gk104_family) {
    const Optional<uint32_t> fuse = nvk_fuse_read(bar0, reg::kFusePgob);
    if (!fuse.has_value() || fuse.value() == 0xffffffffu) [[unlikely]] return NvKeplerStatus::DeviceLost;
    if ((fuse.value() & 1) == 0) return NvKeplerStatus::Ok;   // the board does not power-gate the GPCs
  }
  nv_falcon::NvFalconChip falcon_chip;
  if (!nv_falcon::nv_falcon_chip(chip.chipset, &falcon_chip)) [[unlikely]] return NvKeplerStatus::UnknownChip;
  nv_falcon::NvFalconPgobResult result;
  const NvKeplerStatus status = from_falcon(nv_falcon::nv_falcon_pgob(bar0, time, falcon_chip, false, true, &result));
  out->applied = result.applied;
  out->timeouts = result.timeouts;
  return status;
}

void nvk_fb_blcg(driver::IRegisterSpace& bar0, const NvKeplerChip& chip) { nvk_gr_load_mmio(bar0, chip.packs.fb_blcg); }

void nvk_elcg_enable(driver::IRegisterSpace& bar0, uint32_t engines) {
  engines &= kGateAll;
  for (uint32_t left = engines; left; left &= left - 1) {
    const uint32_t n = static_cast<uint32_t>(__builtin_ctz(left));
    (void)bar0.update32(reg::kThermEngineGating + n * 4, 0x0000ff00u, 0x00004500u);
  }
  bar0.write32(reg::kThermFecsIdleFilter, 0x00001000u);
  bar0.write32(reg::kThermHubmmuIdleFilter, 0x00001000u);
  for (uint32_t left = engines; left; left &= left - 1) {
    const uint32_t n = static_cast<uint32_t>(__builtin_ctz(left));
    (void)bar0.update32(reg::kThermEngineGating + n * 4, 0x000000ffu, 0x00000045u);
  }
}

void nvk_elcg_disable(driver::IRegisterSpace& bar0, uint32_t engines) {
  engines &= kGateAll;
  for (uint32_t left = engines; left; left &= left - 1) {
    const uint32_t n = static_cast<uint32_t>(__builtin_ctz(left));
    (void)bar0.update32(reg::kThermEngineGating + n * 4, 0x000000ffu, 0x00000054u);
  }
}

}  // namespace hardware::nv_kepler
