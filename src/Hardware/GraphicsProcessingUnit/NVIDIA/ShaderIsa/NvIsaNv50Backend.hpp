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

// The shader compiler for NV50 (Tesla: G80, G84-G98, GT200, GT21x, MCP7x) behind the common IShaderBackend interface
// (docs/Hardware/DriverArchitecture.md 4.4, docs/Hardware/Nvidia/ShaderIsa.md 5.1, 5.2, 6.1, 7, 11.5): TGSI lowered to the scalar IR
// (NvIsaIr.hpp), made encodable for the NV50 forms (legalize_nv50), registers allocated, encoded (NvIsaNv50Encoder.hpp) into a program
// (NvIsaNv50Program.hpp: blocks, short/long pairing, the exit bit, branch targets), and the result checked by the envydis-table decoder
// (nv50_validate) before it leaves the unit.
//
// What the code does and what the family unit programs around it:
//   - ShaderBinary::code is the bare instruction stream (NV50 has no program header: the equivalent parameters are 3D-class methods, 1.3).
//     Flow instructions hold code addresses relative to the start of the program: after placing it at byte offset `o` of the stage's code
//     segment, call nv50_relocate(code, o) (ShaderMetadata::target[kNv50CodeTargets] says whether there are any).
//   - Registers: R0-R62 (the 16-bit multiply forms address halves 2r + h in 7-bit fields, and the immediate forms have 6-bit register
//     fields), predicates in the condition-code registers $c0-$c3 (a SET writes the flags of its 0 / 0xffffffff result; a predicate is true
//     where the result is not zero, condition NE). kGprCount is REG_ALLOC_TEMP.
//   - Vertex inputs: VP_ATTR_EN enables all four components of every input the program reads (target words kNv50AttrEnable0 / 1, bit 4 i + c);
//     a[] holds the enabled components packed in order, so input i (the k-th one read) is at a[16 k] and ShaderLink::location is that byte
//     address. VERTEXID and INSTANCEID follow the attributes (in that order; kNv50SystemValues bit 0 / bit 1 says which the program reads).
//   - Vertex outputs: o[16 k] for the k-th output written (all four components reserved); ShaderLink::location is the byte address of
//     component x, kNv50Results the o[] words used (VP_RESULT_MAP_SIZE, VP_REG_ALLOC_RESULT), the family unit fills VP_RESULT_MAP from the links.
//   - Pixel inputs: v[] starts with the position components the program uses (always w, which perspective interpolation needs), mask in
//     kNv50PositionMask; then every non-flat input (four components each), then every flat one. kNv50Interpolants holds the interpolated
//     count (position excluded) in 15:0 and the non-flat count in 31:16 (FP_INTERPOLANT_CTRL). A perspective input is INTERP with the
//     perspective flag and w (the reciprocal of the linearly interpolated position w) as its operand.
//   - Pixel outputs: colour target n in R(4 n) .. R(4 n + 3), the depth in the register after the last colour target's (11.3's NV50 form,
//     FP_RESULT_COUNT = kNv50Results); kNv50Flags bit 0 multiple colour results, bit 1 depth written, bit 2 the program kills.
//   - CONST[i].c is c[kTgsiConstantBuffer][16 i + 4 c]; textures are bound by slot (texture and sampler of SAMP[i] in slot i, BIND_TIC /
//     BIND_TSC), so there is no handle buffer.
//   - IF / ELSE / ENDIF: JOINAT merge; @!P BRA else; THEN; BRA merge; else: ELSE; merge: a NOP with the join bit. kNv50Flags 15:8 is the
//     deepest nesting (stack entries the warp needs).
//   - ShaderMetadata::target words 0-20 are the ShaderInfo of NvIsaShaderInfo.hpp, 21 and 23-25 as for the other backends
//     (NvIsaSm70Backend.hpp), 22 unused, 26-31 the NV50 words below.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaIr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Program.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm70Backend.hpp"

