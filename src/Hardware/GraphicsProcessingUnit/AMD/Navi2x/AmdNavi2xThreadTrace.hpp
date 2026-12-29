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

// SQ thread trace (SQTT) and performance-counter control on GFX10.3 (docs/Hardware/AMD/Navi2x.md 11.9): the per-shader-engine start and
// stop sequences as PM4 (GRBM_GFX_INDEX selection, buffer, masks and the control word with the GFX10.3 LOWATER_OFFSET and inverted
// AUTO_FLUSH_MODE; FINISH_DONE and BUSY waits; the info record copied with COPY_DATA), the RB-harvest workaround that replaces the
// FINISH_DONE wait by a full idle wait, and CP_PERFMON_CNTL with the "never stop SQ counters" rule.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xBarrier.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGfx.hpp"

namespace hardware::amd_navi2x {

inline constexpr uint32_t kSqttInfoDwords = 3;   // WPTR, STATUS, DROPPED_CNTR
inline constexpr uint64_t kSqttBufferAlign = 4096;

// The trace buffer and info record of one shader engine.
struct SqttSeBuffer {
  uint64_t address = 0;        // 4 KiB aligned, below 2^48
  uint64_t size = 0;           // a multiple of 4 KiB, 4 KiB to 16 GiB (SIZE [29:8] in 4 KiB units)
  uint64_t info_address = 0;   // 4-byte aligned: three dwords
};

struct SqttConfig {
  SqttSeBuffer se[kMaxShaderEngines];
  bool instruction_timing = true;   // false: also exclude VALUINST, IMMEDIATE and INST tokens
  // The slot the full idle wait of the RB-harvest workaround writes (needed on the chips of sqtt_idle_wait_instead_of_finish()).
  BarrierCounter idle_counter;
};

// The register words of one SE's start sequence (exposed for tests and for a caller that builds its own stream).
struct SqttSeRegisters {
  uint32_t buf0_size = 0, buf0_base = 0, mask = 0, token_mask = 0, ctrl = 0;
};
// Empty when the SE has no active CU (it is skipped) or the buffer is refused.
[[nodiscard]] Optional<SqttSeRegisters> sqtt_se_registers(const GfxTopology& topology, uint32_t se, const SqttSeBuffer& buffer,
                                                          bool instruction_timing);
// Whether an SE takes part (at least one active CU).
bool sqtt_se_active(const GfxTopology& topology, uint32_t se);
// The control word (MODE 1 to run, 0 to stop).
uint32_t sqtt_ctrl(bool run);
// Whether the render backends are harvested (fewer enabled RBs than SEs x RBs per SE).
bool rbs_harvested(const GfxTopology& topology);

// The start and stop streams; false (writer failed) for a refused buffer of an active SE, a missing idle counter where the workaround
// needs one, or no room. GRBM_GFX_INDEX is back to broadcast at the end.
[[nodiscard]] bool emit_sqtt_start(AmdCorePm4Writer& w, const GfxTopology& topology, const SqttConfig& config);
[[nodiscard]] bool emit_sqtt_stop(AmdCorePm4Writer& w, Chip chip, const GfxTopology& topology, const SqttConfig& config);

// CP_PERFMON_CNTL: start counting; the value to write when sampling stops (start-counting again for both states while SQ counters are in
// use, so they never get stuck off; stop-counting otherwise); and the teardown value (disable and reset).
uint32_t cp_perfmon_cntl_start();
uint32_t cp_perfmon_cntl_stop(bool sq_counters_in_use);
uint32_t cp_perfmon_cntl_teardown();

}  // namespace hardware::amd_navi2x
