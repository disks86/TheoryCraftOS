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

// The NBIO 2.3 common init of the discrete GFX10.3 chips (docs/Hardware/AMD/Navi2x.md 7.2, after Navi1x.md 7.2, 14.2, 15.1 and 15.5;
// NBIO 3.3.x, the pass-through configuration, is programmed the same way): the PCIE_CONFIG_CNTL init bits, the HDP flush remap, the
// doorbell aperture, ranges and self-ring aperture, frame-buffer access, the IH interrupt control, the NBIO 3.3.0 doorbell-interrupt
// clear after leaving BACO, the doorbell-interrupt disable around a BACO reset with RAS active, and the bus-interface clock gating.
// GFX10.3 skips the two Navi 10/12/14 PCIe link workarounds. The ASPM programming of 7.2 step 1 and 15.5 (Navi1x.md 15.5 steps 1 to 15)
// and the ASPM enable / disable (also used around a profiling stable power state, 15.5) are here too.
//
// Direct registers by MMIO (NBIO segment 2, base 0x0D20 on every chip); the PCIe-core registers through the SMN pair PCIE_INDEX2 /
// PCIE_DATA2 (amd_core::AmdCoreMmio's PCIE pair, its own lock). Read-modify-writes of SMN registers are written only on a change, and a
// read of all-ones (the device is gone) is never written back.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xRegisters.hpp"

