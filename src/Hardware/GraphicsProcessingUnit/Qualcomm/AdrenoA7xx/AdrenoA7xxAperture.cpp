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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxAperture.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxRegisters.hpp"

namespace hardware::adreno_a7xx {

uint32_t aperture_value(Pipe pipe, uint8_t cluster) {
  return reg::gpu::kCpApertureCntlHost_Pipe.place(static_cast<uint32_t>(pipe)) | reg::gpu::kCpApertureCntlHost_Cluster.place(cluster);
}

void write_pipe(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipConfig& chip, Pipe pipe, uint32_t reg, uint32_t value) {
  if (!has_bv_pipe(chip)) {
    map.gpu_write(reg, value);
    return;
  }
  map.gpu_write(reg::gpu::kCpApertureCntlHost, aperture_value(pipe));
  map.gpu_write(reg, value);
  map.gpu_write(reg::gpu::kCpApertureCntlHost, 0);
}

uint32_t read_pipe(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipConfig& chip, Pipe pipe, uint32_t reg) {
  if (!has_bv_pipe(chip)) return map.gpu_read(reg);
  map.gpu_write(reg::gpu::kCpApertureCntlHost, aperture_value(pipe));
  const uint32_t value = map.gpu_read(reg);
  map.gpu_write(reg::gpu::kCpApertureCntlHost, 0);
  return value;
}

void write_both_pipes(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipConfig& chip, uint32_t reg, uint32_t value) {
  if (!has_bv_pipe(chip)) {
    map.gpu_write(reg, value);
    return;
  }
  map.gpu_write(reg::gpu::kCpApertureCntlHost, aperture_value(Pipe::Br));
  map.gpu_write(reg, value);
  map.gpu_write(reg::gpu::kCpApertureCntlHost, aperture_value(Pipe::Bv));
  map.gpu_write(reg, value);
  map.gpu_write(reg::gpu::kCpApertureCntlHost, 0);
}

}  // namespace hardware::adreno_a7xx
