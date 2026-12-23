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

// The CP's indexed debug ports (docs/Hardware/Qualcomm/AdrenoGmu.md section 6.5): write 0 to the ADDR register, then every read of DATA gives
// the next word. SQE_STAT, UCODE_DBG, the BV and LPAC copies on A7xx, the ROQ and the memory pool (with the CHICKEN_DBG / MEM_POOL_SIZE rules
// around a pool dump), and the A8xx per-pipe ports reached through the CP aperture.
//
// GX must be powered (the caller holds the OOB GPU request, section 6.2) and nothing else may use the ports or the aperture meanwhile: the crash
// and snapshot paths of the GMU instance serialize these.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_gmu {

enum class CpDebugPort : uint8_t { SqeStat, UcodeDbg, BvSqeStat, BvUcodeDbg, LpacSqeStat, LpacUcodeDbg, Roq, MemPool, BvMemPool };

// Registers the document names by role but whose offsets come from Mesa's register database (a6xx.xml; recorded in the status file):
// CP_ROQ_THRESHOLDS_2 on A6xx, the A7xx BV memory-pool port and CP_BV_CHICKEN_DBG. A8xx per-pipe ports at the offsets of section 6.5.
inline constexpr uint32_t kCpRoqThresholds2A6xx = 0x8c2;
inline constexpr uint32_t kCpBvMemPoolDbgAddr = 0xa96, kCpBvChickenDbg = 0xada;
inline constexpr uint32_t kCpSqeStatAddrPipe = 0x8f0, kCpRoqDbgAddrPipe = 0x8f4, kCpMemPoolDbgAddrPipe = 0x8f6, kCpSqeUcodeDbgAddrPipe = 0x8f8;
inline constexpr uint32_t kCpChickenDbgPipe = 0x8b2;
// UCODE_DBG offset of the hidden control register CP_ROQ_THRESHOLDS_2 on A7xx (bits 31:20 = ROQ size in 4-dword units).
inline constexpr uint32_t kUcodeDbgRoqThresholds = 0x70d3;
// Word 0x2000 of a pool dump holds the pool size.
inline constexpr uint32_t kMemPoolSizeWord = 0x2000;
inline constexpr uint32_t kChickenDbgPoolDump = 1u << 2;

// The hardware pipe ids of the CP aperture (Mesa `adreno_pipe`): BR 1, BV 2, LPAC 3, AQE0 4, AQE1 5, DDE_BR 6, DDE_BV 7.
enum class CpPipe : uint8_t { Br = 1, Bv = 2, Lpac = 3, Aqe0 = 4, Aqe1 = 5, DdeBr = 6, DdeBv = 7 };
// CP_APERTURE_CNTL_HOST for a pipe: A7xx PIPE at 13:12, A8xx PIPEID at 15:12 (with SLICEID 18:16 and USESLICEID bit 23 when `slice` >= 0).
uint32_t aperture_value(Generation generation, CpPipe pipe, int32_t slice = -1);

// The number of words the port holds on the chip; 0 when the chip has no such port. The ROQ size is read from the hardware (A6xx
// CP_ROQ_THRESHOLDS_2 >> 14; A7xx 4 * (UCODE_DBG word 0x70d3 >> 20)), so this may touch registers.
uint32_t cp_debug_port_words(AdrenoGmuRegisterMap& map, const ChipInfo& chip, CpDebugPort port);

enum class CpDebugStatus : uint8_t { Ok, NoSuchPort, TooSmall };
// Reads the whole port into `out` (which must hold cp_debug_port_words()); `words` gets the count. A6xx/A7xx only (A8xx: read_pipe_port).
// A memory-pool dump applies the rules of section 6.5 (CHICKEN_DBG bit 2 on the A650 family and A7xx, BV too for the BV pool; MEM_POOL_SIZE saved,
// zeroed and restored on other A6xx, with the saved size put in word 0x2000).
[[nodiscard]] CpDebugStatus read_cp_debug_port(AdrenoGmuRegisterMap& map, const ChipInfo& chip, CpDebugPort port, ArrayView<uint32_t> out,
                                               uint32_t* words);

// A8xx: selects `pipe` through CP_APERTURE_CNTL_HOST, fills `out` from the per-pipe port (`port`: SqeStat, UcodeDbg, Roq or MemPool; the memory pool
// with CP_CHICKEN_DBG_PIPE bit 2 set around it), and clears the aperture. The word counts of the A8xx ports are not in the document: the caller
// gives them through `out`.
[[nodiscard]] CpDebugStatus read_pipe_port(AdrenoGmuRegisterMap& map, const ChipInfo& chip, CpDebugPort port, CpPipe pipe, ArrayView<uint32_t> out);

}  // namespace hardware::adreno_gmu
