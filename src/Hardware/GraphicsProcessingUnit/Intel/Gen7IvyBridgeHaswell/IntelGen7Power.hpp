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

// Power management bring-up, docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 7 step 12 ("Enable RC6 and RPS (section 15), program
// the ring/IA frequency table (Ivy Bridge, Haswell), release forcewake"), and the GT's idle / busy transitions:
//
//   power_up()    Bay Trail: the CCK clocks first (the CZ clock for the RC6 counters, the GPLL reference for the Punit codes); RC6;
//                 the RPS limits and the RPS enable; the ring / IA table (pcode 0x08 for every GPU frequency from the maximum down to
//                 the minimum; DCLK from 0x145e04); the RPS events handed to the interrupt code. A failure of RC6 or RPS undoes what
//                 was enabled before it. The ring table only tunes the LLC's frequency floor: its failure is kept in
//                 ring_table_status() and power_up() goes on (the GPU runs correctly without it).
//   power_down()  the reverse: RPS events off, RPS, RC6.
//   park()        the GT is known idle: RPS to the idle frequency with its events masked, then RC6 forced to the deepest state.
//   unpark()      the GT is busy again: RC6's final control value, then RPS back at its frequency.
//
// It is the power_up() of IIntelGen7ResetHooks after a full reset (section 15 step 4) and of resume (section 7: steps 2 to 10 and 12).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Clocks.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Rc6.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Rps.hpp"

namespace hardware::intel_gen7 {

// Where the RPS events go: IntelGen7Interrupts::set_rps_events in the driver.
class IIntelGen7RpsEvents {
 public:
  virtual void set_rps_events(uint16_t events) = 0;

 protected:
  ~IIntelGen7RpsEvents() = default;
};

struct Gen7PowerConfig {
  uint32_t cpu_max_mhz = 0;   // Ivy Bridge's IA column of the ring table: the CPU's maximum frequency (the table is skipped when 0)
};

class IntelGen7Power {
 public:
  static constexpr uint32_t kClockAttempts = 10;      // a CCK divider change in progress: read again
  static constexpr uint64_t kClockRetryUs = 100;

  IntelGen7Power(const Gen7Variant& variant, IIntelGen7Mmio& mmio, driver::ITimeSource& time, IntelGen7Rc6& rc6, IntelGen7Rps& rps,
                 IntelGen7Pcode* pcode, intel_mem::IIntelMemSideband* sideband, IIntelGen7RpsEvents* events,
                 const Gen7PowerConfig& config = {});
  IntelGen7Power(const IntelGen7Power&) = delete;
  IntelGen7Power& operator=(const IntelGen7Power&) = delete;

  // Section 7 step 12. NotReady on Bay Trail without a sideband; Busy when the CCK kept changing its dividers; otherwise the status of
  // the part that failed (everything enabled before it switched off again).
  [[nodiscard]] intel_mem::MemStatus power_up();
  // Everything off; the first failure is returned, the rest is still attempted.
  [[nodiscard]] intel_mem::MemStatus power_down();
  [[nodiscard]] intel_mem::MemStatus park();
  [[nodiscard]] intel_mem::MemStatus unpark();

  // The last ring table result: Ok, the pcode failure, Unsupported (Bay Trail, or no pcode), IllegalData (Ivy Bridge without the
  // CPU's maximum frequency, or a DCLK read that failed).
  intel_mem::PcodeStatus ring_table_status() const { return ring_status_; }
  uint32_t ring_table_entries() const { return ring_entries_; }
  const BytClocks& clocks() const { return clocks_; }
  bool up() const { return up_; }

 private:
  [[nodiscard]] intel_mem::MemStatus read_clocks();
  void program_ring_table();

  Gen7Variant variant_;
  IIntelGen7Mmio& mmio_;
  driver::ITimeSource& time_;
  IntelGen7Rc6& rc6_;
  IntelGen7Rps& rps_;
  IntelGen7Pcode* pcode_;
  intel_mem::IIntelMemSideband* sideband_;
  IIntelGen7RpsEvents* events_;
  Gen7PowerConfig config_;
  BytClocks clocks_;
  intel_mem::PcodeStatus ring_status_ = intel_mem::PcodeStatus::Unsupported;
  uint32_t ring_entries_ = 0;
  bool up_ = false;
};

}  // namespace hardware::intel_gen7
