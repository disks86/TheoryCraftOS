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

// The Valhall (v9 to v14) shader back end (docs/Hardware/DriverArchitecture.md 4.4): TGSI vertex and fragment programs into Valhall machine code,
// following docs/Hardware/Arm/MaliShaderIsa.md sections 9 and 11 and the encodings of its companion files. The Mali family units (MaliValhallJm,
// MaliCsf) call it from create_shader_module and program their descriptors from ShaderMetadata and the target words named below.
//
// How a program is compiled:
//
//   1. Lowering. Each TGSI instruction becomes scalar Valhall operations on virtual registers: one per TEMP component, a block of four for each
//      OUT register (the BLEND colour and the varying stores read it as their staging registers), one block of four per IN register. Constants
//      are FAU uniforms (CONST[i].c is 32-bit FAU word 4i + c), immediates small constants where the table of section 9.5 has the value, else
//      MOV_IMM. An arithmetic instruction reads at most one value that is not a register (a uniform, a special value or a small constant), so
//      the FAU limits of section 9.5 hold on every architecture; every word is checked by validate_instruction() all the same.
//   2. Dead code. For a vertex program two variants are built (section 11.3: v9 to v11 need them, and v12 and later still run them): the
//      position shader, which stores only the position, and the varying shader, which stores only the generic varyings. Code no store needs is
//      removed from each.
//   3. Register allocation. Linear scan over live intervals in program order. TGSI has no loops, so every path visits the instructions in
//      address order and an interval from the first to the last mention of a value is exact enough. The pool is r0 to r47: r48 is the blend
//      link register, r49 to r63 hold the preloads (section 11.1). Values live across a BLEND that may call a blend shader stay out of r0 to r15.
//      Nothing is spilled: a program with more than 48 values live at once is TooLarge.
//   4. Flow. The words go through schedule_flow() (waits, message slots, reconverge, discard, end) and layout_program() (padding).
//
// Interface with the device (the conventions a family unit must keep):
//
//   - Vertex inputs: IN[i] (not VERTEXID or INSTANCEID) is LD_ATTR_IMM attribute i of resource table kAttributeTable, indexed by the vertex ID
//     (r60) and instance ID (r61), read as f32. VERTEXID and INSTANCEID are the preloaded r60 and r61 (integers).
//   - Vertex outputs: POSITION is a 16-byte STORE at offset 0 of the position FIFO entry (resource table 61 index 0, ISTREAM); a GENERIC,
//     COLOR or FOG output is a 16-byte STORE at varying_location() x 16 of the varying buffer (table 61, index varying::varying_buffer_index(),
//     ESTREAM), both addressed by LEA_BUF_IMM of the preloaded internal vertex index r59. The varying record is target word kVaryingBytes long.
//   - Fragment inputs: the same location x 16 read with LD_VAR_BUF_IMM (src_f32, center, update store; flat inputs src_flat32, or on v14
//     LD_VAR_BUF_FLAT_IMM) while the offset is below the architecture's limit (256 bytes on v9 and v10), else LD_VAR_IMM / LD_VAR_FLAT_IMM of
//     varying index = location in table 61 (kFlagAttributeVaryings: the device builds those Attribute descriptors). POSITION is gl_FragCoord
//     (x, y from the r59 pixel position plus 0.5, z and w from LD_VAR_SPECIAL frag_z and frag_w), FACE is +1.0 front-facing and -1.0
//     back-facing in x (r58 bit 0), 0 in y, z, w.
//   - Fragment outputs: ATEST with the coverage r60, the alpha of COLOR[0] (1.0 without one) and the ATEST datum; POSITION.z through ZS_EMIT;
//     then one BLEND (and blend shader call, section 9.9) per render target, COLOR[i] to target i, or COLOR[0] to targets 0 to
//     ShaderOptions::color_targets - 1 with FS_COLOR0_WRITES_ALL_CBUFS. The BLEND colour is f32.
//   - Point size: PSIZE.x is a 16-bit float at byte 0 of the attribs section of the position FIFO (LEA_BUF_IMM of r59 + 4, STORE.i16, ISTREAM);
//     with it the code holds a third program, the position shader without that store (target words kNoPointSize*), for draws that are not
//     points. kFlagPointSize: the position shader at 0 needs the extended FIFO format.
//   - Textures: SAMP[n] is TEX_SINGLE with the handle pair (sampler n of kSamplerTable, texture n of kTextureTable); 1D, 2D and 3D targets.
//   - Uniforms: ShaderBinary::uniforms lists the 32-bit FAU words in push order (CONST[i].c at 4i + c); at most 32 rows (64 FAU slots).
//
// What is not compiled (ShaderError::Unsupported with a message; see docs/Hardware/Status/Arm/MaliIsa.md): cube and array textures, TXB in a
// vertex program, compute (TGSI has no compute programs). LG2, SIN and COS are arithmetic sequences (MaliIsaMathSequences.hpp), not the table
// instructions.
//
// Reentrant: compile() keeps no state between calls. Nothing is computed in floating point (immediates stay bit patterns).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Utility/Optional.hpp"

