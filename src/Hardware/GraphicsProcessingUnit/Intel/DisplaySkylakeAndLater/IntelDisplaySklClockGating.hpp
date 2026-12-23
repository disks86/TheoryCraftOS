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

// Clock gating and chicken bits (docs/Hardware/Intel/DisplaySkylakeAndLater.md 15.5):
//
//   init()                    the platform table, at core initialisation and after resume (after the core is up, before outputs)
//   pipe_chicken(pipe)        PIPE_CHICKEN on every pipe enable (version 11+): #1153, Wa_1605353570, underrun recovery, Wa_14010547955
//   pre_plane_update /        version 11 per-pipe dynamic gating: DPFR while a scaler is in use (Wa_2006604312), cursor while HDR
//   post_plane_update         output shows the cursor (Wa_1604331009); set before the update that needs it, cleared after the update
//                             that no longer does
//   gmbus_transfer(active)    #0868: GMBUS clock gating off for the length of a transfer (Skylake-class PCHs, Broxton, Gemini Lake)
//
// Read-modify-writes only; nothing waits. Not synchronised: init() and the pipe calls run on the commit path, gmbus_transfer() under
// the GMBUS lock; the two touch different registers.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"

namespace hardware::intel_display_skl {

class IntelDisplaySklClockGating {
 public:
  static constexpr uint32_t kRmTimeoutBroxtonUs = 950;
  // Bits of 15.5 that the generated register header has no name for (Wa #1142).
  static constexpr uint32_t kKblArbFillSpare22 = 1u << 22, kKblArbFillSpare14 = 1u << 14, kKblArbFillSpare13 = 1u << 13;

  IntelDisplaySklClockGating(driver::IRegisterSpace& registers, const DisplayInfo& info, PchType pch)
      : r_(registers), info_(info), pch_(pch) {}

  void init();
  // The PIPE_CHICKEN value bits this version sets and clears.
  void pipe_chicken_bits(uint32_t* set, uint32_t* clear) const;
  void pipe_chicken(uint8_t pipe);

  // Version 11 only (no effect elsewhere): what the next plane update of `pipe` needs.
  void pre_plane_update(uint8_t pipe, bool scaler_in_use, bool hdr_with_cursor);
  void post_plane_update(uint8_t pipe, bool scaler_in_use, bool hdr_with_cursor);
  // The CLKGATE_DIS_PSL bits this object holds set for a pipe.
  uint32_t dynamic_bits(uint8_t pipe) const { return pipe < 4 ? dynamic_[pipe] : 0u; }

  // Whether #0868 applies to this part (and so gmbus_transfer() writes anything).
  [[nodiscard]] bool gmbus_gating_workaround() const;
  void gmbus_transfer(bool active);

 private:
  driver::IRegisterSpace& r_;
  DisplayInfo info_;
  PchType pch_;
  uint32_t dynamic_[4] = {};
};

}  // namespace hardware::intel_display_skl
