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

// Bay Trail S0ix (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 15, "RC6, Bay Trail"): the SoC loses its Gunit and many GT
// registers in S0ix (system suspend and run-time suspend of the device), so the driver saves them behind a wake-control handshake:
//
//   suspend  (after the engines are quiesced and RC6 and interrupts are off) 1. wait up to 3 ms for both GT wells to be down
//            (VLV_GTLC_PW_STATUS bits 5 and 7; a timeout is only noted), note whether both context-exists bits of VLV_GTLC_WAKE_CTRL
//            are set, clear a pending "access while forbidden" flag (bit 1, write 1 to clear); 2. force the GFX clock on
//            (VLV_GTLC_SURVIVABILITY_REG bit 2) and wait up to 20 ms for it to run (bit 3; the suspend fails otherwise); 3. forbid wake
//            requests (VLV_GTLC_WAKE_CTRL bit 0 cleared, read back) and wait up to 3 ms for the acknowledge (PW_STATUS bit 0 at 0; on
//            failure allow them again and abort); 4. save the 65 registers of the list (generated: doc::kS0ixRegisters); 5. release
//            the clock force.
//   resume   force the clock on (as step 2); restore the list in order (ARB_MODE as a masked write of every bit; WAKE_CTRL without bit 0
//            and SURVIVABILITY without bit 2, which keep their live values); allow wake requests and wait for the acknowledge; release
//            the clock force; clear a pending "access while forbidden" flag; after a run-time resume program the clock gating of
//            section 7 step 6 again.
//
// The accesses go through `mmio` as given: the driver passes the raw BAR (every register here is outside the forcewake ranges or
// reachable while the GFX clock is forced on). Ivy Bridge and Haswell have no S0ix: Unsupported.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7DocTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_gen7 {

class IntelGen7S0ix {
 public:
  static constexpr uint32_t kWakeCtrl = 0x130090, kPwStatus = 0x130094, kSurvivability = 0x130098;
  static constexpr uint32_t kAllowWake = 1u << 0, kMediaContextExists = 1u << 24, kRenderContextExists = 1u << 25;
  static constexpr uint32_t kAllowWakeAck = 1u << 0, kAccessWhileForbidden = 1u << 1, kMediaWellUp = 1u << 5, kRenderWellUp = 1u << 7;
  static constexpr uint32_t kForceGfxClock = 1u << 2, kGfxClockRunning = 1u << 3;
  static constexpr uint64_t kWellsTimeoutUs = 3'000, kClockTimeoutUs = 20'000, kWakeAckTimeoutUs = 3'000, kPollUs = 10;

  // What the last suspend or resume noticed without failing.
  struct Notes {
    bool wells_still_up = false;          // step 1 timed out
    bool contexts_missing = false;        // WAKE_CTRL bits 24 and 25 were not both set
    bool access_while_forbidden = false;  // PW_STATUS bit 1 was set (and was cleared)
  };

  IntelGen7S0ix(IIntelGen7Mmio& mmio, driver::ITimeSource& time, const Gen7Variant& variant);
  IntelGen7S0ix(const IntelGen7S0ix&) = delete;
  IntelGen7S0ix& operator=(const IntelGen7S0ix&) = delete;

  // Timeout when the GFX clock did not start or wake requests were not acknowledged as forbidden (wake allowed again, the clock force
  // released); NoWake / Dead when a register did not answer (likewise undone as far as the registers answer).
  [[nodiscard]] intel_mem::MemStatus suspend();
  // NotReady without a saved state. Timeout when the clock does not start (nothing restored) or the allow-wake acknowledge does not come
  // (the registers are restored; the clock force released). `runtime`: the clock gating of section 7 step 6 is programmed again.
  [[nodiscard]] intel_mem::MemStatus resume(bool runtime);

  bool saved() const { return saved_valid_; }
  const Notes& notes() const { return notes_; }
  // The saved value of the n-th register of doc::kS0ixRegisters (for the tests and the error state).
  uint32_t saved_value(uint32_t n) const { return n < doc::kS0ixRegisterCount ? saved_[n] : 0; }

 private:
  [[nodiscard]] intel_mem::MemStatus read(uint32_t offset, uint32_t* value);
  [[nodiscard]] intel_mem::MemStatus write(uint32_t offset, uint32_t value);
  [[nodiscard]] intel_mem::MemStatus update(uint32_t offset, uint32_t set, uint32_t clear);
  // Polls until (register & mask) == want; Timeout after `timeout_us`.
  [[nodiscard]] intel_mem::MemStatus wait(uint32_t offset, uint32_t mask, uint32_t want, uint64_t timeout_us);
  [[nodiscard]] intel_mem::MemStatus force_clock(bool on);
  [[nodiscard]] intel_mem::MemStatus allow_wake(bool allow);
  [[nodiscard]] intel_mem::MemStatus clear_forbidden_access();

  IIntelGen7Mmio& mmio_;
  driver::ITimeSource& time_;
  Gen7Variant variant_;
  Notes notes_;
  bool saved_valid_ = false;
  uint32_t saved_[doc::kS0ixRegisterCount] = {};
};

}  // namespace hardware::intel_gen7
