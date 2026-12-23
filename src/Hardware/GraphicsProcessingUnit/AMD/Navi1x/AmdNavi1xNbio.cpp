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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xNbio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRegisters.hpp"

namespace hardware::amd_navi1x {

bool AmdNavi1xNbio::smn_update(uint32_t address, uint32_t mask, uint32_t value) {
  uint32_t old = 0;
  if (!mmio_.pcie_read(address, &old)) [[unlikely]] return false;
  const uint32_t next = (old & ~mask) | (value & mask);
  if (next == old) return true;
  return mmio_.pcie_write(address, next);
}

void AmdNavi1xNbio::mmio_update_if_changed(uint32_t mmio, uint32_t mask, uint32_t value) {
  const uint32_t old = mmio_.read(mmio / 4);
  const uint32_t next = (old & ~mask) | (value & mask);
  if (next != old) mmio_.write(mmio / 4, next);
}

bool AmdNavi1xNbio::link_workarounds(Chip chip) {
  if (chip == Chip::kCyanSkillfish) return true;   // 15.5 names Navi 10, 12 and 14
  uint32_t width = 0;
  if (!mmio_.pcie_read(smn::kPcieLcLinkWidthCntl, &width)) [[unlikely]] return false;
  // All-ones is what a PCIe read returns from a device that is gone: do not decide the workaround on it.
  if (width == 0xFFFFFFFFu) [[unlikely]] return false;
  if (smn::kLcLinkWidthRd.take(width) == 3) {
    if (!smn_update(smn::kPcieLcCntl6, smn::kLcSpcMode8gt.mask(), smn::kLcSpcMode8gt.place(2))) [[unlikely]] return false;
  }
  if (chip == Chip::kNavi10) {
    if (!smn_update(smn::kPcieLcLinkWidthCntl, smn::kLcL1ReconfigEn.mask(), smn::kLcL1ReconfigEn.mask())) [[unlikely]] return false;
  }
  return true;
}

bool AmdNavi1xNbio::init_registers() {
  const uint32_t mask = smn::kSwusMaxReadRequestSizeMode.mask() | smn::kSwusMaxReadRequestSizePriv.mask();
  return smn_update(smn::kPcieConfigCntl, mask, smn::kSwusMaxReadRequestSizeMode.place(1) | smn::kSwusMaxReadRequestSizePriv.place(1));
}

bool AmdNavi1xNbio::aspm_enable(bool enable, bool removable) {
  const uint32_t mask = smn::kLcL0sInactivity.mask() | smn::kLcL1Inactivity.mask() | smn::kLcPmiToL1Dis.mask();
  const uint32_t l1 = removable ? kL1InactivityRemovable : kL1InactivityFixed;
  const uint32_t value = enable ? smn::kLcL1Inactivity.place(l1) : smn::kLcPmiToL1Dis.mask();
  return smn_update(smn::kPcieLcCntl, mask, value);
}

bool AmdNavi1xNbio::program_aspm(bool ltr_path, bool removable) {
  // Step 1.
  if (!aspm_enable(false, removable)) [[unlikely]] return false;
  // Steps 2 to 4.
  bool ok = smn_update(smn::kPcieLcCntl7, smn::kLcNbifAspmInputEn.mask(), smn::kLcNbifAspmInputEn.mask()) &&
            smn_update(smn::kNbifMgcgCtrlLclk, smn::kNbifMgcgRegDisLclk.mask(), smn::kNbifMgcgRegDisLclk.mask()) &&
            smn_update(smn::kPcieLcCntl3, smn::kLcDscDontEnterL23AfterPmeAck.mask(), smn::kLcDscDontEnterL23AfterPmeAck.mask());
  if (!ok) [[unlikely]] return false;
  // Steps 5 and 6.
  mmio_update_if_changed(reg::nbio::kRccBifStrap3,
                         reg::nbio::kRccBifStrap3_StrapVlinkAspmIdleTimer.mask() | reg::nbio::kRccBifStrap3_StrapVlinkPmL1EntryTimer.mask(), 0);
  mmio_update_if_changed(reg::nbio::kRccBifStrap5, reg::nbio::kRccBifStrap5_StrapVlinkLdnEntryTimer.mask(), 0);
  // Steps 7 to 10.
  ok = smn_update(smn::kDeviceCntl2, smn::kLtrEn.mask(), 0) && mmio_.pcie_write(smn::kPcieLtrCap, kLtrCapValue) &&
       smn_update(smn::kPswusp0PcieLcCntl2,
                  smn::kLcAllowPdwnInL1.mask() | smn::kLcAllowPdwnInL23.mask() | smn::kLcRcvL0ToRcvL0sDis.mask(),
                  smn::kLcAllowPdwnInL1.mask() | smn::kLcAllowPdwnInL23.mask()) &&
       smn_update(smn::kPcieLcCntl6, smn::kLcL1Powerdown.mask() | smn::kLcRxL0sStandbyEn.mask(),
                  smn::kLcL1Powerdown.mask() | smn::kLcRxL0sStandbyEn.mask());
  if (!ok) [[unlikely]] return false;
  // Step 11.
  if (ltr_path) {
    if (!mmio_.pcie_write(smn::kEpPcieTxLtrCntl, kTxLtrCntlValue)) [[unlikely]] return false;
    mmio_update_if_changed(reg::nbio::kRccBifStrap2, reg::nbio::kRccBifStrap2_StrapLtrInAspml1Dis.mask(), 0);
    ok = smn_update(smn::kEpPcieTxLtrCntl, smn::kLtrPrivMsgDisInPmNonD0.mask(), 0) &&
         smn_update(smn::kDeviceCntl2, smn::kLtrEn.mask(), smn::kLtrEn.mask());
    if (!ok) [[unlikely]] return false;
  }
  // Steps 12 and 13: OR in the timers.
  {
    const uint32_t bits = reg::nbio::kRccBifStrap3_StrapVlinkAspmIdleTimer.place(kVlinkAspmIdleTimer) |
                          reg::nbio::kRccBifStrap3_StrapVlinkPmL1EntryTimer.place(kVlinkPmL1EntryTimer);
    mmio_update_if_changed(reg::nbio::kRccBifStrap3, bits, bits);
    const uint32_t ldn = reg::nbio::kRccBifStrap5_StrapVlinkLdnEntryTimer.place(kVlinkLdnEntryTimer);
    mmio_update_if_changed(reg::nbio::kRccBifStrap5, ldn, ldn);
  }
  // Step 14: OR in L1_INACTIVITY (L0S_INACTIVITY 0 adds no bits), clear PMI_TO_L1_DIS.
  const uint32_t l1 = smn::kLcL1Inactivity.place(removable ? kL1InactivityRemovable : kL1InactivityFixed);
  if (!smn_update(smn::kPcieLcCntl, l1 | smn::kLcPmiToL1Dis.mask(), l1)) [[unlikely]] return false;
  // Step 15.
  return smn_update(smn::kPcieLcCntl3, smn::kLcDscDontEnterL23AfterPmeAck.mask(), 0);
}

bool AmdNavi1xNbio::bif_medium_grain(bool enable) {
  return smn_update(smn::kCpmControl, smn::kCpmGateBits, enable ? smn::kCpmGateBits : 0);
}

bool AmdNavi1xNbio::bif_light_sleep(bool enable) {
  return smn_update(smn::kPcieCntl2, smn::kPcieCntl2LsBits, enable ? smn::kPcieCntl2LsBits : 0);
}

void AmdNavi1xNbio::frame_buffer_access(bool enable) {
  const uint32_t bits = reg::nbio::kBifFbEn_FbReadEn.mask() | reg::nbio::kBifFbEn_FbWriteEn.mask();
  mmio_.write(reg::nbio::kBifFbEn / 4, enable ? bits : 0);
}

NbioInitStatus AmdNavi1xNbio::hardware_init(Chip chip, bool virtual_function, bool aspm, bool ltr_path, bool removable) {
  // Steps 1 to 4.
  if (!link_workarounds(chip)) [[unlikely]] return NbioInitStatus::kSmnFailed;
  if (aspm && !program_aspm(ltr_path, removable)) [[unlikely]] return NbioInitStatus::kSmnFailed;
  if (!init_registers()) [[unlikely]] return NbioInitStatus::kSmnFailed;
  // Step 5, bare metal only (6.8: the one NBIO difference of a virtual function).
  if (!virtual_function && core_.remap_hdp(kHdpFlushHole) != amd_core::NbioStatus::kOk) [[unlikely]] return NbioInitStatus::kCoreFailed;
  // Step 6. amd_core's NBIO 2.3 layout has no RCC_DOORBELL_APER_EN (integration request R1 in the status file): write it here then.
  const amd_core::NbioStatus aperture = core_.enable_doorbell_aperture(true);
  if (aperture == amd_core::NbioStatus::kAbsent) {
    mmio_update_if_changed(kRccDoorbellAperEn, kBifDoorbellAperEn.mask(), kBifDoorbellAperEn.mask());
  } else if (aperture != amd_core::NbioStatus::kOk) [[unlikely]] {
    return NbioInitStatus::kCoreFailed;
  }
  return NbioInitStatus::kOk;
}

NbioInitStatus AmdNavi1xNbio::late_init(uint64_t doorbell_bus_address) {
  if (core_.set_selfring_aperture(true, doorbell_bus_address) != amd_core::NbioStatus::kOk) [[unlikely]] return NbioInitStatus::kCoreFailed;
  return NbioInitStatus::kOk;
}

}  // namespace hardware::amd_navi1x
