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
// checklist item K2): TGSI vertex and fragment programs compiled to EU kernels for one device, through the unit's own builders (payload
// layouts of 11.12, the URB, sampler and render target messages of 11.11, the kernel builder and assembler of K1 with the workarounds,
// the scoreboard and compaction).
//
// The code generator covers Gen8 to Gen12.5: SIMD8 vertex shaders (the payload of 11.12.1, the VUE written with SIMD8 URB writes) and
// SIMD8 fragment shaders (the Gen6-to-Gen12.5 payload of 11.12.5, the render target write of 11.11.3). Each TGSI vec4 component is one
// register of 8 channels (Align1, a scalarised program), so a program is the same code on every one of these generations up to the
// instructions that differ (PLN up to Gen9, three-source MAD from Gen11, the software scoreboard from Gen12). Other generations answer
// supports() false; their payloads and messages differ (4x2 vertex threads before Gen8, 64-byte registers and LSC URB access from Xe2),
// see the status file.
//
// What a family unit programs around the kernel comes from ShaderMetadata and the target words named below. The register layout the
// kernel expects:
//   - vertex: r0, r1 URB handles, the pushed constants (two vec4 rows of the constant block per register, CONST[i] in register
//     kConstantStart + i / 2, bytes 16 x (i % 2)), then the vertex elements, four components each (one register per component), in the
//     order of the inputs that are not system values; a program that reads VERTEXID or INSTANCEID gets one more element after them
//     (kSgvElement) whose component kVertexIdComponent holds the vertex ID and kInstanceIdComponent the instance ID (3DSTATE_VF_SGVS);
//   - fragment: the payload of 11.12.5 for SIMD8 with the perspective pixel barycentrics when any input is interpolated, source depth
//     and W when POSITION.z / .w are read, the constants as above, then the setup data of every fragment input that is not POSITION or
//     FACE, in input order (ShaderLink::location is that order);
//   - the VUE of a vertex shader: slot 0 the Gen6 header (W the point size when PSIZE is written), slot 1 the position, then every other
//     output in output order (ShaderLink::location is the slot);
//   - textures: SAMP[i] is sampler state i and binding table entry kTextureBindingBase + i; colour i is binding table entry i and blend
//     state entry i.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuGeneration.hpp"

namespace hardware::intel_eu {

// The words of ShaderMetadata::target this back end fills.
namespace shader_target {
inline constexpr uint32_t kGeneration = 0;           // static_cast<uint32_t>(Generation) of the code
inline constexpr uint32_t kDispatchSimd = 1;         // the SIMD width the stage must dispatch (8)
inline constexpr uint32_t kRegistersUsed = 2;        // the highest register the kernel touches + 1
inline constexpr uint32_t kConstantStart = 3;        // the first pushed-constant register ("dispatch GRF start register for constant/setup data")
inline constexpr uint32_t kConstantRegisters = 4;    // pushed-constant registers (the constant buffer read length in 256-bit units)
inline constexpr uint32_t kInputStart = 5;           // vertex: first vertex-element register (URB data start); fragment: first setup register
inline constexpr uint32_t kInputRegisters = 6;       // vertex: element registers (4 per element); fragment: setup registers (2 per input)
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
inline constexpr uint32_t kNone = 0xFFFFFFFFu;
}  // namespace shader_target

// Binding table entry of texture 0: entries 0 to 7 are the render targets.
inline constexpr uint32_t kShaderTextureBindingBase = 8;

struct ShaderBackendConfig {
  bool compaction = true;   // compact the kernel where the generation can (section 11.13); false gives the native-only kernel
};

// Whether the back end generates code for `g` (Gen8 to Gen12.5).
bool shader_backend_supports(Generation g);

class IntelEuShaderBackend final : public gpu::IShaderBackend {
 public:
  IntelEuShaderBackend(allocators::IAllocator& allocator, const DeviceTraits& device, const ShaderBackendConfig& config = {})
      : allocator_(allocator), device_(device), config_(config) {}

  // "Intel EU Gen8 (Broadwell)" ... "Intel EU Gen12.5 (Alchemist, Meteor Lake)"; "Intel EU (no code generator)" for other generations.
  const char* name() const override;
  // Vertex and fragment on a generation shader_backend_supports(); nothing elsewhere.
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
