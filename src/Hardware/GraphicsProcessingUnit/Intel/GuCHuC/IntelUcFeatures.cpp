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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFeatures.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcAbi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcMessage.hpp"

namespace hardware::intel_uc {

uint32_t uc_build_opt_in_klvs(const UcPlatform& p, const UcOptInInputs& inputs, ArrayView<uint32_t> out) {
  uint32_t count = 0;
  auto add = [&](uint16_t key) {
    if (count < out.size()) out[count++] = klv_header(key, 0);
  };
  if (uc_version_at_least(inputs.submission, 1, 7, 0)) add(abi::kKlvOptInFeatureExtCatErrType);
  if (uc_version_at_least(inputs.submission, 1, 18, 0) && inputs.uncorrectable_error_supported)
    add(abi::kKlvOptInFeatureUncorrectableLocalErrorNotification);
  if (uc_version_at_least(inputs.submission, 1, 18, 4) && !p.media_gt && uc_is_xe2_or_pvc(p) && inputs.exposed_compute_engines <= 1)
    add(abi::kKlvOptInFeatureDynamicInhibitContextSwitch);
  return count;
}

UcCtStatus uc_send_opt_in_features(UcCtChannel& ct, IUcGgtt& ggtt, uint64_t ggtt_floor, uint64_t ggtt_top, const UcPlatform& p,
                                   const UcOptInInputs& inputs, uint32_t* sent) {
  *sent = 0;
  uint32_t klvs[kUcOptInMaxDwords] = {};
  const uint32_t count = uc_build_opt_in_klvs(p, inputs, ArrayView<uint32_t>(klvs, kUcOptInMaxDwords));
  if (count == 0) return UcCtStatus::Ok;   // nothing to opt in to: no message (8.8)
  UcGgttAllocation memory;
  if (!memory.allocate(ggtt, uint64_t{count} * 4, UcMemoryPlace::System, ggtt_floor, ggtt_top)) [[unlikely]] return UcCtStatus::OutOfMemory;
  const UcSharedDwords words(memory.cpu());
  for (uint32_t i = 0; i < count; ++i) words.store(i, klvs[i]);
  UcSharedDwords::publish_fence();
  memory.cpu_wrote(words.subview(0, count).bytes());
  const uint32_t message[] = {hxg_request(HxgType::Request, abi::kActionOptInFeatureKlv), static_cast<uint32_t>(memory.ggtt()),
                              static_cast<uint32_t>(memory.ggtt() >> 32), count};
  UcCtReply reply;
  const UcCtStatus status = ct.send_blocking(ArrayView<const uint32_t>(message, 4), ArrayView<uint32_t>(), &reply);
  if (status != UcCtStatus::Ok) [[unlikely]] return status;
  *sent = count;
  return UcCtStatus::Ok;
}

bool uc_wants_compute_yield(const UcPlatform& p, const UcVersion& submission) {
  return uc_version_at_least(submission, 1, 1, 0) && p.compute_engines > 0;
}

UcCtStatus uc_send_compute_yield(UcCtChannel& ct, const UcPlatform& p, const UcVersion& submission, bool* sent) {
  *sent = false;
  if (!uc_wants_compute_yield(p, submission)) return UcCtStatus::Ok;
  const uint32_t message[] = {hxg_request(HxgType::Request, abi::kActionUpdateSchedulingPoliciesKlv),
                              klv_header(abi::kKlvSchedulingPoliciesRenderComputeYield, 2), kUcYieldDurationMs, kUcYieldRatioPercent};
  UcCtReply reply;
  const UcCtStatus status = ct.send_blocking(ArrayView<const uint32_t>(message, 4), ArrayView<uint32_t>(), &reply);
  if (status != UcCtStatus::Ok) [[unlikely]] return status;
  *sent = true;
  return UcCtStatus::Ok;
}

bool uc_write_policies(ByteView out, bool disable_engine_reset) {
  if (out.size() < kUcPoliciesBytes) [[unlikely]] return false;
  const UcSharedDwords words(out.first(kUcPoliciesBytes));
  if (!words.valid()) [[unlikely]] return false;
  words.fill(0, kUcPoliciesBytes / 4, 0);   // submission_queue_depth[16] and the reserved dwords
  words.store(0x40 / 4, kUcPolicyDpcPromoteTimeUs);
  words.store(0x44 / 4, 1);   // is_valid
  words.store(0x48 / 4, kUcPolicyMaxWorkItems);
  words.store(0x4C / 4, disable_engine_reset ? kUcPolicyFlagDisableEngineReset : 0);
  return true;
}

UcCtStatus UcGlobalPolicies::change(UcCtChannel& ct, IUcGgtt& ggtt, uint64_t ggtt_floor, uint64_t ggtt_top, bool disable_engine_reset) {
  if (!memory_.valid()) {
    if (!memory_.allocate(ggtt, kUcPoliciesBytes, UcMemoryPlace::System, ggtt_floor, ggtt_top)) [[unlikely]] return UcCtStatus::OutOfMemory;
  }
  if (!uc_write_policies(memory_.cpu(), disable_engine_reset)) [[unlikely]] return UcCtStatus::OutOfMemory;
  UcSharedDwords::publish_fence();
  memory_.cpu_wrote(memory_.cpu().first(kUcPoliciesBytes));
  const uint32_t message[] = {hxg_request(HxgType::FastRequest, abi::kActionGlobalSchedPolicyChange), static_cast<uint32_t>(memory_.ggtt())};
  return ct.send_fast(ArrayView<const uint32_t>(message, 2), 0);
}

}  // namespace hardware::intel_uc
