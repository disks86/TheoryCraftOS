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

// The shader back end of the Intel EU unit (docs/Hardware/DriverArchitecture.md 4.4; docs/Hardware/Intel/ExecutionUnitIsa.md section 18;
// checklist items K2a, K2b, K2c and K3b): TGSI vertex and fragment programs compiled to EU kernels for one device, through the unit's own
// builders (payload layouts of 11.12, the URB, sampler, render target and scratch messages of 11.11, the kernel builder and assembler of K1
// with the workarounds, the scoreboard and compaction).
//
// The back end covers Gen6 to Xe3P. Fragment kernels on every one of them, and vertex kernels from Gen8, come from the scalar code
// generator (IntelEuShaderBackend.cpp): each TGSI vec4 component is one value of the thread's SIMD width (Align1, a scalarised
// program): one register per value for SIMD8 with 32-byte registers and SIMD16 with 64-byte registers, two for SIMD16 and four for SIMD32
// before Xe2, two for SIMD32 from Xe2. Instructions wider than two registers per operand (SIMD32 before Xe2) are split into SIMD16 halves
// with a channel offset (6.1 rule 6).
//   - Vertex: SIMD8 on Gen8 to Gen12.5 (the payload of 11.12.1, the VUE written by SIMD8 URB writes), SIMD16 from Xe2 (the same payload in
//     64-byte registers, the VUE written by LSC stores to the URB, 11.11.4).
//   - Fragment: SIMD8, SIMD16 or SIMD32 on Gen8 to Gen12.5 (the payload of 11.12.5), SIMD16 or SIMD32 from Xe2 (11.12.6); the render target
//     writes of 11.11.3 (two SIMD16 messages with slot groups for SIMD32 before Xe2, one SIMD32 message from Xe2).
//   - Fragment on Gen6 to Gen7.5: SIMD8 or SIMD16, and SIMD32 on Gen7 and Gen7.5 (Gen6 compression control cannot address channels 16
//     to 31); Gen6 builds message payloads in the message registers (MRF) and names the channels of an instruction with compression
//     control; MATH is split to 8 channels on Gen6 and Gen7 (11.5). Before Gen8 the render target write has no null render target bit:
//     a kernel without colour outputs writes binding table entry 0, which the family unit points at a null surface (kRenderTargetMask 0).
//   - Values that do not fit the registers are spilled to the thread's scratch space: OWord block messages to the stateless surface 255
//     on Gen6, scratch block messages on Gen7 to Gen8, stateless OWord block messages (binding table index 253) on Gen9 to Gen12.0,
//     transposed LSC loads and stores with the scratch surface (address type SS) from Gen12.5 (9, 11.11.5, 11.11.6, 11.11.10).
// Vertex kernels of Gen4 to Gen7.5 come from the 4x2 code generator (IntelEuShaderVec4.cpp; 11.12.8): two vertices per thread, a vec4 per
// register (vertex 0 in DW0 to DW3, vertex 1 in DW4 to DW7), Align16 instructions, kDispatchSimd 4. Payload: r0 (also the URB handles),
// the constants from r1 (two vec4 rows per register), then one register per vertex element (kInputRegisters = kVertexElements); the VUE
// is written by interleaved block URB writes (11.11.4); spills take 32 bytes per value.
// Gen4, G45 and Gen5 (K2d1): vertex kernels only, from the same 4x2 generator. Payloads are built in the message registers m1 upward; the
// math shared function replaces MATH; at least one constant register is pushed (kConstantRegisters is never 0 there); the VUE is slot 0
// the Gen4/5 header (W the point width as fixed point in bits 18:8, and on Gen4 bit 6 when the clip-space W is negative), slot 1 the NDC
// position, slot 2 the clip-space position, then the other outputs (ShaderLink::location counts from 3); a fetch on Gen4 and G45 is a
// SIMD16 sample_lod message with a header of which channels 0 to 7 are used.
// Gen4, G45 and Gen5 fragment kernels (K2d2) come from the scalar generator, SIMD8 or SIMD16, with the Gen4/5 rules of the vertex path
// (message registers, the math shared function in SIMD8 halves, CMP and predicated SEL, RNDZ/RNDE with R, IF/ELSE/ENDIF NoMask) and the
// payload of 11.12.9: r0, r1 (the subspans; X and Y start of the plane equations in r1.0 and r1.1 as floats, back facing r1.6 bit 31),
// the depth registers the IZ table gives for ShaderBackendConfig::gen4_fragment (target words kIzIndex, kAaStencilRegister,
// kDestinationDepth, kSourceDepthToTarget), the constants, then the setup data, two registers per input in the PLN layout: input 0 is
// the VUE position (slot 2, with 1/W in .w as the setup kernel leaves it), input k the VUE slot 2 + k (ShaderLink::location = k). The
// kernel computes the pixel deltas from r1, interpolates with PLN (G45, Gen5) or LINE and MAC (Gen4), and multiplies perspective inputs
// by 1 / (the interpolated 1/W); POSITION.w is the interpolated 1/W. The render target write is the data port write with the header r0
// (implied move) and r1, the pixel mask in r0.0's low word when the kernel discards, SIMD16 colours interleaved (11.11.3).
//
// What a family unit programs around the kernel comes from ShaderMetadata and the target words named below. The register layout the
// kernel expects (R = the register size, 32 bytes before Xe2 and 64 from Xe2):
//   - vertex: r0, r1 URB handles, the pushed constants (R / 16 vec4 rows of the constant block per register, CONST[i] in register
//     kConstantStart + i / (R / 16), bytes 16 x (i % (R / 16))), then the vertex elements, four components each (one register per
//     component), in the order of the inputs that are not system values; a program that reads VERTEXID or INSTANCEID gets one more element
//     after them (kSgvElement) whose component kVertexIdComponent holds the vertex ID and kInstanceIdComponent the instance ID
//     (3DSTATE_VF_SGVS);
//   - fragment: the payload of 11.12.5 / 11.12.6 for the dispatch width with the perspective pixel barycentrics when any input is
//     interpolated, source depth and W when POSITION.z / .w are read, the constants as above, then the setup data of every fragment input
//     that is not POSITION or FACE, in input order (ShaderLink::location is that order);
//   - the VUE of a vertex shader: slot 0 the Gen6 header (W the point size when PSIZE is written), slot 1 the position, then every other
//     output in output order (ShaderLink::location is the slot); Gen4 and Gen5 as described above (header, NDC, position, outputs);
//   - textures: SAMP[i] is sampler state i and binding table entry kTextureBindingBase + i; colour i is binding table entry i and blend
//     state entry i;
//   - scratch: kScratchBytes bytes per thread from the per-thread scratch pointer of r0.5 (the stage state's scratch space size must be at
//     least that, a power of two from 1 KiB).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuFragmentPayload.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuGeneration.hpp"

