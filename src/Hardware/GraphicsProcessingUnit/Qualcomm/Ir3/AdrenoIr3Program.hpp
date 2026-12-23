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

// What the command stream must say to the hardware about one compiled ir3 shader (docs/Hardware/Qualcomm/Ir3ShaderIsa.md sections 5.3,
// 5.4, 9, 10, 11.3.3, 11.3.5 and 11.6), as register writes and load-state packet bodies handed to a sink:
//
// - the per-stage program registers of A6xx-A8xx (5.4): CNTL_0 (footprints, branch stack, thread mode and size, merged registers, early
//   preamble), CONFIG, INSTR_SIZE, BASE, PROGRAM_COUNTER_OFFSET, the PVT_MEM_* registers and the stage's CONST_CONFIG (constlen);
// - the HS and GS CNTL_1 local-memory values (5.4) and the compute registers (11.3.5): CS CNTL_1, the work-group id and local id
//   registers, the wave size fields and the A6xx gen4 copy in HLSQ_CS_CTRL_REG1;
// - the bindless base descriptors (11.6);
// - the load sequence of section 10: the CP_LOAD_STATE6 body (dword 0, the source address, the data), the A6xx instruction-cache
//   preload, the immediates cut at constlen, the UBO descriptor of the appended constant data, the A6xx shared-constant sequence of 5.3;
// - the A3xx-A5xx code load (CP_LOAD_STATE, CP_LOAD_STATE4).
//
// The packet headers (PM4 type 7) belong to the command-stream unit (docs/Hardware/Qualcomm/AdrenoCommandStream.md): this unit hands
// the sink the opcode and the payload dwords, and the family unit frames them. Register writes carry a mask: where this unit owns only
// some fields of a register (SP_MODE_CNTL, the A7xx SP_PS_WAVE_CNTL), the family unit merges them with its own fields.
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Layout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Operands.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_ir3 {

// Where register writes and load-state packets go. Implemented by the family unit (it writes PM4 packets) and by test doubles.
class AdrenoIr3StateSink {
 public:
  // A register write of `value` to the dword offset `offset`; only the bits in `mask` are this unit's (0xffffffff: the whole register).
  [[nodiscard]] virtual bool write_register(uint32_t offset, uint32_t value, uint32_t mask) = 0;
  // A load-state packet: `opcode` (CP_LOAD_STATE 0x30, CP_LOAD_STATE6_GEOM 0x32, CP_LOAD_STATE6_FRAG 0x34, CP_LOAD_STATE6 0x36) and the
  // payload dwords that follow the header. False when the sink cannot take it (out of space): the sequence stops there.
  [[nodiscard]] virtual bool load_state(uint8_t opcode, ArrayView<const uint32_t> payload) = 0;

 protected:
  ~AdrenoIr3StateSink() = default;
};

enum class ProgramStatus : uint8_t {
  Ok,
  WrongGeneration,      // the registers or packets do not exist on the chip's generation
  FieldOverflow,        // a value does not fit its register field
  Misaligned,           // an address below the required alignment
  NotSupported,         // a mode the chip lacks (double wave, early preamble, shared constants after A6xx)
  BadArgument,          // a stage that has no such register, an empty or inconsistent input
  SinkRefused,          // the sink refused a write or a packet
};
const char* program_status_name(ProgramStatus status);

// --- 5.4 per-stage program registers (A6xx-A8xx) -------------------------------------------------------------------------------------------

struct StageProgram {
  Stage stage = Stage::Vertex;
  uint32_t full_footprint = 0;      // RegisterFootprint::full_footprint()
  uint32_t half_footprint = 0;      // RegisterFootprint::half_footprint()
  uint32_t branch_depth = 0;        // the maximum nesting of divergent branches (BRANCHSTACK = branch_stack_field(depth))
  bool single_thread_mode = false;  // THREADMODE 1
  bool double_wave = false;         // fragment and compute: 128-fiber waves (chips with double wave size only)
  bool early_preamble = false;      // EARLYPREAMBLE (chips with an early preamble)
  bool compute_round_robin = false; // compute: COMPUTERRMODEEN (the shader needs fair wave scheduling)
  uint32_t instrlen = 0;            // INSTR_SIZE (ObjectLayout::instrlen), at least 1
  uint64_t code_address = 0;        // SP_xS_BASE: 128-byte (one instrlen unit) aligned, as Mesa places it (section 9.1)
  uint32_t entry_offset = 0;        // PROGRAM_COUNTER_OFFSET, in instructions
  PrivateMemory private_memory;     // private_memory(); all zero when the shader has none
  uint32_t hw_stack_size = 0;       // HWSTACKSIZEPERTHREAD (hw_stack_size_per_thread())
  uint64_t private_address = 0;     // SP_xS_PVT_MEM_BASE, 32-byte aligned; 0 when there is no private memory
  bool bindless_tex = false, bindless_samp = false, bindless_uav = false, bindless_ubo = false;
  uint32_t ntex = 0, nsamp = 0, nuav = 0;   // highest non-bindless index used + 1
  uint32_t constlen = 0;            // vec4, as constlen() returned it (a multiple of 4)
};

// Writes the stage's program registers in the order of section 10 step 1: CNTL_0, CONFIG, INSTR_SIZE, BASE (two dwords),
// PROGRAM_COUNTER_OFFSET, PVT_MEM_PARAM, PVT_MEM_BASE (two dwords), PVT_MEM_SIZE, PVT_MEM_STACK_OFFSET, then CONST_CONFIG. A6xx-A8xx only.
[[nodiscard]] ProgramStatus write_stage_program(const ChipInfo& chip, const StageProgram& program, AdrenoIr3StateSink& sink);

// The SP_xS_CNTL_0 value alone (for tests and for callers that build their own sequence).
[[nodiscard]] ProgramStatus stage_cntl0(const ChipInfo& chip, const StageProgram& program, uint32_t* value);

// --- 5.4 HS and GS CNTL_1 ----------------------------------------------------------------------------------------------------------------

struct HullLocalMemory {
  uint32_t control_points = 0;      // input control points per patch (cp)
  uint32_t output_vertices = 0;     // output control points
  uint32_t vs_output_dwords = 0;    // VS output size in dwords
  bool tess_use_shared = false;     // the chip links VS -> HS through shared memory (the divisor is the output vertex count alone)
};
// SP_HS_CNTL_1: the local memory one wave's patches take, in 256-byte units:
// ceil(patches_per_wave * cp * vs_out * 4 / 256), patches_per_wave = min(16384 / (cp * vs_out * 4), 64 / max(cp, output vertices)).
[[nodiscard]] Optional<uint32_t> hs_cntl1(const HullLocalMemory& input);
// SP_GS_CNTL_1: the previous stage's output size in dwords, 63 when it is exactly 64 and 64 when it is larger.
[[nodiscard]] Optional<uint32_t> gs_cntl1(uint32_t previous_output_dwords);

// --- 11.3.5 compute registers -----------------------------------------------------------------------------------------------------------

struct ComputeRegisters {
  uint32_t shared_bytes = 0;        // work-group shared memory
  uint32_t constlen = 0;            // vec4 (for CONSTANTRAMMODE)
  uint8_t work_group_id_regid = kRegNotUsed;   // WGIDCONSTID: x, y, z in three consecutive components (a GPR, or 0xfc)
  uint8_t local_id_regid = kRegNotUsed;        // LOCALIDREGID: x, y, z
  bool double_wave = false;         // 128-fiber waves (chips with double wave size)
};
// SP_CS_CNTL_1 (SHARED_SIZE, CONSTANTRAMMODE), the work-group id and local id registers (SP_CS_CONST_CONFIG_0 on A6xx, SP_CS_WIE_CNTL_0
// from A6xx gen4, both on gen4), the wave-size fields (SP_CS_WGE_CNTL, SP_CS_WIE_CNTL_1; THREAD128 on chips without double wave size,
// whose compute wave size comes from the fragment setting), HLSQ_CS_CTRL_REG1 on A6xx gen4, and on A7xx the THREAD64 of SP_PS_WAVE_CNTL
// (field only). The CS CNTL_0 is part of write_stage_program().
[[nodiscard]] ProgramStatus write_compute_registers(const ChipInfo& chip, const ComputeRegisters& compute, AdrenoIr3StateSink& sink);

// --- 11.6 bindless base descriptors --------------------------------------------------------------------------------------------------------

// SP_CS_BINDLESS_BASE[set] (compute) or SP_GFX_BINDLESS_BASE[set] (graphics), and on A6xx also the HLSQ mirror: ADDR in bits 63:2,
// DESC_SIZE in 1:0 (descriptor stride 2 << DESC_SIZE dwords; 1 = 16 bytes, 3 = 64 bytes). Sets 0-4 on A6xx, 0-7 later. The address must be
// 64-byte aligned (the alignment both open drivers use; the field allows 4, untested, section 19).
[[nodiscard]] ProgramStatus write_bindless_base(const ChipInfo& chip, bool compute, uint32_t set, uint64_t address, uint32_t desc_size,
                                                AdrenoIr3StateSink& sink);

// --- 10 load-state packets -------------------------------------------------------------------------------------------------------------

inline constexpr uint8_t kOpLoadState = 0x30;        // CP_LOAD_STATE (A3xx) and CP_LOAD_STATE4 (A4xx, A5xx)
inline constexpr uint8_t kOpLoadState6Geom = 0x32;
inline constexpr uint8_t kOpLoadState6Frag = 0x34;
inline constexpr uint8_t kOpLoadState6 = 0x36;

enum class StateType6 : uint8_t { Shader = 0, Constants = 1, Ubo = 2, Uav = 3 };
enum class StateSource6 : uint8_t { Direct = 0, Bindless = 1, Indirect = 2, FromUbo = 3 };
inline constexpr uint8_t kStateBlock6Uav = 0xe, kStateBlock6CsUav = 0xf;
constexpr uint8_t state_block6_shader(Stage stage) { return static_cast<uint8_t>(0x8 + static_cast<uint8_t>(stage)); }
constexpr uint8_t state_block6_texture(Stage stage) { return static_cast<uint8_t>(static_cast<uint8_t>(stage)); }
// CP_LOAD_STATE6_GEOM for VS/HS/DS/GS, CP_LOAD_STATE6_FRAG for FS and CS.
constexpr uint8_t load_state6_opcode(Stage stage) { return stage >= Stage::Fragment ? kOpLoadState6Frag : kOpLoadState6Geom; }

// CP_LOAD_STATE6 dword 0: DST_OFF[13:0], STATE_TYPE[15:14], STATE_SRC[17:16], STATE_BLOCK[21:18], NUM_UNIT[31:22]. Empty when a value
// does not fit.
[[nodiscard]] Optional<uint32_t> load_state6_dword0(uint32_t dst_off, StateType6 type, StateSource6 source, uint8_t block, uint32_t num_unit);

// The A6xx UBO descriptor (two dwords): the address in bits 0-48, the size in vec4 in bits 49-63. Empty for an address above 49 bits
// or a size above 15 bits.
struct UboDescriptor {
  uint32_t dword0 = 0;
  uint32_t dword1 = 0;
};
[[nodiscard]] Optional<UboDescriptor> ubo_descriptor(uint64_t address, uint32_t size_vec4);

struct ShaderLoad {
  Stage stage = Stage::Vertex;
  uint64_t code_address = 0;              // SP_xS_BASE (the preload source)
  uint32_t instrlen = 0;
  uint32_t constlen = 0;                  // vec4: nothing is loaded at or above it
  uint32_t immediates_offset = 0;         // vec4 offset of the first immediate (section 11.6)
  ArrayView<const uint32_t> immediates;   // dwords; a short last vec4 is padded with zeroes
  // The constant data appended to the object (section 9.1): when const_data_vec4 is not 0, one UBO descriptor is loaded into slot
  // const_data_ubo pointing at code_address + const_offset.
  uint32_t const_offset = 0;
  uint32_t const_data_vec4 = 0;
  uint32_t const_data_ubo = 0;
};

// The A6xx-A8xx load sequence of section 10, steps 2-4: the instruction-cache preload (A6xx only, NUM_UNIT = min(instrlen, cache size)),
// the immediates (not on A7xx gen3 and A8xx, whose preamble loads its own constants), and the UBO descriptor of the constant data.
[[nodiscard]] ProgramStatus write_shader_load(const ChipInfo& chip, const ShaderLoad& load, AdrenoIr3StateSink& sink);

// One CP_LOAD_STATE6_* of constants at a vec4 offset, direct (section 10 step 5), cut at constlen like the immediates.
[[nodiscard]] ProgramStatus write_constants(const ChipInfo& chip, Stage stage, uint32_t offset_vec4, uint32_t constlen,
                                            ArrayView<const uint32_t> dwords, AdrenoIr3StateSink& sink);

// The A6xx shared constants of section 5.3 (c504-c511 of every stage): SP_UPDATE_CNTL with the shared-constant bit, HLSQ_SHARED_CONSTS
// ENABLE, SP_MODE_CNTL.SHARED_CONSTS_ENABLE (field only), then CP_LOAD_STATE6 (graphics, constants) or CP_LOAD_STATE6_FRAG (compute,
// state type UBO), block SB6_UAV, direct, DST_OFF and NUM_UNIT in dwords with DST_OFF a multiple of 16. A6xx only.
[[nodiscard]] ProgramStatus write_shared_constants(const ChipInfo& chip, bool compute, uint32_t dst_dword, ArrayView<const uint32_t> dwords,
                                                   AdrenoIr3StateSink& sink);

// The A7xx+ replacement of shared constants (section 5.3): the command stream writes the values into SP_SHARED_CONSTANT_GFX[n] (A7xx: 64
// dwords from 0xab40; A8xx: 128 dwords from 0xab30) with plain register writes, and the preamble copies them with stsc. `first_dword` is
// the index of the first value in that store. NotSupported before A7xx (A6xx uses write_shared_constants()), FieldOverflow past the end.
inline constexpr uint32_t kSpSharedConstantGfxA7 = 0xab40, kSpSharedConstantGfxA7Count = 64;
inline constexpr uint32_t kSpSharedConstantGfxA8 = 0xab30, kSpSharedConstantGfxA8Count = 128;
[[nodiscard]] ProgramStatus write_shared_constant_store(const ChipInfo& chip, uint32_t first_dword, ArrayView<const uint32_t> dwords,
                                                        AdrenoIr3StateSink& sink);

// SP_MODE_CNTL.CONSTANT_DEMOTION_ENABLE (A6xx+, section 5.3), field only: set, a half constant operand hcN.c reads the 32-bit cN.c and
// converts it; clear, it reads 16 bits of the packed file. Mesa sets it, and a compiler that narrows 32-bit constants through half
// operands of float instructions needs it set. WrongGeneration before A6xx (the field does not exist there).
[[nodiscard]] ProgramStatus write_constant_demotion(const ChipInfo& chip, bool enable, AdrenoIr3StateSink& sink);

// The alias.rt output-to-constant registers (A7xx gen3+, section 5.3): SP_PS_OUTPUT_CONST_CNTL.ENABLED (set when any component is
// aliased) and SP_PS_OUTPUT_CONST_MASK, one 4-bit component mask per render target (RTn at bits 4n+3:4n). A mask above 0xf is
// FieldOverflow.
[[nodiscard]] ProgramStatus write_output_const_alias(const ChipInfo& chip, const uint8_t (&rt_component_masks)[8], AdrenoIr3StateSink& sink);

// The A3xx-A5xx code load of section 10: CP_LOAD_STATE (A3xx: block VS 4 / GS 5 / FS 6 / CS 7, SS_INDIRECT, ST_SHADER in dword 1's low
// bits) or CP_LOAD_STATE4 (A4xx, A5xx: SB4_xS_SHADER, SS4_INDIRECT, ST4_SHADER, the high address dword on A5xx), NUM_UNIT = instrlen.
// The address must be 32-byte aligned (the A5xx vendor sample shows no more is needed, section 9.1). A3xx has no HS/DS stages.
[[nodiscard]] ProgramStatus write_legacy_shader_load(const ChipInfo& chip, Stage stage, uint64_t code_address, uint32_t instrlen,
                                                     AdrenoIr3StateSink& sink);

}  // namespace hardware::adreno_ir3
