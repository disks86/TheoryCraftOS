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

// Register reads for debuggers and user space (docs/Hardware/AMD/Navi4x.md 6.4 and 15.6):
//
// - 6.4: the indirect wave registers through SQ_IND_INDEX / SQ_IND_DATA. The index pair is reached only while GRBM_GFX_INDEX selects
//   the shader engine and array that hold the wave, so every read runs inside a GfxIndex selection, whose lock also serialises the
//   pair itself.
// - 15.6: the registers an unprivileged process may read (the INFO READ_MMR_REG query of AmdgpuCore.md 17.1), as an
//   amd_core::IReadMmrSource over the device's registers.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMmio.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi4x {

// --- 6.4 --------------------------------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kDebugShaderEngines = 4;   // section 17: 4 shader engines, 2 arrays per engine
inline constexpr uint32_t kDebugArraysPerEngine = 2;
inline constexpr uint32_t kWaveIds = 32;           // SQ_IND_INDEX.WAVE_ID [4:0]
inline constexpr uint32_t kWorkitemIds = 64;       // SQ_IND_INDEX.WORKITEM_ID [10:5]
inline constexpr uint32_t kIndirectRegisters = 0x10000;   // SQ_IND_INDEX.INDEX [31:16]

struct WaveAddress {
  uint32_t se = 0, sa = 0;    // the shader engine and array that hold the wave
  uint32_t wave = 0;          // WAVE_ID
  uint32_t workitem = 0;      // WORKITEM_ID (0 for the wave's scalar state)
};
enum class WaveReadStatus : uint8_t { kOk, kBadAddress, kBadRange };

// The SQ_IND_INDEX value: WAVE_ID, WORKITEM_ID, INDEX and AUTO_INCR.
uint32_t sq_ind_index(uint32_t wave, uint32_t workitem, uint32_t index, bool auto_increment);
// `out.size()` consecutive indirect registers from `first`: one SQ_IND_INDEX write with AUTO_INCR = 1 (none with a single register),
// then that many SQ_IND_DATA reads, all under one GRBM_GFX_INDEX selection of (se, sa, every instance). Nothing is written for a bad
// address (kBadAddress) or a range that runs past the last index (kBadRange).
[[nodiscard]] WaveReadStatus read_wave_registers(GfxIndex& index, const WaveAddress& wave, uint32_t first, ArrayView<uint32_t> out);

// --- 15.6 -------------------------------------------------------------------------------------------------------------------------------
// The registers of 15.6, in the order the document lists them.
inline constexpr reg::Reg kUserReadable[] = {
    reg::kGrbmStatus,      reg::kGrbmStatus2,      reg::kGrbmStatusSe0,    reg::kGrbmStatusSe1,   reg::kGrbmStatusSe2,
    reg::kGrbmStatusSe3,   reg::kSdma0StatusReg,   reg::kSdma1StatusReg,   reg::kCpStat,          reg::kCpStalledStat1,
    reg::kCpStalledStat2,  reg::kCpStalledStat3,   reg::kCpCpfBusyStat,    reg::kCpCpfStalledStat1, reg::kCpCpfStatus,
    reg::kCpCpcBusyStat,   reg::kCpCpcStalledStat1, reg::kCpCpcStatus,     reg::kGbAddrConfig,
};
inline constexpr uint32_t kUserReadableCount = sizeof(kUserReadable) / sizeof(kUserReadable[0]);
static_assert(kUserReadableCount == 19, "15.6 lists 19 registers");

// Whether the absolute dword address `dword_offset` is one of the registers of 15.6 (with this device's segment bases).
bool user_readable(const AmdNavi4xMmio& mmio, uint32_t dword_offset);

// The READ_MMR_REG source: an allowed register read, under a GRBM_GFX_INDEX selection when a shader engine or an array is named
// (amd_core::kReadMmrBroadcast at both levels reads without one). False for an offset that is not allowed or an engine / array out of
// range (nothing is touched then).
class AmdNavi4xUserRegisters final : public amd_core::IReadMmrSource {
 public:
  AmdNavi4xUserRegisters(AmdNavi4xMmio& mmio, GfxIndex& index) : mmio_(mmio), index_(index) {}
  [[nodiscard]] bool read(uint32_t se, uint32_t sh, uint32_t dword_offset, uint32_t* value) override;

 private:
  AmdNavi4xMmio& mmio_;
  GfxIndex& index_;
};

}  // namespace hardware::amd_navi4x
