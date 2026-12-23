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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconVpr.hpp"

namespace hardware::nv_falcon {

namespace {
constexpr uint32_t kGp102VprQueryCommand = 2;
constexpr uint32_t kVprScrubNeeded = 1u << 4;
}  // namespace

NvFalconVprQuery nv_falcon_vpr_query(const NvFalconChip& chip) {
  if (chip.tegra) return NvFalconVprQuery::None;
  switch (chip.generation) {
    case NvFalconGeneration::SecureBootSec2: return NvFalconVprQuery::Gp102;
    case NvFalconGeneration::TuringAcr:
    case NvFalconGeneration::AmperePkc: return NvFalconVprQuery::Tu102;
    default: return NvFalconVprQuery::None;
  }
}

NvFalconStatus nv_falcon_vpr_scrub_needed(driver::IRegisterSpace& bar0, const NvFalconChip& chip, bool* needed) {
  uint32_t value = 0;
  switch (nv_falcon_vpr_query(chip)) {
    case NvFalconVprQuery::Gp102:
      bar0.write32(reg::kGp102VprQuery, kGp102VprQueryCommand);
      value = bar0.read32(reg::kGp102VprQuery);
      break;
    case NvFalconVprQuery::Tu102:
      value = bar0.read32(reg::kTu102VprStatus);
      break;
    case NvFalconVprQuery::None: return NvFalconStatus::Unsupported;
  }
  if (value == 0xffffffffu) [[unlikely]] return NvFalconStatus::DeviceLost;
  if (nv_falcon_priv_error(value)) [[unlikely]] return NvFalconStatus::PrivBlocked;
  *needed = (value & kVprScrubNeeded) != 0;
  return NvFalconStatus::Ok;
}

NvFalconStatus nv_falcon_vpr_scrub(NvFalcon& nvdec, const NvFalconChip& chip, const NvFalconVprScrub& scrub, bool* ran, NvFalconBootResult* result) {
  if (ran) *ran = false;
  if (nvdec.config().engine != NvFalconEngine::Nvdec) [[unlikely]] return NvFalconStatus::BadArgument;
  bool needed = false;
  NvFalconStatus status = nv_falcon_vpr_scrub_needed(nvdec.bar0(), chip, &needed);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (!needed) return NvFalconStatus::Ok;

  NvFalconBootResult boot;
  if (chip.ga102_or_later) {
    NvFalconHsV2Run run = scrub.v2;
    run.boot.check_mailbox0 = true;
    run.boot.expected_mailbox0 = 0;
    status = nv_falcon_run_hs_v2(nvdec, run, &boot);
  } else {
    if (scrub.v1.bootloader) [[unlikely]] return NvFalconStatus::BadArgument;   // GP102..TU1xx load the scrubber by PIO (13.2)
    NvFalconHsV1Run run = scrub.v1;
    run.boot.check_mailbox0 = true;
    run.boot.expected_mailbox0 = 0;
    status = nv_falcon_run_hs_v1(nvdec, run, &boot);
  }
  if (ran) *ran = true;
  if (result) *result = boot;
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;

  status = nv_falcon_vpr_scrub_needed(nvdec.bar0(), chip, &needed);
  if (status != NvFalconStatus::Ok) [[unlikely]] return status;
  if (needed) [[unlikely]] return NvFalconStatus::FirmwareError;   // the scrubber ended without clearing the region
  return NvFalconStatus::Ok;
}

}  // namespace hardware::nv_falcon
