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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxParams.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxGpu.hpp"

namespace hardware::adreno_a3xx {

using adreno_cs::uapi::Err;
using adreno_cs::uapi::Param;

adreno_cs::uapi::DeviceInfo msm_device_info(const ChipConfig& chip, const OperatingPoints& points, bool gmem_available, uint32_t speed_bin) {
  adreno_cs::uapi::DeviceInfo info;
  if (!chip.valid()) [[unlikely]] return info;
  info.gpu_id = chip.info->gpu_id;
  info.chip_id = chip.chip_id;
  info.speed_bin = speed_bin;
  info.gmem_bytes = gmem_available ? chip.info->gmem_bytes : 0;
  info.max_freq_hz = points.fastest();
  info.gmem_base = kMsmGmemBase;
  info.rings = 1;   // 10.1: one ring
  return info;
}

uint64_t AdrenoA3xxParamSource::global_faults() { return gpu_.faults(); }
uint64_t AdrenoA3xxParamSource::suspends() { return gpu_.suspends(); }

Err msm_get_param(const adreno_cs::uapi::ParamArgs& args, const adreno_cs::uapi::DeviceInfo& device, const adreno_cs::uapi::FileState& file,
                  adreno_cs::uapi::IParamSource& source, uint64_t* value) {
  switch (static_cast<Param>(args.param)) {
    case Param::GpuId:
    case Param::GmemSize:
    case Param::ChipId:
    case Param::MaxFreq:
    case Param::GmemBase:
    case Param::Priorities:
    case Param::PpPgtable:
    case Param::Faults:
    case Param::Suspends:
      return adreno_cs::uapi::get_param(args, device, file, source, value);
    case Param::Timestamp:   // 17: no always-on counter readout
    case Param::VaStart:     // 17: no per-process page tables
    case Param::VaSize:
    default:
      return Err::Inval;
  }
}

Err msm_set_param(const adreno_cs::uapi::ParamArgs& args, adreno_cs::uapi::FileState& file, AdrenoA3xxGpu* gpu, adreno_cs::uapi::SetAction* action) {
  *action = adreno_cs::uapi::SetAction::None;
  const Param param = static_cast<Param>(args.param);
  if (param == Param::EnVmBind) [[unlikely]] return Err::Inval;   // VM_BIND needs per-process page tables (9.1)
  if (param != Param::Sysprof) return adreno_cs::uapi::set_param(args, file, action);
  const uint32_t previous = file.sysprof;
  const Err checked = adreno_cs::uapi::set_param(args, file, action);
  if (checked != Err::Ok) [[unlikely]] return checked;
  if (gpu && !gpu->change_sysprof(previous, file.sysprof)) [[unlikely]] {
    file.sysprof = previous;
    *action = adreno_cs::uapi::SetAction::None;
    return Err::Busy;
  }
  return Err::Ok;
}

void msm_release_file(adreno_cs::uapi::FileState& file, AdrenoA3xxGpu* gpu) {
  if (file.sysprof != 0 && gpu) (void)gpu->change_sysprof(file.sysprof, 0);   // (false only if the counts were never taken: nothing to give back)
  file.sysprof = 0;
}

}  // namespace hardware::adreno_a3xx