namespace hardware::amd_navi2x {

namespace nbio23 {
// SMN byte addresses of the PCIe core (Navi1x.md 15.5).
inline constexpr uint64_t kPcieConfigCntl = 0x11180044;
inline constexpr uint64_t kPcieCntl2 = 0x11180070;
inline constexpr uint64_t kCpmControl = 0x11180460;
// PCIE_CONFIG_CNTL: CI_SWUS_MAX_READ_REQUEST_SIZE_MODE [27], _PRIV [29:28] (the positions of Navi2x.md 7.2.1, same register).
inline constexpr uint32_t kMaxReadRequestSizeMode = 1u << 27;
inline constexpr uint32_t kMaxReadRequestSizePrivMask = 3u << 28, kMaxReadRequestSizePrivOne = 1u << 28;
// CPM_CONTROL gate enables (Navi2x.md 7.2.1 table: LCLK_DYN [0], TXCLK_DYN [1], TXCLK_LCNT [5], TXCLK_REGS [6], TXCLK_PRBS [7],
// REFCLK_REGS [8]).
inline constexpr uint32_t kCpmGateEnables = (1u << 0) | (1u << 1) | (1u << 5) | (1u << 6) | (1u << 7) | (1u << 8);
// PCIE_CNTL2: SLV_MEM_LS_EN [16], MST_MEM_LS_EN [18], REPLAY_MEM_LS_EN [19] (AmdgpuCore.Registers.md, segment 5 0x42001C).
inline constexpr uint32_t kPcieCntl2LightSleep = (1u << 16) | (1u << 18) | (1u << 19);
// The remap page (7.2 step 3).
inline constexpr uint32_t kHdpRemapMemFlush = 0x7F000, kHdpRemapRegFlush = 0x7F004;
// ASPM (Navi1x.md 15.5). SMN byte addresses:
inline constexpr uint64_t kPcieLcCntl = 0x11140280;
inline constexpr uint64_t kPswusp0PcieLcCntl2 = 0x111402C4;
inline constexpr uint64_t kPcieLcCntl3 = 0x111402D4;
inline constexpr uint64_t kPcieLcCntl6 = 0x111402EC;
inline constexpr uint64_t kPcieLcCntl7 = 0x111402F0;
inline constexpr uint64_t kDeviceCntl2 = 0x1014008C;      // BIF_CFG_DEV0_EPF0_DEVICE_CNTL2
inline constexpr uint64_t kPcieLtrCap = 0x10140324;       // BIF_CFG_DEV0_EPF0_PCIE_LTR_CAP
inline constexpr uint64_t kEpPcieTxLtrCntl = 0x10123538;  // RCC_EP_DEV0_0_EP_PCIE_TX_LTR_CNTL
inline constexpr uint64_t kNbifMgcgCtrlLclk = 0x1013A21C;
// PCIE_LC_CNTL: LC_L0S_INACTIVITY [11:8], LC_L1_INACTIVITY [15:12], LC_PMI_TO_L1_DIS [16] (Navi1x.md 15.5).
inline constexpr uint32_t kLcL0sInactivityMask = 0xFu << 8, kLcL1InactivityMask = 0xFu << 12, kLcPmiToL1Dis = 1u << 16;
inline constexpr uint32_t kLcL1InactivityFixed = 0xA, kLcL1InactivityRemovable = 0xE;   // about 4 ms, about 400 ms
// Field positions the document does not give (status file, open gaps): PCIE_LC_CNTL7.LC_NBIF_ASPM_INPUT_EN [4],
// NBIF_MGCG_CTRL_LCLK.NBIF_MGCG_REG_DIS_LCLK [12], PCIE_LC_CNTL3.LC_DSC_DONT_ENTER_L23_AFTER_PME_ACK [23], DEVICE_CNTL2.LTR_EN [10],
// PSWUSP0_PCIE_LC_CNTL2 LC_ALLOW_PDWN_IN_L1 [17] / _L23 [18] / LC_RCV_L0_TO_RCV_L0S_DIS [21], PCIE_LC_CNTL6 LC_L1_POWERDOWN [21] /
// LC_RX_L0S_STANDBY_EN [31], EP_PCIE_TX_LTR_CNTL.LTR_PRIV_MSG_DIS_IN_PM_NON_D0 [14].
inline constexpr uint32_t kLcNbifAspmInputEn = 1u << 4;
inline constexpr uint32_t kNbifMgcgRegDisLclk = 1u << 12;
inline constexpr uint32_t kLcDscDontEnterL23AfterPmeAck = 1u << 23;
inline constexpr uint32_t kLtrEn = 1u << 10;
inline constexpr uint32_t kLcAllowPdwnInL1 = 1u << 17, kLcAllowPdwnInL23 = 1u << 18, kLcRcvL0ToRcvL0sDis = 1u << 21;
inline constexpr uint32_t kLcL1Powerdown = 1u << 21, kLcRxL0sStandbyEn = 1u << 31;
inline constexpr uint32_t kLtrPrivMsgDisInPmNonD0 = 1u << 14;
inline constexpr uint32_t kPcieLtrCapValue = 0x10011001;   // step 8, a plain write
inline constexpr uint32_t kTxLtrCntlValue = 0x75EB;        // step 11
inline constexpr uint32_t kVlinkAspmIdleTimer = 0x5DE0, kVlinkPmL1EntryTimer = 0x0010, kVlinkLdnEntryTimer = 0x0010;
inline constexpr uint32_t kIhDoorbellSlots = 2;    // Navi1x.md 14.2 step 8
inline constexpr uint32_t kVcnDoorbellSlots = 8;   // Navi1x.md 13: eight 32-bit VCN doorbells
}  // namespace nbio23

enum class Nbio23Status : uint8_t { kOk, kDeviceLost, kBadArgument, kAccessFailed };

class AmdNavi2xNbio23 {
 public:
  // `segment2` is NBIO segment 2 from the discovery table (0x0D20 on every chip of 4.2); `nbio` the reported version (2.3.x or 3.3.x).
  AmdNavi2xNbio23(amd_core::AmdCoreMmio& mmio, IpVersion nbio, uint32_t segment2 = reg::nbio::kBases[2])
      : mmio_(mmio), nbio_(nbio), segment2_(segment2) {}
  AmdNavi2xNbio23(const AmdNavi2xNbio23&) = delete;
  AmdNavi2xNbio23& operator=(const AmdNavi2xNbio23&) = delete;

  // Whether `nbio` is one of these sequences (NbioSequences::kNbio23).
  bool supported() const { return nbio_sequences(nbio_) == NbioSequences::kNbio23; }

