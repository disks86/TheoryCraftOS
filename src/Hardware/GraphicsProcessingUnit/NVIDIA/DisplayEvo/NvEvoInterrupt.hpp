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

// Display interrupts (docs/Hardware/Nvidia/DisplayEvo.md section 14): reading the status registers of every generation, acknowledging what
// was read, decoding channel exceptions (5.8), and the per-head vblank enables. nv_evo_service_interrupt() does only register work and
// allocates nothing, so it may run in an interrupt handler; what it reports (a supervisor stage, an exception) is handled by the caller in a
// context that can sleep.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"

namespace hardware::nv_evo {

// Exception types (5.8).
enum class NvEvoErrorType : uint8_t {
  None = 0,
  PushBuffer = 1,
  Trap = 2,
  ReservedMethod = 3,
  InvalidArgument = 4,
  InvalidState = 5,
  Reserved6 = 6,
  UnresolvableHandle = 7,
};
const char* nv_evo_error_type_name(NvEvoErrorType type);

struct NvEvoException {
  uint32_t chid = 0;     // control index of the channel
  uint32_t method = 0;   // method byte offset
  NvEvoErrorType type = NvEvoErrorType::None;
  uint32_t data = 0;
  uint32_t code = 0;     // EVO1: ERROR_ADDR bits 23:16; EVO2/NVDisplay: EXC_CODE (NVDisplay: channels 0 to 32 only)
};

// Decodes an exception status word (EVO1 ERROR_ADDR, EVO2 EXC_STAT, NVDisplay FE_EXCEPT) of this family.
NvEvoException nv_evo_decode_exception(NvEvoFamily family, uint32_t chid, uint32_t status);

struct NvEvoInterruptReport {
  static constexpr uint32_t kMaxExceptions = 16;

  bool any = false;                   // something of this unit was pending
  uint32_t vblank_heads = 0;          // bit h: vblank on head h
  uint32_t awaken[3] = {0, 0, 0};     // bit chid (0 to 95): the channel wrote an AWAKEN notifier
  uint8_t supervisor = 0;             // stage bits: 1 = stage 1, 2 = stage 2, 4 = stage 3 (14.2 bits 6:4 shifted down)
  bool vbios_release = false;         // the VBIOS asks for the display back
  uint32_t error_disp = 0;            // NVDisplay CTRL_ERROR (0x611848): RG underflows and other errors
  uint32_t exception_count = 0;
  uint32_t exceptions_dropped = 0;    // acknowledged but not kept: more than kMaxExceptions at once
  NvEvoException exceptions[kMaxExceptions];
  bool pvideo = false;                // NV10 to NV40: the PVIDEO status was pending (and written back)

  bool awakened(uint32_t chid) const { return chid < 96 && (awaken[chid / 32] >> (chid % 32)) & 1u; }
  void add_awaken(uint32_t chid) {
    if (chid < 96) awaken[chid / 32] |= 1u << (chid % 32);
  }
  void add_exception(const NvEvoException& e) {
    if (exception_count < kMaxExceptions) exceptions[exception_count++] = e;
    else ++exceptions_dropped;
  }
};

struct NvEvoInterruptContext {
  uint32_t head_mask = 0;   // heads that exist (NvEvoEngine::resources(); NV04: nv_evo_nv04_resources())
  bool gsp_rm = false;      // TU102+ under GSP-RM: the host only sees vblank (14.4)
};

// Reads, acknowledges and decodes every pending display interrupt (14.1 to 14.4) and fills `out`. DeviceLost when the top-level status reads
// all-ones (nothing is written then).
[[nodiscard]] NvEvoStatus nv_evo_service_interrupt(driver::IRegisterSpace& bar0, const NvEvoChip& chip, const NvEvoInterruptContext& context,
                                                   NvEvoInterruptReport& out);

// Turns head `head`'s vblank interrupt on or off (7.1 step 7, 5.4, 14.3, 14.4). BadArgument for a head the family cannot have.
[[nodiscard]] NvEvoStatus nv_evo_set_vblank(driver::IRegisterSpace& bar0, const NvEvoChip& chip, const NvEvoInterruptContext& context, uint32_t head,
                                            bool enable);

}  // namespace hardware::nv_evo
