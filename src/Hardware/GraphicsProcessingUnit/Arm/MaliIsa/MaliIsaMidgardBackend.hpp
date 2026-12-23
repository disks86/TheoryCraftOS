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

// The Midgard (v4, v5: Mali-T600 to T880) shader back end (docs/Hardware/DriverArchitecture.md 4.4): TGSI vertex and fragment programs into
// Midgard bundles, following docs/Hardware/Arm/MaliShaderIsa.md sections 5.1, 7, 11.2, 11.3 and 16 and MaliShaderIsa.Midgard.md. The Midgard
// family unit calls it from create_shader_module and programs its renderer state from ShaderMetadata and the target words named below.
//
// How a program is compiled:
//
//   1. Lowering. Each TGSI instruction becomes scalar operations on virtual registers: one per TEMP component, a block of four (one 128-bit
//      register) for each IN, OUT and constant row loaded from memory. Each operation is a 32-bit vector ALU operation with a one-lane write
//      mask, its sources picked by the swizzle, so that the scalars pack four to a register. Immediates are the bundle's embedded constants
//      (r26 as a source). Pushed constant rows are uniform registers r23 downward; rows that are not pushed are LD_UBO.128 loads.
//   2. Dead code: an operation whose result nothing reads is removed.
//   3. Register allocation: linear scan over live intervals in program order (TGSI has no loops, so every path visits the operations in address
//      order). Scalars take any free lane, blocks a whole register. The pool is the work registers (section 5.1: r0 to min(16, 24 - n) - 1 with n
//      pushed vec4 uniforms), less r0 and r1 in fragment shaders (the writeout registers, section 11.2) and on INTERPIPE_REG_ALIASING chips in
//      vertex shaders that sample (r0/r1 are the texture result there). Nothing is spilled: more values live at once than the pool holds is
//      TooLarge. With more than 8 pushed rows the compile is tried again with 8, which leaves 16 work registers.
//   4. Bundles: one ALU operation, one or two load/store words or one texture operation per bundle; branches get the compact form when their
//      offset fits 7 bits, else the extended form (a conditional one with "always" in place of the unreliable extended jump); every program is
//      checked by validate_program() and laid out by layout_program() (next tags, break tag, 16 trailing zero bytes).
//
// Interface with the device (the conventions the Midgard family unit must keep):
//
//   - Vertex inputs: IN[k] (k < 16) is LD_ATTR.f32 of attribute record k of the primary table, VERTEXID and INSTANCEID are LD_ATTR.u32 of the
//     special records 16 and 17 (section 11.2).
//   - Varyings (secondary table, ST_VARY.f32 in the vertex shader and LD_VARY in the fragment shader, with automatic conversion): record 0 the
//     transformed position (vertex) or the fragment coordinate special record (fragment), record 1 the point size (vertex, x only), record 2 the
//     front-facing special record (fragment), record 3 + midgard_varying_index() each GENERIC, COLOR or FOG varying as a vec4.
//   - Position: the tiler reads transformed positions (MaliMidgard.md 3, 11.4), so the vertex shader stores (x / w * scale.x + offset.x,
//     y / w * scale.y + offset.y, z / w * scale.z + offset.z, 1 / w) with the viewport scale and offset of push rows 0 and 1 (ShaderUniform
//     Kind::Target words midgard_uniform::k*).
//   - Uniforms: ShaderBinary::uniforms lists the push words in order: vertex shaders the two viewport rows then CONST rows, fragment shaders CONST
//     rows. Push row u is register r(23 - u). CONST rows past the pushed ones are read from uniform buffer midgard_link::kConstantUbo at byte
//     row x 16 (target word kUboRows says how many rows the buffer must hold).
//   - Fragment outputs: before each writeout the colour is in r0 (f32 x 4); COLOR[i] goes to render target i, or COLOR[0] to targets 0 to
//     ShaderOptions::color_targets - 1 with FS_COLOR0_WRITES_ALL_CBUFS. POSITION.z is the depth, written to r1.x before the first writeout; a
//     program that writes depth and no colour does one depth/stencil-only writeout (argument 0xFF).
//   - Textures: TEX (and TXB in fragment shaders, the bias from the coordinate's w) of SAMP[n] uses texture n and sampler n, 1D, 2D or 3D.
//   - FACE is +1.0 front-facing and -1.0 back-facing in x, 0 in y, z and w; the front-facing record reads nonzero for a front-facing
//     primitive (LD_VARY.s32).
//
// What is not compiled (ShaderError::Unsupported with a message; see docs/Hardware/Status/Arm/MaliIsa.md): TXL, TXB in vertex shaders, cube
// and array textures, compute (TGSI has no compute programs), a program that is not standalone.
//
// Reentrant: compile() keeps no state between calls. Nothing is computed in floating point (immediates stay bit patterns).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Utility/Optional.hpp"