namespace hardware::nv_isa {

namespace target {
// Vertex programs.
inline constexpr uint32_t kNv50AttrEnable0 = 26;    // VP_ATTR_EN(0): inputs 0-7, 4 bits each
inline constexpr uint32_t kNv50AttrEnable1 = 27;    // VP_ATTR_EN(1): inputs 8-15
inline constexpr uint32_t kNv50SystemValues = 28;   // bit 0 VERTEXID, bit 1 INSTANCEID read (after the attributes in a[])
// Pixel programs.
inline constexpr uint32_t kNv50PositionMask = 26;   // the position components in v[0 ..] (bit c: component c)
inline constexpr uint32_t kNv50Interpolants = 27;   // interpolated inputs without the position: count 15:0, non-flat 31:16
// Both.
inline constexpr uint32_t kNv50Results = 29;        // vertex: o[] words; pixel: result registers (FP_RESULT_COUNT)
inline constexpr uint32_t kNv50Flags = 30;          // bit 0 multiple colour results, 1 depth, 2 kill; 15:8 the deepest IF nesting
inline constexpr uint32_t kNv50CodeTargets = 31;    // flow instructions with a code address (nonzero: relocate after placing)
}  // namespace target

inline constexpr uint32_t kNv50FlagMultipleResults = 1u << 0, kNv50FlagDepth = 1u << 1, kNv50FlagKill = 1u << 2;
inline constexpr uint32_t kNv50MaxGprs = 63;       // R0-R62 (see above)
inline constexpr uint32_t kNv50MaxIfDepth = 64;    // the emitter's frames; deeper nesting is Unsupported

// The IR as the NV50 forms take it (the first pass of compile, exposed for tests):
//   - immediates carry no modifiers; the zero register (which NV50 lacks) is the immediate 0;
//   - Mov: a plain value, immediate or constant, or a value with float modifiers (emitted as CVT F32);
//   - FAdd / FMul: source 0 a value, source 1 a value, constant or immediate, no absolute value (the encodings have none); FFma: no
//     immediate and no absolute value, at most one constant among sources 1 and 2; FMin / FMax / FSetP: source 1 a value or a constant;
//   - MuFu.Sqrt is RSQ then RCP; Sin, Cos and Ex2 stay (the emitter puts PRESIN / PREEX2 in front);
//   - integer operations take plain values (source 1 also a constant; IAdd and logic also an immediate); IAdd has two sources, at most one
//     negated; Shl / Shr counts are immediates below 32 or values already masked to 5 bits; Lop3 tables do not depend on source 2;
//   - 32-bit IMul, IMad and IMulWide are built from 16 x 16 multiplies (sub = kNv50Mul16 | kNv50MulHigh0 / 1: the high half of source 0
//     / 1), shifts, masks and adds; IMad with kNv50Mul16 adds a 32-bit source 2;
//   - Tex: sub = kNv50TexInPlace, the destination vector first holds the coordinates (a cube direction divided by its largest magnitude, an
//     array layer as an unsigned integer clamped to 511 after them), then the bias or level (level 0 for an implicit-lod lookup in a vertex
//     program); source k names component k of the destination;
//   - a perspective Interp has w (the reciprocal of the linearly interpolated position w) as source 0.
// False only when memory runs out.
inline constexpr uint8_t kNv50Mul16 = 0x80, kNv50MulHigh0 = 0x01, kNv50MulHigh1 = 0x02;
inline constexpr uint8_t kNv50TexInPlace = 4;
[[nodiscard]] bool legalize_nv50(bool vertex, const IrProgram& in, IrProgram& out);

// The NV50 attribute places of a lowered program (the interface listed at the top): a[] / v[] / o[] byte address per 11.2 address the IR
// uses. False for an address the program's interface does not hold.
struct Nv50Interface {
  bool fragment = false;
  uint32_t attr_enable[2] = {0, 0};
  uint32_t system_values = 0;
  uint32_t position_mask = 0;
  uint32_t interpolants = 0, non_flat = 0;
  uint32_t outputs = 0;              // vertex: o[] words
  uint16_t input_base[gcn::TgsiShader::kMaxInputs] = {};    // byte address of component x of input i (0xffff: not read)
  uint16_t output_base[gcn::TgsiShader::kMaxOutputs] = {};  // vertex: byte address of component x of output i (0xffff: not written)
  uint16_t vertex_id = 0xffff, instance_id = 0xffff;
};
[[nodiscard]] bool nv50_interface(const IrProgram& lowered, Nv50Interface* out);
[[nodiscard]] bool nv50_input_address(const IrProgram& lowered, const Nv50Interface& io, uint32_t ir_address, uint32_t* out);
[[nodiscard]] bool nv50_output_address(const IrProgram& lowered, const Nv50Interface& io, uint32_t ir_address, uint32_t* out);

// The whole compile, also giving the placed instructions (tests run them on a model of the instruction set). compile() is this without the
// listing.
[[nodiscard]] gpu::ShaderError nv50_compile(allocators::IAllocator& allocator, const Generation& generation, const gpu::ShaderSource& source,
                                            const gpu::ShaderOptions& options, gpu::ShaderBinary& out, List<Nv50Listed>* listing);

class NvIsaNv50Backend final : public gpu::IShaderBackend {
 public:
  // `generation` must use the NV50 encoder (compile answers BadArgument otherwise).
  NvIsaNv50Backend(allocators::IAllocator& allocator, const Generation& generation) : allocator_(allocator), generation_(generation) {}

  // "NVIDIA SM 1.0 (G80)" ... "NVIDIA SM 1.3 (GT200)".
  const char* name() const override;
  // Vertex and fragment programs (the parsed TGSI has no other stages).
  bool supports(gpu::ShaderBackendStage stage) const override;
  [[nodiscard]] gpu::ShaderError compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const override;

 private:
  allocators::IAllocator& allocator_;
  Generation generation_;
};

}  // namespace hardware::nv_isa
