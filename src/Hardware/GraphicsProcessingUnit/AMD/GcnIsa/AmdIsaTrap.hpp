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

// The trap handler of docs/Hardware/AMD/GcnShaderIsa.md section 8: where TBA (trap base address) and TMA (trap memory address) are
// programmed on each level (8.1), the CWSR placement amdkfd uses, the code a shader runs to read TMA, the decoding of TTMP0/TTMP1 at trap
// entry with the faulting PC (8.2) and the layout of the dump that RADV's debug trap handler writes (8.3).
//
// GFX6 to GFX8 set TBA/TMA per hardware stage through SH registers (written in a command buffer); GFX9 and later set them per VMID through
// privileged GC registers that the kernel writes under the SRBM VMID select. With the MES scheduler (GFX11+) the kernel passes the two
// addresses in the ADD_QUEUE request instead (trap_handler_addr, tma_addr): the MES unit sends them as given.
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaAssembler.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaGcRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaProgram.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_isa {

enum class TrapStatus : uint8_t {
  Ok,
  NotOnLevel,       // the level has no such registers, or the document does not give them for it
  Misaligned,       // TBA or TMA not 256-byte aligned (the registers hold address >> 8)
  AddressTooHigh,   // an address above the 48 bits the registers hold
  NotAllowed,       // GFX9: disabling the handler (GFX9 has no TRAP_EN bit); a stage the level lacks
  Register,         // the register database refused a value (a field missing on the level)
};
const char* trap_status_name(TrapStatus status);

// ---------------------------------------------------------------- 8.1, GFX6 to GFX8: per stage

// TBA_LO (+0) = TBA >> 8, TBA_HI (+4) = TBA >> 40, TMA_LO (+8), TMA_HI (+12). The TBA_LO registers are at PS 0xB000, VS 0xB100, GS 0xB200,
// ES 0xB300, HS 0xB400, LS 0xB500 and compute 0xB838. Writes carry the ShaderReg where the register database names the register
// (SPI_SHADER_TBA_LO_PS, SPI_SHADER_TMA_LO_PS and the four COMPUTE_* registers) and ShaderReg{} elsewhere.
struct TrapStageRegisters {
  RegWrite tba_lo, tba_hi, tma_lo, tma_hi;
};
[[nodiscard]] TrapStatus trap_stage_registers(const IsaTarget& target, HwStage stage, uint64_t tba, uint64_t tma, TrapStageRegisters* out);

// ---------------------------------------------------------------- 8.1, GFX9 and later: per VMID

// SQ_SHADER_TBA_LO/HI and SQ_SHADER_TMA_LO/HI: LO = address >> 8 (bits 39:8), HI [7:0] = address >> 40; from GFX10 TBA_HI bit 31 is
// TRAP_EN. Offsets: GFX9 (and the CDNA cores) 0x031C-0x031F base index 0; GFX10, GFX10.3 0x10BC onward, base index 0; GFX11, GFX11.5 and
// GFX12 0x09E6 onward, base index 1. GFX11.7, GFX12.5 and GFX13 are not given (NotOnLevel). The caller selects the VMID through SRBM
// before writing and deselects after.
inline constexpr uint32_t kSqShaderTrapEn = 1u << 31;
struct TrapVmidRegisters {
  GcRegWrite tba_lo, tba_hi, tma_lo, tma_hi;
};
// `trap_enable` false writes TRAP_EN = 0 (GFX10+). GFX9 has no such bit and refuses it (NotAllowed).
[[nodiscard]] TrapStatus trap_vmid_registers(const IsaTarget& target, uint64_t tba, uint64_t tma, bool trap_enable, TrapVmidRegisters* out);

// amdkfd's CWSR area: two GPU pages per process; TBA at the start, TMA at TBA + page size + 2048 (KFD_CWSR_TBA_TMA_SIZE,
// KFD_CWSR_TMA_OFFSET).
struct CwsrTrapArea {
  uint64_t tba = 0, tma = 0, size = 0;
};
// Empty for a page size that is not a power of two of at least 4096, a base not aligned to it, or an area that passes 2^48.
[[nodiscard]] Optional<CwsrTrapArea> cwsr_trap_area(uint64_t base, uint64_t page_size);

// Reads TMA into the SGPR pair s[sdst], s[sdst + 1]:
//   GFX6 to GFX8   s_mov_b64 s[sdst:sdst+1], tma               (TMA is an SGPR-visible operand, 110/111)
//   GFX9 to GFX10.3 s_getreg_b32 s[sdst], hwreg(TMA_LO) ; s_getreg_b32 s[sdst+1], hwreg(TMA_HI)   (hardware registers 18 and 19)
//   GFX11+         s_sendmsg_rtn_b64 s[sdst:sdst+1], sendmsg(MSG_RTN_GET_TMA)
// The getreg form returns the register contents (address >> 8 and >> 40, as programmed). An odd sdst is refused (BadOperand).
[[nodiscard]] EncodeStatus emit_read_tma(AmdIsaAssembler& assembler, uint32_t sdst);

// ---------------------------------------------------------------- 8.2 trap entry

struct TrapEntry {
  uint64_t pc = 0;            // the return PC: TTMP0 | TTMP1 [15:0] << 32
  uint8_t trap_id = 0;        // the s_trap immediate: TTMP1 [23:16] before GFX12, [31:28] on GFX12
  bool host_trap = false;     // TTMP1 [24], before GFX12
  uint8_t pc_rewind = 0;      // TTMP1 [28:25], before GFX12
  bool has_rewind = false;    // whether faulting_pc is exact (before GFX12); on GFX12 it is the return PC
  uint64_t faulting_pc = 0;   // PC - pc_rewind * 4 (48-bit wrap)
};
// Empty on GFX12.5 and GFX13 (the document gives the layout for GFX6 to GFX11.x and GFX12 only).
[[nodiscard]] Optional<TrapEntry> decode_trap_entry(const IsaTarget& target, uint32_t ttmp0, uint32_t ttmp1);

// ---------------------------------------------------------------- 8.3 RADV's debug trap handler dump

// The ten hardware registers of the dump, in the order of the level (GFX8 to GFX11.x: STATUS, MODE, TRAPSTS, HW_ID, GPR_ALLOC, LDS_ALLOC,
// IB_STS and three reserved dwords; GFX12: STATE_PRIV, MODE, STATUS, GPR_ALLOC, LDS_ALLOC, IB_STS, EXCP_FLAG_PRIV, EXCP_FLAG_USER,
// TRAP_CTRL, HW_ID).
enum class TrapDumpReg : uint8_t {
  Status, Mode, Trapsts, HwId, GprAlloc, LdsAlloc, IbSts, StatePriv, ExcpFlagPriv, ExcpFlagUser, TrapCtrl, Reserved,
};
const char* trap_dump_reg_name(TrapDumpReg reg);
// The order of the ten dwords; empty where the handler is not built (GFX6, GFX7, GFX12.5, GFX13).
ArrayView<const TrapDumpReg> trap_dump_register_order(const IsaTarget& target);

// Byte offsets of the dump. TMA + 0 holds the buffer descriptor of the dump; the dump itself starts at TMA + 16. The arrays have their
// full size whatever the wave used ("up to 256 VGPRs"): ACO's layout is a fixed structure.
namespace trap_dump {
inline constexpr uint32_t kOffsetInTma = 16;
inline constexpr uint32_t kSavedVgprs = 0;                              // 2 VGPRs x 64 lanes
inline constexpr uint32_t kTtmp0 = kSavedVgprs + 2 * 64 * 4;            // 512
inline constexpr uint32_t kTtmp1 = kTtmp0 + 4;
inline constexpr uint32_t kHwRegs = kTtmp1 + 4;                         // 10 dwords
inline constexpr uint32_t kM0 = kHwRegs + 10 * 4;
inline constexpr uint32_t kExecLo = kM0 + 4;
inline constexpr uint32_t kExecHi = kExecLo + 4;
inline constexpr uint32_t kSgprs = kExecHi + 4;                         // 108 SGPRs
inline constexpr uint32_t kSgprCount = 108;
inline constexpr uint32_t kVgprs = kSgprs + kSgprCount * 4;             // 256 VGPRs x 64 lanes, VGPR-major
inline constexpr uint32_t kVgprCount = 256, kLanes = 64;
inline constexpr uint32_t kLds = kVgprs + kVgprCount * kLanes * 4;      // 16384 dwords
inline constexpr uint32_t kLdsDwords = 16384;
inline constexpr uint32_t kBytes = kLds + kLdsDwords * 4;               // the whole dump
}  // namespace trap_dump

// A read-only view of a dump, every access bounds-checked.
class TrapDumpView {
 public:
  // `tma_area` starts at TMA. Empty when it is shorter than 16 + trap_dump::kBytes or the level has no handler layout.
  [[nodiscard]] static Optional<TrapDumpView> parse(const IsaTarget& target, ConstByteView tma_area);

  uint32_t descriptor_word(uint32_t i) const;   // the dump's buffer descriptor at TMA + 0 (i < 4; 0 otherwise)
  uint32_t ttmp0() const { return dword(trap_dump::kTtmp0); }
  uint32_t ttmp1() const { return dword(trap_dump::kTtmp1); }
  // The register's dword; empty when the level's order has no such register.
  [[nodiscard]] Optional<uint32_t> hw_register(TrapDumpReg reg) const;
  uint32_t m0() const { return dword(trap_dump::kM0); }
  uint64_t exec() const { return dword(trap_dump::kExecLo) | static_cast<uint64_t>(dword(trap_dump::kExecHi)) << 32; }
  [[nodiscard]] Optional<uint32_t> sgpr(uint32_t index) const;
  [[nodiscard]] Optional<uint32_t> vgpr(uint32_t index, uint32_t lane) const;
  [[nodiscard]] Optional<uint32_t> saved_vgpr(uint32_t index, uint32_t lane) const;   // the handler's two temporaries (index 0, 1)
  [[nodiscard]] Optional<uint32_t> lds_dword(uint32_t index) const;
  // TTMP0/TTMP1 decoded (8.2).
  Optional<TrapEntry> entry() const { return decode_trap_entry(target_, ttmp0(), ttmp1()); }

 private:
  TrapDumpView(const IsaTarget& target, ConstByteView tma, ConstByteView dump) : target_(target), tma_(tma), dump_(dump) {}
  // A little-endian dword of the dump at `offset` (callers pass offsets inside trap_dump::kBytes; 0 if not).
  uint32_t dword(uint32_t offset) const;
  IsaTarget target_;
  ConstByteView tma_;      // from TMA
  ConstByteView dump_;     // from TMA + 16, at least trap_dump::kBytes long
};

}  // namespace hardware::amd_isa
