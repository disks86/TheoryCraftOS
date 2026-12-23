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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiMaster.hpp"

namespace hardware::nv_fermi {

NvFermiDisplayClasses nvf_display_classes(NvFermiDisplayStyle style) {
  if (style == NvFermiDisplayStyle::Gf119) return {0x9070, 0x907d, 0x907c, 0x907e, 0x907b, 0x907a};
  return {0x8570, 0x857d, 0x857c, 0x857e, 0x857b, 0x857a};
}

NvFermiStatus nvf_display_identify(const NvFermiChip& chip, driver::IRegisterSpace& bar0, NvFermiDisplay* out) {
  *out = NvFermiDisplay{};
  out->style = chip.display;
  const NvFermiEngineFuses fuses = nvf_engine_fuses(bar0);
  if (fuses.raw == 0xffffffffu) [[unlikely]] return NvFermiStatus::NoDevice;
  if (fuses.display) {
    out->fused_off = true;   // (a board without display: an ordinary configuration)
    return NvFermiStatus::Ok;
  }
  const Optional<nv_evo::NvEvoChip> evo = nv_evo::nv_evo_identify_chipset(chip.chipset);
  if (!evo.has_value()) [[unlikely]] return NvFermiStatus::DeviceError;
  const nv_evo::NvEvoChip& e = evo.value();
  const NvFermiDisplayClasses c = nvf_display_classes(chip.display);
  const nv_evo::NvEvoFamily family = chip.display == NvFermiDisplayStyle::Gf119 ? nv_evo::NvEvoFamily::Evo2 : nv_evo::NvEvoFamily::Evo1;
  const bool same = e.family == family && e.classes.root == c.root && e.classes.core == c.core && e.classes.base == c.base &&
                    e.classes.overlay == c.overlay && e.classes.overlay_imm == c.overlay_imm && e.classes.cursor == c.cursor;
  if (!same) [[unlikely]] return NvFermiStatus::DeviceError;
  out->evo = e;
  out->present = true;
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_display_read_resources(driver::IRegisterSpace& bar0, NvFermiDisplay* display) {
  if (display->fused_off || display->evo.family == nv_evo::NvEvoFamily::None) [[unlikely]] return NvFermiStatus::Unsupported;
  nv_evo::NvEvoResources r;
  const nv_evo::NvEvoStatus status = nv_evo::nv_evo_read_resources(bar0, display->evo, r);
  if (status == nv_evo::NvEvoStatus::DeviceLost) [[unlikely]] return NvFermiStatus::NoDevice;
  if (status != nv_evo::NvEvoStatus::Ok) [[unlikely]] return NvFermiStatus::DeviceError;
  display->resources = r;
  display->resources_read = true;
  display->present = r.head_mask != 0 && (r.dac_mask | r.sor_mask | r.pior_mask) != 0;
  return NvFermiStatus::Ok;
}

}  // namespace hardware::nv_fermi
