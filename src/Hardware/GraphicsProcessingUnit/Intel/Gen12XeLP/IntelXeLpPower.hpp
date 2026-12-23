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

// RC6 and power gating of docs/Hardware/Intel/Gen12XeLP.md section 15.2, on the wave 1 IntelMemRc6 (its gen 11 / 12 column holds the
// values of step 1 to 3 and the power gating of step 4, DG1 without the video-box gates; its GuC column writes only bit 18).
//
// What this file adds: the configuration for the part (the engines after fusing, who controls RC6), the GuC's maximum idle count
// (0xc3e4 = 10, step 1), which the wave 1 column does not write (integration request R5), and the disable of 15.2 / 15.5 resume step 2
// in the document's order (PG_ENABLE, RC_CONTROL, RC_STATE).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRc6.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_xelp {

inline constexpr uint32_t kGucMaxIdleCount = 0xc3e4;
inline constexpr uint32_t kRcState = 0xa094;

// The wave 1 RC6 configuration: the present engines (RING_MAX_IDLE of each, the HCP/MFX gates of each present video box), the i915 form,
// and whether the GuC controls RC6 (GuC submission: section 8's policy; then only RC_CONTROL bit 18 is written).
intel_mem::Rc6Config rc6_config(const XeLpTopology& topology, bool guc_controls);

// 15.2 with every well held: the GuC's maximum idle count (unless the GuC controls RC6), then the wave 1 enable (RC_CONTROL 0 first, the
// rates, intervals, thresholds, hystereses, RC_CONTROL, PG_ENABLE). On failure RC6 is left off (RC_CONTROL and PG_ENABLE 0).
[[nodiscard]] intel_mem::MemStatus enable_rc6(intel_mem::IntelMemUncore& uncore, intel_mem::IntelMemRc6& rc6, bool guc_controls);
// 15.2 "to disable" and 15.5 resume step 2: PG_ENABLE = 0, RC_CONTROL = 0, RC_STATE = 0, in that order. NoWake / Dead as the wells or
// the device fail.
[[nodiscard]] intel_mem::MemStatus disable_rc6(intel_mem::IntelMemUncore& uncore);

}  // namespace hardware::intel_xelp
