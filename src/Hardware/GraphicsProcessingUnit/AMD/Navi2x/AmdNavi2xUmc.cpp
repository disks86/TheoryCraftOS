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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xUmc.hpp"

namespace hardware::amd_navi2x {
namespace {

using namespace umc87;

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
// 9.7: instance 0: 2, 11; 1: 4, 13; 2: 1, 8; 3: 7, 14; 4: 10, 3; 5: 12, 5; 6: 9, 0; 7: 15, 6.
constexpr uint8_t kChannelIndex[kInstances][kChannelsPerInstance] = {{2, 11}, {4, 13}, {1, 8}, {7, 14},
                                                                     {10, 3}, {12, 5}, {9, 0}, {15, 6}};

}  // namespace

uint32_t umc87::channel_index(uint32_t instance, uint32_t channel) {
  if (instance >= kInstances || channel >= kChannelsPerInstance) [[unlikely]] return 0;
  return kChannelIndex[instance][channel];
}

UmcStatus AmdNavi2xUmc::select_and_clear(uint32_t instance, uint32_t channel, bool set_interrupt) {
  const uint32_t sel = register_index(instance, channel, kGeccErrCntSel);
  const uint32_t cnt = register_index(instance, channel, kGeccErrCnt);
  uint32_t value = 0;
  if (!read32(sel, &value)) [[unlikely]] return UmcStatus::kAccessFailed;
  if (value == kAllOnes) [[unlikely]] return UmcStatus::kDeviceLost;
  if (set_interrupt) value = (value & ~kErrIntMask) | (kErrIntApic << kErrIntShift);
  for (uint32_t cs = 0; cs < 2; ++cs) {
    value = (value & ~kCsSelMask) | cs;
    if (!write32(sel, value) || !write32(cnt, kCountInit)) [[unlikely]] return UmcStatus::kAccessFailed;
  }
  return UmcStatus::kOk;
}

UmcStatus AmdNavi2xUmc::init() {
  for (uint32_t u = 0; u < kInstances; ++u) {
    for (uint32_t c = 0; c < kChannelsPerInstance; ++c) {
      const UmcStatus status = select_and_clear(u, c, true);
      if (status != UmcStatus::kOk) [[unlikely]] return status;
    }
  }
  return UmcStatus::kOk;
}

UmcStatus AmdNavi2xUmc::query(UmcEccReport* report) {
  for (uint32_t u = 0; u < kInstances; ++u) {
    for (uint32_t c = 0; c < kChannelsPerInstance; ++c) {
      const uint32_t sel = register_index(u, c, kGeccErrCntSel);
      const uint32_t cnt = register_index(u, c, kGeccErrCnt);
      // 2. Correctable errors per chip select, then the SRAM error of the status.
      uint32_t sel_value = 0;
      if (!read32(sel, &sel_value)) [[unlikely]] return UmcStatus::kAccessFailed;
      if (sel_value == kAllOnes) [[unlikely]] return UmcStatus::kDeviceLost;
      for (uint32_t cs = 0; cs < 2; ++cs) {
        uint32_t count = 0;
        if (!write32(sel, (sel_value & ~kCsSelMask) | cs) || !read32(cnt, &count)) [[unlikely]] return UmcStatus::kAccessFailed;
        report->correctable += (count & kCountMask) - kCountInit;
      }
      uint64_t status = 0;
      const uint64_t status_address = uint64_t{register_index(u, c, kMcumcStatusT0)} * 4;
      if (!mmio_.pcie_read64(status_address, &status)) [[unlikely]] return UmcStatus::kAccessFailed;
      report->correctable += status_correctable_sram(status);
      // 3. Uncorrectable errors.
      report->uncorrectable += status_uncorrectable(status);
      // 4. The page to retire, then the status cleared (also when it is not reported).
      if (status != 0 && (status & kVal) && (status & kUecc)) {
        uint64_t address = 0;
        if (!mmio_.pcie_read64(uint64_t{register_index(u, c, kMcumcAddrT0)} * 4, &address)) [[unlikely]] return UmcStatus::kAccessFailed;
        const uint32_t lsb = static_cast<uint32_t>((address >> kLsbShift) & 0x3F);
        uint64_t channel_address = address & kErrorAddrMask;
        channel_address &= ~((uint64_t{1} << lsb) - 1);   // lsb <= 63
        if (report->page_count < umc87::kChannels) {
          report->pages[report->page_count++] = system_address(channel_address, channel_index(u, c));
        }
      }
      if (status != 0 && !mmio_.pcie_write64(status_address, 0)) [[unlikely]] return UmcStatus::kAccessFailed;
      // 5. Reset the counters (GeccErrInt unchanged).
      const UmcStatus reset = select_and_clear(u, c, false);
      if (reset != UmcStatus::kOk) [[unlikely]] return reset;
    }
  }
  return UmcStatus::kOk;
}

void AmdNavi2xUmc::decode_smu_table(ArrayView<const UmcSmuChannel> channels, UmcEccReport* report) {
  uint32_t n = 0;
  for (const UmcSmuChannel& ch : channels) {
    if (n >= kChannels) break;
    const uint32_t instance = n / kChannelsPerInstance, channel = n % kChannelsPerInstance;
    ++n;
    const uint64_t status = ch.mca_status;
    report->correctable += (status & kVal) != 0 && (status & kCecc) != 0;
    report->uncorrectable += status_uncorrectable(status);
    if (status != 0 && (status & kVal) && (status & kUecc) && report->page_count < kChannels) {
      // The SMU path does not clear the LSB low bits.
      report->pages[report->page_count++] = system_address(ch.mca_address & kErrorAddrMask, channel_index(instance, channel));
    }
  }
}

}  // namespace hardware::amd_navi2x
