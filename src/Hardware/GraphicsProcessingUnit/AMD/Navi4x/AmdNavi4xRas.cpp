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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xRas.hpp"

namespace hardware::amd_navi4x {

bool ras_supported(amd_core::IpVersion mp0, bool virtual_function) {
  return !virtual_function && mp0.major == 14 && mp0.minor == 0 && mp0.revision == 3;
}

const char* umc_status_name(UmcStatus status) {
  switch (status) {
    case UmcStatus::kOk: return "ok";
    case UmcStatus::kAbsent: return "no UMC in the discovery table";
    case UmcStatus::kTooMany: return "too many UMC instances";
    case UmcStatus::kOutOfRange: return "UMC address beyond the SMN index";
    case UmcStatus::kNotSupported: return "RAS not active on this part";
  }
  return "?";
}

uint32_t UmcLayout::word(uint32_t channel, uint32_t reg) const {
  const uint32_t instance = channel / umc::kChannelsPerInstance, in_instance = channel % umc::kChannelsPerInstance;
  return channel0_word + reg + umc::kChannelStrideWords * in_instance + umc::kInstanceStrideWords * instance;
}

UmcStatus umc_layout(const amd_core::DiscoveryTable& table, UmcLayout* out) {
  *out = UmcLayout();
  const amd_core::IpEntry* entry = table.find(amd_core::Ip::kUmc, 0);
  if (entry == nullptr || entry->base_count == 0) [[unlikely]] return UmcStatus::kAbsent;
  const uint32_t instances = table.instance_count(amd_core::hwid::kUmc);
  if (instances == 0) [[unlikely]] return UmcStatus::kAbsent;
  if (instances > umc::kMaxInstances) [[unlikely]] return UmcStatus::kTooMany;
  // The highest dword touched is the last channel's GeccErrCnt; its byte address (x 4) must fit the 32-bit SMN index.
  const uint64_t last = uint64_t{entry->base[0]} + umc::kGeccErrCnt + umc::kChannelStrideWords * (umc::kChannelsPerInstance - 1) +
                        uint64_t{umc::kInstanceStrideWords} * (instances - 1);
  if (last > 0x3FFFFFFFull) [[unlikely]] return UmcStatus::kOutOfRange;
  out->channel0_word = entry->base[0];
  out->instances = instances;
  return UmcStatus::kOk;
}

void AmdNavi4xUmc::init() {
  kernel::ScopedMutex guard(lock_);
  const uint32_t channels = layout_.channels();
  for (uint32_t c = 0; c < channels; ++c) {
    const uint32_t select = layout_.word(c, umc::kGeccErrCntSel) * 4;
    const uint32_t value = mmio_.smn_read32(select);
    mmio_.smn_write32(select, (value & ~umc::kGeccErrInt.mask()) | umc::kGeccErrInt.place(1));
    mmio_.smn_write32(layout_.word(c, umc::kGeccErrCnt) * 4, umc::kCounterInitial);
  }
}

UmcCounts AmdNavi4xUmc::query() {
  kernel::ScopedMutex guard(lock_);
  UmcCounts found;
  const uint32_t channels = layout_.channels();
  for (uint32_t c = 0; c < channels; ++c) {
    const uint32_t count = mmio_.smn_read32(layout_.word(c, umc::kGeccErrCnt) * 4);
    const uint32_t correctable = umc::kGeccErrCount.take(count), uncorrectable = umc::kGeccUnCorrErrCount.take(count);
    // The counters start at the initial value; one below it (a counter another agent reset) adds nothing.
    found.correctable += correctable > umc::kCounterInitial ? correctable - umc::kCounterInitial : 0;
    found.uncorrectable += uncorrectable > umc::kCounterInitial ? uncorrectable - umc::kCounterInitial : 0;
  }
  for (uint32_t c = 0; c < channels; ++c) mmio_.smn_write32(layout_.word(c, umc::kGeccErrCnt) * 4, umc::kCounterInitial);
  totals_.correctable += found.correctable;
  totals_.uncorrectable += found.uncorrectable;
  return found;
}

UmcCounts AmdNavi4xUmc::totals() const {
  kernel::ScopedMutex guard(lock_);
  return totals_;
}

void AmdNavi4xAthubFatal::enable(bool on) {
  kernel::ScopedMutex guard(lock_);
  (void)mmio_.write_field(reg::kBifBx0BifDoorbellIntCntl, reg::kBifBx0BifDoorbellIntCntl_RasAthubErrEventInterruptDisable, on ? 0u : 1u);
  enabled_ = on;
}

bool AmdNavi4xAthubFatal::enabled() const {
  kernel::ScopedMutex guard(lock_);
  return enabled_;
}

bool AmdNavi4xAthubFatal::check() {
  kernel::ScopedMutex guard(lock_);
  if (!enabled_) return false;
  const uint32_t value = mmio_.read(reg::kBifBx0BifDoorbellIntCntl);
  if (reg::kBifBx0BifDoorbellIntCntl_RasAthubErrEventInterruptStatus.take(value) == 0) return false;
  (void)mmio_.write_field(reg::kBifBx0BifDoorbellIntCntl, reg::kBifBx0BifDoorbellIntCntl_RasAthubErrEventInterruptClear, 1);
  ++events_;
  if (fatal_) return false;   // a reset is already requested
  fatal_ = true;
  return true;
}

bool AmdNavi4xAthubFatal::fatal() const {
  kernel::ScopedMutex guard(lock_);
  return fatal_;
}

uint64_t AmdNavi4xAthubFatal::events() const {
  kernel::ScopedMutex guard(lock_);
  return events_;
}

void AmdNavi4xAthubFatal::reset_done() {
  kernel::ScopedMutex guard(lock_);
  fatal_ = false;
}

}  // namespace hardware::amd_navi4x
