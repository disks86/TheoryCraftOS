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

// The register side of the display supervisor (docs/Hardware/Nvidia/DisplayEvo.md 12.3.2 and 12.3.6): which heads a stage affects and
// which change their clock, the release of a stage, and the armed and assembly state of heads and output resources (raster, pixel clock,
// depth, OR head mask, protocol and link mask). The stage work itself (VBIOS scripts, VPLL, OR clocks) builds on these.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCoreMethods.hpp"   // NvEvoOrType
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"

namespace hardware::nv_evo {

// The stage number (1 to 3) of the stage bits an interrupt reported (NvEvoInterruptReport::supervisor: bit 0 stage 1, bit 1 stage 2, bit 2
// stage 3); 0 for none. With more than one bit (a missed interrupt), the earliest stage is the one to run.
constexpr uint32_t nv_evo_super_stage(uint8_t bits) { return bits & 7u ? static_cast<uint32_t>(__builtin_ctz(bits & 7u)) + 1u : 0u; }

struct NvEvoSuperHeads {
  uint32_t affected = 0;       // bit h: head h is changing
  uint32_t clock_change = 0;   // bit h: head h's pixel clock changes
};

// Reads the per-head flags of 12.3.2 for `stage` (1 to 3) over the heads of `head_mask`; on EVO2 and NVDisplay each head's flag register
// is written 0 after reading, as the document requires. BadArgument for stage 0 or above 3; Unsupported for NV04; DeviceLost on all-ones.
[[nodiscard]] NvEvoStatus nv_evo_super_heads(driver::IRegisterSpace& bar0, const NvEvoChip& chip, uint32_t stage, uint32_t head_mask,
                                             NvEvoSuperHeads& out);
// Lets the engine go on to the next stage (12.3.2): write 0x80000000 to the release register. Every stage must be released, even one with
// nothing to do.
void nv_evo_super_release(driver::IRegisterSpace& bar0, const NvEvoChip& chip);

// A head's state as the engine holds it (12.3.6).
struct NvEvoHeadState {
  uint32_t pixel_clock_hz = 0;
  bool clock_1000_1001 = false;   // GB202: the clock is multiplied by 1000/1001
  uint16_t h_total = 0, v_total = 0;
  uint16_t h_sync_end = 0, v_sync_end = 0;
  uint16_t h_blank_end = 0, v_blank_end = 0;
  uint16_t h_blank_start = 0, v_blank_start = 0;
  uint8_t depth = 0;   // EVO2: head depth code bits 9:6; NVDisplay bits 7:4; EVO1 keeps it in the OR state (0 here)
  // The sync polarities of the same word (it is the armed or assembly copy of HEAD_SET_CONTROL_OUTPUT_RESOURCE: 907d to 987d bits 3 and
  // 4, NVDisplay bits 2 and 3). EVO1 keeps them in the OR state.
  bool hsync_negative = false, vsync_negative = false;
  uint8_t crc_mode = 0;   // bits 1:0 of that word (907d on)
};
[[nodiscard]] NvEvoStatus nv_evo_read_head_state(driver::IRegisterSpace& bar0, const NvEvoChip& chip, uint32_t head, bool armed, NvEvoHeadState& out);

// SOR protocol codes of 12.3.6.
namespace sor_protocol {
inline constexpr uint8_t kLvdsCustom = 0x0, kTmdsA = 0x1, kTmdsB = 0x2, kTmdsDual = 0x5, kDpA = 0x8, kDpB = 0x9, kCustom = 0xf;
}

struct NvEvoOrState {
  uint32_t head_mask = 0;   // heads driving this OR (EVO1: bits 1:0; EVO2: 3:0; NVDisplay: 7:0)
  uint8_t protocol = 0;     // bits 11:8
  uint8_t depth = 0;        // EVO1 SOR and PIOR: bits 19:16
  uint8_t link_mask = 0;    // SOR: sublinks from the protocol (A = 1, B = 2, both = 3); LVDS and custom: 1 until the VBIOS says otherwise
  // EVO1 SOR and PIOR: the polarities of the same word (the armed or assembly copy of SOR/PIOR_SET_CONTROL: bits 12, 13 and 14). A DAC
  // keeps its polarities in DAC_SET_POLARITY, whose state 12.3.6 does not give (false here).
  bool hsync_negative = false, vsync_negative = false, de_sync_negative = false;
};
// The state of OR `index` of `type` (12.3.6). BadArgument for an OR type the generation does not have (PIOR from GF119, DAC from GV100) or
// an index above its table; DeviceLost on all-ones.
[[nodiscard]] NvEvoStatus nv_evo_read_or_state(driver::IRegisterSpace& bar0, const NvEvoChip& chip, NvEvoOrType type, uint32_t index, bool armed,
                                               NvEvoOrState& out);
// The sublink mask a SOR protocol implies.
constexpr uint8_t nv_evo_sor_link_mask(uint8_t protocol) {
  switch (protocol) {
    case sor_protocol::kTmdsB:
    case sor_protocol::kDpB: return 2;
    case sor_protocol::kTmdsDual: return 3;
    default: return 1;
  }
}

}  // namespace hardware::nv_evo
