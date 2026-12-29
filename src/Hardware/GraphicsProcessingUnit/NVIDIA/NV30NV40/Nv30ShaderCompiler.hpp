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

// TGSI to NV30/NV40 vertex and fragment programs (docs/Hardware/Nvidia/NV30NV40.md section 11) behind gpu::IShaderBackend (contract
// section 4.4). The instruction words come from Nv30ShaderEncode.
//
// Vertex programs (code: 16 bytes per instruction, for VP_UPLOAD_INST):
//   inputs      IN[i] is vertex attribute i (VTXBUF / VTXFMT i); ShaderMetadata::attributes_used and kNv30VpTargetAttribEn give the
//               mask (VP_ATTRIB_EN on Curie).
//   outputs     POSITION, COLOR[0..1], FOG, PSIZE and GENERIC[n] (texture coordinate n: n < 8 Rankine, n < 10 Curie) at the output
//               registers of the section 11 table; ShaderMetadata::outputs[k].location is that register; kNv30VpTargetResultEn is
//               VP_RESULT_EN.
//   constants   CONST[n] is constant n, the immediates follow, then the compiler's own rows. ShaderBinary::uniforms is the whole constant
//               image, four entries per row (Constant or Literal), uploaded from VP_UPLOAD_CONST_ID = the first constant the device
//               chose. Constant indices and branch targets in the code start at 0: nv30_vp_relocate moves them to the slot and
//               constant the device uploads to (section 11: both are absolute).
//   operations  every float operation of the parsed form, natively or built from the vector and scalar opcodes; IF/ELSE/ENDIF through
//               the condition register and BRA; saturation on Rankine (which has no saturate bit) through MAX/MIN.
// Fragment programs (code: four words per instruction, an inline constant of four words after an instruction that reads a constant):
//   inputs      POSITION (attribute 0), COLOR[0..1], FOG, GENERIC[n] (texture coordinate n), FACE (Curie). outputs: COLOR[0..3] in
//               R0, R2, R3, R4 and the depth (POSITION, its z) in R1.z.
//   constants   CONST[n] and immediates are inline constants: ShaderBinary::uniforms lists the inline words in code order (Constant for
//               CONST[n].c, Literal otherwise); nv30_fp_write_constants rewrites them when the constants change (section 11: the
//               program must then be bound again).
//   operations  every float operation; textures (TEX, TXB, and TXL on Curie); KILL and KILL_IF through KIL and the condition
//               register; IF/ELSE/ENDIF through the Curie IF instruction.
// Refused (ShaderError::Unsupported, with a message): the integer and mask operations and UIF (both units compute in floating point
// only), texture sampling and KILL in a vertex program (the document gives no field for the vertex texture unit; Curie's TXL is not
// encodable from it), TXL and IF in a Rankine fragment program (no such opcode / no fragment flow control), FACE on Rankine, reading
// an output in a vertex program, semantics the units have no register for. Over the limits (temporaries, constants, slots,
// coordinates): TooLarge.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30ShaderEncode.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_nv30 {

// ShaderMetadata::target words of a vertex program.
inline constexpr uint32_t kNv30VpTargetInstructions = 0;   // instructions (16 bytes each)
inline constexpr uint32_t kNv30VpTargetAttribEn = 1;       // VP_ATTRIB_EN (0x1ff0): inputs read
inline constexpr uint32_t kNv30VpTargetResultEn = 2;       // VP_RESULT_EN (0x1ff4): outputs written (Curie layout; computed on Rankine too)
inline constexpr uint32_t kNv30VpTargetTemps = 3;          // temporaries used
inline constexpr uint32_t kNv30VpTargetConstRows = 4;      // constant rows (= ShaderMetadata::constant_rows)
inline constexpr uint32_t kNv30VpTargetTexcoords = 5;      // bit n: texture coordinate n written
// ShaderMetadata::target words of a fragment program.
inline constexpr uint32_t kNv30FpTargetInstructions = 0;   // instructions (inline constants not counted)
inline constexpr uint32_t kNv30FpTargetControl = 1;        // FP_CONTROL (0x1d60)
inline constexpr uint32_t kNv30FpTargetTexUnits = 2;       // TEX_UNITS_ENABLE (0x023c, Rankine): texture coordinates read
inline constexpr uint32_t kNv30FpTargetRegisters = 3;      // registers used (the highest + 1, outputs included)
inline constexpr uint32_t kNv30FpTargetInlineBlocks = 4;   // inline constants (four words each)
inline constexpr uint32_t kNv30FpTargetAttributes = 5;     // bit n: input attribute n read (word 0 bits 16:13 values)

// FP_CONTROL bits (section 11).
inline constexpr uint32_t kNv30FpControlKil = 0x80, kNv30FpControlDepth = 0xe;

class Nv30ShaderBackend final : public gpu::IShaderBackend {
 public:
  Nv30ShaderBackend(allocators::IAllocator& allocator, Nv30ShaderIsa isa) : allocator_(allocator), isa_(isa) {}
  const char* name() const override;
  bool supports(gpu::ShaderBackendStage stage) const override;
  [[nodiscard]] gpu::ShaderError compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options,
                                         gpu::ShaderBinary& out) const override;
  Nv30ShaderIsa isa() const { return isa_; }

 private:
  allocators::IAllocator& allocator_;
  Nv30ShaderIsa isa_;
};

// The compilers themselves (what compile() calls).
[[nodiscard]] gpu::ShaderError nv30_compile_vertex(allocators::IAllocator& allocator, Nv30ShaderIsa isa, const gcn::TgsiShader& program,
                                                   const gpu::ShaderOptions& options, gpu::ShaderBinary& out);
[[nodiscard]] gpu::ShaderError nv30_compile_fragment(allocators::IAllocator& allocator, Nv30ShaderIsa isa, const gcn::TgsiShader& program,
                                                     const gpu::ShaderOptions& options, gpu::ShaderBinary& out);

// Moves a compiled vertex program to the instruction slot `first_slot` and the constant `first_constant`: every constant index and
// branch target is made absolute. False (code unchanged in part) when the code is not whole instructions or a field overflows.
[[nodiscard]] bool nv30_vp_relocate(Nv30ShaderIsa isa, ByteView code, uint32_t first_slot, uint32_t first_constant);

// Rewrites the inline constants of a compiled fragment program from `uniforms` (ShaderBinary::uniforms of the program) and
// `constants` (the constant block, four 32-bit values per CONST row). False when the code and the list do not match or a constant is
// outside `constants`.
[[nodiscard]] bool nv30_fp_write_constants(Nv30ShaderIsa isa, ByteView code, ArrayView<const gpu::ShaderUniform> uniforms,
                                           ArrayView<const uint32_t> constants);

}  // namespace hardware::nv_nv30
