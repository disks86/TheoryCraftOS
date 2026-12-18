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

// What the Strix Halo graphics engine's two users share: Gfx11GraphicsDevice (a device of its own) and Gfx11DrawOffload (the draws the CPU
// renderer hands over). A stage is one TGSI shader compiled to RDNA 3 code; a program is a vertex and a pixel stage linked for a pipeline's
// state; a draw is a program run once on views of the targets, textures, vertices and constants (AmdGfx11Rings::draw).
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Rdna3/Rdna3Compiler.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11Draw.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11Rings.hpp"
#include "ObjectContainer/List.hpp"

namespace graphics::gfx11 {

// One shader compiled. A vertex stage's outputs and a pixel stage's inputs keep their declared meanings, which link the two.
struct Stage {
  explicit Stage(allocators::IAllocator& allocator) : code(allocator), shader(allocator) {}
  ShaderStage stage = ShaderStage::Vertex;
  List<uint32_t> code;
  rdna3::ShaderInfo info;
  gcn::TgsiShader shader;   // (kept for a pixel shader that writes COLOR[0] to every target: compiled again for the pipeline's count)
  uint32_t registers = 0;
  gcn::TgsiSemantic semantic[gcn::TgsiShader::kMaxInputs > gcn::TgsiShader::kMaxOutputs ? gcn::TgsiShader::kMaxInputs : gcn::TgsiShader::kMaxOutputs] = {};
  uint8_t semantic_index[sizeof semantic / sizeof semantic[0]] = {};
};

// Compiles `tgsi` (a vertex or fragment shader) into `out`. False when the text is not one the compiler takes.
[[nodiscard]] bool compile_stage(allocators::IAllocator& allocator, const char* tgsi, ShaderStage stage, Stage* out);

// A vertex and a pixel stage linked for one pipeline: the code the card runs, which vertex shader parameter each pixel shader input reads,
// and the blend state as the card has it. The pipeline's state is copied without its shader pointers.
struct Program {
  explicit Program(allocators::IAllocator& allocator) : vertex_code(allocator), pixel_code(allocator) {}
  GraphicsPipelineDesc desc;
  List<uint32_t> vertex_code, pixel_code;
  rdna3::ShaderInfo vertex_info, pixel_info;
  uint8_t ps_param[rdna3::abi::kMaxParams] = {};
  hardware::Gfx11Blend blend;
};

// Links `vs` and `fs` for `desc` into `out`. False for state the card does not draw (depth and stencil, independent blending, instancing,
// a blend factor it lacks) or stages that do not fit together (an input nothing writes, fewer colours than targets).
[[nodiscard]] bool link_program(allocators::IAllocator& allocator, const Stage& vs, const Stage& fs, const GraphicsPipelineDesc& desc, Program* out);

// A texture as a draw reads it: one level of a 2D image.
struct DrawTexture {
  ArrayView<const uint32_t> pixels;   // rows of `width`, 0xAARRGGBB (with rgba: R, G, B, A bytes in memory order); empty: not bound
  uint32_t width = 0, height = 0;
  bool rgba = false;
  uint64_t address = 0;               // the engine's address of `pixels` when they are in the video memory (AmdImageHeap); 0: they are not
  SamplerDesc sampler;
};

// One draw of a list of triangles: everything it reads and the targets it writes, as views.
struct DrawInput {
  ArrayView<uint32_t> targets[hardware::kGfx11MaxTargets];   // the pass's colour targets, all `width` x `height`, in and out
  bool target_rgba[hardware::kGfx11MaxTargets] = {};
  uint64_t target_address[hardware::kGfx11MaxTargets] = {};   // (as DrawTexture::address)
  uint32_t target_count = 0, width = 0, height = 0;
  Viewport viewport;
  Rect2D scissor;                        // the pixels the draw may change (inside the targets)
  ConstByteView streams[kMaxVertexBuffers];   // each slot's vertices from the bound offset (empty: nothing bound)
  ConstByteView indices;                 // from the bound offset
  IndexType index_type = IndexType::Uint16;
  bool indexed = false;
  uint32_t count = 0, first = 0;
  int32_t base_vertex = 0;
  ArrayView<const float> constants;      // rows of four
  DrawTexture textures[rdna3::abi::kMaxSamplers];
};

// Room a draw keeps between draws (the repacked vertices); grown as needed.
struct DrawScratch {
  explicit DrawScratch(allocators::IAllocator& a) : allocator(a) {}
  ~DrawScratch();
  DrawScratch(const DrawScratch&) = delete;
  DrawScratch& operator=(const DrawScratch&) = delete;
  allocators::IAllocator& allocator;
  ByteView vertices;
};

// Whether the card's sampler can do what `s` asks (its filter for both minification and magnification, the address modes, a standard
// border colour, no comparison, anisotropy or reduction, normalised coordinates).
[[nodiscard]] bool sampler_supported(const SamplerDesc& s);

// Whether the engine can draw into or sample, where it is, an image of rows of `width` pixels at engine address `address` (0: not in the
// video memory): its rows must have the engine's linear pitch (a multiple of 64 pixels) and it must start on 256 bytes.
constexpr bool in_place(uint64_t address, uint32_t width) { return address != 0 && width % 64 == 0 && address % 256 == 0; }

// The card's request for `program` run on `input` (the vertices repacked into `scratch`, the indices resolved; a target or texture that is
// in the video memory with rows the engine can use is drawn or sampled in place, any other copied). nullptr when it is made;
// otherwise why not.
[[nodiscard]] const char* build_request(DrawScratch& scratch, const Program& program, const DrawInput& input, hardware::Gfx11DrawRequest* out);

// Runs `program` once on `input`. nullptr when it drew; otherwise why not, with the targets unchanged.
[[nodiscard]] const char* run_draw(hardware::AmdGfx11Rings& rings, DrawScratch& scratch, const Program& program, const DrawInput& input);

}  // namespace graphics::gfx11
