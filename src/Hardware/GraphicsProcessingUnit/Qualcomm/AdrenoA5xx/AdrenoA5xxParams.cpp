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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxParams.hpp"

namespace hardware::adreno_a5xx {

using adreno_cs::uapi::Err;
using adreno_cs::uapi::Param;

adreno_cs::uapi::DeviceInfo a5xx_device_info(const ChipInfo& chip, uint32_t chip_id, uint8_t highest_bank_bit, uint8_t soc_hbb, uint64_t fast_hz, uint32_t rings) {
  adreno_cs::uapi::DeviceInfo info;
  info.gpu_id = chip.gpu_id;
  info.chip_id = chip_id;   // the node's (the A530 has two)
  info.speed_bin = 0;   // only reported for parts without a GPU_ID (17)
  info.gmem_bytes = chip.gmem_bytes;
  info.max_freq_hz = fast_hz;
  info.gmem_base = kGmemBase;
  info.rings = rings;
  info.highest_bank_bit = highest_bank_bit;
  const bool ubwc = soc_hbb != 0;
  info.ubwc_swizzle = ubwc ? kUbwc1Swizzle : 0;
  info.macrotile_mode = 0;   // 4-channel (8-channel came with UBWC 3.1)
  info.uche_trap_base = kUcheTrapBase;
  info.raytracing = false;
  info.has_prr = false;
  info.aqe = false;
  return info;
}

Err AdrenoA5xxParams::get(const adreno_cs::uapi::ParamArgs& args, const adreno_cs::uapi::FileState& file, uint64_t* value) {
  return adreno_cs::uapi::get_param(args, info_, file, *this, value);
}

bool AdrenoA5xxParams::hold(bool on) {
  if (on) {
    if (holders_ == 0 && !device_.set_keep_powered(true)) [[unlikely]] return false;
    ++holders_;
    return true;
  }
  if (holders_ == 0) [[unlikely]] return true;
  --holders_;
  if (holders_ == 0) (void)device_.set_keep_powered(false);   // (only fails when the device stopped: nothing is held then)
  return true;
}

Err AdrenoA5xxParams::set(const adreno_cs::uapi::ParamArgs& args, adreno_cs::uapi::FileState& file, adreno_cs::uapi::SetAction* action) {
  *action = adreno_cs::uapi::SetAction::None;
  // 17: VM_BIND needs per-process page tables, which A5xx does not have. Turning it off (0) is what every file already is.
  if (args.pipe == adreno_cs::uapi::kPipe3d0 && static_cast<Param>(args.param) == Param::EnVmBind && args.value != 0) [[unlikely]] return Err::Inval;
  kernel::ScopedMutex guard(mutex_);
  adreno_cs::uapi::FileState changed = file;
  const Err e = adreno_cs::uapi::set_param(args, changed, action);
  if (e != Err::Ok) [[unlikely]] return e;
  if (*action == adreno_cs::uapi::SetAction::Sysprof) {
    const bool was = file.sysprof == kSysprofNoSuspend, now = changed.sysprof == kSysprofNoSuspend;
    if (was != now && !hold(now)) [[unlikely]] {
      *action = adreno_cs::uapi::SetAction::None;
      return Err::Busy;   // the GPU could not be powered (or the device does not run): nothing changed
    }
  }
  file = changed;
  return Err::Ok;
}

void AdrenoA5xxParams::close(adreno_cs::uapi::FileState& file) {
  kernel::ScopedMutex guard(mutex_);
  if (file.sysprof == kSysprofNoSuspend) (void)hold(false);
  file.sysprof = 0;
}

}  // namespace hardware::adreno_a5xx
