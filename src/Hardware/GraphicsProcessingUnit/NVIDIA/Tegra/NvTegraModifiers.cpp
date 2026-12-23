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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraModifiers.hpp"

namespace hardware::nv_tegra {

Optional<NvTegraTiling> tiling_of_modifier(uint64_t modifier, const NvTegraSocInfo& soc) {
  NvTegraTiling tiling;
  if (modifier == kModifierLinear) return tiling;
  if ((modifier >> 56) != kModifierVendorNvidia) [[unlikely]] return Optional<NvTegraTiling>();
  if (modifier & kModifierSectorLayoutBit) {
    if (!supports_sector_layout(soc)) [[unlikely]] return Optional<NvTegraTiling>();
    tiling.gpu_sector_layout = true;
    modifier &= ~kModifierSectorLayoutBit;
  }
  if (modifier == kModifierTegraTiled) {
    if (tiling.gpu_sector_layout) [[unlikely]] return Optional<NvTegraTiling>();   // (the bit belongs to block-linear layouts)
    tiling.mode = NvTegraTilingMode::Tiled;
    return tiling;
  }
  for (uint32_t height = 0; height <= kMaxBlockHeightLog2; ++height) {
    if (modifier != modifier_16bx2_block(height)) continue;
    tiling.mode = NvTegraTilingMode::Block;
    tiling.value = height;
    return tiling;
  }
  return Optional<NvTegraTiling>();
}

uint64_t modifier_of_tiling(const NvTegraTiling& tiling) {
  switch (tiling.mode) {
    case NvTegraTilingMode::Pitch:
      return kModifierLinear;
    case NvTegraTilingMode::Tiled:
      return kModifierTegraTiled;
    case NvTegraTilingMode::Block:
      return modifier_16bx2_block(tiling.value) | (tiling.gpu_sector_layout ? kModifierSectorLayoutBit : 0);
  }
  return kModifierLinear;
}

Optional<NvTegraTiling> tiling_of_mode(uint32_t mode, uint32_t value) {
  NvTegraTiling tiling;
  switch (mode) {
    case static_cast<uint32_t>(NvTegraTilingMode::Pitch):
    case static_cast<uint32_t>(NvTegraTilingMode::Tiled):
      if (value != 0) [[unlikely]] return Optional<NvTegraTiling>();
      tiling.mode = static_cast<NvTegraTilingMode>(mode);
      return tiling;
    case static_cast<uint32_t>(NvTegraTilingMode::Block):
      if (value > kMaxBlockHeightLog2) [[unlikely]] return Optional<NvTegraTiling>();
      tiling.mode = NvTegraTilingMode::Block;
      tiling.value = value;
      return tiling;
    default:
      return Optional<NvTegraTiling>();
  }
}

}  // namespace hardware::nv_tegra
