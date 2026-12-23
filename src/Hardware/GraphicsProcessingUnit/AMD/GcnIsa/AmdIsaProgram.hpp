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

// Binding a shader (docs/Hardware/AMD/GcnShaderIsa.md 10.1, 11.1, 11.3, 5.9.9): the hardware stages per level, the program address
// registers (PGM_LO/HI) with the 256-byte and MEM_BASE rules, RSRC1 to RSRC4 of every stage (graphics and compute), the user-data
// registers and the merged-stage pointer registers, and RADV's VGPR_COMP_CNT choices.
//
// Every value is built field by field through the generated register table (AmdIsaRegisters.hpp), so a field that the level's layout lacks
// is refused rather than written into another field. GFX12.5 compute takes the GFX12 layout with the differences of 5.9.9. GFX11.7 and
// GFX13 are refused (NotOnLevel): the register companion has no layout for them (status file, open gaps).
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaRegisters.hpp"

namespace hardware::amd_isa {

// The hardware stages of 11.1. Gs is the legacy GS (GFX6-GFX10.3) or, from GFX9, the merged ES+GS stage (legacy or NGG); Hs is the HS
// (GFX6-8) or the merged LS+HS stage (GFX9+). Vs exists up to GFX10.3, Es and Ls up to GFX8.
enum class HwStage : uint8_t { Ps, Vs, Gs, Es, Hs, Ls, Cs };
const char* hw_stage_name(HwStage stage);

// The register layout that binds `stage` on the target: the database level, or GFX12 for GFX12.5 compute (5.9.9). Empty for GFX11.7 and
// GFX13 and for GFX12.5 graphics.
[[nodiscard]] Optional<RegLevel> layout_level(const IsaTarget& target, HwStage stage);

// Whether the level has the stage (ngg: the GS stage in NGG mode, GFX10+; GFX11+ has only NGG).
[[nodiscard]] bool stage_exists(const IsaTarget& target, HwStage stage, bool ngg);
// GFX9+: the GS and HS stages are merged.
constexpr bool merged_stages(const IsaTarget& target) { return at_least(target, GfxLevel::Gfx9); }

enum class ProgramStatus : uint8_t {
  Ok,
  NotOnLevel,      // the stage, or register programming at all, does not exist on this level
  Misaligned,      // a program address that is not 256-byte aligned
  AddressTooHigh,  // an address above the 48 bits PGM_LO/HI hold
  TooMany,         // VGPRs, SGPRs, user SGPRs, LDS or another count above the level's limit
  NotAllowed,      // a combination the document rules out (WGP mode on NGG above GFX10 or on GFX12.5, wave32 below GFX10, ...)
  Register,        // a field the layout lacks or a value that does not fit (ProgramError says which)
};
const char* program_status_name(ProgramStatus status);

struct ProgramError {
  ShaderReg reg = ShaderReg{};
  RegField field = RegField{};
  RegStatus status = RegStatus::Ok;
};

// The exceptions of RSRC2.EXCP_EN in their logical order (bit n of ShaderProgram::exceptions). Graphics stages place the nine bits in
// their EXCP_EN field (seven bits on GFX6, so the last two cannot be enabled there); compute places bits 0-6 in EXCP_EN and bits 7-8 in
// EXCP_EN_MSB (11.3).
inline constexpr uint16_t kExcpInvalid = 1u << 0, kExcpInputDenormal = 1u << 1, kExcpDivideByZero = 1u << 2, kExcpOverflow = 1u << 3,
                          kExcpUnderflow = 1u << 4, kExcpInexact = 1u << 5, kExcpIntDivideByZero = 1u << 6, kExcpAddressWatch = 1u << 7,
                          kExcpMemoryViolation = 1u << 8;

// What the driver knows about one compiled program, in the units the shader uses. The builder turns it into register fields.
struct ShaderProgram {
  HwStage stage = HwStage::Ps;
  bool ngg = false;                 // Gs: NGG mode (GFX10+; required on GFX11+)
  bool wave32 = false;              // GFX10+
  // RSRC1
  uint16_t vgprs = 1;               // VGPRs the program addresses (v0..v[n-1])
  uint16_t sgprs = 1;               // SGPRs the program addresses (s0..s[n-1]), VCC and the other reserved SGPRs not counted (GFX6-9)
  uint8_t priority = 0;
  uint8_t float_mode = 0;           // FLOAT_MODE: the initial MODE round and denorm bits (5.6)
  bool dx10_clamp = true;           // Mesa sets DX10_CLAMP wherever the layout has it (GFX6 to GFX11.5)
  bool ieee_mode = false;
  bool fp16_overflow = false;
  bool wgp_mode = false;            // GFX10+, not PS, not NGG above GFX10, not GFX12.5
  bool fwd_progress = false;
  bool load_provoking_vtx = false;  // PS, GFX10.3+
  bool flat_scratch_is_nv = false;  // GFX12.5 compute (5.9.9)
  // VGPR_COMP_CNT: Vs/Es/Ls VGPR_COMP_CNT, merged Hs LS_VGPR_COMP_CNT, merged Gs GS_VGPR_COMP_CNT; es_vgpr_comp_cnt is the ES part
  // of the merged Gs (RSRC2). Compute uses tidig_comp_cnt. See the *_comp_cnt helpers below.
  uint8_t vgpr_comp_cnt = 0;
  uint8_t es_vgpr_comp_cnt = 0;
  // RSRC2
  bool scratch = false;
  uint8_t user_sgprs = 0;
  bool trap_present = false;
  uint16_t exceptions = 0;          // kExcp* bits
  uint32_t lds_bytes = 0;           // LDS the stage allocates (PS: the extra LDS)
  bool oc_lds = false;              // off-chip tessellation LDS (OC_LDS_EN)
  bool tg_size_en = false;          // Hs (GFX6-8, GFX10+)
  bool streamout = false;           // Vs: SO_EN
  uint8_t streamout_buffers = 0;    // Vs: SO_BASE0..3_EN as bits 0-3
  uint16_t shared_vgprs = 0;        // GFX10+ wave64: VGPRs shared between the two halves (SHARED_VGPR_CNT, blocks of 8)
  bool tgid_x = false, tgid_y = false, tgid_z = false, tg_size = false;   // Cs
  uint8_t tidig_comp_cnt = 0;       // Cs: work-item ID components minus 1
  bool dynamic_vgpr = false;        // Cs, GFX12 (RSRC2) and GFX12.5 (RSRC3)
  // RSRC3 / RSRC4 (and GFX12.5 compute RSRC3)
  uint32_t cu_mask = 0xFFFFFFFFu;   // CU_EN: bits 0-15 in RSRC3, 16-31 in RSRC4 where the level has it
  uint16_t wave_limit = 0;          // 0: no limit (every bit of WAVE_LIMIT set, RADV's 0x3F)
  uint8_t lock_low_threshold = 0;
  uint8_t group_fifo_depth = 0;
  uint8_t late_alloc = 0;           // Gs: LATE_ALLOC_GS (GFX9+); Vs: SPI_SHADER_LATE_ALLOC_VS.LIMIT (GFX7-GFX10.3)
  uint8_t lds_group_size = 0;       // PS, GFX11+
  bool image_op = false;            // GFX11+
  bool trap_on_start = false, trap_on_end = false;   // GFX11/11.5
  uint32_t code_bytes = 0;          // GFX11+: INST_PREF_SIZE = ceil(code / 128) (10.2); 0 leaves the field 0
  uint8_t named_barriers = 0;       // GFX12.5 compute: 0, 4, 8, 12 or 16
  uint8_t tcp_split = 0;            // GFX12.5 compute: 0-7
  bool didt_throttle = false;       // GFX12.5 compute
};

// The register writes that bind one program: PGM_LO, PGM_HI (when asked), RSRC1, RSRC2, RSRC3 and RSRC4 where the stage has them, and
// SPI_SHADER_LATE_ALLOC_VS for the legacy VS (GFX7 to GFX10.3).
struct ProgramRegisters {
  RegWrite writes[8];
  uint8_t count = 0;
  ArrayView<const RegWrite> view() const { return ArrayView<const RegWrite>(writes, count); }
  // The value written to `reg`, if it is in the set.
  [[nodiscard]] Optional<uint32_t> find(ShaderReg reg) const;
};

// Builds the registers of `program` placed at `address`. PGM_HI is written only when write_pgm_hi is set (10.1: a driver either keeps
// every shader in the window PGM_HI already names or writes it with each PGM_LO).
[[nodiscard]] ProgramStatus build_program_registers(const IsaTarget& target, const ShaderProgram& program, uint64_t address, bool write_pgm_hi,
                                                    ProgramRegisters* out, ProgramError* error = nullptr);

// The register groups of a stage on a level (11.1, 10.1): which PGM and RSRC registers bind it. Absent members are empty.
struct StageRegisters {
  Optional<ShaderReg> pgm_lo, pgm_hi, rsrc1, rsrc2, rsrc3, rsrc4;
  Optional<ShaderReg> user_data;      // the first USER_DATA register (the others follow at 4-byte steps)
};
[[nodiscard]] Optional<StageRegisters> stage_registers(const IsaTarget& target, HwStage stage);

// PGM_LO and PGM_HI values for an address (10.1): address >> 8 and address >> 40. Empty when misaligned or above 48 bits.
struct ProgramAddress {
  uint32_t lo = 0;
  uint32_t hi = 0;
};
[[nodiscard]] Optional<ProgramAddress> program_address(uint64_t address);

// The user-data register of user SGPR `index` of the stage (byte address). Empty when the stage does not exist or the index is above
// the stage's user SGPR limit.
[[nodiscard]] Optional<uint32_t> user_data_address(const IsaTarget& target, HwStage stage, uint32_t index);

// The register pair the hardware loads s0/s1 of a merged stage from (section 7): USER_DATA_ADDR_LO/HI_GS or _HS on GFX9 to GFX10.3,
// SPI_SHADER_PGM_LO/HI_GS or _HS on GFX11 and GFX12. Empty for other stages and levels.
struct RegisterPair {
  uint32_t lo = 0, hi = 0;
};
[[nodiscard]] Optional<RegisterPair> merged_pointer_registers(const IsaTarget& target, HwStage stage);
// The values for that pair: the low and high halves of the 64-bit pointer.
constexpr RegWrite pointer_low(const RegisterPair& pair, uint64_t pointer) { return RegWrite{pair.lo, static_cast<uint32_t>(pointer), ShaderReg{}}; }
constexpr RegWrite pointer_high(const RegisterPair& pair, uint64_t pointer) {
  return RegWrite{pair.hi, static_cast<uint32_t>(pointer >> 32), ShaderReg{}};
}

// The user SGPR limit of a stage: 32 for GFX9+ graphics (USER_SGPR and USER_SGPR_MSB), 63 for GFX12.5 compute (6-bit field), otherwise
// what the 5-bit USER_SGPR field holds (31).
uint32_t max_user_sgprs(const IsaTarget& target, HwStage stage);

// RSRC1.VGPRS for a VGPR count: (VGPRs - 1) / 4 in wave64, / 8 in wave32 (GFX10+), / 16 in wave32 on GFX12.5 (5.9.1).
uint32_t rsrc1_vgpr_granule(const IsaTarget& target, bool wave32);
[[nodiscard]] Optional<uint32_t> rsrc1_vgprs(const IsaTarget& target, bool wave32, uint32_t vgprs);
// RSRC1.SGPRS (GFX6-9): (SGPRs - 1) / 8 with the used SGPRs plus RADV's five reserved ones (2 ring-offset, 3 scratch-offset and VCC),
// at most the wave's maximum; the fixed maximum (96) with the Tonga/Iceland SGPR init bug. 0 from GFX10 (fixed allocation).
[[nodiscard]] Optional<uint32_t> rsrc1_sgprs(const IsaTarget& target, uint32_t sgprs);
// RSRC2.LDS_SIZE (or EXTRA_LDS_SIZE for PS): bytes rounded up to the allocation granule, in the stage's LDS_SIZE units (11.3, 5.9.1).
[[nodiscard]] Optional<uint32_t> lds_size_field(const IsaTarget& target, HwStage stage, uint32_t bytes);

// ---------------------------------------------------------------- VGPR_COMP_CNT choices (11.3, RADV)

// The API stage whose inputs the hardware stage's vertex part loads.
enum class VertexSource : uint8_t { Vertex, TessEval, Mesh };
struct VertexInputsUsed {
  bool instance_id = false;
  bool primitive_id = false;
};
// VGPR_COMP_CNT of a legacy VS (GFX6-GFX10.3), an LS or ES (GFX6-8) and of the vertex part of the merged HS (LS_VGPR_COMP_CNT) and
// GS/NGG (ES_VGPR_COMP_CNT) stages. Empty for a stage or level the document gives no choice for.
[[nodiscard]] Optional<uint8_t> vertex_vgpr_comp_cnt(const IsaTarget& target, HwStage stage, VertexSource source, const VertexInputsUsed& used);
// GS_VGPR_COMP_CNT (GFX9 to GFX12): GFX9-11 3 for the invocation ID, 2 for the primitive ID, 1 for vertex offsets 2/3, else 0; GFX12 2
// for primitives of 4 or more vertices, 1 for the primitive ID, else 0; mesh shaders 0.
struct GsInputsUsed {
  bool invocation_id = false;
  bool primitive_id = false;
  bool vertex_offsets_2_3 = false;   // GFX9-11
  bool four_or_more_vertices = false;   // GFX12 (vertex offsets 3-5 in v2)
  bool mesh = false;
};
[[nodiscard]] Optional<uint8_t> gs_vgpr_comp_cnt(const IsaTarget& target, const GsInputsUsed& used);

}  // namespace hardware::amd_isa
