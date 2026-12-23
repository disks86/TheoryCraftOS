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

// Depth, stencil, alpha test, LRZ and blending of an A5xx (docs/Hardware/Qualcomm/AdrenoA5xx.md 11 "Depth, stencil, LRZ, blending"):
//
//   emit_depth_stencil   RB_DEPTH_CNTL, the Z test placement (RB_DEPTH_PLANE_CNTL / GRAS_SU_DEPTH_PLANE_CNTL), RB_STENCIL_CONTROL,
//                        RB_STENCILREFMASK(_BF), RB_ALPHA_CONTROL
//   z_test_mode          early Z unless the shader writes depth, kills or reads frag-coord z
//   LrzState             the GRAS_LRZ_CNTL value of each draw, with the invalidation rule (another depth direction or a direct depth write keeps LRZ
//                        off until the next depth clear) and the LRZ_WRITE conditions of the binning pass
//   emit_lrz_buffer      GRAS_LRZ_BUFFER_BASE / PITCH / FAST_CLEAR_BUFFER_BASE
//   emit_blend           RB_MRT[n].CONTROL / BLEND_CONTROL, RB_BLEND_CNTL, SP_BLEND_CNTL, the constant colour RB_BLEND_RED..ALPHA in its formats
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"

namespace hardware::adreno_a5xx {

enum class StateError : uint8_t { None, BadArgument, Stream };
const char* state_error_name(StateError error);

struct StencilFace {
  uint8_t func = 7;                // adreno_compare_func (ALWAYS)
  uint8_t fail = 0, zpass = 0, zfail = 0;   // adreno_stencil_op
  uint8_t ref = 0, mask = 0xFF, write_mask = 0xFF;
};
struct DepthStencilDesc {
  bool depth_test = false, depth_write = false, depth_clamp = false;
  uint8_t depth_func = 1;          // adreno_compare_func (LESS)
  bool stencil_test = false;
  bool two_sided = false;          // the back face uses `back`
  StencilFace front, back;
  bool alpha_test = false;
  uint8_t alpha_func = 7;
  uint8_t alpha_ref = 0;           // 8-bit reference
};
// What the fragment shader does that moves the Z test (11).
struct FragmentDepthUse {
  bool writes_depth = false;
  bool kills = false;              // discard
  bool reads_fragcoord_z = false;
  bool writes_sample_mask = false;
};
uint32_t z_test_mode(const FragmentDepthUse& use);   // a5xx_ztest_mode
[[nodiscard]] StateError emit_depth_stencil(adreno_cs::StreamWriter& out, const DepthStencilDesc& desc, const FragmentDepthUse& use);

// --- LRZ ---
// What else a draw does that forbids LRZ writes (11).
struct LrzDrawUse {
  bool blending = false;
  bool logic_op_reads_destination = false;
  bool alpha_to_coverage = false;
};
class LrzState {
 public:
  // A depth clear makes the buffer valid again; the direction is chosen by the next draw that tests depth.
  void depth_cleared();
  // GRAS_LRZ_CNTL for a draw. `binning`: the draw is in the binning pass (the only place LRZ_WRITE is set). Updates the invalidation.
  uint32_t draw(const DepthStencilDesc& depth, const FragmentDepthUse& fragment, const LrzDrawUse& use, bool binning);
  bool valid() const { return valid_; }

 private:
  enum class Direction : uint8_t { Unknown, Less, Greater };
  bool valid_ = false;
  Direction direction_ = Direction::Unknown;
};
// The LRZ buffer of a depth surface: `buffer` is its start (fast-clear area first), laid out by compute_lrz().
[[nodiscard]] StateError emit_lrz_buffer(adreno_cs::StreamWriter& out, uint64_t buffer, const LrzLayout& layout);

// --- Blending ---
struct BlendTarget {
  bool blend = false;
  uint8_t rgb_src = 1, rgb_dst = 0, rgb_op = 0;      // adreno_rb_blend_factor, a3xx_rb_blend_opcode (ONE, ZERO, ADD)
  uint8_t alpha_src = 1, alpha_dst = 0, alpha_op = 0;
  uint8_t write_mask = 0xF;
};
struct BlendDesc {
  BlendTarget target[8];
  uint8_t target_count = 1;
  bool independent = false;
  bool logic_op = false;
  uint8_t rop = 0xC;                // a3xx_rop_code (COPY)
  bool alpha_to_coverage = false, alpha_to_one = false, dual_source = false;
  uint16_t sample_mask = 0xFFFF;
  uint32_t constant[4] = {};        // IEEE single bit patterns
};
[[nodiscard]] StateError emit_blend(adreno_cs::StreamWriter& out, const BlendDesc& desc);

}  // namespace hardware::adreno_a5xx
