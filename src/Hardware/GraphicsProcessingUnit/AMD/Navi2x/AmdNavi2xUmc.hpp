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

// UMC 8.7 memory ECC of Navi 21 (docs/Hardware/AMD/Navi2x.md 9.7): 8 instances x 2 channels, every register beyond the register BAR and
// so reached through the SMN pair PCIE_INDEX2 / PCIE_DATA2 (byte address = dword index x 4; the 64-bit MCA registers as two dwords, low
// first). The register path: counter init, correctable and uncorrectable counts, the address of the page to retire, the status clear
// and the counter reset. The SMU path decodes the same per-channel data from the SMU's ECC information table with its simpler rules
// (fetching that table is the SMU table-transfer protocol of FirmwarePspSmu.md, not done here: see the status file).
//
// Used only when the discovery table reports UMC 8.7.0. Not synchronized: one ECC query at a time (the caller's interrupt thread).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi2x {

namespace umc87 {
inline constexpr uint32_t kInstances = 8, kChannelsPerInstance = 2, kChannels = kInstances * kChannelsPerInstance;
inline constexpr uint32_t kSegmentBase = 0x14000;      // UMC segment 0 (dwords)
inline constexpr uint32_t kInstanceStride = 0x40000;
inline constexpr uint32_t kChannelStride = 0x400;
inline constexpr uint32_t kGeccErrCntSel = 0x0328;
inline constexpr uint32_t kGeccErrCnt = 0x0329;
inline constexpr uint32_t kMcumcStatusT0 = 0x03C2;     // 64-bit
inline constexpr uint32_t kMcumcAddrT0 = 0x03C4;       // 64-bit
// GeccErrCntSel
inline constexpr uint32_t kCsSelMask = 0xFu;           // GeccErrCntCsSel [3:0]
inline constexpr uint32_t kErrIntShift = 12, kErrIntMask = 3u << 12;   // GeccErrInt [13:12]
inline constexpr uint32_t kErrIntApic = 1;
// GeccErrCnt
inline constexpr uint32_t kCountMask = 0xFFFFu;        // GeccErrCnt [15:0]
inline constexpr uint32_t kCountInit = 0;              // 0xFFFF - 0xFFFF: the threshold is the full 16-bit range
// MCUMC_STATUST0
inline constexpr uint64_t kErrorCodeExtShift = 16, kErrorCodeExtMask = 0x3Full << 16;
inline constexpr uint64_t kDeferred = 1ull << 44, kUecc = 1ull << 45, kCecc = 1ull << 46, kSyndV = 1ull << 53, kTcc = 1ull << 55;
inline constexpr uint64_t kPcc = 1ull << 57, kAddrV = 1ull << 58, kMiscV = 1ull << 59, kEn = 1ull << 60, kUc = 1ull << 61;
inline constexpr uint64_t kOverflow = 1ull << 62, kVal = 1ull << 63;
inline constexpr uint64_t kSramErrorCodeExt = 6;
// MCUMC_ADDRT0
inline constexpr uint64_t kErrorAddrMask = (1ull << 56) - 1;   // ErrorAddr [55:0]
inline constexpr uint32_t kLsbShift = 56;                       // LSB [61:56]

// The dword index of a channel register.
constexpr uint32_t register_index(uint32_t instance, uint32_t channel, uint32_t offset) {
  return kSegmentBase + offset + instance * kInstanceStride + channel * kChannelStride;
}
// The channel index of (instance, channel) used in the system address (9.7).
uint32_t channel_index(uint32_t instance, uint32_t channel);
// 9.7 step 4: the system address of the 4 KiB page to retire from a channel address.
constexpr uint64_t system_address(uint64_t channel_address, uint32_t channel_idx) {
  return ((channel_address & ~uint64_t{0xFF}) << 4) | (uint64_t{channel_idx} << 8) | (channel_address & 0xFF);
}
// Step 2's extra correctable error, step 3's uncorrectable one (register path).
constexpr bool status_correctable_sram(uint64_t status) {
  return ((status & kErrorCodeExtMask) >> kErrorCodeExtShift) == kSramErrorCodeExt && (status & kVal) && (status & kCecc);
}
constexpr bool status_uncorrectable(uint64_t status) {
  return (status & kVal) != 0 && (status & (kDeferred | kUecc | kPcc | kUc | kTcc)) != 0;
}
}  // namespace umc87

enum class UmcStatus : uint8_t { kOk, kAccessFailed, kDeviceLost };

// The result of one query.
struct UmcEccReport {
  uint32_t correctable = 0;
  uint32_t uncorrectable = 0;
  uint32_t page_count = 0;
  uint64_t pages[umc87::kChannels] = {};   // system addresses of pages to retire (one per channel at most)
};

// One channel of the SMU's ECC information table (the copies of the two counters' registers and the two MCA registers), in the order
// instance 0 channel 0, instance 0 channel 1, instance 1 channel 0, ...
struct UmcSmuChannel {
  uint64_t mca_status = 0;
  uint64_t mca_address = 0;
};

class AmdNavi2xUmc {
 public:
  explicit AmdNavi2xUmc(amd_core::AmdCoreMmio& mmio) : mmio_(mmio) {}

  // Step 1 on every channel.
  [[nodiscard]] UmcStatus init();
  // Steps 2 to 5 on every channel; adds to `report`.
  [[nodiscard]] UmcStatus query(UmcEccReport* report);
  // The SMU path: the same counts from the SMU table's per-channel copies (no counter registers, no status clear).
  static void decode_smu_table(ArrayView<const UmcSmuChannel> channels, UmcEccReport* report);

 private:
  [[nodiscard]] bool read32(uint32_t index, uint32_t* value) { return mmio_.pcie_read(uint64_t{index} * 4, value); }
  [[nodiscard]] bool write32(uint32_t index, uint32_t value) { return mmio_.pcie_write(uint64_t{index} * 4, value); }
  [[nodiscard]] UmcStatus select_and_clear(uint32_t instance, uint32_t channel, bool set_interrupt);

  amd_core::AmdCoreMmio& mmio_;
};

}  // namespace hardware::amd_navi2x
