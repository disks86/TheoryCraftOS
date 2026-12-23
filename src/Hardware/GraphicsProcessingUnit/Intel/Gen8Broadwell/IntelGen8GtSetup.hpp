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

// The GT hardware setup of docs/Hardware/Intel/Gen8Broadwell.md section 7 step 7 (repeated after every full reset and on resume) with
// the global workarounds of 16.2:
//
//   7.1  eDRAM parts: HSW_IDICR |= 0xf << 16.
//   7.2  L3 LRA, HSW_GTT_CACHE_EN and the private PAT: these are the memory-and-submission unit's step 6 (IntelMemQuirks,
//        IntelMemPat), which IntelMemGt runs before this one; apply_gtt_part() runs them alone where no IntelMemGt is in charge
//        (after a full reset, K4).
//   7.3  Broadwell clock gating and workarounds, 7.4 the Cherryview ones, both with
//   7.5  the L3SQCREG1 credit procedure (MISCCPCTL DOP clock gating off around it, a read-back and a 1 us wait).
//
// Every write is a read-modify-write of the bits the document names except the masked RCS PSMI_CTL write. The wells are held for the
// whole sequence. A register that reads all-ones stops the sequence with Dead; the writes made before stay (they are what the reset
// default would be overwritten with anyway).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Identity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_gen8 {

using intel_mem::MemStatus;

struct Gen8L3Credits {
  uint32_t general;   // 30 Broadwell, 38 Cherryview
  uint32_t high;      // 2
};
Gen8L3Credits gen8_l3_credits(Gen8Platform platform);

class IntelGen8GtSetup {
 public:
  // Steps 7.1, 7.3 to 7.5. `edram` from the topology (HSW_EDRAM_CAP). NoWake if the wells cannot be woken (nothing written), Dead if a
  // register reads all-ones.
  [[nodiscard]] static MemStatus apply(intel_mem::IntelMemUncore& uncore, const Gen8DeviceInfo& device, bool edram);
  // Step 7.2 by itself: the L3 LRA, the GTT cache enable and the private PAT through the memory-and-submission unit.
  [[nodiscard]] static MemStatus apply_gtt_part(intel_mem::IntelMemUncore& uncore);
  // The L3SQCREG1 procedure of 7.5 alone (called by apply()); the wells must be held.
  [[nodiscard]] static MemStatus program_l3_credits(intel_mem::IntelMemUncore& uncore, Gen8L3Credits credits);
};

}  // namespace hardware::intel_gen8
