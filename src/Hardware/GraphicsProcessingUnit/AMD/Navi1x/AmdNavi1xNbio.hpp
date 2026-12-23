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

// The NBIO 2.3 / 2.1.1 parts of Navi1x.md 7.2 and 15.5 that amd_core does not cover: the PCIe link workarounds, PCIE_CONFIG_CNTL, ASPM
// enable/disable and the one-time ASPM programming, bus-interface medium-grain gating and light sleep, and the frame-buffer access
// switch. The HDP remap, the doorbell aperture and the self-ring aperture go through amd_core::AmdCoreNbio (its NBIO 2.3 layout).
// The SMN registers are reached through the PCIE pair of 6.2 (amd_core::AmdCoreMmio::pcie_read/pcie_write); every read-modify-write
// writes only when the value changes, as 15.5 asks.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreNbio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xChip.hpp"

namespace hardware::amd_navi1x {

// SMN addresses of 15.5.
namespace smn {
inline constexpr uint32_t kPcieConfigCntl = 0x11180044;
inline constexpr uint32_t kCpmControl = 0x11180460;
inline constexpr uint32_t kPcieCntl2 = 0x11180070;
inline constexpr uint32_t kPcieLcCntl = 0x11140280;
inline constexpr uint32_t kPcieLcLinkWidthCntl = 0x11140288;
inline constexpr uint32_t kPswusp0PcieLcCntl2 = 0x111402C4;
inline constexpr uint32_t kPcieLcCntl3 = 0x111402D4;
inline constexpr uint32_t kPcieLcCntl6 = 0x111402EC;
inline constexpr uint32_t kPcieLcCntl7 = 0x111402F0;
inline constexpr uint32_t kDeviceCntl2 = 0x1014008C;
inline constexpr uint32_t kPcieLtrCap = 0x10140324;
inline constexpr uint32_t kEpPcieTxLtrCntl = 0x10123538;
inline constexpr uint32_t kNbifMgcgCtrlLclk = 0x1013A21C;

// Fields 15.5 names. Positions the document gives are marked "doc"; the others are from the NBIO 2.3 register header of the reference
// tree (see the status file's open gaps).
using Field = driver::RegisterField;
inline constexpr Field kSwusMaxReadRequestSizeMode{27, 1};
inline constexpr Field kSwusMaxReadRequestSizePriv{28, 2};
inline constexpr Field kLcLinkWidthRd{4, 3};       // doc
inline constexpr Field kLcL1ReconfigEn{17, 1};     // doc
inline constexpr Field kLcSpcMode8gt{4, 2};        // doc
inline constexpr Field kLcL1Powerdown{21, 1};
inline constexpr Field kLcRxL0sStandbyEn{31, 1};
inline constexpr Field kLcL0sInactivity{8, 4};     // doc
inline constexpr Field kLcL1Inactivity{12, 4};     // doc
inline constexpr Field kLcPmiToL1Dis{16, 1};       // doc
inline constexpr Field kLcNbifAspmInputEn{4, 1};
inline constexpr Field kNbifMgcgRegDisLclk{12, 1};
inline constexpr Field kLcDscDontEnterL23AfterPmeAck{23, 1};
inline constexpr Field kLtrEn{10, 1};
inline constexpr Field kLcAllowPdwnInL1{17, 1};
inline constexpr Field kLcAllowPdwnInL23{18, 1};
inline constexpr Field kLcRcvL0ToRcvL0sDis{21, 1};
inline constexpr Field kLtrPrivMsgDisInPmNonD0{14, 1};
inline constexpr uint32_t kCpmGateBits = 1u << 0 | 1u << 1 | 1u << 5 | 1u << 6 | 1u << 7 | 1u << 8;   // LCLK_DYN, TXCLK_DYN/LCNT/REGS/PRBS, REFCLK_REGS
inline constexpr uint32_t kPcieCntl2LsBits = 1u << 16 | 1u << 18 | 1u << 19;                         // SLV, MST, REPLAY MEM_LS_EN
}  // namespace smn

inline constexpr uint32_t kLtrCapValue = 0x10011001u;
inline constexpr uint32_t kTxLtrCntlValue = 0x75EBu;
inline constexpr uint32_t kL1InactivityFixed = 0xA, kL1InactivityRemovable = 0xE;
inline constexpr uint32_t kVlinkAspmIdleTimer = 0x5DE0, kVlinkPmL1EntryTimer = 0x0010, kVlinkLdnEntryTimer = 0x0010;
// RCC_DEV0_EPF0_RCC_DOORBELL_APER_EN (7.2 step 6): NBIO segment 2 word 0x00C0, BIF_DOORBELL_APER_EN [0], as AmdgpuCore.Registers.md gives
// it (Navi1x.KernelRegisters.md does not list it).
inline constexpr uint32_t kRccDoorbellAperEn = 4 * (0xD20 + 0x00C0);
inline constexpr driver::RegisterField kBifDoorbellAperEn{0, 1};
inline constexpr uint32_t kHdpFlushHole = 0x7F000;   // the last 4 KiB page below 512 KiB (7.2 step 5)

enum class NbioInitStatus : uint8_t {
  kOk,
  kSmnFailed,     // the PCIE pair could not be used (amd_core reports the index register unusable)
  kCoreFailed,    // amd_core::AmdCoreNbio refused a step (kAbsent / kBadValue)
};

class AmdNavi1xNbio {
 public:
  AmdNavi1xNbio(amd_core::AmdCoreMmio& mmio, amd_core::AmdCoreNbio& core) : mmio_(mmio), core_(core) {}

  // 15.5 "Link workarounds".
  [[nodiscard]] bool link_workarounds(Chip chip);
  // 7.2 step 4.
  [[nodiscard]] bool init_registers();
  // 15.5 "ASPM enable/disable".
  [[nodiscard]] bool aspm_enable(bool enable, bool removable);
  // 15.5 "ASPM programming" (15 steps). `ltr_path` says LTR is enabled on the whole PCIe path to the root (step 11).
  [[nodiscard]] bool program_aspm(bool ltr_path, bool removable);
  // 15.5 bus-interface MGCG and light sleep.
  [[nodiscard]] bool bif_medium_grain(bool enable);
  [[nodiscard]] bool bif_light_sleep(bool enable);
  // 15.5 "Frame-buffer access enable".
  void frame_buffer_access(bool enable);

  // 7.2 in order: link workarounds, ASPM (when wanted), init registers, HDP remap (bare metal only, 6.8), doorbell aperture.
  [[nodiscard]] NbioInitStatus hardware_init(Chip chip, bool virtual_function, bool aspm, bool ltr_path, bool removable);
  // 7.2 step 7 (late).
  [[nodiscard]] NbioInitStatus late_init(uint64_t doorbell_bus_address);

 private:
  // SMN read-modify-write that writes only on change.
  [[nodiscard]] bool smn_update(uint32_t address, uint32_t mask, uint32_t value);
  void mmio_update_if_changed(uint32_t mmio, uint32_t mask, uint32_t value);

  amd_core::AmdCoreMmio& mmio_;
  amd_core::AmdCoreNbio& core_;
};

}  // namespace hardware::amd_navi1x
