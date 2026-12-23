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

// What the host tells the GuC after every boot, once CT is up (docs/Hardware/Intel/GuCHuC.md 8.8, 10.6, 8.4):
//   - the opt-in feature KLVs (zero-length KLVs in GGTT memory, sent with OPT_IN_FEATURE_KLV; nothing is sent when the list is empty);
//   - the global render/compute yield policy (UPDATE_SCHEDULING_POLICIES_KLV, submission version 1.1.0 and later, GTs with compute engines);
//   - the global scheduling policies (`guc_policies`), which the ADS carries at boot and GLOBAL_SCHED_POLICY_CHANGE replaces at run time.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcCt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmwareImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_uc {

// --- 8.8 opt-in features
struct UcOptInInputs {
  UcVersion submission;                   // the GuC's submission interface version
  bool uncorrectable_error_supported = false;   // the GT can report uncorrectable local errors
  uint8_t exposed_compute_engines = 0;    // compute engines the driver exposes on this GT
};
inline constexpr uint32_t kUcOptInMaxDwords = 3;

// The zero-length KLV headers to opt in to, in the table's order. Returns the count (0..3).
uint32_t uc_build_opt_in_klvs(const UcPlatform& p, const UcOptInInputs& inputs, ArrayView<uint32_t> out);

// Builds the list, puts it in GGTT memory and sends OPT_IN_FEATURE_KLV (blocking: address low, high, dword count). Ok without sending when
// the list is empty. `*sent` is the number of KLVs sent. The memory is given back after the answer.
[[nodiscard]] UcCtStatus uc_send_opt_in_features(UcCtChannel& ct, IUcGgtt& ggtt, uint64_t ggtt_floor, uint64_t ggtt_top, const UcPlatform& p,
                                                 const UcOptInInputs& inputs, uint32_t* sent);

// --- 10.6 global scheduling policy KLVs
inline constexpr uint32_t kUcYieldDurationMs = 80;
inline constexpr uint32_t kUcYieldRatioPercent = 20;

// Whether the render/compute yield policy is sent: submission 1.1.0 or later and the GT has compute engines.
bool uc_wants_compute_yield(const UcPlatform& p, const UcVersion& submission);
// Sends UPDATE_SCHEDULING_POLICIES_KLV with KLV 0x1001 {80, 20} when uc_wants_compute_yield; Ok without sending otherwise (`*sent` false).
[[nodiscard]] UcCtStatus uc_send_compute_yield(UcCtChannel& ct, const UcPlatform& p, const UcVersion& submission, bool* sent);

// --- 8.4 guc_policies
inline constexpr uint32_t kUcPoliciesBytes = 0x60;
inline constexpr uint32_t kUcPolicyDpcPromoteTimeUs = 500'000;
inline constexpr uint32_t kUcPolicyMaxWorkItems = 15;
inline constexpr uint32_t kUcPolicyFlagDisableEngineReset = 1u << 0;

// Writes a `guc_policies` (0x60 bytes) at the start of `out`. False when `out` is shorter.
[[nodiscard]] bool uc_write_policies(ByteView out, bool disable_engine_reset);

// The run-time copy of the global policies: one GGTT block, rewritten and announced with GLOBAL_SCHED_POLICY_CHANGE (a fast request: the
// GuC reads the block later, so it stays allocated until release()).
class UcGlobalPolicies {
 public:
  [[nodiscard]] UcCtStatus change(UcCtChannel& ct, IUcGgtt& ggtt, uint64_t ggtt_floor, uint64_t ggtt_top, bool disable_engine_reset);
  void release() { memory_.release(); }
  bool allocated() const { return memory_.valid(); }
  uint64_t ggtt() const { return memory_.ggtt(); }

 private:
  UcGgttAllocation memory_;
};

}  // namespace hardware::intel_uc
