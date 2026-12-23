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

// Display core initialisation and uninitialisation (docs/Hardware/Intel/DisplaySkylakeAndLater.md 7.1), at driver load and resume:
//
//    1  DC states off (DC_STATE_EN = 0 through the rewrite loop), the DC-off domain held for the whole sequence
//    2  Wa_14011294188 (TGP/ADP PCH): PCH_DPMGUNIT_CLOCK_GATE_DISABLE
//    3  PCH (and version 14-30 PICA) reset handshake in HSW_NDE_RSTWRN_OPT
//    4  combo PHYs (versions 11-13)
//    5  PW1 (9-10: and MISC_IO; 20+: and PICA when asked); version 14: HOLD_PHY_*PG1_LATCH cleared
//    6  CD clock: the firmware's if valid, else the lowest point
//    7  DBUF tracker state service (version 12, DG2)
//    8  DBUF slice S1 and any slice already on; PM demand told the slice count (14+)
//    9  MBUS ABOX credits (11-13 except ADL-P)
//   10  BW buddy page masks (12+ integrated, DG1)
//   11  DG2: Synopsys PHY calibration (25 ms); a PHY that does not finish is reported unusable
//   12  Battlemage: CHICKEN_MISC_2 DARB_HALF_BLK_END_BURST (an open point of section 19: the named bit is set)
//   13  resume: the DMC program again
//   14  Wa_14011508470 (12-13), 15  Wa_14011503030 (13), 16  Wa_15013987218 (20)
//   then the clock gating of 15.5 (before outputs are enabled). Interrupts and hot-plug (step 17) are the caller's next step.
//
// Uninit is the reverse: DC states off, MBUS un-joined, every DBUF slice off, CD clock bypass, PW1 off (10 µs), combo PHYs off.
//
// The parts are the unit's objects for 15.1/15.2, 12.8, 12.9.5, 15.4, 12.6.1 and 15.5; the core only orders them. Not synchronised:
// load, suspend and resume run one at a time. The waits may sleep.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklCdclk.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklClockGating.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklComboPhy.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDbuf.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDcStates.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDmc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPmDemand.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPowerWells.hpp"

namespace hardware::intel_display_skl {

enum class [[nodiscard]] CoreStatus : uint8_t {
  Ok,
  DcState,             // step 1 (or uninit): DC_STATE_EN did not take 0
  PowerWell,           // a well of step 5 (or the DC-off domain) did not come on / go off
  Cdclk,               // step 6 / uninit: the CD clock could not be programmed
  Dbuf,                // step 8 / uninit: a DBUF slice did not follow its request
  PmDemand,            // step 8: the punit did not take the slice count
  Dmc,                 // step 13: the DMC program could not be loaded
  DeviceNotAnswering,  // a register read all-ones
};
const char* core_status_name(CoreStatus status);

struct CoreParts {
  IntelDisplaySklDcStates& dc;
  IntelDisplaySklPowerWells& wells;
  IntelDisplaySklCdclk& cdclk;
  IntelDisplaySklDbuf& dbuf;
  IntelDisplaySklPmDemand& pm_demand;
  IntelDisplaySklComboPhy& combo;
  IntelDisplaySklClockGating& gating;
  IntelDisplaySklDmc* dmc;   // null: no DMC (fused off, no file)
};

struct CoreInitOptions {
  bool resume = false;            // reload the DMC program (step 13)
  bool pica = false;              // version 20+: a Type-C/PICA port will be used; switch the PICA well on with PW1
  DramType dram = DramType::Unknown;
  uint8_t dram_channels = 0;
  uint32_t pipe_dmcs = 1;         // pipe DMCs to load on resume (bit n-1 for pipe DMC n; those whose well is on)
};

struct CoreInitResult {
  uint8_t failed_step = 0;        // the 7.1 step number that failed (0: none)
  bool cdclk_kept = false;        // step 6 kept the firmware's CD clock
  uint8_t dbuf_slices = 0;        // slices on after step 8
  uint32_t combo_phys_programmed = 0;
  uint32_t snps_uncalibrated = 0; // DG2: bit per PHY whose calibration did not finish in 25 ms (must not be used)
  bool dmc_loaded = false;
};

class IntelDisplaySklCore {
 public:
  static constexpr uint64_t kSnpsCalibrationUs = 25'000, kSnpsPollUs = 100, kPw1OffSettleUs = 10;
  static constexpr uint32_t kDisplayErrFatalMaskAll = 0xFFFFFFFFu;

  IntelDisplaySklCore(driver::IRegisterSpace& registers, driver::ITimeSource& time, const DisplayInfo& info, PchType pch, const CoreParts& parts)
      : r_(registers), time_(time), info_(info), pch_(pch), p_(parts) {}

  [[nodiscard]] CoreStatus init(const CoreInitOptions& options, CoreInitResult* result);
  [[nodiscard]] CoreStatus uninit();
  bool initialised() const { return initialised_; }

  // Step 11 alone: the PHYs (bit per PHY) whose calibration did not end in 25 ms. 0 off DG2.
  [[nodiscard]] uint32_t wait_snps_calibration();

 private:
  [[nodiscard]] CoreStatus init_locked(const CoreInitOptions& options, CoreInitResult* result);
  [[nodiscard]] CoreStatus enable_well(power::WellId id, const char* name);
  void reset_handshake();

  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
  PchType pch_;
  CoreParts p_;
  bool initialised_ = false;
};

}  // namespace hardware::intel_display_skl
