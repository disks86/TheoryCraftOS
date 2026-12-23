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

// The V3D 4.2 and 7.1 shader compiler behind gpu::IShaderBackend: TGSI (the parsed form of AMD/Gcn/TgsiParse.hpp) to QPU code
// (docs/Hardware/Broadcom/VideoCoreVIandVII.Qpu.md, encoded by Vc6V3dQpu), for vertex shaders (with their coordinate shader) and fragment shaders.
//
// How programs are laid out (the conventions the device follows when it builds shader records and uniform streams, sections 11.5 and 11.6):
// - Every program runs single-threaded (one thread per QPU: the shader record's 4-way-threadable bits clear, "start in final thread section" set),
//   so it switches threads only at its end; TMU results are waited for by ldtmu. IF/ELSE/ENDIF become per-lane predication (an execution mask per
//   nesting level, conditional writes), so the code has no branches and the uniform stream is consumed in program order.
// - Uniform stream: ShaderBinary::uniforms in order. Constants (CONST[i].c) and literals as ShaderUniform::Kind::Constant / Literal; the words
//   only the device knows as Kind::Target with `bits` = a Vc6V3dUniform value (texture configuration words add the SAMP index << 8, and
//   `component` carries the low bits the compiler ORs into the address: the return-word mask of P0, the flags of P1).
// - Vertex shaders: the VPM input of a vertex is the instance ID (when read), then the vertex ID (when read), then four words per vertex
//   attribute IN[i] in the order of i (the attribute records must read four values; the defaults fill what a format lacks). The output is the
//   layout of section 11.6: screen X and Y, Z, 1/Wc, the point size when written, then the varyings. The code holds the vertex shader at offset 0
//   and the coordinate shader (clip X/Y/Z/W, screen X and Y, point size) after it; target words name its offset, size and uniforms, which follow
//   the vertex shader's in ShaderBinary::uniforms.
// - Varyings: vec4 slots, four words each, in an order both stages agree on: the key's layout when given, else every varying the program declares
//   (outputs of a vertex shader, inputs of a fragment shader, other than the position, point size and face) sorted by semantic and index.
//   A fragment shader reads all the words of the slots up to the last one it uses (ldvary takes the next word), smooth by default, flat where the
//   input is declared flat (target words kFlatMask0/1: the Flat Shade Flags).
// - Fragment output: an explicit depth (OUT with the POSITION semantic, .z) first, then COLOR[n] for each render target n (COLOR[0] to all of
//   them with FS_COLOR0_WRITES_ALL_CBUFS); float16 writes (two words, vfpack) unless the key marks the target 32-bit float or integer (four words).
//   A program that discards or writes no colour writes the rasterizer's depth through, so that the TLB is written at least once.
//
// Facts taken from Mesa where the document is silent (listed as gaps in the status file): the flag results of fcmp/sub/min with pushz/pushn/pushc
// (N: a < b, Z: a == b, C: a <= b for fcmp; C: unsigned borrow for sub; C: a > b signed for min), the operand order of stvpmv (index, value),
// the SFU units (exp/log base 2; sin takes x / pi on [-0.5, 0.5]), the VPM order of the system values, smooth varyings as ldvary * W + C, revf
// (0 front, 1 back), and the TLB specifier of float16 colour (the half-swap bit set, as in the default 0xff).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dQpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"

