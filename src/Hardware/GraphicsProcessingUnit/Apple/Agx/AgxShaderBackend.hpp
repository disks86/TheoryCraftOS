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

// The AGX shader compiler (Agx.md 11.9): TGSI to AGX machine code through the G5a encoder (AgxShaderEncoder.hpp), with the calling
// conventions Mesa uses between separately compiled parts.
//
// Vertex programs read attribute a component c in r(8 + 4a + c) (where a vertex prolog fetched it), the vertex id in r5 and the instance
// id in r6, and end by storing every vertex output slot with st_var (11.5: position in slots 0..3, then each other output in TGSI order,
// four slots each, then the point size). Fragment programs interpolate their inputs from coefficient registers (iterproj for smooth
// inputs, through W; ldcf for flat ones), and leave their results where the fragment epilog reads them: colour i in r(4 + 4i), depth in
// r2, and the samples that survive discards in r1l. The epilog (agx_fragment_epilog) tests and kills samples with sample_mask/zs_emit and
// stores the colours to the tilebuffer with st_tile; it is appended to the main program, which is therefore compiled with
// ShaderOptions::standalone = false. agx_link_varyings builds the coefficient binding table from the two programs' metadata.
//
// Uniform registers (16-bit units): a vertex program's convention block is 6n + 5 halves for n attributes (the prolog's base addresses,
// clamps, base vertex/instance and draw id), a fragment program's is 16 halves (spilled render-target heap, blend constants, root
// table); CONST[i].c follows at kAgxTargetConstantBase + 8i + 2c. Texture SAMP/SVIEW i uses texture state register i and sampler state
// register i (loaded by the USC Texture and Sampler records). Array textures (1D/2D/cube arrays) need the layer count of their view
// (cubes for a cube array: the descriptor's depth field + 1) in a 32-bit uniform after the constants: the layer coordinate is rounded to
// nearest even, negative values and NaN go to 0, and it is clamped to count - 1, as GL and Vulkan define the layer of an array lookup.
//
// Register allocation: r0 (r0l is the nesting counter, set to 0 at entry when the program branches) and r1 are never allocated; the
// fixed registers of the convention are reserved, a block of scratch registers serves the lowering of each instruction, and the TGSI
// temporaries, the vertex outputs and the vertex inputs (after their last use) share the rest by linear scan over the instruction order,
// which is exact because the TGSI the parser accepts has no loops. Every TGSI component is one 32-bit register.
//
// Facts taken from Mesa where Agx.md is silent (listed in the status file): sine as sinr then sinc and a multiply on x/(2 pi) reduced to
// quadrants; asr's value and shift in its first two sources; a float ALU destination of 16 bits rounds to fp16 (the texture LOD); the
// coefficient register of a flat input loads three values of which the third is the constant term; the else and if conditions Mesa
// emits; wait-pixel masks 0xC before st_tile and 0x1 before the sample tests.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxStateRecords.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxTilebuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::agx {

// The words of ShaderMetadata::target this backend fills.
enum AgxShaderTarget : uint32_t {
  kAgxTargetGeneralHalves = 0,          // general registers the program uses, in halves, a multiple of 8 (USC Registers record)
  kAgxTargetUniformHalves = 1,          // uniform halves the program reads: the convention block and the constants
  kAgxTargetConstantBase = 2,           // the uniform half of CONST[0].x
  kAgxTargetAttributeCount = 3,         // vertex: n of the convention block (the highest attribute + 1)
  kAgxTargetVertexOutputs = 4,          // vertex: 32-bit vertex output slots written (VDM vertex outputs, PPP output size)
  kAgxTargetPointSizeSlot = 5,          // vertex: the point size's slot, or kAgxNoSlot
  kAgxTargetCoefficientRegisters = 6,   // fragment: coefficient registers the program reads (W, Z, then the inputs)
  kAgxTargetReadsZ = 7,                 // fragment: coefficient register 1 is fragment Z
  kAgxTargetWritesSampleMask = 8,       // fragment: r1l holds the samples that survive (the program discards)
  kAgxTargetColorRegisters = 9,         // fragment: bit i when r(4 + 4i) .. r(7 + 4i) hold colour i
  kAgxTargetTextureStates = 10,         // texture state registers used (the highest + 1)
  kAgxTargetSamplerStates = 11,         // sampler state registers used
  kAgxTargetInputComponents = 12,       // fragment: two bits per input i at 2i: the coefficient registers it has, minus one
  kAgxTargetSystemValues = 13,          // vertex: bit 0 vertex id, bit 1 instance id; fragment: bit 0 position, bit 1 face
  kAgxTargetWritesDepth = 14,           // fragment: r2 holds the depth
  kAgxTargetLayerCountBase = 15,        // the uniform half of SAMP[0]'s layer count (32-bit; SAMP[i] at + 2i), or kAgxNoSlot
  kAgxTargetArraySamplers = 16,         // bit i: SAMP[i] is sampled as an array texture and needs its layer count uniform
};
inline constexpr uint32_t kAgxNoSlot = 0xFFFFFFFFu;
inline constexpr uint32_t kAgxFragmentUniformHalves = 16;
inline constexpr uint32_t kAgxMaxAttributes = 16;
inline constexpr uint32_t kAgxColorRegisterBase = 4;     // r4: colour 0 (32-bit register units)
inline constexpr uint32_t kAgxDepthRegister = 2;
inline constexpr uint32_t kAgxSampleMaskHalf = 2;        // r1l
inline constexpr uint32_t kAgxWCoefficient = 0, kAgxZCoefficient = 1;

