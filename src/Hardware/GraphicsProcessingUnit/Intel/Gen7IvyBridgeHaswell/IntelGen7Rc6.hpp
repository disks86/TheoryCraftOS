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

// RC6, render standby, of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 15 ("RC6 (render standby), Ivy Bridge and Haswell" and
// "RC6, Bay Trail") on the MemoryAndSubmission unit's IntelMemRc6, whose Sandy Bridge / Ivy Bridge / Haswell and Valleyview columns
// write the document's values (checked register by register in IntelGen7PowerTest). What the family adds:
//
//   - park / unpark on Ivy Bridge and Haswell: when the GT is known idle GEN6_RC_CONTROL = bit 18 (software control) and GEN6_RC_STATE
//     = target << 16 enter the deepest enabled state at once (4 RC6, 5 RC6p on Ivy Bridge, which enables RC6p); when it is busy again
//     the final control value (bit 31 | bit 27 | bit 18, plus bit 17 on Ivy Bridge) is written back. Bay Trail runs in timeout mode
//     and needs neither.
//   - the Bay Trail power context address (IntelGen7Stolen::power_context, section 15 step 1) and the CZ clock (IntelGen7Clocks) that
//     converts its 40-bit counters;
//   - one residency figure for the software counters (section 15 "Software counters" item 4): the sum of RC6, RC6p and RC6pp on Ivy
//     Bridge and Haswell, the render RC6 counter on Bay Trail (its 0x13810c is media RC6, not RC6p), accumulated in software across the
//     counters' wraps and across suspend (the counters restart when the GT loses power), never going backwards.
//
// Thread safety: the residency accumulators take the instance's mutex; enable / disable / park / unpark are called by one owner (the
// power code under the device's power lock).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRc6.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_gen7 {

class IntelGen7Rc6 {
 public:
  static constexpr uint32_t kSoftwareControl = 1u << 18;
  static constexpr uint32_t kMaxCounters = 3;

  // `power_context`: Bay Trail's 24 KiB in stolen memory (IntelGen7Stolen::power_context); 0 on Ivy Bridge and Haswell.
  IntelGen7Rc6(intel_mem::IntelMemUncore& uncore, const Gen7Variant& variant, uint64_t power_context);
  IntelGen7Rc6(const IntelGen7Rc6&) = delete;
  IntelGen7Rc6& operator=(const IntelGen7Rc6&) = delete;

  // The programming of section 15 (GEN6_RC_CONTROL = 0 first, ..., the final control value); the GT counts as busy afterwards.
  // BadArgument on Bay Trail without a power context; Dead / NoWake when the GT does not answer (RC6 left off).
  [[nodiscard]] intel_mem::MemStatus enable();
  // GEN6_RC_CONTROL = 0, GEN6_RC_STATE = 0.
  [[nodiscard]] intel_mem::MemStatus disable();
  // Ivy Bridge / Haswell park and unpark (Ok and nothing written on Bay Trail). NotReady unless enabled.
  [[nodiscard]] intel_mem::MemStatus park();
  [[nodiscard]] intel_mem::MemStatus unpark();
  // GEN6_RC_CONTROL after enable() and at unpark; the RC_STATE target of park.
  uint32_t control_value() const;
  intel_mem::Rc6ForcedState park_target() const;
  bool enabled() const { return enabled_; }
  bool parked() const { return parked_; }

  // Bay Trail: the CZ clock (kHz) of the residency units.
  void set_cz_khz(uint32_t khz);
  // The residency in nanoseconds since the first sample (monotonic). BadArgument on Bay Trail before set_cz_khz(); Dead / NoWake from
  // the counters. Call more often than the counters wrap (91 minutes for 1.28 us units).
  [[nodiscard]] intel_mem::MemStatus residency_ns(uint64_t* ns);
  // Before suspend: a last sample. After resume: the counters restarted, so the next sample only takes a new base.
  [[nodiscard]] intel_mem::MemStatus suspend();
  void resume();

  intel_mem::IntelMemRc6& wave1() { return rc6_; }

 private:
  struct Counter {
    intel_mem::Rc6Counter id = intel_mem::Rc6Counter::Rc6;
    uint64_t mask = 0;
    bool based = false;
    uint64_t last = 0;
    uint64_t ticks = 0;
  };
  [[nodiscard]] intel_mem::MemStatus sample_locked();
  uint64_t total_ns_locked() const;
  static intel_mem::Rc6Config config_of(const Gen7Variant& variant, uint64_t power_context);

  intel_mem::IntelMemUncore& uncore_;
  Gen7Variant variant_;
  intel_mem::IntelMemRc6 rc6_;
  bool enabled_ = false, parked_ = false;
  kernel::Mutex mutex_;   // the accumulators
  Counter counters_[kMaxCounters];
  uint32_t counter_count_ = 0;
  uint32_t cz_khz_ = 0;
  uint64_t reported_ns_ = 0;
};

}  // namespace hardware::intel_gen7