namespace hardware::vc6_v3d {

// ShaderMetadata::target words.
namespace qpu_target {
inline constexpr uint32_t kRevision = 0;                  // 42 or 71
inline constexpr uint32_t kThreads = 1;                   // 1
inline constexpr uint32_t kFourThread = 2;                // 0: the 4-way threadable bit of the shader record / CSD CFG5
inline constexpr uint32_t kStartInFinalThreadSection = 3; // 1: "start in final thread section" (single segment)
inline constexpr uint32_t kVaryingWords = 4;              // vertex: varying words written per vertex; fragment: words read (the record's varying count)
inline constexpr uint32_t kFlatMask0 = 5;                 // fragment: bit n set when varying word n (0-31) is flat
inline constexpr uint32_t kFlatMask1 = 6;                 // words 32-63
inline constexpr uint32_t kVpmInputWords = 7;             // vertex: words read per vertex (system values and attributes)
inline constexpr uint32_t kVpmOutputWords = 8;            // vertex: words written per vertex
inline constexpr uint32_t kVertexIdRead = 9;
inline constexpr uint32_t kInstanceIdRead = 10;
inline constexpr uint32_t kPointSizeWritten = 11;
inline constexpr uint32_t kCoordOffset = 12;              // vertex: byte offset of the coordinate shader in the code
inline constexpr uint32_t kCoordBytes = 13;
inline constexpr uint32_t kCoordUniformStart = 14;        // its first entry in ShaderBinary::uniforms
inline constexpr uint32_t kCoordUniformCount = 15;
inline constexpr uint32_t kCoordVpmOutputWords = 16;
inline constexpr uint32_t kWritesZ = 17;                  // fragment: the record's "fragment shader writes Z"
inline constexpr uint32_t kDisablesEarlyZ = 18;           // fragment: explicit depth or discard
inline constexpr uint32_t kTlbWrites = 19;
inline constexpr uint32_t kAttributeCount = 20;           // vertex: attributes fetched (four words each)
inline constexpr uint32_t kInstructions = 21;             // vertex shader (or fragment shader) instructions
inline constexpr uint32_t kUniformCount = 22;             // of the vertex (or fragment) shader
}  // namespace qpu_target

// Kind::Target uniforms.
enum class Vc6V3dUniform : uint32_t {
  ViewportXScale = 1,   // float: half the viewport width times 256 (4.2) or 64 (7.1), the screen-coordinate scale of section 11.6
  ViewportYScale = 2,
  ViewportZScale = 3,   // float: half the depth range
  ViewportZOffset = 4,  // float: the depth range's centre
  TextureP0 = 5,        // TMU Config Parameter 0: the Texture Shader State address of SAMP[bits >> 8] | `component` (return words)
  TextureP1 = 6,        // TMU Config Parameter 1: the Sampler State address of SAMP[bits >> 8] | `component` (flags: bit 0 output 32-bit)
};

inline constexpr uint32_t kMaxVaryingSlots = 16;          // 64 varying words

struct Vc6V3dVarying {
  gcn::TgsiSemantic semantic = gcn::TgsiSemantic::Generic;
  uint8_t index = 0;
};

// The pipeline state a program depends on (gpu::ShaderOptions plus what only V3D needs).
struct Vc6V3dShaderKey {
  gpu::ShaderBackendStage stage = gpu::ShaderBackendStage::Vertex;
  uint32_t color_targets = 1;
  uint8_t f32_color_targets = 0;      // bit n: render target n is 32-bit float (four float32 words)
  uint8_t int_color_targets = 0;      // bit n: render target n is an integer format (four 32-bit words)
  bool write_depth = false;           // write the rasterizer's depth from the shader (sets the record's "writes Z")
  bool standalone = true;             // end with the thread end
  uint32_t max_code_bytes = 0;
  uint32_t varying_count = 0;         // 0: the program's own varyings in the sorted order
  Vc6V3dVarying varyings[kMaxVaryingSlots];
};

class Vc6V3dShaderBackend final : public gpu::IShaderBackend {
 public:
  // version: 42 or 71 (major * 10 + minor of the core).
  Vc6V3dShaderBackend(allocators::IAllocator& allocator, uint32_t version) : allocator_(allocator), version_(version) {}
  const char* name() const override { return version_ >= 71 ? "V3D 7.1 QPU" : "V3D 4.2 QPU"; }
  bool supports(gpu::ShaderBackendStage stage) const override {
    return stage == gpu::ShaderBackendStage::Vertex || stage == gpu::ShaderBackendStage::Fragment;
  }
  // ShaderOptions::target_revision: 0 or this backend's version (42 / 71); anything else is BadArgument.
  [[nodiscard]] gpu::ShaderError compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const override;
  // The same with the full key.
  [[nodiscard]] gpu::ShaderError compile_program(const gcn::TgsiShader& program, const Vc6V3dShaderKey& key, gpu::ShaderBinary& out) const;
  uint32_t version() const { return version_; }

 private:
  allocators::IAllocator& allocator_;
  uint32_t version_;
};

}  // namespace hardware::vc6_v3d