class AgxShaderBackend final : public gpu::IShaderBackend {
 public:
  explicit AgxShaderBackend(allocators::IAllocator& allocator) : allocator_(allocator) {}
  const char* name() const override { return "Apple AGX G13/G14"; }
  bool supports(gpu::ShaderBackendStage stage) const override {
    return stage == gpu::ShaderBackendStage::Vertex || stage == gpu::ShaderBackendStage::Fragment;
  }
  // Vertex programs end with stop when standalone; fragment programs must be compiled with standalone = false and completed with
  // agx_fragment_epilog (a standalone fragment program would need the tilebuffer layout, which ShaderOptions does not carry:
  // ShaderError::Unsupported).
  [[nodiscard]] gpu::ShaderError compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const override;

 private:
  allocators::IAllocator& allocator_;
};

// ------------------------------------------------------------------------------------------------------------------- fragment epilog

// Blending (the GL and Vulkan blend equations). Dual-source factors are not here: the backend's programs have one colour per target.
enum class AgxBlendFactor : uint8_t {
  Zero, One, SrcColor, OneMinusSrcColor, DstColor, OneMinusDstColor, SrcAlpha, OneMinusSrcAlpha, DstAlpha, OneMinusDstAlpha,
  ConstantColor, OneMinusConstantColor, ConstantAlpha, OneMinusConstantAlpha, SrcAlphaSaturate,
};
enum class AgxBlendOp : uint8_t { Add, Subtract, ReverseSubtract, Min, Max };
inline constexpr uint32_t kAgxBlendFactorCount = 15, kAgxBlendOpCount = 5;

struct AgxBlend {
  bool enabled = false;
  AgxBlendOp rgb_op = AgxBlendOp::Add;
  AgxBlendFactor rgb_src = AgxBlendFactor::One, rgb_dst = AgxBlendFactor::Zero;
  AgxBlendOp alpha_op = AgxBlendOp::Add;
  AgxBlendFactor alpha_src = AgxBlendFactor::One, alpha_dst = AgxBlendFactor::Zero;
};

// What the API format's values are, which decides the clamping of blending: fixed-point targets clamp the source colour and the blend
// constants to [0, 1] (unorm) or [-1, 1] (snorm) first; float targets do not clamp; integer targets are never blended (GL and Vulkan
// apply blending only to fixed- and floating-point buffers), whatever `blend.enabled` says.
enum class AgxTargetNumbers : uint8_t { Unorm, Snorm, Float, Integer };

struct AgxEpilogTarget {
  bool bound = false;
  uint8_t render_format = 0;     // AgxRenderFormat
  uint8_t components = 4;        // of the API format (the channels st_tile writes)
  uint8_t write_mask = 0xF;      // the pipeline's colour write mask
  AgxTargetNumbers numbers = AgxTargetNumbers::Unorm;
  AgxBlend blend;
  // Integer targets: the API format's channel widths and signedness. A channel narrower than 32 bits is clamped to its range before the
  // store (Mesa's software clamp: st_tile into an 8- or 16-bit integer render format keeps the low bits, so 300 in R8_UINT would read
  // back as 44, and the API asks for 255).
  bool integer_signed = false;
  uint8_t channel_bits[4] = {32, 32, 32, 32};
};

struct AgxEpilogKey {
  const AgxTilebufferLayout* layout = nullptr;
  AgxEpilogTarget targets[kAgxMaxRenderTargets];
  const gpu::ShaderMetadata* fragment = nullptr;   // the main program's metadata (colours, sample mask, depth)
  // The sampler state register holding agx_txf_sampler(), for reading spilled targets back (blending, partial write masks); kAgxNoSlot
  // when the program has none (then such a read is refused).
  uint32_t txf_sampler_state = kAgxNoSlot;
};

