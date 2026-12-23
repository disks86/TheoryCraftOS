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

// The NBIO 7.2 / 7.3 / 7.5 sequences of the GFX10.3 APUs (docs/Hardware/AMD/Navi2x.md section 7.2.1): revision strap, init registers,
// HDP flush remap, frame-buffer access, doorbell aperture and ranges, the self-ring aperture, interrupt control and the BIF clock gating.
//
// Direct registers are reached by MMIO; the port registers (segments 3 and 5, the PCIe core) through BIF_BX_PF0_RSMU_INDEX (0x00050) /
// _DATA (0x00054), with the read-backs of 7.2.1, through amd_core::AmdCoreMmio's port pair (one lock around each access). The one SMN
// register (RCC_DEV2_EPF0_STRAP2) goes through PCIE_INDEX2 / PCIE_DATA2.
//
// Port read-modify-writes are written only when the value changes (7.2.1 step 2), and a port read of all-ones (the device is gone) is
// never written back.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xChip.hpp"

namespace hardware::amd_navi2x {

namespace nbio72 {
// Direct registers (MMIO byte offsets) of the table of 7.2.1.
inline constexpr uint32_t kRsmuIndex = 0x00050, kRsmuData = 0x00054;
inline constexpr uint32_t kStrap0 = 0x034C4, kStrap0Yc = 0x034D4;
inline constexpr uint32_t kBifFbEn = 0x0387C, kBifFbEnYc = 0x03880;
inline constexpr uint32_t kDoorbellAperEn = 0x03780;
inline constexpr uint32_t kConfigMemsize = 0x0378C;
inline constexpr uint32_t kInterruptCntl = 0x03844, kInterruptCntl2 = 0x03848;
inline constexpr uint32_t kSelfringBaseHigh = 0x0384C, kSelfringBaseLow = 0x03850, kSelfringCntl = 0x03854;
inline constexpr uint32_t kHdpMemCoherencyFlushCntl = 0x0385C;
inline constexpr uint32_t kGpuHdpFlushReq = 0x03898, kGpuHdpFlushDone = 0x0389C;
inline constexpr uint32_t kRemapHdpMemFlushCntl = 0x03934, kRemapHdpRegFlushCntl = 0x03938;
// Port registers: dword indices (segment base + offset); the RSMU index takes 4 x the index.
inline constexpr uint32_t kSegment3 = 0x10400, kSegment5 = 0x4040000;
inline constexpr uint32_t kSdma0DoorbellRange = kSegment3 + 0x4F0AF0;
inline constexpr uint32_t kIhDoorbellRange = kSegment3 + 0x4F0AF2;
inline constexpr uint32_t kVcn0DoorbellRange = kSegment3 + 0x4F0AF3;
inline constexpr uint32_t kPcieConfigCntl = kSegment5 + 0x420011;
inline constexpr uint32_t kPcieCntl2 = kSegment5 + 0x42001C;
inline constexpr uint32_t kCpmControl = kSegment5 + 0x420118;
inline constexpr uint32_t kBif1PcieTxPowerCtrl1 = kSegment5 + 0x460187;
inline constexpr uint32_t kBif1PcieMstCtrl3 = kSegment5 + 0x4601C6;
// SMN byte address (beyond the register BAR).
inline constexpr uint64_t kRccDev2Epf0Strap2 = 0x10136008;
// Fields.
inline constexpr uint32_t kMaxReadRequestSizeMode = 1u << 27;
inline constexpr uint32_t kMaxReadRequestSizePriv = 3u << 28, kMaxReadRequestSizePrivOne = 1u << 28;
inline constexpr uint32_t kStrapNoSoftResetDev2F0 = 1u << 7;
inline constexpr uint32_t kFbReadEn = 1u << 0, kFbWriteEn = 1u << 1;
inline constexpr uint32_t kIhDummyRdOverride = 1u << 0, kIhReqNonsnoopEn = 1u << 3;
inline constexpr uint32_t kSelfringEn = 1u << 0, kSelfringMode = 1u << 1;
inline constexpr uint32_t kCpmGateEnables = (1u << 0) | (1u << 1) | (1u << 5) | (1u << 6) | (1u << 7) | (1u << 8);
inline constexpr uint32_t kSlvMemLsEn = 1u << 16;
// PCIE_CNTL2 MST_MEM_LS_EN [18] and REPLAY_MEM_LS_EN [19]: positions from AmdgpuCore.Registers.md (same register, segment 5 0x42001C);
// Navi2x.md 7.2.1 names the fields without positions.
inline constexpr uint32_t kPcieCntl2MstMemLsEn = 1u << 18, kPcieCntl2ReplayMemLsEn = 1u << 19;
inline constexpr uint32_t kTxPowerMstMemLsEn = 1u << 0, kTxPowerReplayMemLsEn = 1u << 3;
// 7.2 step 3: the remap page.
inline constexpr uint32_t kHdpRemapMemFlush = 0x7F000, kHdpRemapRegFlush = 0x7F004;
}  // namespace nbio72

enum class NbioStatus : uint8_t { kOk, kDeviceLost, kBadArgument, kNotSupported };

class AmdNavi2xNbio72 {
 public:
  // `nbio` must be one of the NBIO 7.x versions of 7.2.1 (supported() tells); the port pair of `mmio` is set to the RSMU registers.
  AmdNavi2xNbio72(amd_core::AmdCoreMmio& mmio, IpVersion nbio);
  AmdNavi2xNbio72(const AmdNavi2xNbio72&) = delete;
  AmdNavi2xNbio72& operator=(const AmdNavi2xNbio72&) = delete;

