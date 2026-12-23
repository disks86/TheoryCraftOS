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

// The Bifrost (v6, v7: Mali-G71 to G52) shader back end (docs/Hardware/DriverArchitecture.md 4.4): TGSI vertex and fragment programs into
// Bifrost clauses, following docs/Hardware/Arm/MaliShaderIsa.md sections 5.2, 8 and 11 and the encodings of MaliShaderIsa.Bifrost.md. The Mali
// Bifrost family unit calls it from create_shader_module and programs its renderer state from ShaderMetadata and the target words named below.
//
// How a program is compiled:
//
//   1. Lowering. Each TGSI instruction becomes scalar operations on virtual registers (one per TEMP component, a block of four for each IN and
//      OUT register, whose messages read or write them as staging registers). Constants are FAU uniforms (CONST[i].c is 32-bit FAU word 4i + c,
//      64-bit slot 2i + c / 2), immediates embedded constants of the clause. An operation reads at most one 64-bit FAU value (a uniform slot, a
//      special value, or one embedded constant holding up to two 32-bit values) and at most three registers (the register block's ports); a
//      source that does not fit goes into a register first. Zero is the FMA unit's `zr` source where the operation runs there.
//   2. Dead code: an operation whose result nothing reads is removed.
//   3. Register allocation: linear scan over live intervals in program order (TGSI has no loops). The pool is r0 to r47 (r48 is the BLEND link
//      register, the preloads sit above). Values live across a BLEND (which may call a blend shader that clobbers r0 to r15) stay out of r0 to r15.
//      Nothing is spilled: more than 48 values live at once is TooLarge.
//   4. Clauses. One operation per tuple, in its FMA or ADD half (the FMA half is tried first; the other half is a NOP), up to eight tuples per
//      clause. A result is written by the next tuple's register block (section 8.4); the tuple right after it reads it through the passthrough T0
//      or T1, later tuples through a register (a source that cannot take a passthrough gets a NOP tuple in between). Every message instruction
//      (and DISCARD.f32) is the last tuple of its clause, signals slot 0, and the next clause waits for it, so no message is ever pending across
//      a clause boundary (the scoreboard of section 8.3 is trivially kept). BLEND and ATEST get the slot 6/7 waits from every predecessor; on v6
//      a NOP clause carries them when the first clause needs them, on v7 the renderer state does (bifrost_target::kRendererStateWaitBits).
//      Branches (BRANCHZ.i32, the offset in the high word of an embedded constant, relative to the clause) end their clause; every clause that
//      ends a block has unconditional reconvergence (flow 2), the others flow 3, the last one flow 0. Every program is checked by
//      validate_program() and laid out by layout_program() (128 bytes of prefetch padding).
//
// Interface with the device (the conventions the Bifrost family unit must keep):
//
//   - Vertex inputs: IN[k] is LD_ATTR_IMM.v4.f32 of attribute k (k < 16), indexed by the preloaded vertex ID (r61) and instance ID (r62).
//     VERTEXID and INSTANCEID are r61 and r62 (integers; the vertex ID is zero-based on Bifrost, section 11.1).
//   - Vertex outputs: each output is LEA_ATTR(_IMM).auto of varying record bifrost_varying_record() (vertex ID r61, instance ID r62), then
//     ST_CVT.v4 (ST_CVT of x only for PSIZE) of the four components with the address and conversion descriptor LEA_ATTR returned (section 11.3).
//     Record 0 is the position, records 1 to 35 the linked varyings (location + 1, the locations of MaliIsaValhallBackend.hpp: GENERIC[0..31] 0 to
//     31, COLOR[0..1] 32 and 33, FOG 34), record 36 the point size. The device's varying descriptors must be laid out with these indices.
//   - Fragment inputs: a linked varying is LD_VAR(_IMM).v4.f32.center.store of the same record index (flat inputs LD_VAR_FLAT(_IMM).v4.auto);
//     POSITION is gl_FragCoord (x, y from the r59 pixel position plus 0.5, z and w from LD_VAR_SPECIAL frag_z and frag_w); FACE is +1.0
//     front-facing and -1.0 back-facing in x (r58 bit 0), 0 in y, z and w.
//   - Fragment outputs: ATEST with the coverage r60, the alpha of COLOR[0] (1.0 without one) and the ATEST datum; POSITION.z through
//     ZS_EMIT.z; then one BLEND (f32 colour in four staging registers, the coverage, blend descriptor <target> from the FAU) per render target,
//     COLOR[i] to target i, or COLOR[0] to targets 0 to ShaderOptions::color_targets - 1 with FS_COLOR0_WRITES_ALL_CBUFS. BLEND writes the return
//     address into r48 (section 11.1).
//   - Uniforms: ShaderBinary::uniforms lists the 32-bit FAU words in push order (CONST[i].c at 4i + c); at most 32 rows (64 FAU slots).
//   - Textures: TEX, TXB and TXL of SAMP[n] are TEXC with the descriptor bifrost_texc_descriptor(n, ...): sampler n and texture n of the
//     tables the family unit binds; 1D, 2D, 3D, 1D array and 2D array targets.
//
// What is not compiled (ShaderError::Unsupported with a message; see docs/Hardware/Status/Arm/MaliIsa.md): cube textures, TXB in a vertex
// program, and on Mali-G71 (NO_FP32_TRANSCENDENTALS) RCP, RSQ, SQRT, DIV, EX2, LG2 and POW (the approximation sequences that replace FRCP.f32, FRSQ.f32 and
// FEXP.f32 there are not described); compute (TGSI has no compute programs); a program that is not standalone. LG2, SIN and COS are arithmetic
// sequences (MaliIsaMathSequences.hpp), not the table instructions; SIN and COS run on G71 too.
//
// Reentrant: compile() keeps no state between calls. Nothing is computed in floating point (immediates stay bit patterns).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Utility/Optional.hpp"

