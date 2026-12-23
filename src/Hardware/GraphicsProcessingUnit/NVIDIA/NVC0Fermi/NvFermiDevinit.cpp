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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDevinit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosBoot.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosVga.hpp"

namespace hardware::nv_fermi {

NvFermiStatus nvf_needs_post(const NvFermiChip& chip, driver::IRegisterSpace& bar0, bool* needs_post) {
  if (bar0.read32(reg::kBoot0) == 0xffffffffu) [[unlikely]] return NvFermiStatus::NoDevice;
  nv_vbios::NvVbiosVga vga(bar0, chip.chipset);
  const nv_vbios::NvVbiosPostState state = nv_vbios::posted_state(bar0, vga, chip.chipset);
  *needs_post = state == nv_vbios::NvVbiosPostState::NeedsPost;
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_vpll_set(driver::IRegisterSpace& bar0, const nv_vbios::NvVbiosPllLimits& limits, uint32_t khz,
                           nv_vbios::NvVbiosPllCoefficients* out) {
  nv_vbios::NvVbiosPllCoefficients c;
  if (nv_vbios::pll_calc_gt215(limits, khz, true, &c) == 0) [[unlikely]] return NvFermiStatus::BadArgument;
  const nv_vbios::NvVbiosPllStatus status = nv_vbios::program_pll(bar0, nv_vbios::NvVbiosPllGeneration::Gf100, limits, c);
  if (status != nv_vbios::NvVbiosPllStatus::Ok) [[unlikely]] return NvFermiStatus::BadArgument;
  if (out != nullptr) *out = c;
  return NvFermiStatus::Ok;
}

}  // namespace hardware::nv_fermi
