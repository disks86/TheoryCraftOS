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

// The fixed-function unit states of docs/Hardware/Intel/Gen4Gen5.md 11.6 to 11.11, written into the state buffer (the caller places
// them at the alignment 9.5 gives: 32 bytes, COLOR_CALC_STATE 64) and pointed to by 3DSTATE_PIPELINED_POINTERS:
//
//  - VS_STATE (11.6): GRF count, alternate floating point, single program flow forced on Ironlake, dispatch GRF, vertex and constant
//    reads, the entry count (in units of 4 on Ironlake), threads = clamp(nr_vs / 2, 1, chip max) - 1, function enable.
//  - GS_STATE (11.7): the decomposing kernel's state; two threads when nr_gs >= 8.
//  - CLIP_STATE (11.8) and CLIP_VIEWPORT with the guard band of `compute_guard_band`; threads (16 on ILK, 2 otherwise, when nr_clip
//    >= 10; else 1 with nr_clip >= 5; an even entry count with several threads); user-clip flags with the 965's six planes and the
//    negative-W bit 6; negative-W clip test on G45/GM45.
//  - SF_STATE (11.9) and SF_VIEWPORT with its scissor rectangle: dispatch GRF 3, read offset 1, threads min(nr_sf, 48 or 24) - 1, the
//    line-width rules (integer for non-smooth lines, at least 1.5 for smooth ones), end-cap widths, AA distance mode on G4X/ILK, the
//    provoking vertices of each convention, point width in 8.3.
//  - WM_STATE (11.10): one kernel width on 965/G4X, the three Ironlake slots of the "variable pixel dispatch" mapping, thread dispatch
//    only when the kernel has an effect, the depth offset (constant = units * 2), AA region widths 0.5 and 1.0, statistics.
//  - COLOR_CALC_STATE (11.11) and CC_VIEWPORT: stencil both faces with the write enable only for a nonzero mask of an enabled face,
//    depth, alpha test in float32, logic op only on UNORM targets, one blend function, the dual-source rule.
//  - Commands of 11.10/11.11: 3DSTATE_GLOBAL_DEPTH_OFFSET_CLAMP, _POLY_STIPPLE_PATTERN, _POLY_STIPPLE_OFFSET, _LINE_STIPPLE (inverse
//    repeat in 1.13), _DRAWING_RECTANGLE, _CONSTANT_COLOR.
//
// Every encoder writes exactly the generation's structure size into `out` and nothing on a refusal (BadArgument).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4StateCommon.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Urb.hpp"

