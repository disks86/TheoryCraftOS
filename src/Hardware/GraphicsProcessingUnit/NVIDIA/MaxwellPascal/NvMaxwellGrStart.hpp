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

// The start of the context-switch falcons FECS and GPCCS on Maxwell and Pascal (docs/Hardware/Nvidia/MaxwellPascal.md section 7.10 "Start",
// 7.9 step 24, 8.1): with NVIDIA's firmware once the ACR has bootstrapped the falcons it manages (GM20B: GPCCS loaded here by PIO from
// gr/gpccs_inst.bin and gpccs_data.bin), and on GM107/GM108 with nouveau's firmware format, the files nouveau/nvXX_fuc409c/d and
// fuc41ac/d loaded by PIO with the register lists ("csdata") of the GrInit companion uploaded to the falcons' DMEM. The falcon sequences
// (PIO load, CPUCTL or its alias, the 0x409800 handshakes, the watchdog and the size methods) are the Falcon unit's NvFalconGr.
//
//   NvMaxwellGrFirmwareImages fw(allocator);  s = nvmaxwell_gr_read_firmware(chip, source, fw);
//   NvMaxwellGrStartReport report;            s = nvmaxwell_gr_start(chip, gr, fw, acr_done, &report);
//
// Not synchronized: the PGRAPH bring-up runs it under the device lock.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconGr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrLists.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::nv_maxwell {

// Which firmware FECS runs: nouveau's format on GM107/GM108 (8.1), NVIDIA's signed images everywhere else.
enum class NvMaxwellCtxswFirmware : uint8_t { Nouveau, Nvidia };
NvMaxwellCtxswFirmware nvmaxwell_ctxsw_firmware(const NvMaxwellChip& chip);

// What the ACR boots (7.10 step 1): FECS on GM200..GP10B; GPCCS too except on GM20B (loaded by the host).
constexpr bool nvmaxwell_acr_boots_fecs(const NvMaxwellChip& chip) { return chip.gr != NvMaxwellGr::Gm107; }
constexpr bool nvmaxwell_acr_boots_gpccs(const NvMaxwellChip& chip) { return chip.gr != NvMaxwellGr::Gm107 && chip.gr != NvMaxwellGr::Gm20b; }

// The images the host loads by PIO: all four on GM107/GM108, the two GPCCS images on GM20B, none elsewhere.
struct NvMaxwellGrFirmwareImages {
  explicit NvMaxwellGrFirmwareImages(allocators::IAllocator& allocator)
      : fecs_code(allocator), fecs_data(allocator), gpccs_code(allocator), gpccs_data(allocator) {}
  ByteBuffer fecs_code, fecs_data, gpccs_code, gpccs_data;
  nv_falcon::NvFalconGrImages view() const {
    return nv_falcon::NvFalconGrImages{fecs_code.view(), fecs_data.view(), gpccs_code.view(), gpccs_data.view()};
  }
};

// Reads the host-loaded images: GM107/GM108 nouveau/nv<chipset>_fuc409c, _fuc409d, _fuc41ac, _fuc41ad (8.1); GM20B nvidia/gm20b/gr/
// gpccs_inst.bin and gpccs_data.bin; nothing elsewhere (Ok). NoFirmware when a file is missing or empty (every buffer emptied).
[[nodiscard]] NvMaxwellStatus nvmaxwell_gr_read_firmware(const NvMaxwellChip& chip, driver::IFirmwareSource* source, NvMaxwellGrFirmwareImages& out);

namespace detail {
template <uint64_t N>
constexpr void nvmaxwell_csdata_rows(const NvMaxwellGrListEntry (&list)[N], nv_falcon::NvFalconCsdataRow (&rows)[N]) {
  for (uint64_t i = 0; i < N; ++i) rows[i] = nv_falcon::NvFalconCsdataRow{list[i].address, list[i].count, list[i].stride};
}
}  // namespace detail

