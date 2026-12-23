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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9ReadMmr.hpp"

namespace hardware::amd_gfx9 {

AmdGfx9ReadMmr::AmdGfx9ReadMmr(AmdGfx9Gc& gc) : gc_(gc) {
  using namespace reg::gc;
  constexpr reg::Reg kLive[] = {kGrbmStatus,        kGrbmStatus2,      kGrbmStatusSe0, kGrbmStatusSe1,     kGrbmStatusSe2,
                                kGrbmStatusSe3,     kCpStat,           kCpStalledStat1, kCpStalledStat2,   kCpStalledStat3,
                                kCpCpfBusyStat,     kCpCpfStalledStat1, kCpCpfStatus,  kCpCpcBusyStat,     kCpCpcStalledStat1,
                                kCpCpcStatus};
  for (const reg::Reg& r : kLive) {
    uint32_t word = 0;
    if (gc_.gc_word(r, &word)) entries_[count_++] = {word, Kind::kLive};
  }
  // SDMA0_STATUS_REG and SDMA1_STATUS_REG: the SDMA0-indexed register at each engine's base (engines that exist).
  const Bases& b = gc_.bases();
  for (uint32_t engine = 0; engine < 2; ++engine) {
    if (b.sdma[engine] != 0 && engine < chip_info(gc_.chip()).ip.sdma_count) {
      entries_[count_++] = {b.sdma[engine] + reg::sdma::kSdma0StatusReg.offset, Kind::kLive};
    }
  }
  uint32_t word = 0;
  if (gc_.gc_word(kGbAddrConfig, &word)) entries_[count_++] = {word, Kind::kGbAddrConfig};
  if (gc_.gc_word(kDbDebug2, &word)) entries_[count_++] = {word, Kind::kDbDebug2};
  refresh_cache();
}

void AmdGfx9ReadMmr::refresh_cache() {
  gb_addr_config_ = gc_.read_gb_addr_config();
  db_debug2_ = gc_.read(reg::gc::kDbDebug2);
}

const AmdGfx9ReadMmr::Entry* AmdGfx9ReadMmr::find(uint32_t dword_offset) const {
  for (uint32_t i = 0; i < count_; ++i) {
    if (entries_[i].word == dword_offset) return &entries_[i];
  }
  return nullptr;
}

bool AmdGfx9ReadMmr::allowed(uint32_t dword_offset) const { return find(dword_offset) != nullptr; }

bool AmdGfx9ReadMmr::read(uint32_t se, uint32_t sh, uint32_t dword_offset, uint32_t* value) {
  const Entry* entry = find(dword_offset);
  if (!entry) [[unlikely]] return false;
  switch (entry->kind) {
    case Kind::kGbAddrConfig: *value = gb_addr_config_; return true;
    case Kind::kDbDebug2: *value = db_debug2_; return true;
    case Kind::kLive: break;
  }
  if (se == amd_core::kReadMmrBroadcast && sh == amd_core::kReadMmrBroadcast) {
    *value = gc_.mmio().read(dword_offset);
    return true;
  }
  // One SE and/or SH: select it (instance broadcast) for this read; the selection goes back to broadcast afterwards (6.1).
  AmdGfx9Gc::IndexSelection selection(gc_, se == amd_core::kReadMmrBroadcast ? kBroadcast : se,
                                      sh == amd_core::kReadMmrBroadcast ? kBroadcast : sh, kBroadcast);
  *value = gc_.mmio().read(dword_offset);
  return true;
}

}  // namespace hardware::amd_gfx9
