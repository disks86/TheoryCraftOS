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

// PGRAPH interrupts of Maxwell and Pascal (docs/Hardware/Nvidia/MaxwellPascal.md 14.2, the SET_SHADER_EXCEPTIONS software method of 11.6,
// and the trap and FECS decoding of NVE0Kepler.md 14.4 that 14.2 refers to): the context, trapped method, data, data-error code and
// subchannel class read on entry; NOTIFY, ILLEGAL_MTHD (SET_SHADER_EXCEPTIONS handled here, other methods offered to the device's
// software objects), ILLEGAL_CLASS, FECS (0x409c18, acknowledged through 0x409c20, with the error codes of nouveau's firmware), DATA_ERROR
// and TRAP with every unit of the trap table, each GPC's units and TPCs and the SM warp / global errors, each cleared as the table says;
// finally 0x400500 = 0x00010001.
//
// Runs in the interrupt routine: no allocation, no sleeping. The trap read-out is bounded by the topology (at most 8 GPCs of 8 TPCs).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"

namespace hardware::nv_maxwell {

inline constexpr uint32_t kGrIntrNotify = 1u << 0, kGrIntrIllegalMethod = 1u << 4, kGrIntrIllegalClass = 1u << 5;
inline constexpr uint32_t kGrIntrFecs = 1u << 19, kGrIntrDataError = 1u << 20, kGrIntrTrap = 1u << 21;
inline constexpr uint32_t kSetShaderExceptions = 0x1528;   // 11.6: 3D and compute classes

// The trap units of 0x400108 (NVE0Kepler.md 14.4).
inline constexpr uint32_t kGrTrapDispatch = 1u << 0, kGrTrapM2mf = 1u << 1, kGrTrapCcache = 1u << 3, kGrTrapShader = 1u << 4,
                          kGrTrapUnk6 = 1u << 6, kGrTrapMacro = 1u << 7, kGrTrapSked = 1u << 8, kGrTrapGpc = 1u << 24,
                          kGrTrapRop = 1u << 25;

const char* nvmaxwell_gr_intr_name(uint32_t bit);
const char* nvmaxwell_sm_warp_error_name(uint32_t code);    // 1..0x15
const char* nvmaxwell_sm_global_error_name(uint32_t bit);   // bits 0-6, 29-31
const char* nvmaxwell_fecs_error_name(uint32_t code);       // nouveau's firmware: 1..3

class INvMaxwellGrEvents {
 public:
  // An illegal method that is not SET_SHADER_EXCEPTIONS: a method of a software object, or a real error. True when handled.
  virtual bool software_method(uint64_t instance, uint32_t klass, uint32_t subchannel, uint32_t method, uint32_t data) = 0;

 protected:
  constexpr INvMaxwellGrEvents() = default;
  ~INvMaxwellGrEvents() = default;
};

struct NvMaxwellSmError {
  uint8_t gpc = 0, tpc = 0;
  uint16_t warp = 0;       // TPC 0x648 bits 15:0
  uint32_t global = 0;     // TPC 0x650
};

struct NvMaxwellGrReport {
  NvMaxwellStatus read = NvMaxwellStatus::Ok;   // 0x400100 did not read as data: nothing written
  uint32_t status = 0;             // 0x400100 as read
  uint32_t handled = 0;
  uint32_t unknown = 0;            // bits the document does not name: acknowledged and masked off in 0x40013c
  uint64_t instance = 0;           // 0x409b00 bits 27:0 << 12
  uint32_t subchannel = 0, method = 0, data = 0, klass = 0;   // 0x400704 bits 18:16 and 13:2 (byte offset), 0x400708, 0x404200 + 4s
  uint32_t data_error = 0;         // 0x400110
  bool shader_exceptions = false;  // SET_SHADER_EXCEPTIONS was applied
  bool software_method = false;    // another illegal method that a software object took
  bool illegal_method = false;     // an illegal method nobody took
  uint32_t fecs_status = 0;        // 0x409c18
  uint32_t fecs_code = 0;          // nouveau firmware, bit 0: 0x409814
  uint32_t fecs_method_class = 0, fecs_method = 0, fecs_method_data = 0;   // code 3: 0x409808, 0x40980c, 0x409810
  uint32_t trap = 0;               // 0x400108 as read
  uint32_t trap_status[9] = {};    // DISPATCH, M2MF, CCACHE, SHADER, UNK6, MACRO, SKED status words (order of the table), MACRO PC, opcode
  uint32_t gpc_traps = 0;          // 0x400118 as read
  uint32_t gpc_status[kMaxGpcs] = {};   // GPC(g, 0x2c90)
  uint32_t rop_status[2] = {};     // the first ROP with a trap: ZROP, CROP
  NvMaxwellSmError sm[8] = {};
  uint32_t sm_count = 0;           // SM errors seen (more than 8 are counted, not stored)
};

// One pass. `nouveau_firmware`: FECS runs nouveau's context-switch firmware (GM107/GM108), whose error codes are decoded.
void nvmaxwell_gr_intr(const NvMaxwellChip& chip, const NvMaxwellGrTopology& topology, bool nouveau_firmware, driver::IRegisterSpace& bar0,
                       INvMaxwellGrEvents* events, NvMaxwellGrReport* report);

}  // namespace hardware::nv_maxwell