// The csdata lists of 7.10 for GM107/GM108, from the generated GrInit lists: hub (FECS, slot 0), gpc_0 and gpc_1 (GPCCS slot 0), tpc
// (slot 4), ppc (slot 8). Each list entry becomes one row {address, count, stride}.
struct NvMaxwellGm107Csdata {
  static constexpr uint32_t kHub = sizeof(kNvMaxwellGm107CtxHub) / sizeof(kNvMaxwellGm107CtxHub[0]);
  static constexpr uint32_t kGpc0 = sizeof(kNvMaxwellGm107CtxGpc0) / sizeof(kNvMaxwellGm107CtxGpc0[0]);
  static constexpr uint32_t kGpc1 = sizeof(kNvMaxwellGm107CtxGpc1) / sizeof(kNvMaxwellGm107CtxGpc1[0]);
  static constexpr uint32_t kTpc = sizeof(kNvMaxwellGm107CtxTpc) / sizeof(kNvMaxwellGm107CtxTpc[0]);
  static constexpr uint32_t kPpc = sizeof(kNvMaxwellGm107CtxPpc) / sizeof(kNvMaxwellGm107CtxPpc[0]);
  nv_falcon::NvFalconCsdataRow hub[kHub] = {}, gpc0[kGpc0] = {}, gpc1[kGpc1] = {}, tpc[kTpc] = {}, ppc[kPpc] = {};
  nv_falcon::NvFalconCsdataList lists[5] = {};

  constexpr NvMaxwellGm107Csdata() {
    detail::nvmaxwell_csdata_rows(kNvMaxwellGm107CtxHub, hub);
    detail::nvmaxwell_csdata_rows(kNvMaxwellGm107CtxGpc0, gpc0);
    detail::nvmaxwell_csdata_rows(kNvMaxwellGm107CtxGpc1, gpc1);
    detail::nvmaxwell_csdata_rows(kNvMaxwellGm107CtxTpc, tpc);
    detail::nvmaxwell_csdata_rows(kNvMaxwellGm107CtxPpc, ppc);
    using K = nv_falcon::NvFalconCsdataKind;
    using Rows = ArrayView<const nv_falcon::NvFalconCsdataRow>;
    lists[0] = {K::Hub, Rows(hub)};
    lists[1] = {K::Gpc, Rows(gpc0)};
    lists[2] = {K::Gpc, Rows(gpc1)};
    lists[3] = {K::Tpc, Rows(tpc)};
    lists[4] = {K::Ppc, Rows(ppc)};
  }
  NvMaxwellGm107Csdata(const NvMaxwellGm107Csdata&) = delete;   // `lists` point into the rows
  NvMaxwellGm107Csdata& operator=(const NvMaxwellGm107Csdata&) = delete;
  constexpr ArrayView<const nv_falcon::NvFalconCsdataList> view() const { return ArrayView<const nv_falcon::NvFalconCsdataList>(lists, 5); }

};
// The lists, built at compile time (read only).
extern const NvMaxwellGm107Csdata kNvMaxwellGm107Csdata;

struct NvMaxwellGrStartReport {
  NvMaxwellCtxswFirmware firmware = NvMaxwellCtxswFirmware::Nvidia;
  nv_falcon::NvFalconGrSizes sizes;    // NVIDIA firmware: context, ZCULL and PM image sizes (7.10 step 6)
  uint32_t context_size = 0;           // the context image size either firmware reports (nouveau's: 0x409804)
  nv_falcon::NvFalconStatus falcon = nv_falcon::NvFalconStatus::Ok;
};

// 7.10 "Start". NVIDIA firmware: `acr_done` must say that the ACR (8.6: SEC2 RTOS, the Tegra PMU RTOS or the HS load) has bootstrapped
// the falcons it manages (BadArgument otherwise, nothing written); then 0x409800 = 0, the DMACTLs cleared, GPCCS (GM20B: after its PIO
// load) and FECS started through CPUCTL or the alias, 0x409800 bit 0 awaited, the watchdog 0x7fffffff and the three sizes. Nouveau's
// format (GM107/GM108): the four images, the csdata lists, 0x409100 = 2, 0x409800 bit 31, the size from 0x409804. BadArgument for images
// the chip does not load or missing ones; the Falcon unit's results (Timeout, FirmwareError, DeviceLost ...) mapped to the unit's status.
[[nodiscard]] NvMaxwellStatus nvmaxwell_gr_start(const NvMaxwellChip& chip, nv_falcon::NvFalconGr& gr, const NvMaxwellGrFirmwareImages& images,
                                                 bool acr_done, NvMaxwellGrStartReport* report);

}  // namespace hardware::nv_maxwell
