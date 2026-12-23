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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiPmcInterrupt.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiMaster.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiRegisters.hpp"

namespace hardware::nv_fermi {

void nvf_pmc_interrupt_arm(driver::IRegisterSpace& bar0, uint32_t handled_mask) {
  bar0.write32(reg::kPmcIntrMask0, handled_mask);
  bar0.write32(reg::kPmcIntrMask1, 0);
  bar0.write32(reg::kPmcIntrEn0, 1);
  bar0.write32(reg::kPmcIntrEn1, 1);
}

void nvf_pmc_interrupt_disarm(driver::IRegisterSpace& bar0) {
  bar0.write32(reg::kPmcIntrEn0, 0);
  bar0.write32(reg::kPmcIntrEn1, 0);
  (void)bar0.read32(reg::kPmcIntrEn0);
}

NvFermiPmcInterrupt nvf_pmc_interrupt(const NvFermiChip& chip, driver::IRegisterSpace& bar0, uint32_t handled_mask, bool msi,
                                      INvFermiUnitInterruptHandler& handler) {
  NvFermiPmcInterrupt out;
  nvf_pmc_interrupt_disarm(bar0);
  out.stall = bar0.read32(reg::kPmcIntr0);
  out.nonstall = bar0.read32(reg::kPmcIntr1);
  if (out.stall == 0xffffffffu) [[unlikely]] {
    out.device_lost = true;
    return out;
  }
  out.dispatched = out.stall & handled_mask;
  for (uint32_t pending = out.dispatched; pending != 0; pending &= pending - 1) {
    handler.on_unit_interrupt(static_cast<uint32_t>(__builtin_ctz(pending)));
  }
  // A level-triggered source without a handler re-fires at once: take it out of the stall enables (14.1).
  out.masked = out.stall & ~handled_mask;
  if (out.masked != 0) [[unlikely]] bar0.update32(reg::kPmcIntrMask0, out.masked, 0);
  bar0.write32(reg::kPmcIntrEn0, 1);
  bar0.write32(reg::kPmcIntrEn1, 1);
  if (msi) nvf_msi_rearm(chip, bar0);
  return out;
}

}  // namespace hardware::nv_fermi
