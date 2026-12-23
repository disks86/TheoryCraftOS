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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrStart.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconFirmwareNames.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellFalconStatus.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::nv_maxwell {

namespace {

constexpr uint32_t kFecsBase = 0x409000, kGpccsBase = 0x41a000;

bool read_one(driver::IFirmwareSource& source, StringView name, ByteBuffer& out) { return source.read(name, out) && out.size() != 0; }

void clear_all(NvMaxwellGrFirmwareImages& out) {
  out.fecs_code.clear();
  out.fecs_data.clear();
  out.gpccs_code.clear();
  out.gpccs_data.clear();
}

}  // namespace

NvMaxwellCtxswFirmware nvmaxwell_ctxsw_firmware(const NvMaxwellChip& chip) {
  return chip.gr == NvMaxwellGr::Gm107 ? NvMaxwellCtxswFirmware::Nouveau : NvMaxwellCtxswFirmware::Nvidia;
}

constinit const NvMaxwellGm107Csdata kNvMaxwellGm107Csdata{};

NvMaxwellStatus nvmaxwell_gr_read_firmware(const NvMaxwellChip& chip, driver::IFirmwareSource* source, NvMaxwellGrFirmwareImages& out) {
  clear_all(out);
  if (chip.gr != NvMaxwellGr::Gm107 && chip.gr != NvMaxwellGr::Gm20b) return NvMaxwellStatus::Ok;   // everything comes through the ACR
  if (!source) [[unlikely]] return NvMaxwellStatus::NoFirmware;
  bool ok = true;
  if (chip.gr == NvMaxwellGr::Gm107) {
    struct Item {
      uint32_t base;
      char suffix;
      ByteBuffer* buffer;
    };
    const Item items[] = {{kFecsBase, 'c', &out.fecs_code}, {kFecsBase, 'd', &out.fecs_data}, {kGpccsBase, 'c', &out.gpccs_code},
                          {kGpccsBase, 'd', &out.gpccs_data}};
    for (const Item& item : items) {
      FixedString<64> name;
      if (!nv_falcon::nv_falcon_legacy_firmware_name(chip.chipset, item.base, item.suffix, &name)) [[unlikely]] {
        ok = false;
        break;
      }
      if (!read_one(*source, name.view(), *item.buffer)) [[unlikely]] {
        ok = false;
        break;
      }
    }
  } else {
    nv_falcon::NvFalconChip falcon_chip;
    ok = nv_falcon::nv_falcon_chip(chip.chipset, &falcon_chip) &&
         nv_falcon::nv_falcon_read_firmware(source, falcon_chip, nv_falcon::NvFalconFirmwareFile::GpccsInst, out.gpccs_code) ==
             nv_falcon::NvFalconStatus::Ok &&
         nv_falcon::nv_falcon_read_firmware(source, falcon_chip, nv_falcon::NvFalconFirmwareFile::GpccsData, out.gpccs_data) ==
             nv_falcon::NvFalconStatus::Ok &&
         out.gpccs_code.size() != 0 && out.gpccs_data.size() != 0;
  }
  if (!ok) [[unlikely]] {
    clear_all(out);
    return NvMaxwellStatus::NoFirmware;
  }
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_gr_start(const NvMaxwellChip& chip, nv_falcon::NvFalconGr& gr, const NvMaxwellGrFirmwareImages& images, bool acr_done,
                                   NvMaxwellGrStartReport* report) {
  if (!report) [[unlikely]] return NvMaxwellStatus::BadArgument;
  *report = NvMaxwellGrStartReport{};
  report->firmware = nvmaxwell_ctxsw_firmware(chip);
  const nv_falcon::NvFalconGrImages view = images.view();
  const bool fecs_given = !view.fecs_code.empty() || !view.fecs_data.empty();
  const bool gpccs_given = !view.gpccs_code.empty() || !view.gpccs_data.empty();
  const bool gpccs_whole = !view.gpccs_code.empty() && !view.gpccs_data.empty();
  if (report->firmware == NvMaxwellCtxswFirmware::Nouveau) {
    if (view.fecs_code.empty() || view.fecs_data.empty() || !gpccs_whole) [[unlikely]] return NvMaxwellStatus::BadArgument;
    report->falcon = gr.start_builtin(view, kNvMaxwellGm107Csdata.view(), &report->context_size);
    return nvmaxwell_from_falcon(report->falcon);
  }
  // NVIDIA firmware: the ACR must have put the falcons it manages into light-secure mode first (7.10 step 1).
  if (!acr_done || fecs_given) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (nvmaxwell_acr_boots_gpccs(chip) ? gpccs_given : !gpccs_whole) [[unlikely]] return NvMaxwellStatus::BadArgument;
  report->falcon = gr.start_external(view, &report->sizes);
  if (report->falcon != nv_falcon::NvFalconStatus::Ok) [[unlikely]] return nvmaxwell_from_falcon(report->falcon);
  report->context_size = report->sizes.context;
  if (report->context_size == 0) [[unlikely]] return NvMaxwellStatus::FirmwareError;
  return NvMaxwellStatus::Ok;
}

}  // namespace hardware::nv_maxwell