namespace hardware::mali_isa {

namespace bifrost_link {
inline constexpr uint32_t kPositionRecord = 0;       // vertex: the position
inline constexpr uint32_t kFirstLinkedRecord = 1;    // GENERIC[0..31] 1 to 32, COLOR[0..1] 33 and 34, FOG 35
inline constexpr uint32_t kLinkedRecords = 35;
inline constexpr uint32_t kPointSizeRecord = 36;     // vertex: the point size (x)
inline constexpr uint32_t kRecords = 37;
inline constexpr uint32_t kMaxAttributes = 16;       // IN[0..15], LD_ATTR_IMM attribute 0 to 15
inline constexpr uint8_t kVertexIdRegister = 61, kInstanceIdRegister = 62;
}  // namespace bifrost_link

// The varying record of a linked GENERIC, COLOR or FOG varying (1 + its location). Empty for anything else.
[[nodiscard]] Optional<uint32_t> bifrost_varying_record(gcn::TgsiSemantic semantic, uint32_t index);

// The 32-bit texture operation descriptor (section 8.8) of the TEXC the back end emits for SAMP[sampler]: immediate indices (sampler index
// `sampler` in bits 3:0, texture index `sampler` in bits 10:4: the family unit puts SAMP[n]'s sampler and texture descriptors at index n of its
// sampler and texture tables), op 7 (sample), `dimension` (1 1D, 2 2D, 3 3D), the LOD mode (bifrost_texc::kLod* below), `array` (an array index in the
// staging registers), result format 4 (f32, no clamp) and write mask 0xF.
namespace bifrost_texc {
inline constexpr uint32_t kLodExplicit = 4;   // TXL: the 8.8 LOD in a staging register
inline constexpr uint32_t kLodBias = 5;       // TXB: the 8.8 bias (low 16 bits; high 16 bits, the lower clamp, zero) in a staging register
inline constexpr uint32_t kLodZero = 6;       // vertex TEX: level 0
inline constexpr uint32_t kLodComputed = 7;   // fragment TEX: from the quad's derivatives
inline constexpr uint32_t kOpSample = 7;
inline constexpr uint32_t kFormatF32 = 4;
}  // namespace bifrost_texc
[[nodiscard]] uint32_t bifrost_texc_descriptor(uint32_t sampler, uint32_t dimension, uint32_t lod_mode, bool array);

// ShaderMetadata::target words of this back end.
namespace bifrost_target {
inline constexpr uint32_t kGpuId = 0;                   // the 32-bit GPU_ID compiled for
inline constexpr uint32_t kArchitecture = 1;            // the instruction-table architecture (major << 4 | minor; Mali-G71 is 0x61)
inline constexpr uint32_t kPreloadBits = 2;             // the renderer state preload bits (abi::bifrost_preload_bits)
inline constexpr uint32_t kFauSlots = 3;                // the uniform count: 64-bit FAU slots pushed
inline constexpr uint32_t kRegistersUsed = 4;           // bit mask of r0 to r31 read or written
inline constexpr uint32_t kRegistersUsedHigh = 5;       // the same for r32 to r63
inline constexpr uint32_t kFlags = 6;                   // kFlag* below
inline constexpr uint32_t kFirstClauseWaits = 7;        // slots (bit 6, bit 7) the first clause waits for
inline constexpr uint32_t kRendererStateWaitBits = 8;   // v7: renderer state properties bits 30 and 31 for those waits (v6: 0, a NOP clause waits)
inline constexpr uint32_t kVaryingRecords = 9;          // the highest varying record read or written + 1
inline constexpr uint32_t kAttributeCount = 10;         // vertex: the highest attribute read + 1
inline constexpr uint32_t kClauses = 11;                // clauses in the program
inline constexpr uint32_t kTuples = 12;                 // tuples in the program (NOP tuples included)

inline constexpr uint32_t kFlagDiscards = 1;            // fragment: may discard (KILL, KILL_IF)
inline constexpr uint32_t kFlagWritesDepth = 2;         // fragment: ZS_EMIT of the depth
inline constexpr uint32_t kFlagFlatVaryings = 4;        // fragment: reads flat varyings
inline constexpr uint32_t kFlagBlend = 8;               // fragment: BLEND (the blend descriptors are read)
inline constexpr uint32_t kFlagFragCoord = 16;          // fragment: reads gl_FragCoord
inline constexpr uint32_t kFlagFrontFacing = 32;        // fragment: reads the facing
inline constexpr uint32_t kFlagPointSize = 64;          // vertex: writes the point size record
inline constexpr uint32_t kFlag32Registers = 128;       // v7: the program fits the 32-register allocation (r0 to r15 and r48 to r63 only)
inline constexpr uint32_t kFlagTextures = 256;          // samples textures (TEXC; ShaderMetadata::samplers_used names the SAMP indices)
}  // namespace bifrost_target

class MaliIsaBifrostBackend final : public gpu::IShaderBackend {
 public:
  // `gpu_id`: the 32-bit GPU_ID register of a Bifrost chip of section 1 (Mali-G71 0x6000xxxx, G72 0x6201xxxx, G51 0x7000xxxx, G31 0x7003xxxx,
  // G76 0x7201xxxx, G52 0x7202xxxx and 0x7402xxxx; the low 16 bits, the version, are ignored). Another value makes supports() false and
  // compile() return BadArgument.
  MaliIsaBifrostBackend(allocators::IAllocator& allocator, uint32_t gpu_id) : allocator_(allocator), gpu_id_(gpu_id) {}

  const char* name() const override;
  bool supports(gpu::ShaderBackendStage stage) const override;
  // ShaderOptions::target_revision: 0 for the GPU given to the constructor, or another Bifrost GPU_ID.
  [[nodiscard]] gpu::ShaderError compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const override;

 private:
  allocators::IAllocator& allocator_;
  uint32_t gpu_id_;
};

}  // namespace hardware::mali_isa
