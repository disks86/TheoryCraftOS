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

// One memory-ECC query of Navi 21 (docs/Hardware/AMD/Navi2x.md 9.7): the SMU's ECC information table when the SMU is running and offers
// it, the UMC registers otherwise. "The register path is the fallback when the SMU reports the table unsupported": only a NotSupported
// answer falls back; any other SMU failure is reported, because the registers belong to the SMU while it serves the table.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xUmc.hpp"

namespace hardware::amd_navi2x {

enum class EccSource : uint8_t { kNone, kSmuTable, kRegisters };

enum class EccQueryStatus : uint8_t {
  kOk,
  kSmuFailed,        // the SMU refused or did not answer the table transfer (smu_status says how)
  kRegistersFailed,  // the register path failed (umc_status says how)
};

struct EccQueryResult {
  EccQueryStatus status = EccQueryStatus::kOk;
  EccSource source = EccSource::kNone;
  amd_fw::SmuStatus smu_status = amd_fw::SmuStatus::Ok;
  UmcStatus umc_status = UmcStatus::kOk;
};

// `smu` may be null (the SMU is not running): the register path is used. Adds to `report`.
[[nodiscard]] EccQueryResult query_ecc(AmdNavi2xUmc& umc, AmdNavi2xSmu* smu, UmcEccReport* report);

}  // namespace hardware::amd_navi2x
