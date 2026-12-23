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
// The register part of the DCN bring-up (docs/Hardware/AMD/DisplayCore.md section 7.2): VGA release (step 2), the reference clock check
// (step 4), allowing power gating (step 7), the pipe reset of step 8 (blank running OTGs, DET to 0, MPCC reset, HUBP blank, clocks off,
// power gate, OTG double-buffer modes, DSC gating, self-refresh), clock gating (step 13) and the arbiter set-up of DCN 3.0+. The steps
// that go through the VBIOS, DMUB, the link encoders, audio, panels, the DMCU, the SMU and interrupts (1, 3, 5, 6, 9 to 12, 14, 15) are
// the callers' (they sit in other blocks).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayClocks.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDpp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHubbub.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHubp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayMpc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayOpp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayOtg.hpp"

namespace hardware::amd_display {

struct AmdDisplayInitOptions {
  uint32_t dccg_reference_khz = 0;     // the crystal (VBIOS firmware information table); 0 skips step 4 and the arbiter set-up
  bool vbios_accelerated = false;      // step 2 runs only when the VBIOS is not in accelerated mode
  bool seamless_boot = false;          // keep the firmware's display: skip step 8
  bool stutter_disabled = false;       // step 8.7: keep self-refresh forced off
  AmdDisplayBlackSpace black = AmdDisplayBlackSpace::RgbFull;   // 8.1: the black the DPG shows on running streams
};

// What init() found (step 8.1): the OTGs that were running, and the OPPs feeding them.
struct AmdDisplayInitReport {
  uint32_t dchub_reference_khz = 0;
  uint32_t running_otgs = 0;            // bit mask
  uint32_t running_opps = 0;            // bit mask
  uint32_t gated_pipes = 0;             // bit mask of pipes whose HUBP/DPP domains were gated (versions with per-pipe domains)
};

class AmdDisplayInit {
 public:
  AmdDisplayInit(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, AmdDisplayVersion version)
      : registers_(registers), time_(time), group_(amd_dcn_group(version)), version_(version), otg_(registers, time, version),
        opp_(registers, time, version), mpc_(registers, time, version), hubp_(registers, time, version), dpp_(registers, time, version),
        hubbub_(registers, time, version), clocks_(registers, time, version) {}

  // Steps 2, 4, 7, 8, 13 and the DCN 3.0+ arbiter, in order; stops at the first failure.
  [[nodiscard]] AmdDisplayStatus init(const AmdDisplayInitOptions& options, AmdDisplayInitReport* report);

  // Step 2: if any D<n>VGA_MODE_ENABLE is set, write 0 to D1..D4VGA_CONTROL, then VGA_TEST_ENABLE = 1 and VGA_TEST_RENDER_START = 1.
  // `released` says whether anything was done.
  [[nodiscard]] AmdDisplayStatus release_vga(bool* released);
  // Step 7: clear DOMAIN<n>_POWER_FORCEON in every DOMAIN<n>_PG_CONFIG, with IP_REQUEST_EN = 1 around it on DCN 2.x.
  [[nodiscard]] AmdDisplayStatus allow_power_gating();
  // Step 8.
  [[nodiscard]] AmdDisplayStatus reset_pipes(const AmdDisplayInitOptions& options, AmdDisplayInitReport* report);
  // Step 13: DCCG_GATE_DISABLE_CNTL* = 0 and DCFCLK_CNTL.DCFCLK_GATE_DIS = 0.
  [[nodiscard]] AmdDisplayStatus enable_clock_gating();

 private:
  [[nodiscard]] AmdDisplayStatus blank_running_otg(uint32_t otg, const AmdDisplayInitOptions& options, uint32_t* opps);
  [[nodiscard]] AmdDisplayStatus gate(PgBlock block, uint32_t instance, bool* gated);

  AmdDisplayRegisterMap& registers_;
  driver::ITimeSource& time_;
  AmdDcnGroup group_;
  AmdDisplayVersion version_;
  AmdDisplayOtg otg_;
  AmdDisplayOpp opp_;
  AmdDisplayMpc mpc_;
  AmdDisplayHubp hubp_;
  AmdDisplayDpp dpp_;
  AmdDisplayHubbub hubbub_;
  AmdDisplayClocks clocks_;
};

}  // namespace hardware::amd_display
