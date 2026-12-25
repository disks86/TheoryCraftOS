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

// The pre-DX (Direct3D 9 style) render commands of a VMware SVGA device (Svga.md 11.2), written whole or not at all, and the translation of the OS's
// graphics state (Graphics3D/IGraphicsDevice.hpp) into their values.
//
//   SETRENDERSTATE {cid} + SVGA3dRenderState {stateName, value}[]       SETTEXTURESTATE {cid} + SVGA3dTextureState {stage, name, value}[]
//   SETRENDERTARGET {cid, type, {sid, face, mipmap}}                   SETVIEWPORT / SETSCISSORRECT {cid, {x, y, w, h}}   SETZRANGE {cid, min, max}
//   CLEAR {cid, flags, color, depth, stencil} + SVGA3dRect[]           PRESENT {sid} + SVGA3dCopyRect[]
//   DRAW_PRIMITIVES {cid, numVertexDecls, numRanges} + SVGA3dVertexDecl[] + SVGA3dPrimitiveRange[] (+ SVGA3dVertexDivisor[], not written here)
//
// DRAW_PRIMITIVES is checked as 11.2 states: 1 .. SVGA3D_MAX_VERTEX_ARRAYS declarations and 1 .. SVGA3D_MAX_DRAW_PRIMITIVE_RANGES ranges, an indexed
// range's indexWidth 2 or 4 and equal to its index array's stride, a non-indexed range (surface SVGA3D_INVALID_ID) with no index fields.
//
// No floating-point arithmetic: the interface's floats are carried as IEEE bit patterns (the AArch64 kernel is built without FP registers), and the
// few conversions to integers (viewport rectangles, 8-bit colour channels, the most detailed mip level) are done on the bits.
//
// The translations from the graphics interface are left out on AArch64, whose kernel cannot include that interface (its virtual functions take
// floats, and the kernel is built without FP registers); the writers are there on every architecture.
#pragma once
#include <stdint.h>
#if !defined(__aarch64__)
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#endif
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommandStream.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaEnums.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::vmw_svga {

struct RenderState {
  uint32_t name = 0;    // SVGA3dRenderStateName
  uint32_t value = 0;   // uint32 or float bits
};
struct TextureState {
  uint32_t stage = 0;
  uint32_t name = 0;    // SVGA3dTextureStateName
  uint32_t value = 0;
};
struct RenderRect {
  uint32_t x = 0, y = 0, w = 0, h = 0;   // SVGA3dRect
};
struct CopyRect {
  uint32_t x = 0, y = 0, w = 0, h = 0, src_x = 0, src_y = 0;   // SVGA3dCopyRect
};
struct VertexDecl {
  uint32_t type = 0, method = 0, usage = 0, usage_index = 0;   // SVGA3dVertexArrayIdentity
  uint32_t sid = 0, offset = 0, stride = 0;                    // SVGA3dArray
  uint32_t first = 0, last = 0;                                // SVGA3dArrayRangeHint (last 0: the whole array)
};
struct PrimitiveRange {
  uint32_t prim_type = 0, primitive_count = 0;
  uint32_t index_sid = def::kInvalidId, index_offset = 0, index_stride = 0;   // SVGA3dArray; INVALID: not indexed
  uint32_t index_width = 0;
  int32_t index_bias = 0;
};

inline constexpr uint32_t kMaxRenderStatesPerCommand = 128;
inline constexpr uint32_t kMaxTextureStatesPerCommand = 128;
inline constexpr uint32_t kMaxClearRects = 64;

bool write_set_render_states(VmwSvgaCommandWriter& writer, uint32_t cid, ArrayView<const RenderState> states);
bool write_set_texture_states(VmwSvgaCommandWriter& writer, uint32_t cid, ArrayView<const TextureState> states);
// `type`: SVGA3D_RT_*; `sid` SVGA3D_INVALID_ID unbinds the target.
bool write_set_render_target(VmwSvgaCommandWriter& writer, uint32_t cid, uint32_t type, uint32_t sid, uint32_t face, uint32_t mip);
bool write_set_viewport(VmwSvgaCommandWriter& writer, uint32_t cid, const RenderRect& rect);
bool write_set_scissor_rect(VmwSvgaCommandWriter& writer, uint32_t cid, const RenderRect& rect);
// min and max as float bits (11.2: 0.0 .. 1.0).
bool write_set_zrange(VmwSvgaCommandWriter& writer, uint32_t cid, uint32_t min_bits, uint32_t max_bits);
// `flags`: SVGA3D_CLEAR_COLOR / DEPTH / STENCIL; at least one rectangle.
bool write_clear(VmwSvgaCommandWriter& writer, uint32_t cid, uint32_t flags, uint32_t color, uint32_t depth_bits, uint32_t stencil,
                 ArrayView<const RenderRect> rects);
bool write_present(VmwSvgaCommandWriter& writer, uint32_t sid, ArrayView<const CopyRect> rects);
bool write_draw_primitives(VmwSvgaCommandWriter& writer, uint32_t cid, ArrayView<const VertexDecl> decls, ArrayView<const PrimitiveRange> ranges);

// --- Float bit patterns, computed on integers.
inline constexpr uint32_t kFloatOne = 0x3F800000u;
inline constexpr uint32_t kFloatMinusOne = 0xBF800000u;
// The value rounded to the nearest integer (halves away from zero) and clamped to [lo, hi]; a NaN gives `lo`.
int64_t float_bits_round(uint32_t bits, int64_t lo, int64_t hi);
// The value towards zero, clamped the same way.
int64_t float_bits_truncate(uint32_t bits, int64_t lo, int64_t hi);
// A colour channel: the value clamped to 0..1, times 255, rounded (a NaN gives 0).
uint32_t float_bits_unorm8(uint32_t bits);

#if !defined(__aarch64__)
// (by reference: a float argument would travel in an FP register, which the AArch64 kernel does not use)
inline uint32_t float_bits(const float& value) { return __builtin_bit_cast(uint32_t, value); }
// 0xAARRGGBB of a colour (x red, y green, z blue, w alpha), each channel as float_bits_unorm8.
uint32_t argb_of(const graphics::Vec4& color);
uint32_t argb_of_rgba(const float rgba[4]);

// --- The OS's state as SVGA3D values. False / 0 where the device has no counterpart (the feature bits of the graphics device leave those out).
uint32_t svga_compare(graphics::CompareOp op);           // SVGA3dCmpFunc
uint32_t svga_stencil_op(graphics::StencilOp op);        // SVGA3dStencilOp
uint32_t svga_blend_factor(graphics::BlendFactor f);     // SVGA3dBlendOp (0 for the dual-source factors)
uint32_t svga_blend_equation(graphics::BlendOp op);      // SVGA3dBlendEquation
uint32_t svga_cull(graphics::CullMode mode);             // SVGA3dFace: the faces culled
uint32_t svga_winding(graphics::FrontFace face);         // SVGA3dFrontWinding
uint32_t svga_address(graphics::AddressMode mode);       // SVGA3dTextureAddress
uint32_t svga_filter(graphics::Filter filter);           // SVGA3dTextureFilter
uint32_t svga_mip_filter(graphics::MipFilter filter);
// SVGA3dDeclType of a vertex format: the four float formats only (0xFFFFFFFF for the others).
uint32_t svga_decl_type(graphics::VertexFormat format);
// The primitive type and count of `vertices` vertices of `topology`; false for a topology the pre-DX path has no list for.
bool svga_primitives(graphics::PrimitiveTopology topology, uint32_t vertices, uint32_t* type, uint32_t* count);
#endif  // !__aarch64__

}  // namespace hardware::vmw_svga
