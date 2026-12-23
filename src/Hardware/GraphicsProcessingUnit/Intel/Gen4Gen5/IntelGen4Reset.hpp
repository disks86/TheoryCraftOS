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

// GPU reset of docs/Hardware/Intel/Gen4Gen5.md 15.1 on top of the MemoryAndSubmission library's IntelMemReset, which writes the three
// register handshakes (965G/965GM configuration byte 0xC0 with the 50 us settle and the 50 ms polls of bit 1; G4X media then render
// domain with the VDECCLK_GATE_D VCP gate; Ironlake ILK_GDSR render then media, 5 ms each). This class adds what 15.1 asks around
// them:
//
//   1  the rings are stopped (7.3, stop sequence; a hung ring that does not go idle does not stop the reset) and interrupts masked
//      (14.1 / 14.2 reset);
//   2  965G/965GM only: the display is saved or shut down first (the reset takes the display with it) through the display side;
//   3  the reset, retried up to 3 times;
//   4  G4X: VDECCLK_GATE_D bit 4 is clear again and read back (the library restores the value it found; 15.1 step 5 wants the bit clear
//      and a posting read);
//   5  the error state cleared: PGTBL_ER = 0, IPEIR_I965 = 0, EIR cleared, EIR read again; bits still set are stuck: ORed into EMR and
//      the master-error identity acknowledged;
//   6  965G/965GM: the display re-programmed.
//
// Ring bring-up (7.3), workarounds (7.5), interrupt enable and context invalidation come after this and are the device's (see
// IntelGen4Submission::recover for the ring side).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Engine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Interrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemReset.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen4 {

// The display around a 965G/965GM reset (DisplayLegacy). save(): shut the pipes down or save their state; restore(): program them again.
class IIntelGen4DisplayReset {
 public:
  [[nodiscard]] virtual bool save() = 0;
  [[nodiscard]] virtual bool restore() = 0;

 protected:
  ~IIntelGen4DisplayReset() = default;
};

struct ResetResult {
  uint32_t attempts = 0;          // resets tried (1 to 3)
  uint32_t stop_timeouts = 0;     // rings that did not report idle when stopped (expected for a hung ring)
  uint32_t stuck_errors = 0;      // EIR bits that stayed set and are now masked in EMR
  bool display_saved = false;
  bool display_restored = false;
  MemStatus reset_status = MemStatus::Ok;   // the library's answer to the last attempt
};

class IntelGen4Reset {
 public:
  static constexpr uint32_t kAttempts = 3;

  IntelGen4Reset(IntelGen4Mmio& mmio, Group group, intel_mem::IntelMemReset& reset, IntelGen4Interrupts& interrupts);

  // Steps 1 to 6. `engines`: the rings to stop (the present ones of the device). `display` may be null (no display driven; on G4X and
  // Ironlake the display is preserved and it is not called). Timeout when no attempt completed; Dead if the device stopped answering;
  // Invalid when the display could not be saved or restored (the reset itself is reported in `result`).
  [[nodiscard]] MemStatus reset(ArrayView<IntelGen4Engine* const> engines, IIntelGen4DisplayReset* display, ResetResult* result);

  // Step 5 alone (also used at start-up and on resume, 7.6 step 2). `*stuck`: the bits that stayed set.
  [[nodiscard]] MemStatus clear_errors(uint32_t* stuck);

 private:
  IntelGen4Mmio& mmio_;
  Group group_;
  intel_mem::IntelMemReset& reset_;
  IntelGen4Interrupts& interrupts_;
};

}  // namespace hardware::intel_gen4
