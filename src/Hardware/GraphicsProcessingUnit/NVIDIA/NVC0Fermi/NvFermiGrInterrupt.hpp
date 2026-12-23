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

// The PGRAPH interrupt of Fermi (docs/Hardware/Nvidia/NVC0Fermi.md section 14.4) with its FECS part (14.2): the status bits, the
// software method 0x1528 (shader exceptions), the DATA_ERROR codes, every unit trap (dispatch, M2MF, CCACHE, shader, UNK6, macro, SKED,
// GPC with PROP/ZCULL/CCACHE/ESETUP and its TPCs with TEX/MP/POLY/L1C/MPC, ROP) re-armed with 0xc0000000, the MP warp and global errors,
// and the 0x400500 continue. The FECS errors of the built-in firmware are decoded; with NVIDIA's firmware every FECS bit is "other", as
// nouveau treats them.
//
// The handler reads, decodes and acknowledges; it fills a fixed-size report and never allocates or waits, so it may run in the deferred
// half of the interrupt. It does not recover the channel: `channel_error` asks the owner to run the PFIFO recovery of section 10.11 on
// the channel whose instance is in the report. Not for concurrent use on one GPU: the owner serialises its interrupt work.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiGrTopology.hpp"

namespace hardware::nv_fermi {

namespace reg {
inline constexpr uint32_t kGrIntr = 0x400100;            // status, write 1 to clear
inline constexpr uint32_t kGrTrap = 0x400108;            // unit trap summary
inline constexpr uint32_t kGrDataErrorCode = 0x400110;
inline constexpr uint32_t kGrGpcTrap = 0x400118;         // one bit per GPC
inline constexpr uint32_t kGrContinue = 0x400500;        // 0x00010001 after handling
inline constexpr uint32_t kGrTrapMethod = 0x400704;      // method bits 13:2, subchannel bits 18:16
inline constexpr uint32_t kGrTrapData = 0x400708;
inline constexpr uint32_t kGrSubchannelClass = 0x404200; // + subc * 4
inline constexpr uint32_t kGrChannelInstance = 0x409b00; // bits 27:0 = instance >> 12
inline constexpr uint32_t kGrShaderExceptions0 = 0x419e44;
inline constexpr uint32_t kGrShaderExceptions1 = 0x419e4c;
inline constexpr uint32_t kTrapDispatch = 0x404000;
inline constexpr uint32_t kTrapM2mf = 0x404600;
inline constexpr uint32_t kTrapCcache = 0x408030;
inline constexpr uint32_t kTrapShader = 0x405840;
inline constexpr uint32_t kTrapUnk6 = 0x40601c;
inline constexpr uint32_t kTrapMacro = 0x404490;
inline constexpr uint32_t kTrapMacroPc = 0x404494;
inline constexpr uint32_t kTrapMacroOpcode = 0x40449c;
inline constexpr uint32_t kTrapSked = 0x407020;
inline constexpr uint32_t kFecsIntr = 0x409c18;
inline constexpr uint32_t kFecsIntrAck = 0x409c20;
inline constexpr uint32_t kFecsFwClass = 0x409808;
inline constexpr uint32_t kFecsFwMethod = 0x40980c;
inline constexpr uint32_t kFecsFwData = 0x409810;
inline constexpr uint32_t kFecsFwError = 0x409814;
inline constexpr uint32_t kTrapRearm = 0xc0000000;       // bits 31:30: enable and reset
}  // namespace reg

// PGRAPH status bits (0x400100) the handler knows.
inline constexpr uint32_t kNvfGrNotify = 1u << 0;
inline constexpr uint32_t kNvfGrComputeQuery = 1u << 1;
inline constexpr uint32_t kNvfGrIllegalMethod = 1u << 4;
inline constexpr uint32_t kNvfGrIllegalClass = 1u << 5;
inline constexpr uint32_t kNvfGrFecs = 1u << 19;
inline constexpr uint32_t kNvfGrDataError = 1u << 20;
inline constexpr uint32_t kNvfGrTrap = 1u << 21;

// Trap summary bits (0x400108).
inline constexpr uint32_t kNvfTrapDispatch = 1u << 0;
inline constexpr uint32_t kNvfTrapM2mf = 1u << 1;
inline constexpr uint32_t kNvfTrapCcache = 1u << 3;
inline constexpr uint32_t kNvfTrapShader = 1u << 4;
inline constexpr uint32_t kNvfTrapUnk6 = 1u << 6;
inline constexpr uint32_t kNvfTrapMacro = 1u << 7;
inline constexpr uint32_t kNvfTrapSked = 1u << 8;        // no SKED unit on Fermi (envytools): reported as unknown, never decoded
inline constexpr uint32_t kNvfTrapGpc = 1u << 24;
inline constexpr uint32_t kNvfTrapRop = 1u << 25;

// The software method of 14.4: class 0x..97 (3D) or 0x..c0 (compute), method 0x1528 sets the shader exceptions.
inline constexpr uint32_t kNvfSwMethodShaderExceptions = 0x1528;

inline constexpr uint8_t kNvfMaxRops = 8;   // Fermi has at most 6 ROPs (1.5); the report has room for 8

enum class NvFermiFirmwareKind : uint8_t { BuiltIn, Nvidia };

struct NvFermiFecsReport {
  uint32_t status = 0;              // 0x409c18 as read (and written to 0x409c20)
  bool firmware_error = false;      // built-in: bit 0
  uint32_t error_code = 0;          // 0x409814
  bool bad_firmware_method = false; // error code 3 (E_BAD_FWMTHD)
  uint32_t method_class = 0;        // 0x409808
  uint32_t method = 0;              // 0x40980c bits 13:2 (byte address)
  uint8_t method_subchannel = 0;    // 0x40980c bits 18:16
  uint32_t method_data = 0;         // 0x409810
  bool watchdog = false;            // built-in: bit 19
  uint32_t other = 0;               // every other bit (all bits with NVIDIA's firmware)
};
inline constexpr uint32_t kNvfFecsBadFirmwareMethod = 3;

struct NvFermiTpcTrap {
  uint32_t status = 0;              // TPC_UNIT(g, t, 0x508)
  uint32_t tex = 0;                 // 0x224 (bit 0)
  bool mp = false;                  // bit 1
  uint16_t mp_warp_error = 0;       // 0x648 bits 15:0 (nvf_gr_warp_error_name)
  uint32_t mp_global_error = 0;     // 0x650 (nvf_gr_global_error_name per bit)
  uint32_t poly = 0;                // 0x084 (bit 2)
  uint32_t l1c = 0;                 // 0x48c (bit 3)
  uint32_t mpc = 0;                 // 0x430 (bit 4)
  uint32_t unknown = 0;             // other bits of 0x508
};

struct NvFermiGpcTrap {
  uint32_t status = 0;              // GPC_UNIT(g, 0x2c90)
  uint32_t prop = 0;                // 0x420 bits 29:0 (bit 0)
  uint16_t prop_x = 0, prop_y = 0;  // 0x434
  uint8_t prop_format = 0;          // 0x438 bits 13:8
  uint8_t prop_storage_type = 0;    // 0x43c bits 7:0
  uint32_t zcull = 0;               // 0x900 (bit 1)
  uint32_t ccache = 0;              // 0x1028 (bit 2)
  uint32_t esetup = 0;              // 0x824 (bit 3)
  uint8_t tpc_mask = 0;             // bits 16+t that were handled
  NvFermiTpcTrap tpc[kNvfMaxTpcsPerGpc];
  uint32_t unknown = 0;             // other bits, including TPC bits at or above the GPC's TPC count (written back unhandled)
};

struct NvFermiRopTrap {
  uint32_t zrop = 0;                // ROP_UNIT(r, 0x070)
  uint32_t crop = 0;                // ROP_UNIT(r, 0x144)
};

struct NvFermiGrTrapReport {
  uint32_t status = 0;              // 0x400108
  uint32_t dispatch = 0;            // bits 29:0 of each unit's status
  uint32_t m2mf = 0;
  uint32_t ccache = 0;
  uint32_t shader = 0;
  uint32_t shader_header = 0;       // bits 23:0: shader program header address
  uint8_t shader_stage = 0;         // bits 29:24
  uint32_t unk6 = 0;
  uint32_t macro = 0;               // bits 28:0 (NvFermiMmeTrap bits)
  bool macro_pc_valid = false;      // 0x404494 bit 28
  uint32_t macro_pc = 0;            // bits 10:0
  uint32_t macro_opcode = 0;        // 0x40449c
  uint32_t gpc_mask = 0;            // 0x400118 as read
  NvFermiGpcTrap gpc[kNvfMaxGpcs];
  uint32_t gpc_beyond = 0;          // GPC bits at or above the GPC count (written back unhandled)
  uint8_t rop_count = 0;
  NvFermiRopTrap rop[kNvfMaxRops];
  uint32_t unknown = 0;             // trap bits without a unit (SKED included), written back
};

struct NvFermiGrReport {
  uint32_t status = 0;              // 0x400100 as read
  uint64_t channel_instance = 0;    // (0x409b00 & 0x0fffffff) << 12
  uint32_t method = 0;              // 0x400704 bits 13:2 (byte address)
  uint8_t subchannel = 0;           // 0x400704 bits 18:16
  uint32_t data = 0;                // 0x400708
  uint32_t class_id = 0;            // 0x404200 + subchannel * 4, bits 15:0
  bool notify = false;
  bool compute_query = false;
  bool illegal_method = false;
  bool software_method = false;     // the 0x1528 software method was carried out
  bool illegal_class = false;
  bool fecs = false;
  NvFermiFecsReport fecs_report;
  bool data_error = false;
  uint32_t data_error_code = 0;     // 0x400110 (nvf_gr_data_error_name)
  bool trap = false;
  NvFermiGrTrapReport traps;
  uint32_t unknown = 0;             // other status bits (written back)
  bool channel_error = false;       // the channel at channel_instance must be recovered (10.11)
};

// Handles one PGRAPH interrupt. `topology` gives the GPC, TPC and ROP counts whose trap registers exist. False when 0x400100 read 0
// (nothing written then); true after every pending bit was handled and written back, and 0x400500 = 0x00010001.
bool nvf_gr_interrupt(driver::IRegisterSpace& bar0, const NvFermiGrTopology& topology, NvFermiFirmwareKind firmware,
                      NvFermiGrReport* report);

// Names, "" for a value the document does not name.
const char* nvf_gr_data_error_name(uint32_t code);     // 0x400110 codes
const char* nvf_gr_warp_error_name(uint32_t code);     // MP warp error codes 0x01-0x15
const char* nvf_gr_global_error_name(uint32_t bit);    // MP global error bits
enum class NvFermiTrapUnit : uint8_t { Dispatch, M2mf, Ccache, Unk6, Macro, Prop };
const char* nvf_gr_trap_bit_name(NvFermiTrapUnit unit, uint32_t bit);

}  // namespace hardware::nv_fermi
