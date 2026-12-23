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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xNbio72.hpp"

namespace hardware::amd_navi2x {
namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t w(uint32_t mmio) { return mmio / 4; }

}  // namespace

AmdNavi2xNbio72::AmdNavi2xNbio72(amd_core::AmdCoreMmio& mmio, IpVersion nbio) : mmio_(mmio) {
  supported_ = nbio72_variant(nbio, &variant_);
  mmio_.set_pcie_port_pair(w(nbio72::kRsmuIndex), w(nbio72::kRsmuData));
}

NbioStatus AmdNavi2xNbio72::port_update(uint32_t reg, uint32_t mask, uint32_t value) {
  uint32_t old = 0;
  if (!mmio_.pcie_port_read(reg, &old)) [[unlikely]] return NbioStatus::kDeviceLost;
  if (old == kAllOnes) [[unlikely]] return NbioStatus::kDeviceLost;
  const uint32_t updated = (old & ~mask) | (value & mask);
  if (updated == old) return NbioStatus::kOk;
  if (!mmio_.pcie_port_write(reg, updated)) [[unlikely]] return NbioStatus::kDeviceLost;
  return NbioStatus::kOk;
}

NbioStatus AmdNavi2xNbio72::read_revision(uint32_t* revision) {
  if (!supported_) [[unlikely]] return NbioStatus::kNotSupported;
  const uint32_t strap = mmio_.read(w(variant_.yc_locations ? nbio72::kStrap0Yc : nbio72::kStrap0));
  if (strap == kAllOnes) [[unlikely]] return NbioStatus::kDeviceLost;
  *revision = strap_revision(strap);
  return NbioStatus::kOk;
}

uint32_t AmdNavi2xNbio72::memsize_mib() { return mmio_.read(w(nbio72::kConfigMemsize)); }

NbioStatus AmdNavi2xNbio72::init_registers() {
  if (!supported_) [[unlikely]] return NbioStatus::kNotSupported;
  const uint32_t mask = nbio72::kMaxReadRequestSizeMode | nbio72::kMaxReadRequestSizePriv;
  const uint32_t value = nbio72::kMaxReadRequestSizeMode | nbio72::kMaxReadRequestSizePrivOne;
  const NbioStatus status = port_update(variant_.yc_locations ? nbio72::kBif1PcieMstCtrl3 : nbio72::kPcieConfigCntl, mask, value);
  if (status != NbioStatus::kOk) [[unlikely]] return status;
  if (variant_.clear_no_soft_reset) {
    uint32_t strap = 0;
    if (!mmio_.pcie_read(nbio72::kRccDev2Epf0Strap2, &strap) || strap == kAllOnes) [[unlikely]] return NbioStatus::kDeviceLost;
    if (!mmio_.pcie_write(nbio72::kRccDev2Epf0Strap2, strap & ~nbio72::kStrapNoSoftResetDev2F0)) [[unlikely]] return NbioStatus::kDeviceLost;
  }
  return NbioStatus::kOk;
}

void AmdNavi2xNbio72::remap_hdp(bool direct_flush) {
  if (direct_flush) return;
  mmio_.write(w(nbio72::kRemapHdpMemFlushCntl), nbio72::kHdpRemapMemFlush);
  mmio_.write(w(nbio72::kRemapHdpRegFlushCntl), nbio72::kHdpRemapRegFlush);
}

void AmdNavi2xNbio72::set_fb_access(bool enable) {
  mmio_.write(w(variant_.yc_locations ? nbio72::kBifFbEnYc : nbio72::kBifFbEn), enable ? nbio72::kFbReadEn | nbio72::kFbWriteEn : 0);
}

void AmdNavi2xNbio72::set_doorbell_aperture(bool enable) { mmio_.update(w(nbio72::kDoorbellAperEn), 1, enable ? 1 : 0); }

NbioStatus AmdNavi2xNbio72::set_sdma_doorbell_range(uint32_t slot, uint32_t size) {
  if (slot > 0x3FF || size > 31) [[unlikely]] return NbioStatus::kBadArgument;
  if (!mmio_.pcie_port_write(nbio72::kSdma0DoorbellRange, doorbell_range_value(slot, size))) [[unlikely]] return NbioStatus::kDeviceLost;
  return NbioStatus::kOk;
}

NbioStatus AmdNavi2xNbio72::set_ih_doorbell_range(uint32_t slot, bool enable) {
  if (slot > 0x3FF) [[unlikely]] return NbioStatus::kBadArgument;
  if (!mmio_.pcie_port_write(nbio72::kIhDoorbellRange, doorbell_range_value(slot, enable ? 2 : 0))) [[unlikely]] return NbioStatus::kDeviceLost;
  return NbioStatus::kOk;
}

NbioStatus AmdNavi2xNbio72::set_vcn_doorbell_range(uint32_t slot, bool enable) {
  if (slot > 0x3FF) [[unlikely]] return NbioStatus::kBadArgument;
  if (!mmio_.pcie_port_write(nbio72::kVcn0DoorbellRange, doorbell_range_value(slot, enable ? 8 : 0))) [[unlikely]] return NbioStatus::kDeviceLost;
  return NbioStatus::kOk;
}

void AmdNavi2xNbio72::enable_selfring_aperture(uint64_t doorbell_bar_physical) {
  mmio_.write(w(nbio72::kSelfringBaseLow), static_cast<uint32_t>(doorbell_bar_physical));
  mmio_.write(w(nbio72::kSelfringBaseHigh), static_cast<uint32_t>(doorbell_bar_physical >> 32));
  mmio_.write(w(nbio72::kSelfringCntl), nbio72::kSelfringEn | nbio72::kSelfringMode);   // SIZE 0
}

void AmdNavi2xNbio72::disable_selfring_aperture() { mmio_.write(w(nbio72::kSelfringCntl), 0); }

void AmdNavi2xNbio72::program_interrupt_control(uint64_t dummy_page_address) {
  mmio_.write(w(nbio72::kInterruptCntl2), static_cast<uint32_t>(dummy_page_address >> 8));
  mmio_.update(w(nbio72::kInterruptCntl), nbio72::kIhDummyRdOverride | nbio72::kIhReqNonsnoopEn, 0);
}

NbioStatus AmdNavi2xNbio72::set_medium_grain_clock_gating(bool enable) {
  return port_update(nbio72::kCpmControl, nbio72::kCpmGateEnables, enable ? nbio72::kCpmGateEnables : 0);
}

NbioStatus AmdNavi2xNbio72::set_light_sleep(bool enable) {
  if (variant_.yc_locations) {
    const NbioStatus status = port_update(nbio72::kPcieCntl2, nbio72::kSlvMemLsEn, enable ? nbio72::kSlvMemLsEn : 0);
    if (status != NbioStatus::kOk) [[unlikely]] return status;
    const uint32_t bits = nbio72::kTxPowerMstMemLsEn | nbio72::kTxPowerReplayMemLsEn;
    return port_update(nbio72::kBif1PcieTxPowerCtrl1, bits, enable ? bits : 0);
  }
  const uint32_t bits = nbio72::kSlvMemLsEn | nbio72::kPcieCntl2MstMemLsEn | nbio72::kPcieCntl2ReplayMemLsEn;
  return port_update(nbio72::kPcieCntl2, bits, enable ? bits : 0);
}

}  // namespace hardware::amd_navi2x