namespace hardware::intel_gen4 {

// Structure sizes in dwords for the generation (the generated tables).
uint32_t vs_state_dwords(GenIndex gen);
uint32_t gs_state_dwords(GenIndex gen);
uint32_t clip_state_dwords(GenIndex gen);
uint32_t sf_state_dwords(GenIndex gen);
uint32_t wm_state_dwords(GenIndex gen);
uint32_t cc_state_dwords(GenIndex gen);

// --- 11.6

struct VsStateDesc {
  KernelRef kernel;
  bool single_program_flow = false;     // forced on Ironlake
  uint32_t binding_table_entries = 0;   // prefetch hint
  uint32_t sampler_count = 0;           // prefetch hint (the reference leaves 0)
  uint32_t sampler_state = 0;           // general-state pointer, 32-byte aligned, 0 without samplers
  uint32_t dispatch_grf = 1;            // first register of the pushed constants
  uint32_t vertex_read_length = 1;      // attribute slots in 256-bit units
  uint32_t constant_read_offset = 0, constant_read_length = 0;   // from the CURBE layout (11.4), 256-bit units
  bool statistics = false;
  bool vertex_cache_disable = false;
};
[[nodiscard]] MemStatus build_vs_state(Group group, const VsStateDesc& d, const UrbLayout& urb, ArrayView<uint32_t> out);
// The VS thread count field: clamp(nr_vs / 2, 1, chip max) - 1 (each thread holds an input and an output handle).
uint32_t vs_thread_field(Group group, uint32_t nr_vs);
// The 965G/965GM negative-W erratum (11.3) applies: the VS kernel zeroes the NDC position and sets header dword 3 bit 6, the clip
// state enables user-clip flag bit 6.
inline bool negative_w_erratum(Group group) { return is_gen4(group); }

// --- 11.7

struct GsStateDesc {
  KernelRef kernel;
  uint32_t vue_slots = 3;               // VUE slots of a vertex; the read length is slots / 2 rounded up
};
[[nodiscard]] MemStatus build_gs_state(Group group, const GsStateDesc& d, const UrbLayout& urb, ArrayView<uint32_t> out);

// --- 11.8

enum class ClipMode : uint8_t { Normal = 0, All = 1, ClipNonRejected = 2, RejectAll = 3, AcceptAll = 4, KernelClip = 5 };
struct ClipStateDesc {
  KernelRef kernel;
  uint32_t vue_slots = 3;
  uint32_t constant_read_offset = 0, constant_read_length = 0;   // the clip-plane part of the CURBE
  ClipMode mode = ClipMode::Normal;
  uint32_t user_planes = 0;             // bit mask of the enabled user clip planes (8 on G4X/ILK, 6 on the 965)
  bool depth_clip = true;               // viewport Z clip test (off for depth clamp)
  bool d3d_mode = false;                // API mode: z from 0 to w instead of -w to w
  uint32_t clip_viewport = 0;           // general-state pointer to the CLIP_VIEWPORT, 32-byte aligned
};
[[nodiscard]] MemStatus build_clip_state(Group group, const ClipStateDesc& d, const UrbLayout& urb, ArrayView<uint32_t> out);

// The guard band of 11.8 in NDC units, from the viewport scale (m00, m11) and translation (m30, m31) and the framebuffer size.
struct GuardBand {
  float xmin = 0, xmax = 0, ymin = 0, ymax = 0;
};
GuardBand compute_guard_band(float m00, float m11, float m30, float m31, uint32_t fb_width, uint32_t fb_height);
[[nodiscard]] MemStatus build_clip_viewport(const GuardBand& g, ArrayView<uint32_t> out);   // 4 dwords

// --- 11.9

enum class CullMode : uint8_t { Both = 0, None = 1, Front = 2, Back = 3 };
struct SfStateDesc {
  KernelRef kernel;
  uint32_t vertex_read_length = 1;      // slots after the header and NDC slots, 256-bit units
  uint32_t sf_viewport = 0;             // general-state pointer to the SF_VIEWPORT, 32-byte aligned
  bool front_ccw = true;
  CullMode cull = CullMode::None;
  bool scissor = true;
  float line_width = 1.0f;
  bool line_smooth = false;
  bool last_pixel = false;
  float point_width = 1.0f;
  bool point_size_from_vertex = false;
  bool sprite_points = false;
  bool first_vertex_convention = false;   // provoking vertex: false = last (GL default), true = first
};
[[nodiscard]] MemStatus build_sf_state(Group group, const SfStateDesc& d, const UrbLayout& urb, ArrayView<uint32_t> out);
// The line width field (u3.1) after the rules of 11.9.
uint32_t sf_line_width_field(float width, bool smooth);

struct ScissorBox {
  uint16_t xmin = 0, ymin = 0, xmax = 0, ymax = 0;   // inclusive
};
struct SfViewportDesc {
  float m00 = 1, m11 = 1, m22 = 1, m30 = 0, m31 = 0, m32 = 0;
  ScissorBox scissor;
};
[[nodiscard]] MemStatus build_sf_viewport(const SfViewportDesc& d, ArrayView<uint32_t> out);   // 8 dwords

// --- 11.10

struct PixelKernels {
  // Offsets of each width's code from the program's start (the program is `kernel.start`); `has_simd*` says which exist.
  bool has_simd8 = false, has_simd16 = false, has_simd32 = false;
  uint32_t offset8 = 0, offset16 = 0, offset32 = 0;
  uint32_t grf8 = 16, grf16 = 16, grf32 = 16;
  uint32_t dispatch_grf = 2;            // the SIMD8 kernel's (or, without one, the other kernel's) first constant/setup register
};
struct WmStateDesc {
  uint32_t program = 0;                 // kernel start pointer of the program (absolute on 965/G4X, from the instruction base on ILK)
  PixelKernels kernels;
  uint32_t scratch_bytes = 0, scratch_base = 0;
  bool ieee_float = true;               // alternate mode only when the kernel was compiled for it
  uint32_t binding_table_entries = 0;
  uint32_t sampler_count = 0;
  uint32_t sampler_state = 0;
  uint32_t constant_read_offset = 0, constant_read_length = 0;
  uint32_t varying_slots = 0;           // setup read length = slots * 2
  // What the kernel does: thread dispatch only when something is written or discarded.
  bool writes_color = false, writes_depth_computed = false, depth_write = false, discards = false, alpha_test = false;
  bool uses_source_depth = false;
  // The colour calculator writes stencil: the thread is dispatched for it too (11.10 lists render targets, depth write, discard and
  // computed depth; a stencil write is dispatched as well, so that its result does not rest on whether the windower updates stencil for
  // pixels no thread runs for - status file, "Stencil-only draws").
  bool stencil_write = false;
  bool polygon_offset = false;
  float offset_units = 0, offset_factor = 0;
  bool line_stipple = false, polygon_stipple = false;
  bool statistics = false;              // only while an occlusion query runs
};
[[nodiscard]] MemStatus build_wm_state(Group group, const WmStateDesc& d, ArrayView<uint32_t> out);
// The Ironlake kernel slots (11.10): which width goes to slot 0, 1, 2 (8, 16, 32; 0 = empty).
struct WmSlots {
  uint32_t width[3] = {};
};
WmSlots ironlake_wm_slots(bool simd8, bool simd16, bool simd32);

// --- 11.11

struct StencilFace {
  uint32_t function = 0;   // enums::CompareFunction3d
  uint32_t fail = 0, depth_fail = 0, pass = 0;   // enums::StencilOperation3d
  uint8_t reference = 0, test_mask = 0xFF, write_mask = 0xFF;
};
struct BlendSetting {
  bool enable = false;
  uint32_t color_function = 0, color_src = 1, color_dst = 17;   // ADD, ONE, ZERO
  uint32_t alpha_function = 0, alpha_src = 1, alpha_dst = 17;
  bool independent_alpha = false;
};
struct CcStateDesc {
  bool stencil = false;
  bool two_sided = false;
  StencilFace front, back;
  bool depth_test = false;
  uint32_t depth_function = 2;          // LESS
  bool depth_write = false;
  bool alpha_test = false;
  uint32_t alpha_function = 0;
  float alpha_reference = 0;
  bool logic_op = false;
  uint32_t logic_function = 12;         // COPY
  bool target_is_unorm = true;          // logic ops work only on UNORM targets
  bool dither = false;
  BlendSetting blend;
  bool dual_source_kernel = false;      // G4X/ILK: the kernel sends two colours
  uint32_t cc_viewport = 0;             // general-state pointer to the CC_VIEWPORT
  bool statistics = false;
};
// The blend setting the hardware gets (11.11): with a dual-source kernel and blending off, blending on with ADD, ONE, ZERO.
BlendSetting effective_blend(const CcStateDesc& d);
[[nodiscard]] MemStatus build_cc_state(Group group, const CcStateDesc& d, ArrayView<uint32_t> out);
[[nodiscard]] MemStatus build_cc_viewport(float min_depth, float max_depth, ArrayView<uint32_t> out);   // 2 dwords

// --- commands of 11.10, 11.11

[[nodiscard]] MemStatus emit_global_depth_offset_clamp(GenIndex gen, float clamp, IntelMemCommandWriter& w);
[[nodiscard]] MemStatus emit_poly_stipple_pattern(GenIndex gen, const uint32_t (&rows)[32], IntelMemCommandWriter& w);
[[nodiscard]] MemStatus emit_poly_stipple_offset(GenIndex gen, uint32_t x, uint32_t y, IntelMemCommandWriter& w);
// `enable` false: every field 0 (the reference's off state). Repeat 1..256.
[[nodiscard]] MemStatus emit_line_stipple(GenIndex gen, bool enable, uint16_t pattern, uint32_t repeat, IntelMemCommandWriter& w);
uint32_t line_stipple_inverse_repeat(uint32_t repeat);   // 1 / repeat in u1.13
[[nodiscard]] MemStatus emit_drawing_rectangle(GenIndex gen, uint32_t fb_width, uint32_t fb_height, IntelMemCommandWriter& w);
[[nodiscard]] MemStatus emit_constant_color(GenIndex gen, float r, float g, float b, float a, IntelMemCommandWriter& w);

}  // namespace hardware::intel_gen4
