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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xEcc.hpp"

namespace hardware::amd_navi2x {

EccQueryResult query_ecc(AmdNavi2xUmc& umc, AmdNavi2xSmu* smu, UmcEccReport* report) {
  EccQueryResult result;
  if (smu != nullptr && smu->started()) {
    UmcSmuChannel channels[umc87::kChannels];
    uint32_t count = 0;
    result.smu_status = smu->read_ecc_info(ArrayView<UmcSmuChannel>(channels, umc87::kChannels), &count);
    if (result.smu_status == amd_fw::SmuStatus::Ok) {
      AmdNavi2xUmc::decode_smu_table(ArrayView<const UmcSmuChannel>(channels, count), report);
      result.source = EccSource::kSmuTable;
      return result;
    }
    if (result.smu_status != amd_fw::SmuStatus::NotSupported) [[unlikely]] {
      result.status = EccQueryStatus::kSmuFailed;
      return result;
    }
  }
  result.umc_status = umc.query(report);
  if (result.umc_status != UmcStatus::kOk) [[unlikely]] {
    result.status = EccQueryStatus::kRegistersFailed;
    return result;
  }
  result.source = EccSource::kRegisters;
  return result;
}

}  // namespace hardware::amd_navi2x
