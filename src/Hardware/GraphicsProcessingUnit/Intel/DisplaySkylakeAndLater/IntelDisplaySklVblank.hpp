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

// The vblank counter, the scan-out position and vblank timestamps (docs/Hardware/Intel/DisplaySkylakeAndLater.md 14.4, 12.1.3):
//
//   counter    PIPE_FRMCOUNT, a full 32-bit hardware counter; on a version 11+ DSI command-mode pipe (TE driven) a software counter that
//              the TE vblank advances instead (the hardware one only moves at the TE after the frame's)
//   position   PIPEDSL [19:0] converted with line = (PIPEDSL + vtotal + offset) mod vtotal (offset 1 on 20+ and Battlemage; 2 for HDMI
//              and 1 otherwise on 9-14); a 0 that may be spurious is read again every 1 µs, up to 100 times, until it changes
//   fallback   the line from PIPE_FRMTMSTMP and the free-running IVB_TIMESTAMP_CTR where the scan-line counter is unusable
//   timestamp  the time of the last vblank start from the position and the line time
//
// On version 20+ with the DMC wakelock in use, pass the wakelock register wrapper (6.5): the pipe registers are in its ranges. The
// position reads may wait 1 µs at a time: thread context only. Not synchronised beyond the atomic software counters.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"

namespace hardware::intel_display_skl {

struct VblankTiming {
  uint32_t htotal = 0, vtotal = 0, vblank_start = 0;   // lines and pixels of the mode, vblank_start = the first blank line
  uint32_t pixel_clock_khz = 0;
  bool hdmi = false;
  // Line time in nanoseconds; 0 for an incomplete mode.
  [[nodiscard]] constexpr uint64_t line_time_ns() const {
    return pixel_clock_khz == 0 ? 0 : uint64_t(htotal) * 1'000'000ull / pixel_clock_khz;
  }
};

// The PIPEDSL offset of 12.1.3.
[[nodiscard]] uint32_t scanline_offset(const DisplayInfo& info, bool hdmi);
// PIPEDSL -> mode line.
[[nodiscard]] constexpr uint32_t scanline_from_dsl(uint32_t dsl_line, uint32_t vtotal, uint32_t offset) {
  return vtotal == 0 ? 0u : uint32_t((uint64_t(dsl_line) + vtotal + offset) % vtotal);
}

class IntelDisplaySklVblank {
 public:
  static constexpr uint32_t kSpuriousRetries = 100, kTimestampRetries = 100;
  static constexpr uint64_t kSpuriousRetryUs = 1;

  IntelDisplaySklVblank(driver::IRegisterSpace& registers, driver::ITimeSource& time, const DisplayInfo& info)
      : r_(registers), time_(time), info_(info) {}

  // The vblank counter of a pipe (hardware, or software while set_software_counter()).
  [[nodiscard]] uint32_t counter(uint8_t pipe);
  // Version 11+ DSI command mode on this pipe: count TE vblanks in software (vblank_event()).
  void set_software_counter(uint8_t pipe, bool software);
  // A vblank was delivered for the pipe (call from the interrupt thread half; advances the software counter only).
  void vblank_event(uint8_t pipe);
  // The flip counter (PIPE_FLIPCOUNT).
  [[nodiscard]] uint32_t flip_counter(uint8_t pipe);

  // The current scan-out line of the mode. False when the timing is incomplete or the pipe does not exist.
  [[nodiscard]] bool scanline(uint8_t pipe, const VblankTiming& timing, uint32_t* line);
  // The line computed from the frame timestamp (where PIPEDSL is unusable). False when the timestamps never agreed.
  [[nodiscard]] bool scanline_from_timestamps(uint8_t pipe, const VblankTiming& timing, uint32_t* line);
  // The time (ITimeSource clock) of the start of the current or last vblank, from the scan-out line read now.
  [[nodiscard]] bool vblank_start_time(uint8_t pipe, const VblankTiming& timing, uint64_t* time_us);

 private:
  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
  uint32_t software_[4] = {};
  uint8_t software_pipes_ = 0;
};

}  // namespace hardware::intel_display_skl
