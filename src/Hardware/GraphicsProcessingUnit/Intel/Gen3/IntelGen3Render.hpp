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

// The whole 3D state of a Gen3 draw and its emission (docs/Hardware/Intel/Gen3.md 11.2, 11.4, 18.12, 18.17, 18.18): the order of 11.2
// (invariant block, load state immediate 1, dynamic state, static state, maps and samplers, constants and program, drawing rectangle),
// the flushes it requires (MI_FLUSH with map cache invalidate before a colour or depth buffer change, the pipeline flush before a
// drawing-rectangle offset change or an early-depth toggle), the classic early depth rule, and the render-target format rules of 11.4
// (blend factors of alpha-only and alpha-less targets, the red/blue permutation of RGBA-ordered targets).
//
// IntelGen3StateEmitter remembers the words of each group it last sent and sends a group again only when its words differ, so state
// that did not change costs nothing; invalidate() forgets everything (the start of every batch: the engine keeps whatever any client
// sent last, 17).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Program.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3State3d.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Texture.hpp"

namespace hardware::intel_gen3 {

// How a render target stores the pipeline's output (11.4, 11.10).
enum class TargetOrder : uint8_t {
  Argb,        // the hardware order (B, G, R, A in memory)
  Rgba,        // R, G, B, A in memory: red and blue swapped in the program output, write masks and blend colour
  Rgbx,        // as Rgba with no alpha
  Xrgb,        // hardware order, no alpha (X8 formats)
  Alpha8,      // 8-bit target holding alpha
  Luminance8,  // 8-bit target holding luminance or intensity
};
// The output swizzle MOV a target needs (11.10): false when none.
bool target_output_swizzle(TargetOrder order, Channel (&swizzle)[4]);
// 11.4: blend factors and write masks of `pixel` and `alpha` for `order`, and the constant colour permuted like the output.
void adapt_to_target(TargetOrder order, PixelState* pixel, IndependentAlpha* alpha, uint32_t* blend_color);

struct RenderState {
  // Load state immediate 1 (11.5).
  VertexFormat vertex;
  RasterState raster;
  PixelState pixel;
  TexCoordFlags texcoord_flags[kTexCoordSets] = {};
  uint64_t vertex_buffer = 0;                 // S0: 0 when only inline primitives are drawn
  bool vertex_buffer_no_auto_invalidate = false;
  uint32_t vertex_max_index = 0;              // S1 bits 15:0 (0 in the reference)
  float depth_offset_constant = 0.0f;         // S7

  // Dynamic state (11.2 step 4).
  LogicOp logic_op = LogicOp::Copy;
  bool two_sided_stencil = false;
  StencilFace back;
  IndependentAlpha alpha;
  uint32_t blend_color = 0;
  bool stipple_enable = false;
  uint16_t stipple = 0;
  bool scissor = false;
  uint32_t scissor_xmin = 0, scissor_ymin = 0, scissor_xmax = 0, scissor_ymax = 0;
  float depth_offset_scale = 0.0f;

  // Static state (step 5).
  bool has_color = true;
  RenderBuffer color;
  ColorFormat color_format = ColorFormat::Argb8888;
  bool has_depth = false;
  RenderBuffer depth;
  DepthFormat depth_format = DepthFormat::Fixed24;
  uint8_t dither = 0;                         // destination variables bits 27:26

  // Maps and samplers (step 6): slots in ascending order.
  MapState maps[16] = {};
  uint32_t map_count = 0;
  SamplerWords samplers[16] = {};
  uint32_t sampler_count = 0;

  // Program (step 7).
  const FragmentProgram* program = nullptr;

  // Drawing rectangle (step 8).
  DrawingRectangle rect;
};

// 11.4: classic early depth only on a class 945 chip, with a tiled depth buffer, when the program does not write depth.
bool classic_early_depth(const Chip& chip, const RenderState& state);

class IntelGen3StateEmitter {
 public:
  explicit IntelGen3StateEmitter(const Chip& chip) : chip_(chip) {}

  // Forget what was sent: the next emit() sends the invariant block and every group.
  void invalidate();
  // Emits what `state` needs on top of what was sent last, in the order of 11.2 with its flushes. On failure nothing that was emitted
  // is remembered (the emitter is invalidated) and the writer holds a partial sequence: the caller drops the batch.
  [[nodiscard]] Status emit(intel_mem::IntelMemCommandWriter& w, const RenderState& state);
  // The clear of 11.12 against the state last emitted (which must be current). Each sequence of clear_plan is sent; the scissor is
  // not restored, so the dynamic group is sent again by the next emit().
  [[nodiscard]] Status clear(intel_mem::IntelMemCommandWriter& w, const ClearRequest& request, bool keep_stencil);

  // S0 was loaded outside emit() (emit_indirect_chunks): remember it, so that the next emit() sends its own S0 again if it differs.
  void s0_changed(uint32_t s0) {
    if (lis_.valid) lis_words_[1] = s0;
  }

  // Counters for tests and diagnostics: flushes of each kind sent since construction.
  uint32_t buffer_flushes() const { return buffer_flushes_; }
  uint32_t pipeline_flushes() const { return pipeline_flushes_; }

 private:
  static constexpr uint32_t kLisWords = 1 + kMaxLoadStateWords;
  static constexpr uint32_t kDynamicWords = 24;
  static constexpr uint32_t kStaticWords = 2 * kBufferInfoDwords + kDestinationVariablesDwords;
  static constexpr uint32_t kMapWords = 2 * (2 + 3 * 16);   // map state and sampler state
  static constexpr uint32_t kProgramWords = 1 + 3 * kMaxProgramInstructions + 2 + 4 * kConstantRegisters;

  struct Group {
    uint32_t count = 0;
    bool valid = false;
  };
  [[nodiscard]] Status encode_lis(const RenderState& s, ArrayView<uint32_t> out, uint32_t* count) const;
  [[nodiscard]] Status encode_dynamic(const RenderState& s, ArrayView<uint32_t> out, uint32_t* count) const;
  [[nodiscard]] Status encode_static(const RenderState& s, ArrayView<uint32_t> out, uint32_t* count) const;
  [[nodiscard]] Status encode_maps(const RenderState& s, ArrayView<uint32_t> out, uint32_t* count) const;
  [[nodiscard]] Status encode_program(const RenderState& s, ArrayView<uint32_t> out, uint32_t* count) const;

  Chip chip_;
  bool invariant_sent_ = false;
  Group lis_, dynamic_, static_, maps_, program_, rect_;
  uint32_t lis_words_[kLisWords] = {};
  uint32_t dynamic_words_[kDynamicWords] = {};
  uint32_t static_words_[kStaticWords] = {};
  uint32_t map_words_[kMapWords] = {};
  uint32_t program_words_[kProgramWords] = {};
  uint32_t rect_words_[kDrawingRectangleDwords] = {};
  ColorFormat color_format_ = ColorFormat::Argb8888;
  DepthFormat depth_format_ = DepthFormat::Fixed24;
  uint32_t buffer_flushes_ = 0, pipeline_flushes_ = 0;
  // Scratch for the encodings of the next state (members, not stack: the program group alone is 2 KiB).
  uint32_t scratch_[kProgramWords] = {};
};

}  // namespace hardware::intel_gen3
