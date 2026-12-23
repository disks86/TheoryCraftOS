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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellVpr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconFirmwareNames.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconVpr.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::nv_maxwell {

namespace {

constexpr bool has_vpr_scrub(const NvMaxwellChip& chip) {
  return chip.gr == NvMaxwellGr::Gp102 || chip.gr == NvMaxwellGr::Gp104 || chip.gr == NvMaxwellGr::Gp107 || chip.gr == NvMaxwellGr::Gp108;
}

}  // namespace

NvMaxwellStatus nvmaxwell_vpr_scrub(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                    const NvMaxwellFifoInfo& engines, driver::IFirmwareSource* firmware, allocators::IAllocator& allocator,
                                    NvMaxwellVprReport* report) {
  if (!report) [[unlikely]] return NvMaxwellStatus::BadArgument;
  *report = NvMaxwellVprReport{};
  if (!has_vpr_scrub(chip)) return NvMaxwellStatus::Ok;
  report->applies = true;
  nv_falcon::NvFalconChip falcon_chip;
  if (!nv_falcon::nv_falcon_chip(chip.chipset, &falcon_chip)) [[unlikely]] return NvMaxwellStatus::Unsupported;
  const NvMaxwellEngine* nvdec = engines.find(NvMaxwellEngineKind::Nvdec, 0);
  if (!nvdec || nvdec->falcon_base == 0) [[unlikely]] return NvMaxwellStatus::BadArgument;

  // 7.6 step 1: nothing to do when VPR is not locked (the file is not needed then).
  bool needed = false;
  report->falcon = nv_falcon::nv_falcon_vpr_scrub_needed(bar0, falcon_chip, &needed);
  if (report->falcon != nv_falcon::NvFalconStatus::Ok) [[unlikely]] return nvmaxwell_from_falcon(report->falcon);
  report->needed = needed;
  report->locked = needed;
  if (!needed) return NvMaxwellStatus::Ok;

  // Step 2: the scrubber, an HS v1 image without boot loader, with a writable copy for the signature patch.
  ByteBuffer file(allocator);
  report->falcon = nv_falcon::nv_falcon_read_firmware(firmware, falcon_chip, nv_falcon::NvFalconFirmwareFile::NvdecScrubber, file);
  if (report->falcon != nv_falcon::NvFalconStatus::Ok) [[unlikely]] return nvmaxwell_from_falcon(report->falcon);
  nv_falcon::NvFalconHsImage image;
  report->falcon = nv_falcon::nv_falcon_parse_hs_v1(file.view(), &image);
  if (report->falcon != nv_falcon::NvFalconStatus::Ok) [[unlikely]] return NvMaxwellStatus::BadFirmware;
  ByteBuffer copy(allocator);
  if (!copy.append(image.image)) [[unlikely]] return NvMaxwellStatus::OutOfMemory;

  nv_falcon::NvFalconEngineSpec spec;
  spec.ptop_base = nvdec->falcon_base;
  spec.enable_mask = nvdec->reset_mask();
  nv_falcon::NvFalconConfig config;
  report->falcon = nv_falcon::nv_falcon_config(falcon_chip, nv_falcon::NvFalconEngine::Nvdec, spec, &config);
  if (report->falcon != nv_falcon::NvFalconStatus::Ok) [[unlikely]] return nvmaxwell_from_falcon(report->falcon);
  nv_falcon::NvFalcon falcon(bar0, time, config);

  nv_falcon::NvFalconVprScrub scrub;
  scrub.v1.image = &image;
  scrub.v1.image_bytes = copy.writable_view();
  bool ran = false;
  report->falcon = nv_falcon::nv_falcon_vpr_scrub(falcon, falcon_chip, scrub, &ran, &report->boot);
  report->ran = ran;
  if (report->falcon == nv_falcon::NvFalconStatus::Ok) {
    report->locked = false;
    return NvMaxwellStatus::Ok;
  }
  // Step 3 failed (or the run did): ask again so that the report says whether the top of VRAM is still locked.
  bool still = true;
  if (nv_falcon::nv_falcon_vpr_scrub_needed(bar0, falcon_chip, &still) == nv_falcon::NvFalconStatus::Ok) report->locked = still;
  return nvmaxwell_from_falcon(report->falcon);
}

}  // namespace hardware::nv_maxwell
