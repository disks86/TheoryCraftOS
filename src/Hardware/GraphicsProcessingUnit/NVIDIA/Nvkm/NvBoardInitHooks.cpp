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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvBoardInitHooks.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvI2cEdid.hpp"

// After nouveau nvkm/subdev/i2c/base.c (nvkm_i2c_bus_find, nvkm_i2c_aux_find; MIT license), compared with Linux 7.2.

namespace hardware {
namespace nv {

namespace {
constexpr uint32_t kGf117 = 0xd7;   // gf117_i2c: GF119's buses, no hybrid pads and no AUX channels
}

II2cBus* NvBoardInitHooks::i2c_bus(uint8_t index) {
  if (index == kInitI2cPrimary || index == kInitI2cSecondary) index = board_.i2c_default[index == kInitI2cSecondary];
  const I2cRoute route = i2c_route(board_, index);
  if (!route.has_bus()) return nullptr;
  bus_.emplace(registers_, i2c_variant_for(chip_), route.drive, chip_.chipset == kGf117 ? kNoPad : route.pad);
  return bus_->valid() ? &*bus_ : nullptr;
}

IDpcdAux* NvBoardInitHooks::aux_channel(uint8_t i2c_index) {
  const I2cRoute route = i2c_route(board_, i2c_index);
  if (!route.has_aux() || chip_.chipset == kGf117) return nullptr;
  aux_.emplace(registers_, i2c_variant_for(chip_), route.aux);
  return aux_->valid() ? &*aux_ : nullptr;
}

}  // namespace nv
}  // namespace hardware
