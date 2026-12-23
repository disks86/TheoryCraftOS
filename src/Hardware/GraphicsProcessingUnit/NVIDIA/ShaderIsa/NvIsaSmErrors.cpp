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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSmErrors.hpp"

namespace hardware::nv_isa {
namespace {

// The highest offset either scheme touches inside a TPC, plus the register's width: a TPC whose window would leave the space is refused before
// anything is written.
constexpr uint32_t kTpcSpan = smreg::kVoltaWarpEsrPcHigh + smreg::kVoltaSmStride + 4;

bool tpc_fits(const driver::IRegisterSpace& registers, uint32_t gpc, uint32_t tpc) {
  if (gpc >= 0x100 || tpc >= smreg::kGpcStride / smreg::kTpcStride) [[unlikely]] return false;   // TPCs of one GPC lie inside its stride
  const uint64_t base = tpc_base(gpc, tpc);
  return base + kTpcSpan <= registers.length();
}

}  // namespace

bool sm_error_scheme(const Generation& generation, SmErrorScheme* out) {
  const uint8_t sm = generation.sm;
  if (sm < 20) [[unlikely]] return false;
  // GK20A and GM20B have no such step in Linux; nvgpu programs them, GM20B with the Maxwell masks. GK20A takes the Kepler values.
  *out = sm < 50 ? SmErrorScheme::FermiKepler : sm < 60 ? SmErrorScheme::Maxwell : sm < 70 ? SmErrorScheme::Pascal : SmErrorScheme::Volta;
  return true;
}

uint32_t nvgpu_volta_warp_report_mask() {
  static constexpr uint8_t kCodeBits[] = {0x01, 0x02, 0x04, 0x05, 0x06, 0x08, 0x09, 0x0b, 0x0d, 0x0e, 0x0f, 0x10, 0x12,
                                          22 /* stack overflow 0x16 */, 23 /* MMU fault 0x17 */, 26 /* MMU NACK, code 0x20 */};
  uint32_t mask = 0;
  for (const uint8_t bit : kCodeBits) mask |= 1u << bit;
  return mask;
}

bool program_sm_error_reporting(driver::IRegisterSpace& registers, const Generation& generation, uint32_t gpc, uint32_t tpc,
                                const SmErrorOptions& options) {
  SmErrorScheme scheme;
  if (!sm_error_scheme(generation, &scheme) || !tpc_fits(registers, gpc, tpc)) [[unlikely]] return false;
  const uint32_t base = tpc_base(gpc, tpc);
  registers.write32(base + smreg::kTpcException, 0xffffffff);
  registers.write32(base + smreg::kTpcExceptionEnable, 0xffffffff);
  registers.write32(base + smreg::kPoly, smreg::kUnitErrorClear);
  if (scheme == SmErrorScheme::Volta) {
    registers.write32(base + smreg::kVoltaUnnamed610, 1);   // Linux gv100; no source names the register on Volta (document 19)
    for (uint32_t sm = 0; sm < 2; ++sm) {
      const uint32_t at = base + sm * smreg::kVoltaSmStride;
      if (options.nvgpu_volta_warp_mask || !options.report)
        registers.write32(at + smreg::kVoltaWarpReportMask, options.report ? nvgpu_volta_warp_report_mask() : 0);
      registers.write32(at + smreg::kVoltaGlobalReportMask, options.report ? kVoltaGlobalReportMask : 0);
    }
    return true;
  }
  static constexpr uint32_t kWarp[] = {kFermiWarpReportMask, kMaxwellWarpReportMask, kPascalWarpReportMask};
  static constexpr uint32_t kGlobal[] = {kFermiGlobalReportMask, kMaxwellGlobalReportMask, kPascalGlobalReportMask};
  const uint32_t index = static_cast<uint32_t>(scheme);
  registers.write32(base + smreg::kWarpReportMask, options.report ? kWarp[index] : 0);
  registers.write32(base + smreg::kGlobalReportMask, options.report ? kGlobal[index] : 0);
  return true;
}

const char* warp_error_name(uint32_t code) {
  static constexpr const char* kNames[] = {
      "none", "stack error", "API stack error", "return with empty stack", "PC wrap", "misaligned PC", "PC overflow",
      "misaligned immediate-constant address", "misaligned register", "illegal instruction encoding", "instruction not allowed with this SPH",
      "illegal instruction parameter", "invalid constant address", "register out of range", "address out of range", "misaligned address",
      "invalid address space", "illegal instruction parameter", "invalid LDC constant address", "geometry SM error", "divergent", "warp exit",
      "stack overflow", "MMU fault", "texture format", "texture layout"};
  if (code < sizeof(kNames) / sizeof(kNames[0])) return kNames[code];
  return code == 0x20 ? "MMU NACK" : "unknown warp error";
}

const char* global_error_name(uint32_t bit) {
  switch (bit) {
    case 0: return "SM-to-SM fault";
    case 1: return "L1 error";
    case 2: return "multiple warp errors";
    case 3: return "physical stack overflow";
    case 4: return "breakpoint interrupt";
    case 5: return "breakpoint pause";
    case 6: return "single step complete";
    case 8: return "error in trap handler";
    case 29: return "ECC single-bit error";
    case 30: return "ECC double-bit error";
    case 31: return "timeout";
    default: return "unknown global error";
  }
}

bool service_tpc_trap(driver::IRegisterSpace& registers, const Generation& generation, uint32_t gpc, uint32_t tpc, TpcTrap* out) {
  *out = TpcTrap{};
  SmErrorScheme scheme;
  if (!sm_error_scheme(generation, &scheme) || !tpc_fits(registers, gpc, tpc)) [[unlikely]] return false;
  const uint32_t base = tpc_base(gpc, tpc);
  TpcTrap trap;
  trap.exception = registers.read32(base + smreg::kTpcException);
  trap.unknown = trap.exception & ~kTpcExceptionKnown;
  if (trap.exception & kTpcExceptionTex) {
    trap.tex = registers.read32(base + smreg::kTex);
    registers.write32(base + smreg::kTex, smreg::kUnitErrorClear);
  }
  if (trap.exception & kTpcExceptionSm) {
    const bool pascal = scheme == SmErrorScheme::Pascal;
    if (scheme != SmErrorScheme::Volta) {
      SmTrap& sm = trap.sm[0];
      sm.present = true;
      sm.warp_esr = registers.read32(base + smreg::kWarpEsr);
      sm.global_esr = registers.read32(base + smreg::kGlobalEsr);
      sm.pc = registers.read32(base + smreg::kWarpEsrPc);
      sm.code = static_cast<uint16_t>(sm.warp_esr & 0xffff);
      sm.address_valid = pascal && ((sm.warp_esr >> 24) & 1) != 0;
      sm.address_type = pascal ? static_cast<uint8_t>((sm.warp_esr >> 25) & 7) : 0;
      registers.write32(base + smreg::kWarpEsr, 0);
      registers.write32(base + smreg::kGlobalEsr, sm.global_esr);
    } else {
      trap.sm_select = registers.read32(base + smreg::kVoltaEsrSmSelect);
      const uint32_t select = (trap.sm_select & 3) != 0 ? trap.sm_select & 3 : 3;
      for (uint32_t index = 0; index < 2; ++index) {
        if ((select & (1u << index)) == 0) continue;
        const uint32_t at = base + index * smreg::kVoltaSmStride;
        SmTrap& sm = trap.sm[index];
        sm.present = true;
        sm.warp_esr = registers.read32(at + smreg::kVoltaWarpEsr);
        sm.global_esr = registers.read32(at + smreg::kVoltaGlobalEsr);
        sm.pc = registers.read32(at + smreg::kVoltaWarpEsrPc) | (uint64_t{registers.read32(at + smreg::kVoltaWarpEsrPcHigh)} << 32);
        sm.code = static_cast<uint16_t>(sm.warp_esr & 0xffff);
        sm.warp_id = static_cast<uint8_t>((sm.warp_esr >> 16) & 0xff);
        sm.address_type = static_cast<uint8_t>((sm.warp_esr >> 24) & 0xf);
        registers.write32(at + smreg::kVoltaWarpEsr, 0);
        registers.write32(at + smreg::kVoltaGlobalEsr, sm.global_esr);
      }
    }
  }
  if (trap.exception & kTpcExceptionPoly) {
    trap.poly = registers.read32(base + smreg::kPoly);
    registers.write32(base + smreg::kPoly, smreg::kUnitErrorClear);
  }
  if (trap.exception & kTpcExceptionL1c) {
    trap.l1c = registers.read32(base + smreg::kL1c);
    registers.write32(base + smreg::kL1c, smreg::kUnitErrorClear);
  }
  if (trap.exception & kTpcExceptionMpc) {
    trap.mpc = registers.read32(base + smreg::kMpc);
    registers.write32(base + smreg::kMpc, smreg::kUnitErrorClear);
  }
  *out = trap;
  return true;
}

}  // namespace hardware::nv_isa
