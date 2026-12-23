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

// The register-file model of docs/Hardware/Qualcomm/Ir3ShaderIsa.md sections 5.1 and 5.2: which register storage an operand touches,
// whether two operands overlap (separate half and full files on A3xx-A5xx, half registers aliasing the full file on A6xx+, the same
// rule inside the shared file), and the register footprints a shader's stage registers carry (SP_xS_CNTL_0 FULLREGFOOTPRINT and
// HALFREGFOOTPRINT, 5.4).
//
// Footprints. FULLREGFOOTPRINT is the highest full vec4 used plus one and HALFREGFOOTPRINT the highest half vec4 plus one, shared
// registers and the special registers (a0.x, a1.x, p0) excluded. With merged registers the half use is folded into the full footprint
// (half regid h lies in full regid h >> 1) and HALFREGFOOTPRINT is 0, as the document says the compiler reports it (MERGEDREGS set).
// The A8xx FULLREGFOOTPRINT_LSB and HALFREGFOOTPRINT_LSB bits have no documented meaning; nothing here produces them (status file).
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Operands.hpp"

namespace hardware::adreno_ir3 {

// A run of `count` consecutive scalar registers starting at `regid` (a vec4 load, an (rptN) operand), half or full.
struct RegisterRange {
  uint8_t regid = 0;
  uint8_t count = 1;
  bool half = false;
};

enum class RangeStatus : uint8_t {
  Ok,
  Empty,             // count 0
  InvalidRegister,   // not a register on the chip (reserved numbers, 0xfc, shared before A5xx, a1.x before A5xx, p0.y-w before A6xx)
  CrossesFile,       // the run leaves its file (past r47.w, past r55.w) or is longer than one special register
};

// Checks a range against the chip's register files.
RangeStatus check_range(const ChipInfo& chip, const RegisterRange& range);

// Whether two ranges touch the same storage: within one class, full ranges by regid; half against half by regid; on merged-register
// chips a half against a full one through the half's full regid (h >> 1, counted from 0xc0 in the shared file). On separate files a half
// and a full range never overlap. The special registers overlap only themselves.
bool ranges_overlap(const ChipInfo& chip, const RegisterRange& a, const RegisterRange& b);

class RegisterFootprint {
 public:
  explicit RegisterFootprint(const ChipInfo& chip)
      : merged_(chip.has(kFeatureMergedRegisters)), chip_(&chip) {}

  // Records a use (read or write). Fails, recording nothing, for a range check_range() refuses.
  [[nodiscard]] RangeStatus use(const RegisterRange& range);

  bool merged() const { return merged_; }
  // SP_xS_CNTL_0.FULLREGFOOTPRINT: highest full vec4 + 1 (half use folded in on merged chips), 0 when no GPR is used.
  uint32_t full_footprint() const { return max_full_vec4_ + 1; }
  // SP_xS_CNTL_0.HALFREGFOOTPRINT: highest half vec4 + 1 on separate files; 0 on merged chips.
  uint32_t half_footprint() const { return merged_ ? 0 : max_half_vec4_ + 1; }
  // The register count occupancy is computed from (section 9.5): the full footprint, at least 1.
  uint32_t occupancy_regs() const { return full_footprint() == 0 ? 1 : full_footprint(); }
  bool uses_shared() const { return shared_used_; }
  // Highest shared full regid touched (half shared folded on merged chips), valid when uses_shared().
  uint8_t max_shared_regid() const { return max_shared_; }

 private:
  bool merged_;
  const ChipInfo* chip_;
  int32_t max_full_vec4_ = -1;
  int32_t max_half_vec4_ = -1;
  bool shared_used_ = false;
  uint8_t max_shared_ = 0;
};

}  // namespace hardware::adreno_ir3
