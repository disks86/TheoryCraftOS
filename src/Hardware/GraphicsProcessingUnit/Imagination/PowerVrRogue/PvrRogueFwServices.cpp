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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFwServices.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueRegisters.hpp"

namespace hardware::pvr_rogue {

using fwif::RogueFwifGpuUtilFwcb;
using fwif::RogueFwifTimeCorr;

uint64_t read_gpu_timer(driver::IRegisterSpace& registers) {
  uint64_t raw = registers.read64(reg::kTimer);
  if (timer_read_torn(raw)) raw = registers.read64(reg::kTimer);   // cannot wrap again so soon
  return raw & kTimerValueMask;
}

namespace {
uint32_t entry_offset(uint32_t index) { return RogueFwifGpuUtilFwcb::time_corr.offset + (index % kTimeCorrEntries) * RogueFwifTimeCorr::kSize; }
}  // namespace

bool add_time_correlation(const PvrRogueFwObject& gpu_util, const TimeCorrelation& entry, uint32_t* sequence) {
  if (!gpu_util.valid()) [[unlikely]] return false;
  const uint32_t seq = gpu_util.read32(RogueFwifGpuUtilFwcb::time_corr_seq_count.offset);
  const uint32_t at = entry_offset(seq + 1);
  gpu_util.write64(at + RogueFwifTimeCorr::os_timestamp.offset, entry.os_timestamp_ns);
  gpu_util.write64(at + RogueFwifTimeCorr::os_mono_timestamp.offset, entry.os_mono_timestamp_ns);
  gpu_util.write64(at + RogueFwifTimeCorr::cr_timestamp.offset, entry.cr_timestamp & kTimerValueMask);
  gpu_util.write64(at + RogueFwifTimeCorr::cr_delta_to_os_delta_kns.offset, time_corr_delta_factor(entry.core_clock_hz));
  gpu_util.write32(at + RogueFwifTimeCorr::core_clock_speed.offset, entry.core_clock_hz);
  gpu_util.write32(at + RogueFwifTimeCorr::reserved.offset, 0);
  __atomic_thread_fence(__ATOMIC_RELEASE);   // the entry is in memory before the count that publishes it
  gpu_util.write32(RogueFwifGpuUtilFwcb::time_corr_seq_count.offset, seq + 1);
  if (sequence) *sequence = seq + 1;
  return true;
}

TimeCorrelation latest_time_correlation(const PvrRogueFwObject& gpu_util) {
  TimeCorrelation out;
  if (!gpu_util.valid()) [[unlikely]] return out;
  const uint32_t at = entry_offset(gpu_util.read32(RogueFwifGpuUtilFwcb::time_corr_seq_count.offset));
  out.os_timestamp_ns = gpu_util.read64(at + RogueFwifTimeCorr::os_timestamp.offset);
  out.os_mono_timestamp_ns = gpu_util.read64(at + RogueFwifTimeCorr::os_mono_timestamp.offset);
  out.cr_timestamp = gpu_util.read64(at + RogueFwifTimeCorr::cr_timestamp.offset);
  out.core_clock_hz = gpu_util.read32(at + RogueFwifTimeCorr::core_clock_speed.offset);
  return out;
}

MulticoreError read_multicore(driver::IRegisterSpace& registers, const PvrRogueDeviceInfo& info, MulticoreInfo* out) {
  *out = MulticoreInfo{};
  if (!info.has(Feature::GpuMulticoreSupport)) {
    out->core[0] = MulticoreCore{0, true, true, true, true, true};
    return MulticoreError::None;
  }
  const uint64_t width = info.value(Feature::XpuMaxRegbanksAddrWidth);
  if (!info.has(Feature::XpuMaxRegbanksAddrWidth) || width == 0 || width > 31) [[unlikely]] return MulticoreError::NoBankWidth;
  const uint32_t count = static_cast<uint32_t>(reg::kMulticoreSystem_GpuCount.take(registers.read32(reg::kMulticoreSystem)));
  if (count == 0 || count > kMaxMulticoreCores) [[unlikely]] return MulticoreError::TooManyCores;
  out->cores = count;
  out->bank_stride = 1u << width;
  out->read = true;
  const uint64_t window = registers.length();
  for (uint32_t i = 0; i < count; ++i) {
    MulticoreCore& core = out->core[i];
    const uint64_t at = uint64_t{i} * out->bank_stride + reg::kMulticoreGpu;
    if (at > window || window - at < 4) continue;   // outside the window the platform gave: not readable
    const uint32_t value = registers.read32(at);
    core.readable = true;
    core.id = static_cast<uint8_t>(reg::kMulticoreGpu_Id.take(value));
    core.primary = reg::kMulticoreGpu_CapabilityPrimary.take(value) != 0;
    core.compute = reg::kMulticoreGpu_CapabilityCompute.take(value) != 0;
    core.geometry = reg::kMulticoreGpu_CapabilityGeometry.take(value) != 0;
    core.fragment = reg::kMulticoreGpu_CapabilityFragment.take(value) != 0;
  }
  return MulticoreError::None;
}

const char* reg_config_error_name(RegConfigError error) {
  static constexpr const char* kNames[] = {"none", "lists enabled", "lists full", "type out of order", "bad type", "out of memory"};
  const uint32_t index = static_cast<uint32_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

RegConfigError PvrRogueRegConfigLists::check_add(RegConfigType type) const {
  if (static_cast<uint32_t>(type) >= static_cast<uint32_t>(RegConfigType::All)) [[unlikely]] return RegConfigError::BadType;
  if (enabled_) [[unlikely]] return RegConfigError::Enabled;
  if (records_.count() >= kRegConfigMaxRecords) [[unlikely]] return RegConfigError::Full;
  if (records_.count() != 0 && static_cast<uint32_t>(type) < static_cast<uint32_t>(records_[records_.count() - 1].type)) [[unlikely]] {
    return RegConfigError::OutOfOrder;
  }
  return RegConfigError::None;
}

RegConfigError PvrRogueRegConfigLists::add(RegConfigType type, const RegConfigRecord& record) {
  const RegConfigError error = check_add(type);
  if (error != RegConfigError::None) [[unlikely]] return error;
  if (!records_.push_back(Entry{type, record})) [[unlikely]] return RegConfigError::NoMemory;
  return RegConfigError::None;
}

uint32_t PvrRogueRegConfigLists::count(RegConfigType type) const {
  uint32_t n = 0;
  for (const Entry& entry : records_) n += entry.type == type;
  return n;
}

}  // namespace hardware::pvr_rogue
