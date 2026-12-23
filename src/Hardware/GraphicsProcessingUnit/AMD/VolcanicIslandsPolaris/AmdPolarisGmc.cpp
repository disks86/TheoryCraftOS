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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisRegisters.hpp"

namespace hardware::amd_polaris {
namespace {

constexpr uint32_t kMcBusy = reg::kSrbmStatus_McbBusy.mask() | reg::kSrbmStatus_McbNonDisplayBusy.mask() | reg::kSrbmStatus_MccBusy.mask() |
                             reg::kSrbmStatus_McdBusy.mask() | reg::kSrbmStatus_VmcBusy.mask() | reg::kSrbmStatus_Vmc1Busy.mask();

}  // namespace

const char* mc_program_result_name(McProgramResult result) {
  switch (result) {
    case McProgramResult::Ok: return "ok";
    case McProgramResult::NotIdleBefore: return "memory controller busy before programming";
    case McProgramResult::NotIdleAfter: return "memory controller busy after programming";
  }
  return "?";
}

bool wait_mc_idle(AmdPolarisAccess& access) { return access.wait(reg::kSrbmStatus, kMcBusy, 0); }

void gmc_golden_init(AmdPolarisAccess& access) { apply_golden(access, gmc_golden(access.info().chip)); }

McProgramResult mc_program(AmdPolarisAccess& access, const McAddressMap& map) {
  // 1, 2: the HDP surface groups and the register coherency flush control.
  for (uint32_t group = 0; group < kHdpSurfaceGroups; ++group) {
    for (uint32_t word = 0; word < kHdpSurfaceWords; ++word) access.write(kHdpSurfaceFirst + kHdpSurfaceStride * group + word, 0);
  }
  access.write(reg::kHdpRegCoherencyFlushCntl, 0);
  // 3.
  if (!wait_mc_idle(access)) [[unlikely]] return McProgramResult::NotIdleBefore;
  // 4: keep VGA out of memory.
  if (access.info().display != DisplayVersion::None) {
    access.update(reg::kVgaHdpControl, reg::kVgaHdpControl_VgaMemoryDisable.mask(), reg::kVgaHdpControl_VgaMemoryDisable.mask());
    access.update(reg::kVgaRenderControl, reg::kVgaRenderControl_VgaVstatusCntl.mask(), 0);
  }
  // 5: the system aperture; under SR-IOV also the frame-buffer location and the HDP non-surface range.
  access.write(reg::kMcVmSystemApertureLowAddr, static_cast<uint32_t>(map.vram_start >> 12));
  access.write(reg::kMcVmSystemApertureHighAddr, static_cast<uint32_t>(map.vram_end >> 12));
  access.write(reg::kMcVmSystemApertureDefaultAddr, static_cast<uint32_t>(map.scratch_page >> 12));
  if (map.sriov) {
    const uint32_t location = (static_cast<uint32_t>(map.vram_end >> 24) & 0xFFFF) << 16 | (static_cast<uint32_t>(map.vram_start >> 24) & 0xFFFF);
    access.write(reg::kMcVmFbLocation, location);
    access.write(reg::kHdpNonsurfaceBase, static_cast<uint32_t>(map.vram_start >> 8));
    access.write(reg::kHdpNonsurfaceInfo, (2u << 7) | (1u << 30));
    access.write(reg::kHdpNonsurfaceSize, 0x3FFFFFFF);
  }
  // 6: the AGP aperture.
  access.write(reg::kMcVmAgpBase, 0);
  access.write(reg::kMcVmAgpTop, static_cast<uint32_t>(map.agp_end >> 22));
  access.write(reg::kMcVmAgpBot, static_cast<uint32_t>(map.agp_start >> 22));
  // 7.
  if (!wait_mc_idle(access)) [[unlikely]] return McProgramResult::NotIdleAfter;
  access.write(reg::kBifFbEn, reg::kBifFbEn_FbReadEn.mask() | reg::kBifFbEn_FbWriteEn.mask());
  // 8.
  access.update(reg::kHdpMiscCntl, reg::kHdpMiscCntl_FlushInvalidateCache.mask(), 0);
  access.write(reg::kHdpHostPathCntl, access.read(reg::kHdpHostPathCntl));
  return McProgramResult::Ok;
}

}  // namespace hardware::amd_polaris
