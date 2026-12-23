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
// The DCN hub arbiter (DCHUBBUB, docs/Hardware/AMD/DisplayCore.md sections 7.2 step 4, 9.4, 11.6 and 15.4): the DCHUB reference clock
// check, the watermark sets A..D converted from nanoseconds, the arbiter saturation level and outstanding-request minimum, the DET and
// compressed buffer sizes, and the self-refresh / p-state force bits. One caller at a time.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_display {

// One watermark set (11.6), in nanoseconds. A watermark the version does not have must be 0.
struct AmdDisplayWatermarks {
  uint32_t urgent_ns = 0;
  uint32_t pte_meta_urgent_ns = 0;
  uint32_t sr_enter_ns = 0, sr_exit_ns = 0;
  uint32_t dram_clock_change_ns = 0;        // DRAM_CLK_CHANGE (to DCN 3.1) or UCLK_PSTATE_CHANGE (DCN 3.2+): the memory clock switch
  uint32_t fclk_pstate_change_ns = 0;       // DCN 3.2+
  uint32_t usr_retraining_ns = 0;           // DCN 3.2+
  uint32_t refcyc_per_trip_to_memory_ns = 0;
};
inline constexpr uint32_t kAmdWatermarkSets = 4;

// ns x reference MHz / 1000 (computed in kHz), clamped to a field of `bits` bits.
[[nodiscard]] uint32_t amd_display_watermark_value(uint32_t ns, uint32_t refclk_khz, uint32_t bits);

class AmdDisplayHubbub {
 public:
  AmdDisplayHubbub(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, AmdDisplayVersion version)
      : registers_(registers), time_(time), group_(amd_dcn_group(version)), version_(version) {}

  // 7.2 step 4: REFCLK_CNTL.REFCLK_CLOCK_EN must read 0 and the global timer must be on; the DCHUB reference is the DCCG reference
  // (the crystal), halved when GLOBAL_TIMER_REFDIV = 2, and must be 20..50 MHz. Failed for any of these.
  [[nodiscard]] AmdDisplayStatus reference_clock(uint32_t dccg_reference_khz, uint32_t* dchub_reference_khz);
  // 11.6: program every set given (at most the version's count: 4, or 2 on DCN 4.0.1/6.0) and make them take effect (DCN 1.x: CHANGE_REQUEST
  // 0 then 1; later: CHANGE_DONE_INTERRUPT_DISABLE = 1). NotSupported for a watermark the version does not have; BadArgument for more
  // sets than it has or a zero reference.
  [[nodiscard]] AmdDisplayStatus set_watermarks(ArrayView<const AmdDisplayWatermarks> sets, uint32_t refclk_khz);
  // 11.6: SAT_LEVEL = 60 x reference MHz; MIN_REQ_OUTSTAND = 180 (DCN 2.0), 68 (DCN 2.0.1), 0x1FF (DCN 3.0+), untouched elsewhere.
  [[nodiscard]] AmdDisplayStatus init_arbiter(uint32_t refclk_khz);
  // 9.4 (DCN 3.1+): DET sizes per pipe and the compressed buffer, both in 64 KiB segments, shrinking before growing and waiting for each
  // *_SIZE_CURRENT. NotSupported before DCN 3.1; BadArgument for more pipes than the version has or a size outside its field.
  [[nodiscard]] AmdDisplayStatus set_buffers(ArrayView<const uint32_t> det_segments, uint32_t compbuf_segments);
  [[nodiscard]] AmdDisplayStatus set_det(uint32_t pipe, uint32_t segments);
  [[nodiscard]] AmdDisplayStatus set_compbuf(uint32_t segments);
  // 9.4 (DCN 3.2+): COMPBUF_RESERVED_SPACE {64B = bytes / 32, ZS = bytes / 128} and, on DCN 3.2, DET_DEPTH = 0x47F.
  [[nodiscard]] AmdDisplayStatus set_compbuf_reserved(uint32_t bytes);
  // 15.4: force "allow self refresh" and "allow p-state change" (force = false lets the watermarks decide).
  [[nodiscard]] AmdDisplayStatus force_self_refresh(bool force, bool allow);
  [[nodiscard]] AmdDisplayStatus force_pstate(bool force, bool allow);

 private:
  AmdDisplayRegisterMap& registers_;
  driver::ITimeSource& time_;
  AmdDcnGroup group_;
  AmdDisplayVersion version_;
};

}  // namespace hardware::amd_display