  bool supported() const { return supported_; }
  const Nbio72Variant& variant() const { return variant_; }

  // Step 1: STRAP_ATI_REV_ID [27:24] at the location of the version.
  [[nodiscard]] NbioStatus read_revision(uint32_t* revision);
  // The carve-out size in MiB.
  uint32_t memsize_mib();
  // Step 2.
  [[nodiscard]] NbioStatus init_registers();
  // Step 3. `direct_flush`: a VF or a host page size above 4 KiB: the remap is not used (nothing written; flush through
  // HDP_MEM_COHERENCY_FLUSH_CNTL).
  void remap_hdp(bool direct_flush);
  uint32_t hdp_flush_register(bool direct_flush) const {
    return direct_flush ? nbio72::kHdpMemCoherencyFlushCntl : nbio72::kHdpRemapMemFlush;
  }
  // Step 4.
  void set_fb_access(bool enable);
  // Step 5.
  void set_doorbell_aperture(bool enable);
  // OFFSET [11:2] = slot index, SIZE [20:16] = slots; size 0 disables. False (nothing written) for a slot above 0x3FF or a size above 31.
  [[nodiscard]] NbioStatus set_sdma_doorbell_range(uint32_t slot, uint32_t size);
  [[nodiscard]] NbioStatus set_ih_doorbell_range(uint32_t slot, bool enable);    // SIZE 2
  [[nodiscard]] NbioStatus set_vcn_doorbell_range(uint32_t slot, bool enable);   // SIZE 8
  static constexpr uint32_t doorbell_range_value(uint32_t slot, uint32_t size) { return (slot & 0x3FFu) << 2 | (size & 0x1Fu) << 16; }
  void enable_selfring_aperture(uint64_t doorbell_bar_physical);
  void disable_selfring_aperture();
  // Step 6.
  void program_interrupt_control(uint64_t dummy_page_address);
  // Step 7.
  [[nodiscard]] NbioStatus set_medium_grain_clock_gating(bool enable);
  [[nodiscard]] NbioStatus set_light_sleep(bool enable);

 private:
  [[nodiscard]] NbioStatus port_update(uint32_t reg, uint32_t mask, uint32_t value);

  amd_core::AmdCoreMmio& mmio_;
  Nbio72Variant variant_{};
  bool supported_ = false;
};

}  // namespace hardware::amd_navi2x
