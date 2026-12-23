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

// The DCN multiple pipe/plane combiner (MPC, docs/Hardware/AMD/DisplayCore.md sections 7.2 step 8.3, 7.3 step 7, 11.4, 12.3, 16): the
// blend tree of MPCCs per OPP (initialise, insert a plane above a given MPCC or at the bottom, remove one), the blend settings, the
// background colour, the wait for an MPCC to go idle, the output depth (denormalisation) and the output rate control. The tree is
// read back from the hardware (MPC_OUT_MUX and the MPCC_BOT_SEL chain), so no copy can drift from what the hardware has. The caller
// serialises changes to one OPP's tree (they touch several registers).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"

namespace hardware::amd_display {

inline constexpr uint32_t kAmdMpcNone = 0xF;   // "no MPCC / DPP / OPP / OTG" in every selector

// MPCC_CONTROL and the gains (11.4, 12.3 step 4).
struct AmdDisplayBlend {
  uint32_t alpha_mode = 0;          // MPCC_ALPHA_BLND_MODE: 0 per-pixel alpha, 1 per-pixel x global gain, 2 global alpha only
  bool premultiplied = false;       // MPCC_ALPHA_MULTIPLIED_MODE
  bool overlap_only = false;        // MPCC_BLND_ACTIVE_OVERLAP_ONLY
  uint32_t global_alpha = 0xFF;     // MPCC_GLOBAL_ALPHA (8 bits)
  uint32_t global_gain = 0xFF;      // MPCC_GLOBAL_GAIN (8 bits)
  uint32_t background_bpc = 2;      // MPCC_BG_BPC (DCN 2+)
  uint32_t bottom_gain_mode = 0;    // MPCC_BOT_GAIN_MODE
  // MPCC_TOP_GAIN, MPCC_BOT_GAIN_INSIDE/OUTSIDE (DCN 2+). The document names the registers but not their fixed-point format or a
  // unity value, so they are written only when the caller sets `program_gains` with values it knows (an open gap).
  bool program_gains = false;
  uint32_t top_gain = 0;
  uint32_t bottom_gain_inside = 0;
  uint32_t bottom_gain_outside = 0;
};

class AmdDisplayMpc {
 public:
  AmdDisplayMpc(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, AmdDisplayVersion version)
      : registers_(registers), time_(time), group_(amd_dcn_group(version)), version_(version) {}

  // 7.2 step 8.3: every MPCC's selectors and every output mux to 0xF.
  [[nodiscard]] AmdDisplayStatus init();
  // 12.3 insert: MPCC `mpcc` takes DPP `dpp` into OPP `opp`'s tree, locked by OTG `otg`, directly above MPCC `below` (kAmdMpcNone: at
  // the bottom). BadArgument when `mpcc` is already in a tree or `below` is not in this OPP's tree.
  [[nodiscard]] AmdDisplayStatus insert(uint32_t mpcc, uint32_t dpp, uint32_t opp, uint32_t otg, uint32_t below);
  // 12.3 remove: unlink `mpcc` from OPP `opp`'s tree and reset its selectors. BadArgument when it is not in that tree.
  [[nodiscard]] AmdDisplayStatus remove(uint32_t mpcc, uint32_t opp);
  // The MPCCs of an OPP's tree from the top down; `count` gets how many (at most out.size()).
  [[nodiscard]] AmdDisplayStatus tree(uint32_t opp, ArrayView<uint8_t> out, uint32_t* count);
  // 12.3 step 4.
  [[nodiscard]] AmdDisplayStatus set_blend(uint32_t mpcc, const AmdDisplayBlend& blend);
  // 12.3: the background colour of the bottom-most MPCC, 10-bit components (written << 2 into the 12-bit fields).
  [[nodiscard]] AmdDisplayStatus set_background(uint32_t mpcc, uint16_t r_cr, uint16_t g_y, uint16_t b_cb);
  // 12.3: wait for MPCC_IDLE = 1 and, where the field exists (DCN 2+), MPCC_DISABLED = 1 (1 us x 100000).
  [[nodiscard]] AmdDisplayStatus wait_idle(uint32_t mpcc);
  // 12.3 output depth: MPC_OUT_DENORM_MODE for 6, 8, 9, 10, 11 or 12 bits.
  [[nodiscard]] AmdDisplayStatus set_output_depth(uint32_t opp, uint32_t bits);
  // 7.3 step 7 and section 16: DCN 2.0.1 programs the rate control (two pixels per clock: interlaced, 4:2:0, ODM; the flow-control count
  // is the horizontal blank, halved for two pixels per clock or ODM and again for 4:1); DCN 3.0+ always turns it off; DCN 1.x and the
  // other 2.x MPCs have no such control (nothing is written).
  [[nodiscard]] AmdDisplayStatus set_output_rate(uint32_t opp, bool two_pixels_per_clock, uint32_t h_blank, uint32_t odm_segments);

 private:
  [[nodiscard]] bool read_sel(AmdDisplayField field, uint32_t instance, uint32_t* value) { return registers_.read_field(field, instance, value); }
  // The MPCC whose MPCC_BOT_SEL is `target` in OPP `opp`'s tree (kAmdMpcNone with *is_mux = true when the mux points at it).
  [[nodiscard]] AmdDisplayStatus find_above(uint32_t opp, uint32_t target, uint32_t* above, bool* is_mux);

  AmdDisplayRegisterMap& registers_;
  driver::ITimeSource& time_;
  AmdDcnGroup group_;
  AmdDisplayVersion version_;
};

}  // namespace hardware::amd_display
