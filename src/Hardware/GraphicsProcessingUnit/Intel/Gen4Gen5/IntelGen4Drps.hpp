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

// Ironlake dynamic render frequency (DRPS) of docs/Hardware/Intel/Gen4Gen5.md 15.3, mobile parts only.
//
// Frequency points are the hardware's: a smaller number is a faster clock. MEMMODECTL's "fmax" field holds the fastest (numerically
// smallest) point, "fmin" the slowest. Like the reference, the unit keeps a level `v` that runs the other way (larger = faster), from the
// fmax field value (slowest level) to the fmin field value (fastest level), and programs hardware point `fmax + fmin - v`. Its start
// level is fstart, so the first point is `fmax + fmin - fstart` (section 19: kept as the reference does it); its idle level is the
// slowest, hardware point = the fmin field.
//
// Sequences (each exactly as 15.3 lists it): enable (steps 1 to 12, with the energy monitor's first samples at step 11), set point (the
// MEMSWCTL busy check, the command, the command with the start bit), the PCU event (DE bit 25: acknowledge, read the busy averages, one
// level up or down within the software limits, remember the level only if the set was accepted) and disable.
//
// Threads: every member function serializes on one mutex; enable, disable and set_level wait (delay_us), so none of them runs in an
// interrupt handler: the device's interrupt routine only notes the PCU event, and the thread that pumps it calls handle_event().
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Energy.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Interrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_gen4 {

// MEMMODECTL's fields (15.3).
struct DrpsRange {
  uint8_t fmax = 0;     // bits 7:4: the fastest point (numerically smallest) = the slowest level
  uint8_t fmin = 0;     // bits 3:0: the slowest point = the fastest level
  uint8_t fstart = 0;   // bits 11:8: the start level
};
constexpr DrpsRange decode_memmodectl(uint32_t v) {
  DrpsRange r;
  r.fmax = static_cast<uint8_t>((v >> 4) & 0xF);
  r.fmin = static_cast<uint8_t>(v & 0xF);
  r.fstart = static_cast<uint8_t>((v >> 8) & 0xF);
  return r;
}
// The hardware point for level `v`, and back (the mapping is its own inverse).
constexpr uint8_t drps_point(const DrpsRange& r, uint8_t level) { return static_cast<uint8_t>(r.fmax + r.fmin - level); }
// The MEMSWCTL "change frequency" command for point `p`: `(2 << 13) | (p << 8) | (1 << 7)`, the start bit (12) not yet set.
constexpr uint16_t drps_change_command(uint8_t point) {
  return static_cast<uint16_t>((2u << 13) | ((uint32_t{point} & 0xFu) << 8) | (1u << 7));
}

// What one PCU event did.
struct DrpsEvent {
  uint32_t busy_up = 0, busy_down = 0, max_threshold = 0, min_threshold = 0;
  uint8_t from_level = 0, to_level = 0;
  bool changed = false;    // a new level was asked for
  bool accepted = false;   // ... and MEMSWCTL took it
};

class IntelGen4Drps {
 public:
  static constexpr uint32_t kEvaluationUs = 100000;    // step 3: RCUPEI, RCDNEI
  static constexpr uint32_t kUpThreshold = 90000;      // step 4: RCBMAXAVG
  static constexpr uint32_t kDownThreshold = 80000;    // step 4: RCBMINAVG
  static constexpr uint64_t kIdleWaitUs = 10'000;      // step 9
  static constexpr uint64_t kSettleUs = 1'000;         // step 9 and the disable's waits
  static constexpr uint64_t kPollUs = 100;
  static constexpr uint16_t kSwctlStart = 1u << 12;
  static constexpr uint32_t kModeSoftware = 1u << 14;
  static constexpr uint16_t kIntCxSupervisor = 1u << 7, kIntEvaluationChange = 1u << 4;   // MEMINTREN numbering
  static constexpr uint16_t kStsEvaluationChange = 1u << 4;                               // MEMINTRSTS numbering

  // `energy` may be null (the energy monitor is optional, 15.4): step 11 is then skipped.
  IntelGen4Drps(IntelGen4Mmio& mmio, IntelGen4Interrupts& interrupts, IntelGen4Energy* energy, Group group, bool mobile);
  IntelGen4Drps(const IntelGen4Drps&) = delete;
  IntelGen4Drps& operator=(const IntelGen4Drps&) = delete;

  // Whether this chip has DRPS (Ironlake mobile).
  bool supported() const { return supported_; }

  // Enable, steps 1 to 12. Unsupported off Ironlake mobile, Dead if the device answers all-ones, Invalid if MEMMODECTL's fields make no
  // range (fmax field above the fmin field, or fstart outside them; nothing past step 5 is written then). A start point that MEMSWCTL
  // refused (busy) is not an error: the current level is then read back from MEMSTAT. `step9_timeout` (may be null) tells whether the
  // 10 ms wait of step 9 ran out (logged and continued, as the document says).
  [[nodiscard]] MemStatus enable(bool* step9_timeout = nullptr);
  // Disable (also before suspend). Safe when not enabled (does nothing).
  [[nodiscard]] MemStatus disable();
  bool enabled() const;

  // Asks for level `level` (within the software limits). `*accepted` false: MEMSWCTL was busy, retry later. BadArgument outside the
  // limits, NotReady when not enabled.
  [[nodiscard]] MemStatus set_level(uint8_t level, bool* accepted);
  // The software limits (default the whole range): slowest and fastest level. BadArgument when outside the range or inverted; the
  // current level is moved inside them.
  [[nodiscard]] MemStatus set_limits(uint8_t slowest, uint8_t fastest);

  // The PCU event (DE bit 25). NotReady when not enabled (the event is then only acknowledged).
  [[nodiscard]] MemStatus handle_event(DrpsEvent* event);

  DrpsRange range() const;
  uint8_t level() const;
  uint8_t slowest_limit() const;
  uint8_t fastest_limit() const;
  uint32_t refused_sets() const;   // sets that found MEMSWCTL busy

 private:
  [[nodiscard]] MemStatus set_point_locked(uint8_t point, bool* accepted);
  [[nodiscard]] MemStatus read_current_level_locked(uint8_t* level);

  IntelGen4Mmio& mmio_;
  IntelGen4Interrupts& interrupts_;
  IntelGen4Energy* energy_;
  bool supported_;
  bool enabled_ = false;
  DrpsRange range_;
  uint8_t level_ = 0;
  uint8_t slowest_ = 0, fastest_ = 0;
  bool limits_set_ = false;   // set_limits() was called: kept across disable and enable while they fit the range
  uint32_t refused_ = 0;
  mutable kernel::Mutex mutex_;
};

}  // namespace hardware::intel_gen4