namespace hardware::intel_eu {

// The words of ShaderMetadata::target this back end fills.
namespace shader_target {
inline constexpr uint32_t kGeneration = 0;           // static_cast<uint32_t>(Generation) of the code
inline constexpr uint32_t kDispatchSimd = 1;         // the SIMD width the stage must dispatch (8, 16 or 32; 4 = SIMD4x2)
inline constexpr uint32_t kRegistersUsed = 2;        // the highest register the kernel touches + 1
inline constexpr uint32_t kConstantStart = 3;        // the first pushed-constant register ("dispatch GRF start register for constant/setup data")
inline constexpr uint32_t kConstantRegisters = 4;    // pushed-constant registers (of the generation's size; 64 bytes from Xe2)
inline constexpr uint32_t kInputStart = 5;           // vertex: first vertex-element register (URB data start); fragment: first setup register
inline constexpr uint32_t kInputRegisters = 6;       // vertex: element registers (4 per element, 1 for 4x2); fragment: setup registers
inline constexpr uint32_t kTextureBindingBase = 7;   // the binding table entry of texture 0
inline constexpr uint32_t kPrefetchPadding = 8;      // bytes the instruction heap must hold past the kernel's end (section 16)
inline constexpr uint32_t kVertexElements = 9;       // vertex: elements the fetch delivers, four components each, the SGV element included
inline constexpr uint32_t kSgvElement = 10;          // vertex: the element carrying VertexID / InstanceID, kNone when neither is read
inline constexpr uint32_t kVertexIdComponent = 11;   // vertex: its component of the vertex ID, kNone when not read
inline constexpr uint32_t kInstanceIdComponent = 12; // vertex: its component of the instance ID, kNone when not read
inline constexpr uint32_t kVueSlots = 13;            // vertex: the 16-byte slots of the VUE written (header and position included)
inline constexpr uint32_t kBarycentricModes = 14;    // fragment: bit per Barycentric mode the payload carries
inline constexpr uint32_t kSourceDepth = 15;         // fragment: 1 when the payload carries source depth
inline constexpr uint32_t kSourceW = 16;             // fragment: 1 when the payload carries source W
inline constexpr uint32_t kSetupInputs = 17;         // fragment: interpolated (setup) inputs, vec4 each
inline constexpr uint32_t kRenderTargetMask = 18;    // fragment: bit t for every render target t the kernel writes (none: one null write)
inline constexpr uint32_t kKills = 19;               // fragment: 1 when the kernel may discard (pixel shader kill pixel / "uses kill")
inline constexpr uint32_t kComputedDepth = 20;       // fragment: 1 when the kernel writes the depth (oDepth in the render target write)
inline constexpr uint32_t kPayloadRegisters = 21;    // registers the hardware loads for a thread (r0 up to the end of the inputs)
inline constexpr uint32_t kScratchBytes = 22;        // per-thread scratch space the spilled values take (0: none)
inline constexpr uint32_t kSpilledValues = 23;       // values kept in scratch space (0: everything in registers)
// Fragment kernels of Gen4, G45 and Gen5 (11.12.9): the payload the windower must deliver follows from the depth/stencil/alpha state the
// kernel was compiled for (ShaderBackendConfig::gen4_fragment), which the family unit must program unchanged.
inline constexpr uint32_t kIzIndex = 24;             // the 6-bit IZ table index the payload was laid out for
inline constexpr uint32_t kAaStencilRegister = 25;   // 1 when the payload carries the antialias alpha / destination stencil register
inline constexpr uint32_t kDestinationDepth = 26;    // 1 when the payload carries the destination depth (2 registers)
inline constexpr uint32_t kSourceDepthToTarget = 27; // 1 when the render target write carries the interpolated source depth
inline constexpr uint32_t kNone = 0xFFFFFFFFu;
}  // namespace shader_target

// Binding table entry of texture 0: entries 0 to 7 are the render targets.
inline constexpr uint32_t kShaderTextureBindingBase = 8;

// The pipeline state a Gen4, G45 or Gen5 fragment kernel depends on (11.12.9): the windower chooses the payload's depth registers from
// it, so the kernel is compiled for one combination and the family unit programs exactly that one. Whether the shader kills pixels or
// computes depth comes from the program itself.
struct Gen4FragmentState {
  bool alpha_test = false;
  bool depth_write = false;
  bool depth_test = false;
  bool stencil_write = false;
  bool stencil_test = false;
  LineAntialiasing line_aa = LineAntialiasing::Off;
  bool statistics = false;   // pixel shader statistics are counted (the "promoted" kill case brings the source depth)
};

struct ShaderBackendConfig {
  bool compaction = true;   // compact the kernel where the generation can (section 11.13); false gives the native-only kernel
  // The dispatch width of fragment kernels: 8, 16 or 32 (16 or 32 from Xe2); 0 picks SIMD8 before Xe2 and SIMD16 from Xe2. A width the
  // generation does not dispatch is refused with Unsupported (Gen4 to Gen6: 8 or 16).
  uint8_t fragment_simd = 0;
  Gen4FragmentState gen4_fragment;   // Gen4, G45 and Gen5 fragment kernels only
};

// Whether the back end generates code for `g` for any stage (Gen4 to Xe3P), and for that stage (vertex and fragment from Gen4).
bool shader_backend_supports(Generation g);
bool shader_backend_supports(Generation g, gpu::ShaderBackendStage stage);

class IntelEuShaderBackend final : public gpu::IShaderBackend {
 public:
  IntelEuShaderBackend(allocators::IAllocator& allocator, const DeviceTraits& device, const ShaderBackendConfig& config = {})
      : allocator_(allocator), device_(device), config_(config) {}

  // "Intel EU Gen4 (965)" ... "Intel EU Xe3P".
  const char* name() const override;
  // shader_backend_supports(generation, stage): vertex and fragment from Gen4, nothing else.
  bool supports(gpu::ShaderBackendStage stage) const override;
  [[nodiscard]] gpu::ShaderError compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options,
                                         gpu::ShaderBinary& out) const override;

  const DeviceTraits& device() const { return device_; }

 private:
  allocators::IAllocator& allocator_;
  DeviceTraits device_;
  ShaderBackendConfig config_;
};

}  // namespace hardware::intel_eu
