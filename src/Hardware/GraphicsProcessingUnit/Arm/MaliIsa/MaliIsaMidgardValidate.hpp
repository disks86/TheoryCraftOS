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

// The rules of a Midgard (v4, v5) program beyond its encoding (docs/Hardware/Arm/MaliShaderIsa.md sections 5.1, 7, 11.2 and 16), checked over the
// bundles of a program in address order, and what the renderer state needs to know about the program:
//
// - tags: writeout tags 12 to 15 exactly on bundles with a writeout or tile-buffer wait branch, the plain tags on NO_UPPER_ALU chips (7.1, 16);
// - branches: jump and conditional targets on a bundle start with that bundle's tag, the tile-buffer wait and the writeout branch looping on
//   their own bundle, no unconditional extended branch (7.5), discard only in fragment shaders, writeout only in fragment and blend shaders;
// - conditions: a branch reads r31 written in its own bundle by SMUL or VADD, a scalar csel by SADD, a vector csel by VMUL, a scalar condition
//   written to component w, one condition-consuming operation per bundle (7.2);
// - writeout bundles: SADD writes the argument to r1.z and VADD writes r1.w, nothing else writes r1 (11.2);
// - ALU: no inline immediate in 8-bit and 64-bit modes, a bundle that reads r26 carries its constants (7.2, 7.3);
// - load/store: no LD_TILEBUFFER on v4, no typed tile buffer loads on BROKEN_BLEND_LOADS chips, LD_SPECIAL only with a documented selector and
//   index register 7, no ST_SPECIAL, colour packing or trap (no source documents them), at most 2 x 128 bits of pipeline registers per bundle
//   (7.6, 11.2, 16);
// - texture: the coordinate register written before the operation, which on INTERPIPE_REG_ALIASING chips is r26/r27 and not r28/r29 (7.7, 16);
// - registers: no write to a pushed uniform, only work registers below the work register count, at most 8 registers in a blend shader (5.1).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardBundle.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::mali_isa::midgard {

enum class MidgardStage : uint8_t { Vertex, Fragment, Blend, Compute };

struct MidgardValidateOptions {
  uint32_t quirks = 0;   // the chip's quirk:: bits (MaliIsaGpuId.hpp)
  MidgardStage stage = MidgardStage::Compute;
  uint32_t uniforms = 0;   // vec4 uniforms pushed into registers (0 to 16)
};

enum class MidgardRule : uint8_t {
  None,
  NotEncodable,            // a bundle does not pack
  WriteoutTag,             // a writeout or tile wait branch without a writeout tag, or a writeout tag without one
  NoUpperAluTag,           // a writeout tag on a NO_UPPER_ALU chip
  BranchTarget,            // a jump or conditional branch that does not land on a bundle start
  BranchTag,               // the branch's tag is not its target's
  UnconditionalExtended,   // the extended unconditional branch is unreliable: use a conditional one with "always"
  SelfLoop,                // a tile wait or writeout branch that does not branch to its own bundle
  Stage,                   // discard outside fragment shaders, writeout or tile wait outside fragment and blend shaders
  ConditionMissing,        // a condition consumer without an r31 write in its bundle
  ConditionStage,          // r31 written by the wrong pipeline stage for its consumer
  ConditionComponent,      // a scalar condition not written to r31.w
  TwoConditions,           // two condition-consuming operations in one bundle
  WriteoutRegister,        // an r1 write in a writeout bundle other than SADD r1.z and VADD r1.w
  WriteoutArgument,        // a writeout bundle without the SADD r1.z and VADD r1.w writes
  ImmediateMode,           // an inline immediate in an 8-bit or 64-bit vector operation
  ConstantsMissing,        // a source reads r26 and the bundle has no constants
  TileBufferOpcode,        // LD_TILEBUFFER on a chip without it
  BrokenBlendLoad,         // a typed tile buffer load on a BROKEN_BLEND_LOADS chip
  SpecialSelector,         // LD_SPECIAL with an undocumented selector or index register, or ST_SPECIAL
  UndocumentedOpcode,      // PACK/UNPACK_COLOUR or trap
  PipelineBudget,          // a load/store bundle reading more than 2 x 128 bits of r26/r27
  TextureInput,            // a texture operation whose coordinate register nothing wrote before
  UniformWrite,            // a write to a pushed uniform register
  WorkRegister,            // a register outside the work and uniform ranges
  BlendRegister,           // a blend shader using r8 or above
};
const char* midgard_rule_name(MidgardRule rule);

struct MidgardValidateResult {
  MidgardRule rule = MidgardRule::None;
  uint32_t bundle = 0;
  uint8_t item = 0;   // the ALU unit (AluUnit), 5 for the branch, or the load/store word
};

[[nodiscard]] MidgardValidateResult validate_program(ArrayView<const Bundle> bundles, const MidgardValidateOptions& options);

// The registers a texture operation reads its coordinates from and writes its result to (section 7.7, quirk INTERPIPE_REG_ALIASING).
uint8_t texture_input_register(const TextureWord& word, uint32_t quirks);
uint8_t texture_output_register(const TextureWord& word, uint32_t quirks);

// What the renderer state takes from the program (section 11.1, Midgard).
struct MidgardProgramInfo {
  uint32_t registers = 0;        // bit n for each rn of r0 to r23 the program reads or writes
  uint32_t work_registers = 0;   // the work register count field
  bool reads_tile_buffer = false;
  bool writes_depth = false;     // r1.x written outside the writeout bundle
  bool writes_stencil = false;   // r1.y
  bool discards = false;
  bool writes_out = false;       // has a writeout branch
};
// Empty when the program uses a register outside the work and uniform ranges.
[[nodiscard]] Optional<MidgardProgramInfo> analyze_program(ArrayView<const Bundle> bundles, const MidgardValidateOptions& options);

}  // namespace hardware::mali_isa::midgard
