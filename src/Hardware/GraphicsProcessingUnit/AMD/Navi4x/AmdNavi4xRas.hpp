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

// Memory error reporting of docs/Hardware/AMD/Navi4x.md section 15.8:
//
// - when RAS is active: MP0 14.0.3 on bare metal only (`ras_supported`);
// - the UMC 8.14 error counters: 2 channels per UMC instance, as many instances as the discovery table lists UMC entries; channel c of
//   instance u at the channel-0 dword address + 0x400 c + 0x40000 u, reached through SMN with the byte address
//   (AmdNavi4xMmio::smn_read32); per-channel init (GeccErrInt = 1, counter = the initial value 0) and the query that adds every
//   channel's counts and then writes the initial value back to every channel;
// - the NBIF 6.3.1 ATHUB fatal-error event: enable clears RAS_ATHUB_ERR_EVENT_INTERRUPT_DISABLE; after every pass over the IH ring the
//   status bit is checked, cleared with RAS_ATHUB_ERR_EVENT_INTERRUPT_CLEAR = 1, and the first event asks for a mode-1 reset (later ones
//   are ignored until the reset is reported done).
//
// The two UMC registers are given by 15.8 itself (offsets and fields), not by a companion table, so they are defined here.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMmio.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_navi4x {

// 15.8 "When RAS is active": MP0 14.0.3 (Navi 48), never on a virtual function.
bool ras_supported(amd_core::IpVersion mp0, bool virtual_function);

namespace umc {
inline constexpr uint32_t kChannelsPerInstance = 2;
inline constexpr uint32_t kChannelStrideWords = 0x400;
inline constexpr uint32_t kInstanceStrideWords = 0x40000;
inline constexpr uint32_t kGeccErrCntSel = 0x328;   // UMCCH0_GeccErrCntSel, segment 0 of the UMC block
inline constexpr uint32_t kGeccErrCnt = 0x329;      // UMCCH0_GeccErrCnt
inline constexpr driver::RegisterField kGeccErrInt{12, 2};          // 1: report through an APIC interrupt
inline constexpr driver::RegisterField kGeccErrCntEn{15, 1};
inline constexpr driver::RegisterField kPoisonCntEn{16, 2};
inline constexpr driver::RegisterField kGeccErrCount{0, 16};        // correctable
inline constexpr driver::RegisterField kGeccUnCorrErrCount{16, 16}; // uncorrectable
inline constexpr uint32_t kCounterMaximum = 0xFFFF, kInterruptThreshold = 0xFFFF;
inline constexpr uint32_t kCounterInitial = kCounterMaximum - kInterruptThreshold;   // 0
inline constexpr uint32_t kMaxInstances = amd_core::kMaxInstances;
}  // namespace umc

enum class UmcStatus : uint8_t {
  kOk,
  kAbsent,        // no UMC entry in the discovery table (or no segment base)
  kTooMany,       // more instances than the driver's per-IP limit
  kOutOfRange,    // the last channel's byte address does not fit the 32-bit SMN index
  kNotSupported,  // RAS is not active on this part (ras_supported)
};
const char* umc_status_name(UmcStatus status);

struct UmcLayout {
  uint32_t channel0_word = 0;   // UMC instance 0, segment 0 base (dwords); registers are added to it
  uint32_t instances = 0;
  uint32_t channels() const { return instances * umc::kChannelsPerInstance; }
  // The dword address of `reg` (kGeccErrCntSel / kGeccErrCnt) of channel `channel` (instance channel / 2, channel channel % 2).
  uint32_t word(uint32_t channel, uint32_t reg) const;
};
// The layout from the discovery table: the UMC entries' count and instance 0's first base. Checked so that every address fits.
[[nodiscard]] UmcStatus umc_layout(const amd_core::DiscoveryTable& table, UmcLayout* out);

struct UmcCounts {
  uint64_t correctable = 0, uncorrectable = 0;
};

class AmdNavi4xUmc {
 public:
  AmdNavi4xUmc(AmdNavi4xMmio& mmio, const UmcLayout& layout) : mmio_(mmio), layout_(layout) {}
  AmdNavi4xUmc(const AmdNavi4xUmc&) = delete;
  AmdNavi4xUmc& operator=(const AmdNavi4xUmc&) = delete;

  const UmcLayout& layout() const { return layout_; }
  // Init, per channel: GeccErrCntSel.GeccErrInt = 1 (read-modify-write), GeccErrCnt = the initial value.
  void init();
  // Query: every channel's counts above the initial value added to the totals, then the initial value written back to every channel.
  // Returns what this query found.
  UmcCounts query();
  UmcCounts totals() const;

 private:
  AmdNavi4xMmio& mmio_;
  UmcLayout layout_;
  mutable kernel::Mutex lock_;
  UmcCounts totals_;
};

// The ATHUB fatal-error event (15.8 last bullet).
class AmdNavi4xAthubFatal {
 public:
  explicit AmdNavi4xAthubFatal(AmdNavi4xMmio& mmio) : mmio_(mmio) {}

  // Clears (enable) or sets (disable) RAS_ATHUB_ERR_EVENT_INTERRUPT_DISABLE.
  void enable(bool on);
  bool enabled() const;
  // After a pass over the IH ring: when the status bit is set, writes the clear bit and records the event. True only for the first event
  // since the last reset_done(): the caller then requests the mode-1 reset.
  [[nodiscard]] bool check();
  bool fatal() const;
  uint64_t events() const;
  // The mode-1 reset happened: later events request a reset again.
  void reset_done();

 private:
  AmdNavi4xMmio& mmio_;
  mutable kernel::Mutex lock_;
  bool enabled_ = false, fatal_ = false;
  uint64_t events_ = 0;
};

}  // namespace hardware::amd_navi4x
