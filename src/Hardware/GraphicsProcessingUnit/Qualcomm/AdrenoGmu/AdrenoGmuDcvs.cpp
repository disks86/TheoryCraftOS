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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuDcvs.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuMessages.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"

namespace hardware::adreno_gmu {

const char* dcvs_status_name(DcvsStatus status) {
  static constexpr const char* kNames[] = {"ok", "unchanged", "deferred", "not ready", "hfi failed", "oob failed", "refused", "bandwidth failed"};
  const auto index = static_cast<uint8_t>(status);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

void AdrenoGmuDcvs::bind(const Setup& setup) {
  setup_ = setup;
  gmu_scales_bandwidth_ = setup.chip && setup.bandwidth && adreno_gmu::gmu_scales_bandwidth(*setup.chip, *setup.bandwidth);
  known_ = false;
  // The current performance index starts at the top entry (section 7.1 step 2).
  if (setup.gpu && setup.gpu->count) {
    perf_index_ = setup.gpu->count - 1;
    current_hz_ = setup.gpu->entry[perf_index_].hz;
  }
}

DcvsStatus AdrenoGmuDcvs::set_frequency(uint64_t hz, bool suspended) {
  const FrequencyTable* gpu = setup_.gpu;
  if (!gpu || gpu->count == 0 || !setup_.chip || !setup_.map) [[unlikely]] return DcvsStatus::NotReady;
  // 1. Nothing to do for the frequency the GMU already has.
  if (known_ && hz == current_hz_) return DcvsStatus::Unchanged;
  // 2. The performance index (the last one when the table has no such frequency).
  uint32_t index = gpu->count - 1;
  for (uint32_t i = 0; i < gpu->count; ++i) {
    if (gpu->entry[i].hz == hz) {
      index = i;
      break;
    }
  }
  // 3. The bandwidth word, when the GMU votes bandwidth itself.
  uint32_t word = 0;
  if (gmu_scales_bandwidth_) {
    const uint32_t kbps = gpu->entry[index].peak_kbps;
    word = bandwidth_vote_word(*setup_.chip, setup_.bandwidth->index_of(kbps), kbps, setup_.bandwidth->max_kbps());
  }
  // 4. Remember; a suspended GPU gets it at the next resume.
  perf_index_ = index;
  bandwidth_word_ = word;
  current_hz_ = gpu->entry[index].hz;
  if (suspended) {
    known_ = false;
    return DcvsStatus::Deferred;
  }
  const DcvsStatus status = apply();
  known_ = status == DcvsStatus::Ok;
  return status;
}

DcvsStatus AdrenoGmuDcvs::restore_after_resume() {
  if (!setup_.gpu || setup_.gpu->count == 0) [[unlikely]] return DcvsStatus::NotReady;
  known_ = false;
  return set_frequency(current_hz_, false);
}

DcvsStatus AdrenoGmuDcvs::host_bandwidth(uint32_t kbytes_per_second) {
  if (!setup_.resources || !setup_.gpu_device) [[unlikely]] return DcvsStatus::BandwidthFailed;
  // OPP tables give kilobytes per second; the resource interface takes kilobits.
  const uint64_t kbits = uint64_t{kbytes_per_second} * 8;
  const uint32_t peak = kbits > 0xffffffffu ? 0xffffffffu : static_cast<uint32_t>(kbits);
  if (setup_.resources->set_bandwidth(*setup_.gpu_device, setup_.path, 0, peak) != driver::ResourceStatus::Ok) [[unlikely]]
    return DcvsStatus::BandwidthFailed;
  return DcvsStatus::Ok;
}

DcvsStatus AdrenoGmuDcvs::apply() {
  const uint32_t kbps = setup_.gpu->entry[perf_index_].peak_kbps;
  if (setup_.power == PowerControl::Gmu) {
    // 5. HFI v2.
    if (!setup_.hfi) [[unlikely]] return DcvsStatus::NotReady;
    HfiPayload payload;
    if (!build_gx_bw_perf_vote(perf_index_, bandwidth_word_, &payload)) [[unlikely]] return DcvsStatus::HfiFailed;
    if (setup_.hfi->send(kHfiGxBwPerfVote, payload) != HfiResult::Ok) [[unlikely]] return DcvsStatus::HfiFailed;
    if ((bandwidth_word_ & 0xff) == 0) return host_bandwidth(kbps);
    return DcvsStatus::Ok;
  }
  if (setup_.power != PowerControl::LegacyGmu || !setup_.oob) [[unlikely]] return DcvsStatus::NotReady;
  // 6. Legacy: the DCVS registers and the DCVS OOB; DCVS_RETURN says whether the firmware made the change.
  using namespace reg::gmu;
  AdrenoGmuRegisterMap& map = *setup_.map;
  map.gmu_write(kGmuDcvsAckOption, 0);
  map.gmu_write(kGmuDcvsPerfSetting, kLegacyPerfSettingBase | perf_index_);
  map.gmu_write(kGmuDcvsBwSetting, kLegacyBandwidthAuto);
  // The request is cleared even when its acknowledgement did not come, so the firmware is not left with it set (as Linux does).
  const OobStatus set = setup_.oob->set(OobRequest::Dcvs);
  const OobStatus clear = setup_.oob->clear(OobRequest::Dcvs);
  if (set != OobStatus::Ok || clear != OobStatus::Ok) [[unlikely]] return DcvsStatus::OobFailed;
  if (map.gmu_read(kGmuDcvsReturn) != 0) [[unlikely]] return DcvsStatus::Refused;
  return host_bandwidth(kbps);
}

}  // namespace hardware::adreno_gmu
