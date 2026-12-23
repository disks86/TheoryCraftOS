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

// RC6 of docs/Hardware/Intel/Gen8Broadwell.md 15.1 for Broadwell and Cherryview.
//
// Enable (forcewake held): RC_CONTROL 0, the wake rate limit, evaluation interval and idle hysteresis, MAX_IDLE = 10 on every engine,
// RC_SLEEP 0, the RC6 threshold of the platform; Cherryview then runs the residency counters (VLV_COUNTER_CONTROL = 0x80038003) and
// places the power context (PCBR, when the firmware left it empty, at the last 32 KiB of stolen memory) and writes its RC_CONTROL value
// (timeout mode: the Punit decides). Broadwell carries the RC6 context-corruption workaround: its busy RC_CONTROL value is 0, RC6 is
// entered by software request only when the GT goes idle (gt_idle: RC_CONTROL = 0x00040000, RC_STATE = 4 << 16) after RC6_CTX_INFO
// was checked, and left by gt_busy (RC_CONTROL = 0). An RC6_CTX_INFO that reads 0 (the power context was lost) leaves RC6 off for good
// (RC_CONTROL = RC_STATE = 0) and forbids runtime suspend.
//
// Residency through the memory-and-submission unit's IntelMemRc6 (the 32-bit Broadwell counter of 1.28 us, the 40-bit Cherryview counter
// behind the VLV_COUNTER_CONTROL window, in CZ clock periods), with its wrap accounting.
//
// Threading: every call takes the object's mutex.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Identity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRc6.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_gen8 {

using intel_mem::MemStatus;

struct Gen8Rc6Config {
  // Cherryview: stolen memory (IntelMemStolen's layout), for the power context when PCBR is empty, and the CZ clock (from the CCK, 15.2)
  // that the residency counters count in.
  uint64_t stolen_base = 0;
  uint64_t stolen_bytes = 0;
  uint32_t cz_clock_khz = 0;
};

enum class Gen8Rc6State : uint8_t {
  Off,           // not enabled, or disabled
  Busy,          // enabled; Broadwell: requests are running (RC_CONTROL 0); Cherryview: the Punit decides
  Resident,      // Broadwell: entry was requested by software while idle
  ContextLost,   // Broadwell: RC6_CTX_INFO read 0; RC6 stays off and runtime suspend is not allowed
};

class IntelGen8Rc6 {
 public:
  IntelGen8Rc6(intel_mem::IntelMemUncore& uncore, const Gen8DeviceInfo& device, const Gen8Rc6Config& config);
  IntelGen8Rc6(const IntelGen8Rc6&) = delete;
  IntelGen8Rc6& operator=(const IntelGen8Rc6&) = delete;

  // 15.1 step 7: the power context address for PCBR, the last 32 KiB of stolen memory rounded down to 4 KiB. False if stolen memory is
  // smaller than 32 KiB or the address does not fit PCBR's bits 31:12.
  [[nodiscard]] static bool chv_power_context(uint64_t stolen_base, uint64_t stolen_bytes, uint64_t* address);

  // The enable sequence (steps 1 to 9). Dead / NoWake if the GT does not answer (RC_CONTROL is written 0 again where it can be);
  // BadArgument on Cherryview when PCBR is empty and the configuration has no usable stolen memory; NotReady on Broadwell when
  // RC6_CTX_INFO reads 0 (RC6 stays off, state ContextLost). The GT is taken to be busy afterwards.
  [[nodiscard]] MemStatus enable();
  // RC_CONTROL = 0, RC_STATE = 0 with every forcewake domain held. The ContextLost state is kept (it is not undone by disabling).
  [[nodiscard]] MemStatus disable();
  // The GT became busy: Broadwell writes the busy value (0); Cherryview keeps its value. Ok without effect when RC6 is off.
  [[nodiscard]] MemStatus gt_busy();
  // The last request retired: Broadwell checks RC6_CTX_INFO and forces entry (NotReady and RC6 off for good if it reads 0);
  // Cherryview: nothing to do. Ok without effect when RC6 is off.
  [[nodiscard]] MemStatus gt_idle();

  Gen8Rc6State state() const;
  bool runtime_suspend_allowed() const { return state() != Gen8Rc6State::ContextLost; }

  // Render (and on Cherryview media) RC6 residency in nanoseconds since the first sample. Unsupported for media on Broadwell;
  // BadArgument on Cherryview without the CZ clock.
  [[nodiscard]] MemStatus residency_ns(bool media, uint64_t* ns);

 private:
  [[nodiscard]] MemStatus write(uint32_t offset, uint32_t value);
  [[nodiscard]] MemStatus program();
  [[nodiscard]] MemStatus power_context();
  [[nodiscard]] MemStatus check_context();
  void off();

  intel_mem::IntelMemUncore& uncore_;
  const Gen8DeviceInfo& device_;
  Gen8Rc6Config config_;
  bool cherryview_;
  intel_mem::IntelMemRc6 counters_;
  mutable kernel::Mutex mutex_;
  Gen8Rc6State state_ = Gen8Rc6State::Off;
};

}  // namespace hardware::intel_gen8
