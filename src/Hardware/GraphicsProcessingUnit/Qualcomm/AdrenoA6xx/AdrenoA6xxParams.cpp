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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxParams.hpp"

namespace hardware::adreno_a6xx {

using adreno_cs::uapi::Err;
using adreno_cs::uapi::Param;

ParamDevice param_device(const ChipInfo& chip, const Optional<UbwcProgram>& ubwc, const adreno_gmu::SpeedBin& bin, uint64_t max_freq_hz) {
  ParamDevice out;
  adreno_cs::uapi::DeviceInfo& d = out.info;
  const ChipEntry& entry = *chip.entry;
  d.gpu_id = entry.revn;
  d.chip_id = chip.chip_id;
  d.speed_bin = bin.reported;   // get_param places it in bits 47:32 when gpu_id is 0
  d.gmem_bytes = entry.gmem_bytes;
  d.max_freq_hz = max_freq_hz;
  d.gmem_base = gmem_base_parameter(entry);
  d.rings = 1;                  // one ring (10.1): PRIORITIES = 3
  d.uche_trap_base = kUcheTrapAddress;
  d.raytracing = false;
  d.has_prr = false;
  d.aqe = false;
  out.has_ubwc_config = ubwc.has_value();
  if (ubwc.has_value()) {
    d.highest_bank_bit = ubwc->highest_bank_bit;
    d.ubwc_swizzle = ubwc->swizzle;
    d.macrotile_mode = ubwc->macrotile_mode;
  }
  return out;
}

bool set_per_process_range(const ChipEntry& chip, uint32_t ias, adreno_cs::uapi::FileState* file) {
  uint64_t size = 0;
  if (!user_va_size(chip, ias, &size)) [[unlikely]] return false;
  file->per_process_vm = true;
  file->va_start = kUserVaStart;
  file->va_size = size;
  return true;
}

Err get_param(const adreno_cs::uapi::ParamArgs& args, const ParamDevice& device, const adreno_cs::uapi::FileState& file,
              adreno_cs::uapi::IParamSource& source, uint64_t* value) {
  if (args.pipe == adreno_cs::uapi::kPipe3d0 && !device.has_ubwc_config) {
    const Param param = static_cast<Param>(args.param);
    if (param == Param::HighestBankBit || param == Param::UbwcSwizzle || param == Param::MacrotileMode) [[unlikely]] return Err::NoEnt;
  }
  return adreno_cs::uapi::get_param(args, device.info, file, source, value);
}

}  // namespace hardware::adreno_a6xx
