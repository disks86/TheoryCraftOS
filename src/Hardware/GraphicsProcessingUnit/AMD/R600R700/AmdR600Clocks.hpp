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

// The clocks of an R600/R700 (docs/Hardware/AMD/R600R700.md section 15.5): the engine reference clock (xclk) of each generation, and
// the UVD clocks (VCLK, DCLK) through the chip's UPLL routine.
//
// The R6xx routine (RV610 to RV635, and its RS780/RS880 form with the GFX macro bypass and REFCLK_SRC_SEL) is written here from 15.5
// steps 1 to 10, with the divider search of the RadeonKmsCore unit (amd_radeon::upll_parameters / upll_dividers: reference divider 34
// or 4, feedback factor reference divider + 1). The VideoCodecs unit's R600 routine is not used: it takes the factor as 34 or 4 and
// writes 33 or 3 into UPLL_REF_DIV, one less than 15.5 step 5 (status file, integration request). The RV770 routine (RV770, RV730,
// RV710) and the Evergreen routine RV740 uses (16) are the VideoCodecs unit's (amd_video::AmdVideoRadeonClocks, VideoCodecs.Legacy.md
// 2.4), which follow 15.5. This file chooses the routine and the feedback-divider rule of 15.5 step 6 from the chip, gives it the
// SPLL reference from the video BIOS, and serialises the changes (the UVD bring-up, the IB test and DPM all set the clocks). Engine
// and memory clocks go through ATOM or DPM (15.5, 15.7), not through this file.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600UvdBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonUvd.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoRadeonClocks.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_r600 {

// 15.5: the fixed TCLK that CG_CLKPIN_CNTL.MUX_TCLK_TO_XCLK selects, in 10 kHz units (100 MHz).
inline constexpr uint32_t kTclk10Khz = 10000;

// 15.5: the engine reference clock in 10 kHz units. R7xx: TCLK when MUX_TCLK_TO_XCLK is set, else the crystal / 4 when XTALIN_DIVIDE is
// set, else the crystal. R6xx: the crystal. `crystal` is the reference clock of the BIOS firmware-info table (10 kHz units).
uint32_t engine_reference_clock(AmdR600Mmio& mmio, uint32_t crystal);

// The UPLL routine of the chip (15.5, 16). False for chips without UVD (R600 itself, the RS780/RS880 boards 1.2 lists without it).
[[nodiscard]] bool uvd_clock_routine(const AmdR600Chip& chip, amd_video::UvdClockRoutine* out);
// 15.5 R6xx: the UPLL timing (the control-request handshake polls 100 times 10 ms after a 10 ms settle; 15 ms after the divider and
// the reset change; 100 ms after the switch to the PLL outputs).
inline constexpr uint64_t kUpllHandshakeSettleUs = 10'000, kUpllPollUs = 10'000, kUpllDividerSettleUs = 15'000, kUpllSwitchUs = 100'000;
inline constexpr uint32_t kUpllPolls = 100;

// 15.5 step 6: RV670, RV620 and RV635 shift the feedback divider right by one; the other R6xx chips set its bit 0.
bool uvd_fb_div_shift(const AmdR600Chip& chip);

// The chip's UVD clocks. `spll_reference`: the SPLL reference clock of the BIOS firmware-info table (10 kHz units; 10000 for a 100 MHz
// reference, which selects reference divider 34 on R6xx). One change at a time (a lock around the sequence, which sleeps).
class AmdR600UvdClocks final : public amd_radeon::IAmdRadeonUvdClocks, public IAmdR600UvdClocks {
 public:
  AmdR600UvdClocks(AmdR600Mmio& mmio, uint32_t spll_reference);
  AmdR600UvdClocks(const AmdR600UvdClocks&) = delete;
  AmdR600UvdClocks& operator=(const AmdR600UvdClocks&) = delete;

  // Whether the chip has a UPLL routine (it has UVD).
  bool present() const { return present_; }
  // VCLK and DCLK in 10 kHz units; both 0 puts the PLL to sleep. BadConfig without UVD or without a reference clock.
  [[nodiscard]] amd_video::ClockStatus set(uint32_t vclk, uint32_t dclk);
  // What the last change set (0/0 until one succeeded, and again after a failed one: the PLL is left on its bypass clock).
  uint32_t vclk() const { return vclk_; }
  uint32_t dclk() const { return dclk_; }

  // --- amd_radeon::IAmdRadeonUvdClocks and IAmdR600UvdClocks (the same call)
  [[nodiscard]] bool set_uvd_clocks(uint32_t vclk, uint32_t dclk) override { return set(vclk, dclk) == amd_video::ClockStatus::Ok; }

 private:
  // The routines of these chips never use the SMC index space, the AtomBIOS divider query or the SMU mailbox of AmdVideoClockPlatform
  // (those belong to Sumo/Palm/Aruba, SI and CIK); the platform refuses them, so a wrong routine choice could not touch anything.
  class Platform final : public amd_video::AmdVideoClockPlatform {
   public:
    uint32_t smc_read(uint32_t) override { return 0xFFFFFFFFu; }
    void smc_write(uint32_t, uint32_t) override {}
    [[nodiscard]] bool atom_post_divider(amd_video::AtomDividerMode, uint32_t, uint32_t*) override { return false; }
    [[nodiscard]] bool smu_message(uint16_t, bool, uint32_t) override { return false; }
  };

  [[nodiscard]] amd_video::ClockStatus r6xx(uint32_t vclk, uint32_t dclk);
  [[nodiscard]] bool handshake();

  AmdR600Mmio& mmio_;
  amd_video::AmdVideoRegisters registers_;
  Platform platform_;
  amd_video::AmdVideoRadeonClocks clocks_;
  amd_video::UvdClockRequest request_;
  bool present_ = false;
  kernel::Mutex lock_;
  uint32_t vclk_ = 0, dclk_ = 0;
};

}  // namespace hardware::amd_r600
