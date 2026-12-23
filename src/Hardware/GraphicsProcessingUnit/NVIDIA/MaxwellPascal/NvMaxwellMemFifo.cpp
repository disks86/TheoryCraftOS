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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMemFifo.hpp"

namespace hardware::nv_maxwell {

NvMaxwellStatus nvmaxwell_memfifo_chip(const NvMaxwellChip& chip, nv_memfifo::NvMemFifoChip* out) {
  if (!out) [[unlikely]] return NvMaxwellStatus::BadArgument;
  nv_memfifo::NvMemFifoChip mf;
  if (!nv_memfifo::nvmf_describe_chip(chip.chipset, &mf)) [[unlikely]] return NvMaxwellStatus::Unsupported;
  const nv_memfifo::NvMemFifoGeneration want = chip.is_pascal() ? nv_memfifo::NvMemFifoGeneration::Pascal : nv_memfifo::NvMemFifoGeneration::Maxwell;
  if (mf.generation != want || mf.tegra != chip.tegra) [[unlikely]] return NvMaxwellStatus::Unsupported;
  *out = mf;
  return NvMaxwellStatus::Ok;
}

}  // namespace hardware::nv_maxwell
