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

// BACO ("bus active, chip off") of Bonaire and Hawaii: docs/Hardware/AMD/SouthernSeaIslands.Baco.md and main document section 15.6.
//   - the board test (the PowerPlay BACO capability, which the caller reads from the video BIOS, and CC_BIF_BX_FUSESTRAP0.STRAP_BIF_PX_CAPABLE);
//   - entering BACO: nothing when BACO_CNTL.BACO_MODE is already set, else the GPIO, framebuffer-reject, bypass-clock, PLL-off and enter
//     tables (generated into AmdSiBacoTables.hpp) in order;
//   - leaving BACO: nothing when BACO_MODE is clear, else at least 20 ms after the regulator went off, the exit table and the clean-up table;
//   - the BACO reset of 15.6 step 2: enter, and only when that succeeded, exit.
// The tables' accesses to GCK_SMC_IND_INDEX / _DATA (0x200 / 0x204) go through AmdSiRegisterAccess's SMC pair (its lock, the address written
// to the index register), every other offset is a direct register. A poll reads once per millisecond, 5000 times; a failed poll ends the
// sequence. After leaving BACO the chip is at its power-on state: the caller runs section 7 from the start, firmware included.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiBacoTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_si {

inline constexpr uint32_t kBacoCntl = 0x5394;
inline constexpr uint32_t kBacoCntlMode = 1u << 6;          // BACO_MODE
inline constexpr uint32_t kCcBifBxFusestrap0 = 0x535C;
inline constexpr uint32_t kStrapBifPxCapable = 1u << 1;
inline constexpr uint32_t kBacoSmcIndex = 0x200;            // GCK_SMC_IND_INDEX
inline constexpr uint32_t kBacoSmcData = 0x204;             // GCK_SMC_IND_DATA
inline constexpr uint32_t kBacoPollReads = 5000;
inline constexpr uint64_t kBacoPollIntervalUs = 1000;
inline constexpr uint64_t kBacoRegulatorOffUs = 20000;     // wait after the regulator was switched off, before leaving

enum class BacoTable : uint8_t { Gpio, FbReqReject, UseBypassClock, TurnOffPlls, Enter, Exit, Clean, None };
const char* baco_table_name(BacoTable table);

enum class BacoStatus : uint8_t {
  Done,
  AlreadyInState,   // enter: BACO_MODE already set; exit: already clear
  NotSupported,     // not Bonaire or Hawaii
  PollTimeout,      // a poll of `table` step `step` (1-based) did not see its value
  BadTable,         // an SMC data access before any index write (never in the companion's tables)
};
const char* baco_status_name(BacoStatus status);

struct BacoResult {
  BacoStatus status = BacoStatus::Done;
  BacoTable table = BacoTable::None;
  uint32_t step = 0;
  uint32_t last_value = 0;   // the last value read by the failed poll
};

// The board test of the companion: the chip is Bonaire or Hawaii, the PowerPlay table sets the BACO platform capability and the strap
// register has STRAP_BIF_PX_CAPABLE.
bool baco_supported(Chip chip, bool powerplay_baco_capability, uint32_t cc_bif_bx_fusestrap0);

class AmdSiBaco {
 public:
  AmdSiBaco(AmdSiRegisterAccess& access, Chip chip) : access_(access), chip_(chip) {}
  AmdSiBaco(const AmdSiBaco&) = delete;
  AmdSiBaco& operator=(const AmdSiBaco&) = delete;

  uint32_t fusestrap() { return access_.read(kCcBifBxFusestrap0); }
  bool in_baco() { return (access_.read(kBacoCntl) & kBacoCntlMode) != 0; }

  BacoResult enter();
  BacoResult exit();
  // 15.6 step 2: enter, then exit only if entering succeeded (AlreadyInState counts: the chip is in BACO).
  BacoResult reset();

 private:
  BacoResult run(BacoTable table, ArrayView<const tables::BacoStep> steps);

  AmdSiRegisterAccess& access_;
  Chip chip_;
  uint32_t smc_address_ = 0;
  bool smc_selected_ = false;
  bool entered_known_ = false;
  uint64_t entered_at_us_ = 0;
};

}  // namespace hardware::amd_si
