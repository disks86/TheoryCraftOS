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

// Frequency scaling of docs/Hardware/Intel/Gen8Broadwell.md 15.2 for Broadwell and Cherryview.
//
// Broadwell (50 MHz units): the limits from RP_STATE_CAP and pcode 0x1a (RPe, clamped into [RPn, RP0], RP1 when pcode fails); enable
// (RC_VIDEO_FREQ = RP1 << 24, RP_IDLE_HYSTERSIS = 10, the power-mode registers, the minimum requested, the up and down threshold events
// unmasked); a request (RPNSWREQ = f << 24, RP_INTERRUPT_LIMITS = max << 24 plus min << 16 only at the minimum, PMINTRMSK = the
// complement of the events still useful, bit 31 clear); the actual frequency from RPSTAT1 bits 13:7.
//
// Cherryview (Punit codes, even only): the GPU PLL reference from the CCK (HPLL VCO, CZ and GPLL dividers, rounded), the code
// conversions, the limits from the Punit by EU count, enable (the interval registers of step 4, RP_CONTROL 0x592, the SoC bias 0x0f, the
// GPLL check), a request (the code to Punit 0xd4) with the up/down threshold and down-timeout events.
//
// Both: the power-mode table (up interval and 95 %, down interval and 85 %, RP_CONTROL 0xd92) programmed whenever the mode changes and on
// the first request after enable, with intervals converted as ceil(ns / 1280); the governor of 15.2 (IntelMemRpsGovernor of the
// memory-and-submission unit: adjustments doubling while the direction holds, starting at 1 on Broadwell and 2 on Cherryview, the down
// timeout to RPe or the minimum); idle, busy (the last frequency back) and the boost to the maximum for a waiting client.
//
// Bank 2 of the GT interrupts is IntelGen8Interrupts' (14.3 step 4): enable() sets the events there; on_events() hands them back with
// pm_events_done() once the new frequency is requested (14.4 step 3).
//
// Threading: every call takes the object's mutex.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Identity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Interrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_gen8 {

using intel_mem::MemStatus;

// The power modes of 15.2 (low, between, high).
using Gen8PowerMode = intel_mem::RpsBand;

struct Gen8PowerModeRegisters {
  uint32_t up_ei, up_threshold, down_ei, down_threshold;
};

class IntelGen8Rps {
 public:
  // `pcode` (Broadwell) and `sideband` (Cherryview: Punit and CCK) may be null on the other platform; `interrupts` may be null (events are
  // then left masked in bank 2 and the governor only runs when called). `eu_count`: total EUs from the fuses (Cherryview's RP0 field).
  IntelGen8Rps(intel_mem::IntelMemUncore& uncore, const Gen8DeviceInfo& device, intel_mem::IntelMemPcode* pcode,
               intel_mem::IIntelMemSideband* sideband, IntelGen8Interrupts* interrupts, uint32_t eu_count);
  IntelGen8Rps(const IntelGen8Rps&) = delete;
  IntelGen8Rps& operator=(const IntelGen8Rps&) = delete;

  // ceil(ns x 12.5e6 / 1e9 / 16): nanoseconds to RPS interval units (1.28 us).
  static uint32_t interval_units(uint64_t ns);
  static Gen8PowerModeRegisters power_mode_registers(Gen8PowerMode mode);

  // Step 1 of either platform. Dead / NoWake from the registers; Cherryview: NotReady without a sideband, Timeout when a sideband
  // access fails, Busy while a CCK divider change is in progress; Invalid for limits that make no sense (RP0 0, RPn above RP0).
  [[nodiscard]] MemStatus read_limits();
  const intel_mem::RpsLimits& limits() const { return limits_; }
  bool pcode_failed() const { return pcode_failed_; }
  // Cherryview clocks of step 1 (kHz).
  uint32_t cz_khz() const { return cz_khz_; }
  uint32_t ref_khz() const { return ref_khz_; }

  // MHz of a frequency in the platform's units and back (Broadwell 50 MHz; Cherryview through ref_khz, the code rounded to even).
  uint32_t to_mhz(uint32_t f) const;
  uint32_t from_mhz(uint32_t mhz) const;

  // Step 2 (Broadwell) / step 4 (Cherryview), then the minimum requested and the events unmasked. NotReady before read_limits() or, on
  // Cherryview, when the Punit reports the GPU PLL off (frequency control is switched off again then). On a failure nothing stays enabled.
  [[nodiscard]] MemStatus enable();
  // RP_CONTROL = 0, every event masked (PMINTRMSK and bank 2).
  [[nodiscard]] MemStatus disable();
  bool enabled() const;

  // Step 3 / 5: request f (clamped to the soft limits). NotReady before enable().
  [[nodiscard]] MemStatus request(uint32_t f);
  // The governor on PM events (hw::kPm* bits), then the events handed back to bank 2.
  [[nodiscard]] MemStatus on_events(uint16_t events);
  // The GT went idle: the minimum is requested (before RC6). busy(): the frequency before idle() back. boost(): the maximum at once.
  [[nodiscard]] MemStatus idle();
  [[nodiscard]] MemStatus busy();
  [[nodiscard]] MemStatus boost();
  // The user's limits, inside [RPn, RP0]; the current frequency is requested again inside them when enabled.
  [[nodiscard]] MemStatus set_soft_limits(uint32_t min, uint32_t max);
  // The achieved frequency: Broadwell RPSTAT1 bits 13:7; Cherryview Punit 0xd8 bits 15:8.
  [[nodiscard]] MemStatus actual(uint32_t* f);

  uint32_t current() const;
  Gen8PowerMode mode() const;
  // The register values a request of f writes (step 3), at the soft limits in force.
  uint32_t interrupt_limits_value(uint32_t f) const;
  uint32_t pmintrmsk_value(uint32_t f) const;
  // The events this platform uses (Broadwell up/down threshold, Cherryview also the down timeout).
  uint16_t wanted_events() const;

 private:
  [[nodiscard]] MemStatus read(uint32_t offset, uint32_t* value);
  [[nodiscard]] MemStatus write(uint32_t offset, uint32_t value);
  [[nodiscard]] MemStatus sb_read(intel_mem::IIntelMemSideband::Unit unit, uint32_t reg, uint32_t* value);
  [[nodiscard]] MemStatus sb_write(intel_mem::IIntelMemSideband::Unit unit, uint32_t reg, uint32_t value);
  [[nodiscard]] MemStatus read_limits_broadwell();
  [[nodiscard]] MemStatus read_limits_cherryview();
  [[nodiscard]] MemStatus cck_divided(uint32_t reg, uint32_t reference_khz, uint32_t* khz);
  [[nodiscard]] MemStatus program_mode(Gen8PowerMode mode);
  [[nodiscard]] MemStatus apply(uint32_t f, bool force_mode);
  [[nodiscard]] MemStatus enable_locked();
  void disable_locked();

  intel_mem::IntelMemUncore& uncore_;
  bool cherryview_;
  intel_mem::IntelMemPcode* pcode_;
  intel_mem::IIntelMemSideband* sideband_;
  IntelGen8Interrupts* interrupts_;
  uint32_t eu_count_;
  mutable kernel::Mutex mutex_;
  intel_mem::RpsLimits limits_;
  intel_mem::IntelMemRpsGovernor governor_;
  bool have_limits_ = false;
  bool enabled_ = false;
  bool pcode_failed_ = false;
  Gen8PowerMode mode_ = Gen8PowerMode::Low;
  uint32_t before_idle_ = 0;
  bool idle_ = false;
  uint32_t cz_khz_ = 0, ref_khz_ = 0;
};

}  // namespace hardware::intel_gen8
