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

// GPU soft reset of an R300-R500 Radeon or RS4xx-RS7xx chipset core (docs/Hardware/AMD/R300.md 15.3): the legacy form (R300 and R400
// groups, RS400/RS480) and the AVIVO form (R500 group, RS600, RS690, RS740), each with the display stop and resume of 9.2 around it,
// the CP pointer reset, the PCI configuration save and restore, the bus-master disable, the RBBM_SOFT_RESET pulses and the busy check
// that decides whether it worked. Hang detection (15.3, 6.5) is AmdR300FenceSource::locked_up(); after a reset the caller runs the whole
// start-up sequence of 7.2 again (the GART, MC and CP state are lost), with the BIOS init tables first if the card no longer looks
// posted.
//
// The PCI state saved is the 64-byte type-0 header (dwords 1 to 15; dword 0, the IDs, is read-only). It is written back from the last
// dword to the first, so the command register (with the bus-master bit) is restored last. Capability structures are not part of it:
// 15.3 says "save PCI configuration state" without naming them, and the soft reset does not touch configuration space.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Access.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Memory.hpp"

namespace hardware::amd_r300 {

namespace reset_reg {
inline constexpr uint32_t kBusCntl = 0x0030, kBusMasterDis = 1u << 6;
inline constexpr uint32_t kRbbmSoftReset = 0x00F0;
inline constexpr uint32_t kSoftResetCp = 1u << 0, kSoftResetVap = 1u << 2, kSoftResetMc = 1u << 8, kSoftResetGa = 1u << 13;
inline constexpr uint32_t kRbbmStatus = 0x0E40, kRbbmVapBusy = 1u << 20, kRbbmGaBusy = 1u << 26, kRbbmGuiActive = 1u << 31;
inline constexpr uint32_t kCpRbCntl = 0x0704, kCpRbRptrWrEna = 1u << 31, kCpRbWptr = 0x0714, kCpRbRptrWr = 0x071C, kCpCsqCntl = 0x0740;
// PCI configuration space.
inline constexpr uint16_t kPciCommand = 0x04, kPciCommandBusMaster = 1u << 2;
inline constexpr uint32_t kPciHeaderDwords = 16;
}  // namespace reset_reg

enum class ResetStatus : uint8_t {
  NotNeeded,   // RBBM_STATUS bit 31 was clear: the engine was not busy, nothing was done (15.3)
  Done,        // reset, VAP and GA idle afterwards
  Failed,      // reset, but VAP (bit 20) or GA (bit 26) still busy (15.3 step 8)
  NoPci,       // no PCI configuration access: the bus-master disable and the state save are impossible, nothing was done
  DeviceLost,  // RBBM_STATUS read all ones: the device does not answer, nothing was done
};
const char* reset_status_name(ResetStatus status);

struct ResetResult {
  ResetStatus status = ResetStatus::NotNeeded;
  uint32_t rbbm_status = 0;        // RBBM_STATUS after the pulses (before them for NotNeeded)
  uint32_t display_timeouts = 0;   // waits of the AVIVO display stop and resume that expired
};

class AmdR300Reset {
 public:
  static constexpr uint64_t kPulseUs = 500'000;   // 15.3 steps 5 and 6: 500 ms with the reset bits set
  static constexpr uint64_t kSettleUs = 1000;     // the 1 ms waits

  // `pci` may be null (reset() then answers NoPci); `function` is the GPU's PCI function. `mc` provides the display stop and resume.
  AmdR300Reset(AmdR300Access& access, const IPciBus* pci, PciAddress function, AmdR300MemoryController& mc)
      : access_(access), pci_(pci), function_(function), mc_(mc) {}

  bool engine_busy() { return (access_.read(reset_reg::kRbbmStatus) & reset_reg::kRbbmGuiActive) != 0; }

  // The form of the chip (15.3). `force` runs it even with the engine idle (a hang the lock-up test saw while bit 31 has dropped).
  [[nodiscard]] ResetResult reset(bool force = false);
  [[nodiscard]] ResetResult legacy_reset(bool force = false);
  [[nodiscard]] ResetResult avivo_reset(bool force = false);

 private:
  [[nodiscard]] bool precheck(bool force, ResetResult* result);
  void stop_cp();
  void save_pci();
  void restore_pci();
  void clear_pci_bus_master();
  void pulse(uint32_t bits);

  AmdR300Access& access_;
  const IPciBus* pci_;
  PciAddress function_;
  AmdR300MemoryController& mc_;
  uint32_t saved_[reset_reg::kPciHeaderDwords] = {};
};

}  // namespace hardware::amd_r300
