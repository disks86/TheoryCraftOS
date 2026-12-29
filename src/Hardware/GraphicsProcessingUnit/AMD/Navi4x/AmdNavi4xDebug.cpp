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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xDebug.hpp"

namespace hardware::amd_navi4x {

uint32_t sq_ind_index(uint32_t wave, uint32_t workitem, uint32_t index, bool auto_increment) {
  return reg::kSqIndIndex_WaveId.place(wave) | reg::kSqIndIndex_WorkitemId.place(workitem) | reg::kSqIndIndex_Index.place(index) |
         reg::kSqIndIndex_AutoIncr.place(auto_increment ? 1 : 0);
}

WaveReadStatus read_wave_registers(GfxIndex& index, const WaveAddress& wave, uint32_t first, ArrayView<uint32_t> out) {
  const bool address_ok = (wave.se < kDebugShaderEngines) & (wave.sa < kDebugArraysPerEngine) & (wave.wave < kWaveIds) &
                          (wave.workitem < kWorkitemIds);
  if (!address_ok) [[unlikely]] return WaveReadStatus::kBadAddress;
  if (first >= kIndirectRegisters || out.size() > kIndirectRegisters - first) [[unlikely]] return WaveReadStatus::kBadRange;
  if (out.size() == 0) return WaveReadStatus::kOk;
  AmdNavi4xMmio& mmio = index.mmio();
  GfxIndex::Selection selection(index, wave.se, wave.sa, GfxIndex::kBroadcast);
  mmio.write(reg::kSqIndIndex, sq_ind_index(wave.wave, wave.workitem, first, out.size() > 1));
  for (uint32_t& word : out) word = mmio.read(reg::kSqIndData);
  return WaveReadStatus::kOk;
}

bool user_readable(const AmdNavi4xMmio& mmio, uint32_t dword_offset) {
  bool found = false;
  for (const reg::Reg r : kUserReadable) found |= mmio.word(r) == dword_offset;
  return found & (dword_offset != kNoWord);
}

bool AmdNavi4xUserRegisters::read(uint32_t se, uint32_t sh, uint32_t dword_offset, uint32_t* value) {
  if (!user_readable(mmio_, dword_offset)) [[unlikely]] return false;
  const bool se_all = se == amd_core::kReadMmrBroadcast, sh_all = sh == amd_core::kReadMmrBroadcast;
  if ((!se_all && se >= kDebugShaderEngines) || (!sh_all && sh >= kDebugArraysPerEngine)) [[unlikely]] return false;
  if (se_all && sh_all) {
    *value = mmio_.read_word(dword_offset);
    return true;
  }
  GfxIndex::Selection selection(index_, se_all ? GfxIndex::kBroadcast : se, sh_all ? GfxIndex::kBroadcast : sh, GfxIndex::kBroadcast);
  *value = mmio_.read_word(dword_offset);
  return true;
}

}  // namespace hardware::amd_navi4x
