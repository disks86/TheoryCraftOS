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

// Access-side helpers of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 6 that the MemoryAndSubmission unit leaves to the family:
//
//   IntelGen7Unclaimed  unclaimed-register detection: Haswell FPGA_DBG bit 31 (write the bit back to clear), Bay Trail CLAIM_ER bits
//                       15:0 (a count; write bit 31 to clear). Ivy Bridge has no such register. Cleared at start (section 7 step 2),
//                       checked after a burst of accesses as a self-check.
//   IntelGen7Sideband   the Bay Trail IOSF sideband for the MemoryAndSubmission unit's RPS and RC6 code (IIntelMemSideband: Punit, NC,
//                       CCK), over the DisplayLegacy unit's transport (doorbell protocol, one transaction at a time, the C-state
//                       guard around Punit transactions of section 6).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySideband.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_gen7 {

class IntelGen7Unclaimed {
 public:
  static constexpr uint32_t kFpgaDbg = 0x42300;            // Haswell
  static constexpr uint32_t kFpgaDbgUnclaimed = 1u << 31;
  static constexpr uint32_t kClaimEr = 0x182028;           // Bay Trail
  static constexpr uint32_t kClaimErClear = 1u << 31;
  static constexpr uint32_t kClaimErCountMask = 0xffff;

  explicit IntelGen7Unclaimed(const Gen7Variant& variant)
      : scheme_(variant.hsw() ? Scheme::FpgaDbg : (variant.byt() ? Scheme::ClaimEr : Scheme::None)) {}

  // Whether the chip can detect unclaimed accesses at all.
  bool supported() const { return scheme_ != Scheme::None; }
  // Clears a stale indication (section 7 step 2). Unsupported on Ivy Bridge; Dead if the register reads all-ones.
  [[nodiscard]] intel_mem::MemStatus clear(IIntelGen7Mmio& mmio);
  // Reads the indication, adds what it shows to the total and clears it. `*unclaimed` (if not null): how many accesses since the last
  // check hit no register (Haswell reports only whether one did: 0 or 1).
  [[nodiscard]] intel_mem::MemStatus check(IIntelGen7Mmio& mmio, uint32_t* unclaimed = nullptr);
  uint64_t total() const { return total_; }

 private:
  enum class Scheme : uint8_t { None, FpgaDbg, ClaimEr };
  [[nodiscard]] intel_mem::MemStatus read_and_clear(IIntelGen7Mmio& mmio, uint32_t* found);

  Scheme scheme_;
  uint64_t total_ = 0;
};

class IntelGen7Sideband final : public intel_mem::IIntelMemSideband {
 public:
  explicit IntelGen7Sideband(intel_display_legacy::Sideband& transport) : transport_(transport) {}
  bool read(Unit unit, uint32_t reg, uint32_t* value) override;
  bool write(Unit unit, uint32_t reg, uint32_t value) override;
  // The status of the last failed transaction, and how many failed.
  intel_display_legacy::SidebandStatus last_failure() const {
    return static_cast<intel_display_legacy::SidebandStatus>(__atomic_load_n(&last_failure_, __ATOMIC_RELAXED));
  }
  uint32_t failures() const { return __atomic_load_n(&failures_, __ATOMIC_RELAXED); }

 private:
  static intel_display_legacy::IosfUnit unit_of(Unit unit);
  bool note(intel_display_legacy::SidebandStatus status);

  intel_display_legacy::Sideband& transport_;
  // Written by whichever thread's transaction failed (the RPS work, resume): relaxed atomics, a diagnostic only.
  uint8_t last_failure_ = 0;
  uint32_t failures_ = 0;
};

}  // namespace hardware::intel_gen7
