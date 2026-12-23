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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xNbio23.hpp"

namespace hardware::amd_navi2x {
namespace {

namespace nb = reg::nbio;
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kSelfringEn = 1u << 0, kSelfringMode = 1u << 1;
constexpr uint32_t kFbReadEn = 1u << 0, kFbWriteEn = 1u << 1;
constexpr uint32_t kIhDummyRdOverride = 1u << 0, kIhReqNonsnoopEn = 1u << 3;
constexpr uint32_t kRbEnable = 1u << 0;
constexpr uint32_t kDoorbellIntStatus = 1u << 0, kDoorbellIntClear = 1u << 16, kDoorbellIntDisable = 1u << 24;

constexpr reg::Reg kSdmaRanges[4] = {nb::kBifSdma0DoorbellRange, nb::kBifSdma1DoorbellRange, nb::kBifSdma2DoorbellRange,
                                     nb::kBifSdma3DoorbellRange};
constexpr reg::Reg kVcnRanges[2] = {nb::kBifMmsch0DoorbellRange, nb::kBifMmsch1DoorbellRange};

}  // namespace

Nbio23Status AmdNavi2xNbio23::read_revision(uint32_t* revision) {
  const uint32_t strap = mmio_.read(word(nb::kRccDev0Epf0Strap0));
  if (strap == kAllOnes) [[unlikely]] return Nbio23Status::kDeviceLost;
  *revision = strap_revision(strap);
  return Nbio23Status::kOk;
}

uint32_t AmdNavi2xNbio23::memsize_mib() { return mmio_.read(word(nb::kRccDev0Epf0RccConfigMemsize)); }

Nbio23Status AmdNavi2xNbio23::smn_update(uint64_t address, uint32_t mask, uint32_t value) {
  uint32_t old = 0;
  if (!mmio_.pcie_read(address, &old)) [[unlikely]] return Nbio23Status::kAccessFailed;
  if (old == kAllOnes) [[unlikely]] return Nbio23Status::kDeviceLost;
  const uint32_t next = (old & ~mask) | (value & mask);
  if (next == old) return Nbio23Status::kOk;
  if (!mmio_.pcie_write(address, next)) [[unlikely]] return Nbio23Status::kAccessFailed;
  return Nbio23Status::kOk;
}

Nbio23Status AmdNavi2xNbio23::init_registers() {
  using namespace nbio23;
  return smn_update(kPcieConfigCntl, kMaxReadRequestSizeMode | kMaxReadRequestSizePrivMask,
                    kMaxReadRequestSizeMode | kMaxReadRequestSizePrivOne);
}

void AmdNavi2xNbio23::remap_hdp(bool direct_flush) {
  if (direct_flush) return;
  mmio_.write(word(nb::kRemapHdpMemFlushCntl), nbio23::kHdpRemapMemFlush);
  mmio_.write(word(nb::kRemapHdpRegFlushCntl), nbio23::kHdpRemapRegFlush);
}

void AmdNavi2xNbio23::set_doorbell_aperture(bool enable) {
  (void)mmio_.update(word(nb::kRccDev0Epf0RccDoorbellAperEn), 1u, enable ? 1u : 0u);
}

void AmdNavi2xNbio23::enable_selfring_aperture(uint64_t doorbell_bar_physical) {
  mmio_.write(word(nb::kBifBxPfDoorbellSelfringGpaAperBaseLow), static_cast<uint32_t>(doorbell_bar_physical));
  mmio_.write(word(nb::kBifBxPfDoorbellSelfringGpaAperBaseHigh), static_cast<uint32_t>(doorbell_bar_physical >> 32));
  mmio_.write(word(nb::kBifBxPfDoorbellSelfringGpaAperCntl), kSelfringEn | kSelfringMode);
}

void AmdNavi2xNbio23::disable_selfring_aperture() { mmio_.write(word(nb::kBifBxPfDoorbellSelfringGpaAperCntl), 0); }

void AmdNavi2xNbio23::set_fb_access(bool enable) { mmio_.write(word(nb::kBifFbEn), enable ? kFbReadEn | kFbWriteEn : 0); }

Nbio23Status AmdNavi2xNbio23::set_sdma_doorbell_range(uint32_t instance, uint32_t slot, uint32_t size) {
  if (instance >= 4 || slot > 0x3FF || size > 31) [[unlikely]] return Nbio23Status::kBadArgument;
  mmio_.write(word(kSdmaRanges[instance]), doorbell_range_value(slot, size));
  return Nbio23Status::kOk;
}

Nbio23Status AmdNavi2xNbio23::set_ih_doorbell_range(uint32_t slot, bool enable) {
  if (slot > 0x3FF) [[unlikely]] return Nbio23Status::kBadArgument;
  mmio_.write(word(nb::kBifIhDoorbellRange), doorbell_range_value(slot, enable ? nbio23::kIhDoorbellSlots : 0));
  return Nbio23Status::kOk;
}

Nbio23Status AmdNavi2xNbio23::set_vcn_doorbell_range(uint32_t instance, uint32_t slot, bool enable) {
  if (instance >= 2 || slot > 0x3FF) [[unlikely]] return Nbio23Status::kBadArgument;
  mmio_.write(word(kVcnRanges[instance]), doorbell_range_value(slot, enable ? nbio23::kVcnDoorbellSlots : 0));
  return Nbio23Status::kOk;
}

void AmdNavi2xNbio23::program_interrupt_control(uint64_t dummy_page_address) {
  mmio_.write(word(nb::kInterruptCntl2), static_cast<uint32_t>(dummy_page_address >> 8));
  (void)mmio_.update(word(nb::kInterruptCntl), kIhDummyRdOverride | kIhReqNonsnoopEn, 0);
}

Nbio23Status AmdNavi2xNbio23::clear_doorbell_interrupt_after_baco(bool* cleared) {
  *cleared = false;
  if (nbio_.base() != ip_version(3, 3, 0)) return Nbio23Status::kOk;
  const uint32_t rb = mmio_.read(word(nb::kBifRbCntl));
  const uint32_t status = mmio_.read(word(nb::kBifDoorbellIntCntl));
  if (rb == kAllOnes && status == kAllOnes) [[unlikely]] return Nbio23Status::kDeviceLost;
  if ((rb & kRbEnable) == 0 && (status & kDoorbellIntStatus) != 0) {
    (void)mmio_.update(word(nb::kBifDoorbellIntCntl), kDoorbellIntClear, kDoorbellIntClear);
    *cleared = true;
  }
  return Nbio23Status::kOk;
}

void AmdNavi2xNbio23::set_doorbell_interrupt(bool enable) {
  (void)mmio_.update(word(nb::kBifDoorbellIntCntl), kDoorbellIntDisable, enable ? 0 : kDoorbellIntDisable);
}

Nbio23Status AmdNavi2xNbio23::set_medium_grain_clock_gating(bool enable) {
  return smn_update(nbio23::kCpmControl, nbio23::kCpmGateEnables, enable ? nbio23::kCpmGateEnables : 0);
}

Nbio23Status AmdNavi2xNbio23::set_light_sleep(bool enable) {
  return smn_update(nbio23::kPcieCntl2, nbio23::kPcieCntl2LightSleep, enable ? nbio23::kPcieCntl2LightSleep : 0);
}

// --- ASPM (15.5, Navi1x.md 15.5) ------------------------------------------------------------------------------------------------------

Nbio23Status AmdNavi2xNbio23::mmio_change(const reg::Reg& r, uint32_t clear, uint32_t set) {
  const uint32_t old = mmio_.read(word(r));
  if (old == kAllOnes) [[unlikely]] return Nbio23Status::kDeviceLost;
  const uint32_t value = (old & ~clear) | set;
  if (value != old) mmio_.write(word(r), value);
  return Nbio23Status::kOk;
}

uint32_t AmdNavi2xNbio23::aspm_lc_cntl(uint32_t current, bool enable, bool removable) {
  using namespace nbio23;
  uint32_t value = current & ~(kLcL0sInactivityMask | kLcL1InactivityMask);
  if (!enable) return value | kLcPmiToL1Dis;
  const uint32_t l1 = removable ? kLcL1InactivityRemovable : kLcL1InactivityFixed;
  return (value | (l1 << 12)) & ~kLcPmiToL1Dis;   // L0s inactivity 0: L0s stays off
}

Nbio23Status AmdNavi2xNbio23::set_aspm(bool enable, bool removable) {
  uint32_t old = 0;
  if (!mmio_.pcie_read(nbio23::kPcieLcCntl, &old)) [[unlikely]] return Nbio23Status::kAccessFailed;
  if (old == kAllOnes) [[unlikely]] return Nbio23Status::kDeviceLost;
  const uint32_t value = aspm_lc_cntl(old, enable, removable);
  if (value == old) return Nbio23Status::kOk;
  if (!mmio_.pcie_write(nbio23::kPcieLcCntl, value)) [[unlikely]] return Nbio23Status::kAccessFailed;
  return Nbio23Status::kOk;
}

Nbio23Status AmdNavi2xNbio23::program_aspm(bool removable, bool ltr_on_path) {
  using namespace nbio23;
  Nbio23Status status = Nbio23Status::kOk;
  // 1. ASPM off while programming.
  if ((status = set_aspm(false, removable)) != Nbio23Status::kOk) [[unlikely]] return status;
  // 2. to 4.
  if ((status = smn_update(kPcieLcCntl7, kLcNbifAspmInputEn, kLcNbifAspmInputEn)) != Nbio23Status::kOk) [[unlikely]] return status;
  if ((status = smn_update(kNbifMgcgCtrlLclk, kNbifMgcgRegDisLclk, kNbifMgcgRegDisLclk)) != Nbio23Status::kOk) [[unlikely]] return status;
  if ((status = smn_update(kPcieLcCntl3, kLcDscDontEnterL23AfterPmeAck, kLcDscDontEnterL23AfterPmeAck)) != Nbio23Status::kOk) [[unlikely]] {
    return status;
  }
  // 5. and 6. the VLINK timers cleared.
  const uint32_t strap3_fields = nb::kRccBifStrap3_StrapVlinkAspmIdleTimer.mask() | nb::kRccBifStrap3_StrapVlinkPmL1EntryTimer.mask();
  const uint32_t strap5_field = nb::kRccBifStrap5_StrapVlinkLdnEntryTimer.mask();
  if ((status = mmio_change(nb::kRccBifStrap3, strap3_fields, 0)) != Nbio23Status::kOk) [[unlikely]] return status;
  if ((status = mmio_change(nb::kRccBifStrap5, strap5_field, 0)) != Nbio23Status::kOk) [[unlikely]] return status;
  // 7. LTR off; 8. the LTR capability, a plain write.
  if ((status = smn_update(kDeviceCntl2, kLtrEn, 0)) != Nbio23Status::kOk) [[unlikely]] return status;
  if (!mmio_.pcie_write(kPcieLtrCap, kPcieLtrCapValue)) [[unlikely]] return Nbio23Status::kAccessFailed;
  // 9. power down in L1 and L2/3 allowed, L0 to L0s allowed; 10. L1 power-down and L0s receiver standby.
  if ((status = smn_update(kPswusp0PcieLcCntl2, kLcAllowPdwnInL1 | kLcAllowPdwnInL23 | kLcRcvL0ToRcvL0sDis,
                           kLcAllowPdwnInL1 | kLcAllowPdwnInL23)) != Nbio23Status::kOk) [[unlikely]] {
    return status;
  }
  if ((status = smn_update(kPcieLcCntl6, kLcL1Powerdown | kLcRxL0sStandbyEn, kLcL1Powerdown | kLcRxL0sStandbyEn)) != Nbio23Status::kOk)
      [[unlikely]] {
    return status;
  }
  // 11. LTR, only when the whole path to the root has it.
  if (ltr_on_path) {
    if (!mmio_.pcie_write(kEpPcieTxLtrCntl, kTxLtrCntlValue)) [[unlikely]] return Nbio23Status::kAccessFailed;
    if ((status = mmio_change(nb::kRccBifStrap2, nb::kRccBifStrap2_StrapLtrInAspml1Dis.mask(), 0)) != Nbio23Status::kOk) [[unlikely]] {
      return status;
    }
    if ((status = smn_update(kEpPcieTxLtrCntl, kLtrPrivMsgDisInPmNonD0, 0)) != Nbio23Status::kOk) [[unlikely]] return status;
    if ((status = smn_update(kDeviceCntl2, kLtrEn, kLtrEn)) != Nbio23Status::kOk) [[unlikely]] return status;
  }
  // 12. and 13. the VLINK timers OR-ed in.
  if ((status = mmio_change(nb::kRccBifStrap3, 0,
                            nb::kRccBifStrap3_StrapVlinkAspmIdleTimer.place(kVlinkAspmIdleTimer) |
                                nb::kRccBifStrap3_StrapVlinkPmL1EntryTimer.place(kVlinkPmL1EntryTimer))) != Nbio23Status::kOk) [[unlikely]] {
    return status;
  }
  if ((status = mmio_change(nb::kRccBifStrap5, 0, nb::kRccBifStrap5_StrapVlinkLdnEntryTimer.place(kVlinkLdnEntryTimer))) !=
      Nbio23Status::kOk) [[unlikely]] {
    return status;
  }
  // 14. ASPM on; 15. L2/3 entry after the PME acknowledgement allowed again.
  if ((status = set_aspm(true, removable)) != Nbio23Status::kOk) [[unlikely]] return status;
  return smn_update(kPcieLcCntl3, kLcDscDontEnterL23AfterPmeAck, 0);
}

}  // namespace hardware::amd_navi2x
