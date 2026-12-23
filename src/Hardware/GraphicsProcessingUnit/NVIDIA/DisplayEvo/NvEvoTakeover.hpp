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

// Taking over the display the VBIOS lit without blanking it (docs/Hardware/Nvidia/DisplayEvo.md 7.5 step 7, 12.3.6, 18 step 8).
//
// At driver start every armed OR names the heads it is driven by and its protocol: those heads are "already enabled". For each such head
// the boot state keeps its armed raster, exact pixel clock, depth and polarities, the OR and the DCB output it belongs to (through
// NvEvoSuperStage::head_or), the mode those words describe, and on a DP output the link the VBIOS trained (12.7.3 read back). The first
// commit then restates exactly that configuration (nv_evo_takeover_methods: the OR's SET_CONTROL with the same owner, protocol, depth and
// polarities, and the head's raster, clock and output resource, word for word), so the armed state does not change, the engine starts
// no modeset supervisor, and only the surface and viewport the caller adds take effect. A head is shown with a new picture on the next
// vertical blank instead of going dark.
//
// What the armed state does not say: whether a head is interlaced (12.3.6 gives no structure bit; the raster is taken as progressive,
// see the status file), and the polarities of an EVO1 DAC (kept in DAC_SET_POLARITY, not in the 12.3.6 words). NV04 has no armed state:
// its takeover is the head state save of 6.2 (NvEvoNv04State). Under GSP-RM the display state is RM's (3.3): GspOwned.
//
// Locking: plain register reads, called once at bring-up by the display's owner before the first commit.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCoreMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHead.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoSuperStage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoSupervisor.hpp"

namespace hardware::nv_evo {

inline constexpr uint32_t kNvEvoMaxBootHeads = 8;

// The mode a head's raster words describe (12.2.1 read backwards): active = blank start - blank end, sync start = total - blank end - 1,
// sync end = sync start + sync end word + 1, blank end = total; the clock rounded to kHz. BadArgument for words no mode produces (no
// clock or total, blank start not after blank end or not below the total, the sync not inside the blanking).
[[nodiscard]] NvEvoStatus nv_evo_mode_from_head_state(const NvEvoHeadState& state, NvEvoMode& out);
// The refresh rate of the head in millihertz (pixel clock / (h total * v total)); 0 when a total is 0.
uint32_t nv_evo_head_refresh_millihz(const NvEvoHeadState& state);

// The link the VBIOS trained on a DP SOR, read back from SOR_CLK and DP_CTRL (12.7.3): G94 to GF116 bit 18 of 0x614300 (2.7 Gb/s, else
// 1.62), GF119 to TU10x bits 22:18 of 0x612300 as the DPCD code, GA102+ the LINK_SPEED code; the lane count from the DP_CTRL lane mask of
// the sublink, enhanced framing from its bit 14. lanes = 0 when the lane mask is empty. BadArgument for a SOR past the family's table or
// a GA102 code with no DPCD rate; Unsupported before G94 (no DP); DeviceLost on all-ones.
[[nodiscard]] NvEvoStatus nv_evo_read_dp_link(driver::IRegisterSpace& bar0, const NvEvoChip& chip, uint32_t sor, uint8_t link_mask, NvEvoDpLinkConfig& out);

struct NvEvoBootHead {
  uint32_t head = 0;
  NvEvoHeadState state;             // the armed head state
  NvEvoHeadOr output;               // the OR driving it (found = true), with the DCB output when one matches
  NvEvoMode mode;                   // what the raster describes (progressive)
  uint32_t refresh_millihz = 0;
  NvEvoDpLinkConfig dp_link;        // a DP SOR: the trained link (lanes 0 for other protocols)
};

struct NvEvoBootState {
  NvEvoBootHead heads[kNvEvoMaxBootHeads];
  uint32_t count = 0;
  uint32_t lit_heads = 0;        // bit h: head h is lit and in heads[]
  uint32_t undecodable = 0;      // bit h: head h has an armed OR but its raster describes no mode (not taken over: the first commit sets it)
  const NvEvoBootHead* find(uint32_t head) const {
    for (uint32_t i = 0; i < count; ++i) {
      if (heads[i].head == head) return &heads[i];
    }
    return nullptr;
  }
};

// Reads what the VBIOS left lit (7.5 step 7) over the heads of `head_mask` (NvEvoResources::head_mask). A head with no armed OR is not
// lit; one whose OR is armed but whose raster or clock reads 0 or describes no mode is counted in `undecodable`. DP SORs get their link
// read back (and given to `stage` through set_dp_link, so a later stage 2.2 of the same output programs the right transfer unit).
// GspOwned under GSP-RM (`gsp_rm`, or a chip where GSP-RM is required); Unsupported for NV04; DeviceLost on all-ones reads.
[[nodiscard]] NvEvoStatus nv_evo_read_boot_state(driver::IRegisterSpace& bar0, const NvEvoChip& chip, NvEvoSuperStage& stage, uint32_t head_mask,
                                                 bool gsp_rm, NvEvoBootState& out);

// The core methods that restate a lit head's configuration unchanged (12.3.6): the OR's SET_CONTROL (owner = the OR's armed head mask,
// the protocol, on 507d to 887d the polarities and, from 837d, the depth), the head's raster and exact clock (nv_evo_head_mode with
// NvEvoRaster::clock_hz), and on 907d and later HEAD_SET_CONTROL_OUTPUT_RESOURCE with the armed polarities, depth and CRC mode. The
// caller appends the surface (nv_evo_head_core_surface, a base or window flip), the viewport and the UPDATE. BadArgument for a boot
// head without an OR or with a depth code the method cannot carry (NVDisplay codes above 8); failures of the method builders pass up.
[[nodiscard]] NvEvoStatus nv_evo_takeover_methods(const NvEvoChip& chip, const NvEvoBootHead& boot, NvEvoMethodList& out);

}  // namespace hardware::nv_evo
