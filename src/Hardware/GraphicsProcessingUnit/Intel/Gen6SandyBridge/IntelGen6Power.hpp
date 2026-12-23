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

// The Sandy Bridge power-controller commands and the RC6 states the driver switches between (docs/Hardware/Intel/Gen6SandyBridge.md
// sections 5.7, 6.6, 15.1, 15.3):
//
//  - IntelGen6Pcode: the five mailbox commands of 5.7 (RC6 voltage IDs read and write, the minimum-frequency table entry read and write,
//    the overclocking parameters) with their data layouts, over intel_mem::IntelMemPcode, which runs the transaction of 6.6 (busy check,
//    DATA, DATA1 = 0, the command with bit 31, the 500 us / 20 ms read and 250 us write waits, the completion codes 0, 1, 2, 3, 0xFF) under
//    one lock;
//  - the voltage-ID arithmetic (`245 + 5 * v` millivolts) and the 450 mV floor of 15.1 step 14;
//  - RC6 "unparked" and "parked" (15.1): the hardware-controlled value 0x88040000 (RC6, time-based evaluation, hardware control; never
//    RC6p or RC6pp), and RC6 alone with an immediate RC6 request.
//
// The RC6 enable sequence itself (steps 1 to 15), disable and residency are intel_mem::IntelMemRc6's Sandy Bridge column, and the ring
// frequency table of 15.3 is intel_mem::IntelMemRps::program_ring_frequencies; IntelGen6PowerTest checks both against this document.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRc6.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_gen6 {

// 5.7: a voltage ID v means 245 + 5 v millivolts.
constexpr uint32_t vid_millivolts(uint8_t vid) { return 245u + 5u * vid; }
// The voltage ID of `millivolts`, which must be 245 + 5 v for v of 0 to 255.
inline Optional<uint8_t> millivolts_vid(uint32_t millivolts) {
  if (millivolts < 245 || millivolts > 245 + 5 * 255 || (millivolts - 245) % 5 != 0) return {};
  return static_cast<uint8_t>((millivolts - 245) / 5);
}
inline constexpr uint32_t kMinRc6Millivolts = 450;   // 15.1 step 14
inline constexpr uint8_t kMinRc6Vid = 41;

struct Rc6Vids {
  uint8_t rc6 = 0, rc6p = 0, rc6pp = 0;   // bits 7:0, 15:8, 23:16
  constexpr uint32_t word() const { return uint32_t{rc6} | (uint32_t{rc6p} << 8) | (uint32_t{rc6pp} << 16); }
  static constexpr Rc6Vids from(uint32_t w) { return Rc6Vids{static_cast<uint8_t>(w), static_cast<uint8_t>(w >> 8), static_cast<uint8_t>(w >> 16)}; }
};

struct Overclock {
  bool supported = false;   // bit 31
  uint8_t max_ratio = 0;    // bits 7:0, 50 MHz units
};

class IntelGen6Pcode {
 public:
  static constexpr uint8_t kWriteRc6Vids = 0x04, kReadRc6Vids = 0x05, kWriteMinFrequency = 0x08, kReadMinFrequency = 0x09;
  static constexpr uint8_t kReadOverclock = 0x0C;

  explicit IntelGen6Pcode(intel_mem::IntelMemPcode& pcode) : pcode_(pcode) {}

  // 0x05 with data 0; the answer has the same layout as 0x04's data.
  [[nodiscard]] intel_mem::PcodeStatus read_rc6_vids(Rc6Vids* out);
  // 0x04: bits 7:0 RC6, 15:8 RC6p, 23:16 RC6pp.
  [[nodiscard]] intel_mem::PcodeStatus write_rc6_vids(const Rc6Vids& vids);
  // 15.1 step 14: reads the IDs and, if RC6's is below 450 mV, writes them back with RC6's raised to 41 and the other two unchanged.
  [[nodiscard]] intel_mem::PcodeStatus raise_rc6_voltage(bool* raised);
  // 0x08: bits 7:0 GPU frequency (50 MHz units), 15:8 CPU frequency (100 MHz units), 23:16 ring frequency (0 on this part).
  [[nodiscard]] intel_mem::PcodeStatus write_min_frequency(uint8_t gpu_ratio, uint8_t cpu_ratio);
  // 0x09: data in bits 7:0 the GPU frequency, data out bits 7:0 the CPU frequency of that entry.
  [[nodiscard]] intel_mem::PcodeStatus read_min_frequency(uint8_t gpu_ratio, uint8_t* cpu_ratio);
  // 0x0C with data 0.
  [[nodiscard]] intel_mem::PcodeStatus read_overclock(Overclock* out);

 private:
  intel_mem::IntelMemPcode& pcode_;
};

// 15.1 step 13: RC6 (bit 18), time-based evaluation (bit 27), hardware control (bit 31).
inline constexpr uint32_t kRc6ControlValue = (1u << 31) | (1u << 27) | (1u << 18);
inline constexpr uint32_t kRc6ParkedControl = 1u << 18;
inline constexpr uint32_t kRc6RequestNow = 4u << 16;   // GEN6_RC_STATE: request RC6 at once

// The RC6 configuration of this part for intel_mem::IntelMemRc6: the three engines' RING_MAX_IDLE.
intel_mem::Rc6Config rc6_config();
// "Unparked" (requests outstanding): RC_CONTROL = the control value, the hardware decides.
[[nodiscard]] intel_mem::MemStatus rc6_unpark(intel_mem::IntelMemUncore& uncore);
// "Parked" (the last request retired): RC_CONTROL = bit 18 only, then RC_STATE = 4 << 16.
[[nodiscard]] intel_mem::MemStatus rc6_park(intel_mem::IntelMemRc6& rc6);
// 15.1: GEN6_GT_GFX_RC6 counts 1.28 us units.
constexpr uint64_t rc6_residency_ns(uint64_t count) { return count * 1280u; }

}  // namespace hardware::intel_gen6
