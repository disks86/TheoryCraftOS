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

// Shader errors (docs/Hardware/Nvidia/ShaderIsa.md section 14): turning on SM error reporting for one TPC during graphics-engine
// initialisation, and reading, naming and clearing what a TPC reports when its exception bit is raised in the graphics trap tree. The family
// units walk the GPCs and TPCs (their counts and the trap tree are in the family documents) and call these per TPC; the space handed in is the
// GPU's BAR0 register space (offsets are absolute, TPC(g, t) = 0x504000 + g * 0x8000 + t * 0x800).
//
// Pre-Volta chips have one SM per TPC with its registers at TPC + 0x6xx; Volta and later two, with per-SM registers at TPC + 0x7xx + sm * 0x80.
// NV50 (Tesla) reports SM traps differently (NV50Tesla.md) and is refused here. On GSP-managed chips the GSP firmware owns these registers:
// the family unit decides whether to call this at all.
//
// Not synchronized: the caller holds its graphics-engine lock (the trap handler runs in its deferred work, never in the fast interrupt routine:
// it writes and reads many registers).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"

namespace hardware::nv_isa {

namespace smreg {
inline constexpr uint32_t kTpcBase = 0x504000, kGpcStride = 0x8000, kTpcStride = 0x800;
inline constexpr uint32_t kBroadcastBase = 0x419800;        // pre-Volta: every TPC of every GPC at 0x419800 + offset
// Offsets from TPC(g, t), every generation.
inline constexpr uint32_t kPoly = 0x084, kTex = 0x224, kMpc = 0x430, kL1c = 0x48c;
inline constexpr uint32_t kTpcException = 0x508, kTpcExceptionEnable = 0x50c;
// Fermi to Pascal (one SM).
inline constexpr uint32_t kDbgrStatus0 = 0x60c, kDbgrControl0 = 0x610;
inline constexpr uint32_t kWarpReportMask = 0x644, kWarpEsr = 0x648, kGlobalReportMask = 0x64c, kGlobalEsr = 0x650, kWarpEsrPc = 0x654;
inline constexpr uint32_t kSmCfg = 0x698, kSmArch = 0x69c;
// Volta and later.
inline constexpr uint32_t kVoltaSmArch = 0x330, kVoltaSmCfg = 0x608, kVoltaEsrSmSelect = 0x60c, kVoltaUnnamed610 = 0x610;
inline constexpr uint32_t kVoltaSmStride = 0x80;
inline constexpr uint32_t kVoltaDbgrStatus0 = 0x700, kVoltaDbgrControl0 = 0x704;
inline constexpr uint32_t kVoltaWarpReportMask = 0x728, kVoltaGlobalReportMask = 0x72c, kVoltaWarpEsr = 0x730, kVoltaGlobalEsr = 0x734;
inline constexpr uint32_t kVoltaWarpEsrPc = 0x738, kVoltaWarpEsrPcHigh = 0x73c;
inline constexpr uint32_t kVoltaBroadcastWarpReportMask = 0x419ea8, kVoltaBroadcastGlobalReportMask = 0x419eac, kVoltaBroadcastGlobalEsr = 0x419eb4;
// The clear value of the TEX, POLY, L1C and MPC error registers (and the POLY write before enabling).
inline constexpr uint32_t kUnitErrorClear = 0xc0000000;
}  // namespace smreg

inline constexpr uint32_t tpc_base(uint32_t gpc, uint32_t tpc) { return smreg::kTpcBase + gpc * smreg::kGpcStride + tpc * smreg::kTpcStride; }

// Which of the Linux enable sequences a generation takes.
enum class SmErrorScheme : uint8_t { FermiKepler, Maxwell, Pascal, Volta };
// False for NV50 (no SM error registers of this form).
[[nodiscard]] bool sm_error_scheme(const Generation& generation, SmErrorScheme* out);
// SMs per TPC as these registers see them: 1 before Volta, 2 from Volta.
inline constexpr uint32_t sm_error_sms(SmErrorScheme scheme) { return scheme == SmErrorScheme::Volta ? 2 : 1; }

// The report-mask values (14, "What the Linux values mean").
inline constexpr uint32_t kFermiWarpReportMask = 0x001ffffe, kFermiGlobalReportMask = 0x0000000f;
inline constexpr uint32_t kMaxwellWarpReportMask = 0x00dffffe, kMaxwellGlobalReportMask = 0x00000005;
inline constexpr uint32_t kPascalWarpReportMask = 0x00dffffe, kPascalGlobalReportMask = 0x00000105;
inline constexpr uint32_t kVoltaGlobalReportMask = 0x00000004;
// The Volta warp report mask nvgpu GV11B writes (Linux leaves the reset value): stack error, API stack error, PC wrap, misaligned PC, PC
// overflow, misaligned register, illegal instruction encoding, illegal instruction parameter (code 0x0b), register out of range, address out of
// range, misaligned address, invalid address space, invalid LDC constant address, stack overflow (bit 22), MMU fault (bit 23), MMU NACK (bit 26).
uint32_t nvgpu_volta_warp_report_mask();

struct SmErrorOptions {
  bool report = true;              // false: SET_SHADER_EXCEPTIONS off, both report masks written 0 (nvgpu)
  bool nvgpu_volta_warp_mask = false;   // Volta and later: also write the warp report mask as nvgpu does
};

// Enables (or with options.report false, disables) SM error reporting on TPC(gpc, tpc): TPC + 0x508 and + 0x50c = 0xffffffff, TPC + 0x084 =
// 0xc0000000, then the scheme's mask writes (Volta: TPC + 0x610 = 1 and, for sm 0 and 1, the global mask at 0x72c + sm * 0x80). False
// (nothing written) for a generation without a scheme or a GPC/TPC whose registers would leave `registers`.
[[nodiscard]] bool program_sm_error_reporting(driver::IRegisterSpace& registers, const Generation& generation, uint32_t gpc, uint32_t tpc,
                                              const SmErrorOptions& options = {});

// Warp error codes (low 16 bits of the warp ESR), with the codes nvgpu's Volta headers add.
enum class WarpError : uint16_t {
  None = 0x00, StackError = 0x01, ApiStackError = 0x02, RetEmptyStack = 0x03, PcWrap = 0x04, MisalignedPc = 0x05, PcOverflow = 0x06,
  MisalignedImmcAddress = 0x07, MisalignedRegister = 0x08, IllegalInstructionEncoding = 0x09, IllegalSphInstructionCombination = 0x0a,
  IllegalInstructionParameter = 0x0b, InvalidConstAddress = 0x0c, RegisterOutOfRange = 0x0d, OutOfRangeAddress = 0x0e, MisalignedAddress = 0x0f,
  InvalidAddressSpace = 0x10, IllegalInstructionParameter2 = 0x11, InvalidConstAddressLdc = 0x12, GeometrySmError = 0x13, Divergent = 0x14,
  WarpExit = 0x15, StackOverflow = 0x16, MmuFault = 0x17, TextureFormat = 0x18, TextureLayout = 0x19, MmuNack = 0x20,
};
const char* warp_error_name(uint32_t code);
// Global ESR bits.
inline constexpr uint32_t kGlobalSmToSmFault = 1u << 0, kGlobalL1Error = 1u << 1, kGlobalMultipleWarpErrors = 1u << 2,
                          kGlobalPhysicalStackOverflow = 1u << 3, kGlobalBreakpointInterrupt = 1u << 4, kGlobalBreakpointPause = 1u << 5,
                          kGlobalSingleStepComplete = 1u << 6, kGlobalErrorInTrap = 1u << 8, kGlobalEccSingleBit = 1u << 29,
                          kGlobalEccDoubleBit = 1u << 30, kGlobalTimeout = 1u << 31;
const char* global_error_name(uint32_t bit);
// TPC exception bits.
inline constexpr uint32_t kTpcExceptionTex = 1u << 0, kTpcExceptionSm = 1u << 1, kTpcExceptionPoly = 1u << 2, kTpcExceptionL1c = 1u << 3,
                          kTpcExceptionMpc = 1u << 4;
inline constexpr uint32_t kTpcExceptionKnown = 0x1f;

struct SmTrap {
  bool present = false;
  uint32_t warp_esr = 0;
  uint16_t code = 0;               // WarpError
  uint8_t warp_id = 0;             // Volta: bits 23:16
  bool address_valid = false;      // Pascal: bit 24
  uint8_t address_type = 0;        // Pascal: bits 27:25; Volta: bits 27:24
  uint64_t pc = 0;                 // the faulting warp's PC (64 bits from Volta)
  uint32_t global_esr = 0;
};

struct TpcTrap {
  uint32_t exception = 0;          // TPC + 0x508 as read
  uint32_t unknown = 0;            // exception bits no unit is known for (reported, not cleared)
  uint32_t tex = 0, poly = 0, l1c = 0, mpc = 0;   // each unit's error register, when its bit was set
  uint32_t sm_select = 0;          // Volta: SM_TPC_ESR_SM_SEL (bit n: SM n has an error)
  SmTrap sm[2];
};

// Reads TPC(gpc, tpc)'s exception status and every error register it points to, and clears them as Linux does (TEX/POLY/L1C/MPC: write
// 0xc0000000; warp ESR: write 0; global ESR: write the value back). Volta: the SMs named by SM_TPC_ESR_SM_SEL, or both when it reads 0 while the
// SM bit is set. False when the generation has no scheme or the registers would leave the space; `out` then holds nothing.
[[nodiscard]] bool service_tpc_trap(driver::IRegisterSpace& registers, const Generation& generation, uint32_t gpc, uint32_t tpc, TpcTrap* out);

struct SmArch {
  uint32_t warps = 0;          // bits 7:0
  uint32_t spa_version = 0;    // bits 19:8
  uint32_t sm_version = 0;     // bits 31:20
};
inline constexpr SmArch decode_sm_arch(uint32_t value) { return {value & 0xff, (value >> 8) & 0xfff, value >> 20}; }
// SM_CFG: the SM id (pre-Volta) or TPC id (Volta) in bits 15:0.
inline constexpr uint32_t decode_sm_cfg(uint32_t value) { return value & 0xffff; }

}  // namespace hardware::nv_isa
