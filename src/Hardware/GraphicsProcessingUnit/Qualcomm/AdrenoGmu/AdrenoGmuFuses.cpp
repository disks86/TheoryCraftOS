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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuFuses.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"

namespace hardware::adreno_gmu {

uint32_t gpu_init_request(const ChipInfo& chip) {
  return kGpuInitAlwaysEnable | kGpuInitTsenseEnable | (chip.clx ? kGpuInitClxEnable : 0u);
}

uint32_t gpu_init_request_kgsl(const ChipInfo& chip, bool bcl) { return gpu_init_request(chip) | (bcl ? kGpuInitBclEnable : 0u); }

SecureInitReport secure_init(AdrenoGmuRegisterMap& map, const ChipInfo& chip, IAdrenoGmuSecureWorld* secure, uint32_t request) {
  using namespace reg::cx_misc;
  SecureInitReport report;
  if (!(chip.flags & kFlagSecureInit)) {
    report.result = SecureInitReport::Result::NotNeeded;
    report.ray_tracing = (chip.flags & kFlagRayTracingAlways) != 0;
    return report;
  }
  if (!map.has_cx_misc()) [[unlikely]] {
    report.result = SecureInitReport::Result::NoCxMisc;
    return report;
  }
  if (secure && secure->present()) {
    report.called = true;
    report.call = secure->gpu_init_registers(request != 0 ? request : gpu_init_request(chip));
    if (report.call != SecureStatus::Ok) [[unlikely]] {
      report.result = SecureInitReport::Result::CallFailed;
      return report;
    }
    report.fuse_value = map.cx_misc_read(kCxMiscSwFuseValue);
    report.ray_tracing = kCxMiscSwFuseValue_Raytracing.take(report.fuse_value) != 0;
    return report;
  }
  // No secure world: the host may write the fuse register itself and enables every feature.
  map.cx_misc_write(kCxMiscSwFuseValue, kSoftwareFuseAll);
  report.wrote_fuse = true;
  report.fuse_value = kSoftwareFuseAll;
  report.ray_tracing = true;
  return report;
}

SpeedBinStatus read_speed_bin(AdrenoGmuRegisterMap& map, const ChipInfo& chip, const ConstByteView* cell, ArrayView<const SpeedBinEntry> list,
                              SpeedBin* out) {
  *out = SpeedBin{};
  if (cell) {
    if (cell->empty() || cell->size() > 4) [[unlikely]] return SpeedBinStatus::BadCell;
    uint32_t value = 0;
    for (uint64_t i = 0; i < cell->size(); ++i) value |= uint32_t{(*cell)[i]} << (8 * i);
    out->source = SpeedBin::Source::Nvmem;
    out->fuse = value;
  } else if ((chip.flags & kFlagSoftFuse) && map.has_cx_misc()) {
    using namespace reg::cx_misc;
    out->source = SpeedBin::Source::SoftFuse;
    out->fuse = kCxMiscSwFuseFreqLimitStatus_Finalfreqlimit.take(map.cx_misc_read(kCxMiscSwFuseFreqLimitStatus));
  } else {
    return SpeedBinStatus::Ok;   // no speed bin on this platform
  }
  for (const SpeedBinEntry& entry : list) {
    if (entry.fuse != out->fuse) continue;
    if (entry.speed_bin < 32) {
      out->known = true;
      out->speed_bin = entry.speed_bin;
      out->supported_hw = 1u << entry.speed_bin;
    }
    break;
  }
  out->reported = out->fuse != 0 ? static_cast<uint16_t>(out->fuse) : 0xffff;
  return SpeedBinStatus::Ok;
}

uint32_t read_slice_mask(AdrenoGmuRegisterMap& map, const ChipInfo& chip) {
  if (generation(chip) != Generation::A8xx || chip.max_slices == 0) return 0;
  const uint32_t all = chip.max_slices >= 32 ? 0xffffffffu : (1u << chip.max_slices) - 1;
  if (chip.family == Family::A8xxGen1 || !map.has_cx_misc()) return all;
  return all & map.cx_misc_read(reg::cx_misc::kCxMiscSliceEnableFinal);
}

uint32_t chip_id_with_slices(const ChipInfo& chip, uint32_t chip_id, uint32_t slice_mask) {
  if (generation(chip) != Generation::A8xx) return chip_id;
  const uint32_t slices = static_cast<uint32_t>(__builtin_popcount(slice_mask)) & 0xf;
  return (chip_id & ~0xf0u) | (slices << 4);
}

bool SystemProfiling::change(uint32_t old_value, uint32_t new_value, int* transition, int* keep_awake) {
  *transition = 0;
  *keep_awake = 0;
  if (old_value > 2 || new_value > 2) [[unlikely]] return false;
  const bool was = old_value != 0, is = new_value != 0;
  const bool was_awake = old_value == 2, is_awake = new_value == 2;
  if (was != is) {
    if (is) {
      *transition = holders_++ == 0 ? 1 : 0;
    } else if (holders_ != 0) {
      *transition = --holders_ == 0 ? -1 : 0;
    }
  }
  if (was_awake != is_awake) {
    if (is_awake) {
      *keep_awake = awake_++ == 0 ? 1 : 0;
    } else if (awake_ != 0) {
      *keep_awake = --awake_ == 0 ? -1 : 0;
    }
  }
  return true;
}

}  // namespace hardware::adreno_gmu