// Appends the epilog for `key` to `code` and ends the program. A target is replaced (write mask honoured), or blended with what the
// tilebuffer holds (read back with ld_tile, the blend constants from the convention's uniforms u4, u6, u8, u10). A partial write mask
// on a render format without per-channel masks (RGB10A2, RG11B10F, RGB9E5) is a read-modify-write of the whole pixel. With several
// samples per pixel, a target that reads the tilebuffer is read, blended and written one sample at a time (each sample has its own
// destination). Integer targets with channels narrower than 32 bits are clamped to the channel's range (unsigned [0, 2^b - 1], signed
// [-2^(b-1), 2^(b-1) - 1]) before the store; an 8- or 16-bit integer render format needs Integer numbers and channels that fit it.
// A spilled target (AgxSpilledTarget.hpp) is written with imgw through its PBE in the spilled-target heap at u0, at every covered sample
// (the input coverage, less the samples the program discarded) of a pixel inside the image; it is read back through its texture
// descriptor (sampler state `txf_sampler_state`) where a tilebuffer target would be read with ld_tile, one sample at a time. Samples
// that the depth or stencil test rejects are still written to a spilled target (as in Mesa: the image write does not see the test).
// `*general_halves` gets the registers the epilog uses, to merge with the main program's count; `*spilled` (when given) the targets
// written to memory (the Fragment shader word's tag write disable must then be clear even when no tilebuffer target is written).
[[nodiscard]] gpu::ShaderError agx_fragment_epilog(const AgxEpilogKey& key, ByteBuffer& code, uint32_t* general_halves, const char** message,
                                                   uint32_t* spilled = nullptr);

// What the linked fragment program (main program and epilog) does to the tilebuffer and memory (Mesa's agx_shader_info, merged over the
// program and its epilog), which decides the pass type, tag write disable and triangle merging of Fragment control 2 and the early Z
// test of the USC Fragment properties, as Mesa's linker decides them.
struct AgxFragmentFacts {
  bool writes_tilebuffer = false;    // an st_tile of a colour target
  bool writes_memory = false;        // a spilled target's imgw (or the program's own stores)
  bool writes_sample_mask = false;   // discards, or writes depth (zs_emit uses the same mechanism)
  bool reads_tilebuffer = false;     // blending or a partial write mask on a tilebuffer target (ld_tile)
  bool writes_depth = false;
  // The fragment program has no effect on the tilebuffer: the hardware may skip it (Mesa then also leaves out the Fragment shader word).
  bool tag_write_disable() const { return !(writes_tilebuffer | writes_memory | writes_sample_mask); }
  cs::PassType pass_type() const;
  // USC Fragment properties: early Z testing unless the program writes the sample mask (Agx.md 11.2).
  bool early_z() const { return !writes_sample_mask; }
};

// The facts of the fragment program the epilog for `key` completes (the targets it stores, reads back and writes to memory, the
// program's discards and depth). Invalid for a key agx_fragment_epilog refuses.
[[nodiscard]] Status agx_fragment_facts(const AgxEpilogKey& key, AgxFragmentFacts* out);

// ------------------------------------------------------------------------------------------------------------------- varying linkage

inline constexpr uint32_t kAgxMaxCoefficientBindings = 2 + gpu::ShaderMetadata::kMaxInputs;

struct AgxVaryingLink {
  uint32_t slots32 = 0;                  // the fragment side's 32-bit varying slots: W, Z when read, then the user varyings
  uint32_t coefficient_registers = 0;
  uint32_t binding_count = 0;
  AgxCoefficientBinding bindings[kAgxMaxCoefficientBindings];
};

// The vertex of a triangle whose values flat inputs take (0, 1 or 2): the last vertex (2) or the first (0); for a triangle fan with the
// first vertex provoking it is vertex 1, since vertex 0 of every fan triangle is the fan's centre (the shade model "flat vertex 1",
// Agx.md 11.5, as Mesa chooses it).
constexpr uint32_t agx_provoking_vertex(bool last, bool triangle_fan) { return last ? 2u : triangle_fan ? 1u : 0u; }

// Matches the fragment program's inputs with the vertex program's outputs by semantic; flat inputs read `provoking_vertex`
// (agx_provoking_vertex). Invalid when an input has no output, the provoking vertex is above 2, or the metadata is not of a vertex and a
// fragment program of this backend.
[[nodiscard]] Status agx_link_varyings(const gpu::ShaderMetadata& vertex, const gpu::ShaderMetadata& fragment, uint32_t provoking_vertex,
                                       AgxVaryingLink* out);

}  // namespace hardware::agx