namespace hardware::mali_isa {

// The resource table the vertex attributes are read from (the convention of Mesa's Gallium driver, MaliValhallJm.md 11.3).
inline constexpr uint32_t kAttributeTable = 1;
// The internal resource table of the IDVS buffers and of the fragment shader's varying attribute descriptors (section 11.3).
inline constexpr uint32_t kVaryingTable = 61;
// The locations of linked varyings: GENERIC[0..31] 0 to 31, COLOR[0..1] 32 and 33, FOG 34. Each has 16 bytes at location x 16 of the varying record.
inline constexpr uint32_t kVaryingLocations = 35;
[[nodiscard]] Optional<uint32_t> varying_location(gcn::TgsiSemantic semantic, uint32_t index);

// ShaderMetadata::target words of this back end.
namespace valhall_target {
inline constexpr uint32_t kArchitecture = 0;              // major << 4 | minor the code was compiled for
inline constexpr uint32_t kRegisterAllocation = 1;        // the shader program descriptor's register allocation field (2: 32 registers, 0: 64)
inline constexpr uint32_t kPreloadMask = 2;               // the 16-bit preload mask (bit n: r(48 + n))
inline constexpr uint32_t kFauSlots = 3;                  // the uniform count: 64-bit FAU slots pushed
inline constexpr uint32_t kRegistersUsed = 4;             // bit mask of r0 to r31 written or read (the program's registers)
inline constexpr uint32_t kRegistersUsedHigh = 5;         // the same for r32 to r63
inline constexpr uint32_t kFlags = 6;                     // kFlag* below
inline constexpr uint32_t kVaryingProgramOffset = 7;      // vertex: byte offset of the varying shader in the code (0: none; the position shader is at 0)
inline constexpr uint32_t kVaryingRegisterAllocation = 8; // vertex: the varying shader's register allocation field
inline constexpr uint32_t kVaryingPreloadMask = 9;        // vertex: the varying shader's preload mask
inline constexpr uint32_t kVaryingBytes = 10;             // vertex: bytes of one vertex's varying record; fragment: the end of the highest varying read
inline constexpr uint32_t kPositionProgramBytes = 11;     // vertex: bytes of the position shader (padding included)
inline constexpr uint32_t kInstructions = 12;             // instructions of the (position or fragment) program, NOPs included
inline constexpr uint32_t kVaryingInstructions = 13;      // vertex: instructions of the varying shader
// vertex, with kFlagPointSize: the position shader without the point-size store, for draws that are not points (it needs no extended FIFO)
inline constexpr uint32_t kNoPointSizeProgramOffset = 14;      // byte offset in the code (after the position and varying shaders)
inline constexpr uint32_t kNoPointSizeRegisterAllocation = 15; // its register allocation field
inline constexpr uint32_t kNoPointSizePreloadMask = 16;        // its preload mask
inline constexpr uint32_t kNoPointSizeInstructions = 17;       // its instructions, NOPs included

inline constexpr uint32_t kFlagDiscards = 1;              // fragment: may discard (KILL, KILL_IF)
inline constexpr uint32_t kFlagWritesDepth = 2;           // fragment: ZS_EMIT of the depth
inline constexpr uint32_t kFlagAttributeVaryings = 4;     // fragment: reads varyings through Attribute descriptors of table 61 (index = location)
inline constexpr uint32_t kFlagFlatVaryings = 8;          // fragment: reads flat varyings
inline constexpr uint32_t kFlagBlend = 16;                // fragment: BLEND and the blend shader call (the blend descriptors are read)
inline constexpr uint32_t kFlagFragCoord = 32;            // fragment: reads gl_FragCoord
inline constexpr uint32_t kFlagFrontFacing = 64;          // fragment: reads the facing
inline constexpr uint32_t kFlagPointSize = 128;           // vertex: the position shader at 0 writes gl_PointSize (a 16-bit float at byte 0 of the
                                                           // attribs section, index r59 + 4), so it needs the extended FIFO format
inline constexpr uint32_t kFlagTextures = 256;            // samples textures (TEX_SINGLE; ShaderMetadata::samplers_used names the units)

// The resource tables TEX_SINGLE names its sampler and texture in: SAMP[n] is sampler n of table 3 and texture n of table 4 (the handle
// (table << 24) | n, the sampler in the low word of the `.wide` handle pair). These are the tables of Mesa's Gallium driver; the family unit lays
// out its resource tables the same way.
inline constexpr uint32_t kSamplerTable = 3;
inline constexpr uint32_t kTextureTable = 4;
}  // namespace valhall_target

class MaliIsaValhallBackend final : public gpu::IShaderBackend {
 public:
  // `arch`: major << 4 | minor, 0x90 to 0xEF. Another value makes supports() false and compile() return BadArgument.
  MaliIsaValhallBackend(allocators::IAllocator& allocator, uint8_t arch) : allocator_(allocator), arch_(arch) {}

  const char* name() const override;
  bool supports(gpu::ShaderBackendStage stage) const override;
  // ShaderOptions::target_revision: 0 for the architecture given to the constructor, or another major << 4 | minor of v9 to v14.
  [[nodiscard]] gpu::ShaderError compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const override;

 private:
  allocators::IAllocator& allocator_;
  uint8_t arch_;
};

}  // namespace hardware::mali_isa
