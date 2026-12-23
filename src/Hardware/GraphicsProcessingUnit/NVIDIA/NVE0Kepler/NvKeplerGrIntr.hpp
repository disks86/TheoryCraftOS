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

// The PGRAPH interrupt of the Kepler chips (docs/Hardware/Nvidia/NVE0Kepler.md 14.4, 10.9): the trapped method, NOTIFY,
// ILLEGAL_MTHD with the software method 0x1528 (SET_SHADER_EXCEPTIONS), ILLEGAL_CLASS, DATA_ERROR with the NV50 code names, the FECS
// interrupt for either context firmware, and the sub-unit traps (front end, GPCs with their TPCs and SMs, ROPs). The handler only reads,
// acknowledges and reports: none of these paths resets PGRAPH or a channel (14.4); recovery belongs to the FIFO paths of 15.7.
//
// It touches only registers and its output record, never allocates or sleeps, so it may run in the fast interrupt routine.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGrTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerStatus.hpp"

namespace hardware::nv_kepler {

// 0x400100 bits.
inline constexpr uint32_t kGrIntrNotify = 0x00000001, kGrIntrIllegalMthd = 0x00000010, kGrIntrIllegalClass = 0x00000020,
                          kGrIntrFecs = 0x00080000, kGrIntrDataError = 0x00100000, kGrIntrTrap = 0x00200000;
// 0x400108 bits.
inline constexpr uint32_t kGrTrapDispatch = 0x1, kGrTrapM2mf = 0x2, kGrTrapCcache = 0x8, kGrTrapShader = 0x10, kGrTrapUnk6 = 0x40,
                          kGrTrapMacro = 0x80, kGrTrapSked = 0x100, kGrTrapGpc = 0x01000000, kGrTrapRop = 0x02000000;

enum class NvKeplerGrEventKind : uint8_t {
  IllegalMethod,   // not taken by a software method
  IllegalClass,
  DataError,       // detail[0] = code
  Fecs,            // status = 0x409c18; detail: mailbox code (nouveau bit 0), class and method for code 3 (data: fecs_method_data)
  FrontEndTrap,    // unit = the 0x400108 bit number; status = the unit's status register; MACRO: detail = PC, opcode
  GpcTrap,         // gpc; unit = the 0x2c90 bit (0 ROP, 1-3); status; GPC ROP: detail = 0x434, 0x438, 0x43c
  TpcTrap,         // gpc, tpc; unit = the 0x508 bit (0 TEX, 2, 3, 4); status
  SmTrap,          // gpc, tpc; status = warp error (0x648 bits 15:0); detail[0] = global error (0x650)
  RopTrap,         // unit = ROP; status = ZROP (0x070); detail[0] = CROP (0x144)
  Unknown,         // status = the bits no handler knows (unit: 0 INTR, 1 TRAP, 2 GPC status of `gpc`)
};

struct NvKeplerGrEvent {
  NvKeplerGrEventKind kind = NvKeplerGrEventKind::Unknown;
  uint8_t gpc = 0, tpc = 0, unit = 0;
  uint32_t status = 0;
  uint32_t detail[3] = {};
};

inline constexpr uint32_t kNvKeplerMaxGrEvents = 48;

struct NvKeplerGrIntr {
  uint32_t status = 0;                 // 0x400100 as read; 0 = not PGRAPH's
  uint32_t subchannel = 0, method = 0; // 0x400704: bits 18:16, bits 13:2 (as a byte address)
  uint32_t data = 0;                   // 0x400708
  uint32_t class_id = 0;               // 0x404200 + subchannel * 4 (0 for subchannels 4-7)
  uint32_t instance = 0;               // 0x409b00 bits 27:0 (instance block >> 12)
  bool software_method = false;        // the ILLEGAL_MTHD was SET_SHADER_EXCEPTIONS and was carried out
  bool fecs_watchdog = false;
  uint32_t fecs_method_data = 0;       // 0x409810 for nouveau's code 3 (bad firmware method)          // nouveau firmware bit 19: the caller dumps the falcon state
  NvKeplerGrEvent events[kNvKeplerMaxGrEvents];
  uint32_t count = 0;
  bool truncated = false;
};

// 14.4 in full. `nvidia_firmware` selects the FECS interrupt layout. DeviceLost for an all-ones 0x400100 (nothing written).
[[nodiscard]] NvKeplerStatus nvk_gr_intr(driver::IRegisterSpace& bar0, const NvKeplerGrTopology& topology, bool nvidia_firmware,
                                         NvKeplerGrIntr* out);

// 10.9: SET_SHADER_EXCEPTIONS (method 0x1528 of a class whose low byte is 0x97 or 0xc0): true when (class, method) is it, and then
// 0x419e44 and 0x419e4c are written (0xffffffff for data != 0, else 0).
bool nvk_gr_software_method(driver::IRegisterSpace& bar0, uint32_t class_id, uint32_t method, uint32_t data);

// Names of 14.4 and of the NV50 DATA_ERROR table; null when the code or bit has none.
const char* nvk_gr_data_error_name(uint32_t code);
const char* nvk_sm_warp_error_name(uint32_t code);
const char* nvk_sm_global_error_name(uint32_t bit);
const char* nvk_gr_trap_name(uint32_t bit);

}  // namespace hardware::nv_kepler