namespace hardware::mali_isa {

namespace midgard_link {
inline constexpr uint32_t kPositionVarying = 0;      // vertex: the transformed position; fragment: the fragment coordinate special record
inline constexpr uint32_t kPointSizeVarying = 1;     // vertex: the point size (x)
inline constexpr uint32_t kFrontFacingVarying = 2;   // fragment: the front-facing special record
inline constexpr uint32_t kFirstLinkedVarying = 3;   // GENERIC[0..31] 3 to 34, COLOR[0..1] 35 and 36, FOG 37
inline constexpr uint32_t kLinkedVaryings = 35;
inline constexpr uint32_t kVertexIdAttribute = 16, kInstanceIdAttribute = 17;
inline constexpr uint32_t kMaxAttributes = 16;       // IN[0..15]
inline constexpr uint32_t kConstantUbo = 0;
}  // namespace midgard_link

// The varying record of a linked GENERIC, COLOR or FOG varying (record 3 + this). Empty for anything else.
[[nodiscard]] Optional<uint32_t> midgard_varying_index(gcn::TgsiSemantic semantic, uint32_t index);

// ShaderUniform::Kind::Target values (`bits`) of the vertex shader's viewport rows.
namespace midgard_uniform {
inline constexpr uint32_t kViewportScaleX = 0, kViewportScaleY = 1, kViewportScaleZ = 2;
inline constexpr uint32_t kViewportOffsetX = 3, kViewportOffsetY = 4, kViewportOffsetZ = 5;
inline constexpr uint32_t kViewportRows = 2;
}  // namespace midgard_uniform

// ShaderMetadata::target words of this back end.
namespace midgard_target {
inline constexpr uint32_t kProduct = 0;           // the Midgard product ID compiled for (0x0600 ... 0x0880)
inline constexpr uint32_t kArchitecture = 1;      // 4 or 5
inline constexpr uint32_t kWorkRegisters = 2;     // the renderer state's work register count
inline constexpr uint32_t kUniformCount = 3;      // the renderer state's uniform count: vec4 rows pushed
inline constexpr uint32_t kFirstTag = 4;          // the first bundle's tag (the low 4 bits of the shader pointer)
inline constexpr uint32_t kFlags = 5;             // kFlag* below
inline constexpr uint32_t kVaryingCount = 6;      // varying records used (the highest + 1)
inline constexpr uint32_t kAttributeCount = 7;    // vertex: attribute records used (the highest + 1, the special 16 and 17 included)
inline constexpr uint32_t kUboRows = 8;           // CONST rows read from the constant uniform buffer (the highest + 1; 0: none)
inline constexpr uint32_t kBundles = 9;
inline constexpr uint32_t kRegistersUsed = 10;    // bit n for each rn of r0 to r23 read or written

inline constexpr uint32_t kFlagDiscards = 1;      // fragment: may discard (KILL, KILL_IF)
inline constexpr uint32_t kFlagWritesDepth = 2;   // fragment: r1.x holds the depth at writeout
inline constexpr uint32_t kFlagFragCoord = 4;     // fragment: reads the fragment coordinate record
inline constexpr uint32_t kFlagFrontFacing = 8;   // fragment: reads the front-facing record
inline constexpr uint32_t kFlagPointSize = 16;    // vertex: writes the point size record
inline constexpr uint32_t kFlagUbo = 32;          // reads CONST rows from the constant uniform buffer
inline constexpr uint32_t kFlagTextures = 64;     // samples textures
}  // namespace midgard_target

class MaliIsaMidgardBackend final : public gpu::IShaderBackend {
 public:
  // `product`: the Midgard product ID (GPU_ID bits 31:16) of a chip of section 1: 0x0600, 0x0620, 0x0720, 0x0750, 0x0820, 0x0830, 0x0860, 0x0880.
  // Another value makes supports() false and compile() return BadArgument.
  MaliIsaMidgardBackend(allocators::IAllocator& allocator, uint16_t product) : allocator_(allocator), product_(product) {}

  const char* name() const override;
  bool supports(gpu::ShaderBackendStage stage) const override;
  // ShaderOptions::target_revision: 0 for the product given to the constructor, or another Midgard product ID.
  [[nodiscard]] gpu::ShaderError compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const override;

 private:
  allocators::IAllocator& allocator_;
  uint16_t product_;
};

}  // namespace hardware::mali_isa