  // 1.2: STRAP_ATI_REV_ID [27:24] of RCC_DEV0_EPF0_STRAP0.
  [[nodiscard]] Nbio23Status read_revision(uint32_t* revision);
  // RCC_CONFIG_MEMSIZE: VRAM in MiB.
  uint32_t memsize_mib();
  // 7.2 step 2: CI_SWUS_MAX_READ_REQUEST_SIZE_MODE = 1 and _PRIV = 1 in PCIE_CONFIG_CNTL, written only on a change.
  [[nodiscard]] Nbio23Status init_registers();
  // 7.2 step 3; nothing on a virtual function or without the remap (`direct_flush`).
  void remap_hdp(bool direct_flush);
  // 7.2 step 4 and the late self-ring aperture (step 5): base low / high, then CNTL = EN | MODE with SIZE 0; 0 disables.
  void set_doorbell_aperture(bool enable);
  void enable_selfring_aperture(uint64_t doorbell_bar_physical);
  void disable_selfring_aperture();
  // BIF_FB_EN = FB_READ_EN | FB_WRITE_EN, or 0.
  void set_fb_access(bool enable);
  // BIF_SDMAn_DOORBELL_RANGE (n = 0-3), BIF_IH_DOORBELL_RANGE (SIZE 2), BIF_MMSCHn_DOORBELL_RANGE for VCN instance n (SIZE 8): OFFSET
  // [11:2] = slot index, SIZE [20:16]; size 0 disables. kBadArgument (nothing written) for a slot above 0x3FF, a size above 31 or an
  // instance the chip cannot have.
  [[nodiscard]] Nbio23Status set_sdma_doorbell_range(uint32_t instance, uint32_t slot, uint32_t size);
  [[nodiscard]] Nbio23Status set_ih_doorbell_range(uint32_t slot, bool enable);
  [[nodiscard]] Nbio23Status set_vcn_doorbell_range(uint32_t instance, uint32_t slot, bool enable);
  // Navi1x.md 14.2 step 2: INTERRUPT_CNTL2 = dummy page >> 8; INTERRUPT_CNTL: IH_DUMMY_RD_OVERRIDE and IH_REQ_NONSNOOP_EN cleared.
  void program_interrupt_control(uint64_t dummy_page_address);
  // 7.2: on NBIO 3.3.0 after leaving BACO, when BIF_RB_CNTL.RB_ENABLE is 0 and DOORBELL_INTERRUPT_STATUS is set, write
  // DOORBELL_INTERRUPT_CLEAR = 1. *cleared tells whether it was written. Nothing on other versions.
  [[nodiscard]] Nbio23Status clear_doorbell_interrupt_after_baco(bool* cleared);
  // Navi1x.md 15.1: DOORBELL_INTERRUPT_DISABLE [24] of BIF_DOORBELL_INT_CNTL around a BACO reset while RAS is active.
  void set_doorbell_interrupt(bool enable);
  // Navi1x.md 15.5: the six CPM_CONTROL gate enables, and the three PCIE_CNTL2 light-sleep enables.
  [[nodiscard]] Nbio23Status set_medium_grain_clock_gating(bool enable);
  [[nodiscard]] Nbio23Status set_light_sleep(bool enable);

  // 15.5 / Navi1x.md 15.5 "ASPM programming": steps 1 to 15 in order, each a read-modify-write written only on a change (step 8 a
  // plain write). `removable`: the device is removable (behind Thunderbolt): L1 inactivity 0xE instead of 0xA. `ltr_on_path`: LTR is
  // enabled on the whole PCIe path to the root port (step 11). Stops at the first SMN access that fails or reads all-ones.
  [[nodiscard]] Nbio23Status program_aspm(bool removable, bool ltr_on_path);
  // ASPM on: inactivity fields cleared, L0s 0, L1 0xA (0xE removable), LC_PMI_TO_L1_DIS cleared; off: inactivity cleared and
  // LC_PMI_TO_L1_DIS set. Written only on a change.
  [[nodiscard]] Nbio23Status set_aspm(bool enable, bool removable);
  // The PCIE_LC_CNTL value of set_aspm() from a current value.
  static uint32_t aspm_lc_cntl(uint32_t current, bool enable, bool removable);

  static constexpr uint32_t doorbell_range_value(uint32_t slot, uint32_t size) { return (slot & 0x3FFu) << 2 | (size & 0x1Fu) << 16; }

 private:
  uint32_t word(const reg::Reg& r) const { return segment2_ + r.index; }
  [[nodiscard]] Nbio23Status smn_update(uint64_t address, uint32_t mask, uint32_t value);
  // An MMIO NBIO register: clear `clear`, set `set`, written only on a change; all-ones is the device gone.
  [[nodiscard]] Nbio23Status mmio_change(const reg::Reg& r, uint32_t clear, uint32_t set);

  amd_core::AmdCoreMmio& mmio_;
  IpVersion nbio_;
  uint32_t segment2_;
};

}  // namespace hardware::amd_navi2x
