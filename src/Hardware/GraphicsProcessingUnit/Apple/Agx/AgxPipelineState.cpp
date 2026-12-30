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

#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxPipelineState.hpp"
#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxFloat.hpp"

namespace hardware::agx {
namespace {

namespace sf = emulation::softfloat;

uint32_t f32_min(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::minimum(sf::Format::F32, a, b, env));
}
uint32_t f32_max(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::maximum(sf::Format::F32, a, b, env));
}
// A pixel coordinate rounded per `mode`, clamped to [0, limit] (negative values and NaN go to 0).
uint32_t f32_pixel(uint32_t value, sf::Rounding mode, uint32_t limit) {
  sf::Env env;
  const uint64_t n = sf::to_integer_saturating(sf::Format::F32, value, mode, 32, true, 0, env);
  return n < limit ? static_cast<uint32_t>(n) : limit;
}

bool face_valid(const AgxStencilFace& f) {
  return static_cast<uint32_t>(f.compare) <= 7 && static_cast<uint32_t>(f.fail) <= 7 && static_cast<uint32_t>(f.depth_fail) <= 7 &&
         static_cast<uint32_t>(f.pass) <= 7;
}

// Mesa's packing of a disabled stencil test: compare always, masks 0xFF, every operation keep.
cs::FragmentStencil stencil_record(bool enable, const AgxStencilFace& f) {
  cs::FragmentStencil r;
  r.compare = cs::ZSFunc::kAlways;
  r.write_mask = 0xFF;
  r.read_mask = 0xFF;
  r.depth_pass = r.depth_fail = r.stencil_fail = cs::StencilOp::kKeep;
  if (!enable) return r;
  r.compare = f.compare;
  r.write_mask = f.write_mask;
  r.read_mask = f.compare_mask;
  r.depth_pass = f.pass;
  r.depth_fail = f.depth_fail;
  r.stencil_fail = f.fail;
  return r;
}

}  // namespace

Status agx_pipeline_ppp(const AgxRasterPipeline& p, const AgxFragmentFacts& fragment, const AgxDrawRaster& draw, AgxPppState* out) {
  if (static_cast<uint32_t>(draw.primitive) > static_cast<uint32_t>(AgxPrimitiveClass::Points) ||
      static_cast<uint32_t>(p.front_fill) > 2 || static_cast<uint32_t>(p.back_fill) > 2 || static_cast<uint32_t>(p.depth_function) > 7 ||
      !face_valid(p.front) || !face_valid(p.back)) [[unlikely]] {
    return Status::Invalid;
  }
  if (draw.scissor_index >= kAgxMaxStateRecords || draw.depth_bias_index >= kAgxMaxStateRecords) [[unlikely]] return Status::Invalid;
  const bool visible = draw.visibility != cs::VisibilityMode::kNone;
  if ((visible && draw.visibility != cs::VisibilityMode::kCounting && draw.visibility != cs::VisibilityMode::kBoolean) ||
      (visible && draw.occlusion_index >= kAgxMaxOcclusionCounters)) [[unlikely]] {
    return Status::Invalid;
  }
  if (p.back_fill != p.front_fill) [[unlikely]] return Status::Unsupported;

  const bool triangles = draw.primitive == AgxPrimitiveClass::Triangles;
  const bool lines = draw.primitive == AgxPrimitiveClass::Lines;
  const bool points = draw.primitive == AgxPrimitiveClass::Points;
  // Lines are drawn by the line topologies and by wireframe triangles; other draws keep a width of one pixel.
  const bool draws_lines = lines || (triangles && p.front_fill == cs::PolygonMode::kLine);
  if (draws_lines && p.line_sixteenths == 0) [[unlikely]] return Status::Unsupported;
  uint32_t line_width = 0;
  if (!agx_line_width(draws_lines ? p.line_sixteenths : 16, &line_width)) [[unlikely]] return Status::Invalid;

  cs::ObjectType object = cs::ObjectType::kTriangle;
  if (lines) object = cs::ObjectType::kLine;
  // A point sprite's coordinate origin: UV10 for GL's lower-left origin, UV01 for upper-left (as Mesa chooses; Agx.md 11.1 leaves
  // which is which unverified).
  if (points) object = p.points_lower_left ? cs::ObjectType::kPointSpriteUv10 : cs::ObjectType::kPointSpriteUv01;

  // Fragment control: the draw's part.
  cs::FragmentControl control;
  control.visibility_mode = draw.visibility;
  control.scissor_enable = true;   // (every draw is scissored to its viewport)
  control.depth_bias_enable = triangles && p.depth_bias;
  control.stencil_test_enable = p.stencil_enable;
  control.two_sided_stencil = p.stencil_enable && p.two_sided_stencil;
  control.disable_tri_merging = lines || points;   // (merging breaks derivatives along the edges)
  out->has_fragment_control = true;
  out->fragment_control = control;

  // Fragment control 2: the linked fragment program's part, with rasterizer discard as tag write disable (the first word does not honour
  // it reliably, Agx.md 11.1).
  cs::FragmentControl control2;
  control2.tag_write_disable = fragment.tag_write_disable() || draw.rasterizer_discard;
  control2.disable_tri_merging = fragment.writes_memory;   // (Mesa: a program that writes memory must see every triangle on its own)
  control2.pass_type = fragment.pass_type();
  out->has_fragment_control_2 = true;
  out->fragment_control_2 = control2;

  // Face words: without a depth test the function is always and depth is not written (Agx.md 11.1).
  const AgxStencilFace& back = p.two_sided_stencil ? p.back : p.front;
  cs::FragmentFace front_face;
  front_face.stencil_reference = p.front.reference;
  front_face.line_width = line_width;
  front_face.polygon_mode = p.front_fill;
  front_face.disable_depth_write = !(p.depth_test && p.depth_write);
  front_face.depth_function = p.depth_test ? p.depth_function : cs::ZSFunc::kAlways;
  cs::FragmentFace back_face = front_face;
  back_face.stencil_reference = back.reference;
  out->has_front_face = out->has_back_face = true;
  out->front_face = front_face;
  out->back_face = back_face;

  // Face 2 acts as a second set of disables: always and no write, so that the Face words alone decide (Mesa), with the program's
  // conservative depth (a TGSI program declares no depth layout: any when it writes depth).
  cs::FragmentFace2 face2;
  face2.disable_depth_write = true;
  face2.depth_function = cs::ZSFunc::kAlways;
  face2.object_type = object;
  face2.conservative_depth = fragment.writes_depth ? cs::ConservativeDepth::kAny : cs::ConservativeDepth::kUnchanged;
  out->has_front_face_2 = out->has_back_face_2 = true;
  out->front_face_2 = out->back_face_2 = face2;

  out->has_front_stencil = out->has_back_stencil = true;
  out->front_stencil = stencil_record(p.stencil_enable, p.front);
  out->back_stencil = stencil_record(p.stencil_enable, back);

  out->has_depth_bias_scissor = true;
  out->depth_bias_scissor.scissor = draw.scissor_index;
  out->depth_bias_scissor.depth_bias = draw.depth_bias_index;

  // Cull: the provoking vertex is the one agx_link_varyings reads flat inputs from (PPP vertex n + 1).
  cs::Cull cull;
  cull.cull_front = p.cull_front;
  cull.cull_back = p.cull_back;
  constexpr cs::PPPVertex kVertices[] = {cs::PPPVertex::k0, cs::PPPVertex::k1, cs::PPPVertex::k2};
  cull.flat_shading_vertex = kVertices[agx_provoking_vertex(p.provoking_last, draw.triangle_fan)];
  cull.depth_clip = p.depth_clip;
  cull.depth_clamp = !p.depth_clip;
  cull.front_face_ccw = p.front_ccw;   // (as seen on screen, y down: Vulkan's convention, which Mesa's Vulkan driver passes on)
  cull.rasterizer_discard = draw.rasterizer_discard;
  out->has_cull = true;
  out->cull = cull;

  out->has_cull_2 = true;
  out->cull_2 = cs::Cull2{};
  out->cull_2.clamp_w = true;
  out->cull_2.needs_primitive_id = draw.needs_primitive_id;

  out->has_occlusion_query = true;
  out->occlusion_query.index = visible ? draw.occlusion_index : 0;
  return Status::Ok;
}

void agx_viewport_record(const AgxViewportBits& v, cs::Viewport* out) {
  constexpr uint32_t kHalf = 0x3F000000;   // 0.5
  const uint32_t half_width = f32::mul(v.width, kHalf), half_height = f32::mul(v.height, kHalf);
  out->translate_x = f32::add(v.x, half_width);
  out->scale_x = half_width;
  out->translate_y = f32::add(v.y, half_height);
  out->scale_y = half_height;
  out->translate_z = v.min_depth;
  out->scale_z = f32::sub(v.max_depth, v.min_depth);
}

AgxPixelBounds agx_viewport_bounds(const AgxViewportBits& v, const AgxScissorRect* scissor, uint32_t width, uint32_t height) {
  // The viewport either way round (a negative width or height flips it), widened to the pixels it touches.
  const uint32_t x1 = f32::add(v.x, v.width), y1 = f32::add(v.y, v.height);
  AgxPixelBounds b;
  b.min_x = f32_pixel(f32_min(v.x, x1), sf::Rounding::Down, width);
  b.max_x = f32_pixel(f32_max(v.x, x1), sf::Rounding::Up, width);
  b.min_y = f32_pixel(f32_min(v.y, y1), sf::Rounding::Down, height);
  b.max_y = f32_pixel(f32_max(v.y, y1), sf::Rounding::Up, height);
  if (scissor) {
    // [x, x + width) of the scissor, in 64 bits so that no edge wraps; negative edges are 0.
    const int64_t sx0 = scissor->x, sy0 = scissor->y;
    const int64_t sx1 = sx0 + scissor->width, sy1 = sy0 + scissor->height;
    const auto clamp = [](int64_t value, uint32_t limit) {
      return static_cast<uint32_t>(value < 0 ? 0 : value > limit ? limit : value);
    };
    const uint32_t cx0 = clamp(sx0, width), cx1 = clamp(sx1, width), cy0 = clamp(sy0, height), cy1 = clamp(sy1, height);
    b.min_x = b.min_x > cx0 ? b.min_x : cx0;
    b.max_x = b.max_x < cx1 ? b.max_x : cx1;
    b.min_y = b.min_y > cy0 ? b.min_y : cy0;
    b.max_y = b.max_y < cy1 ? b.max_y : cy1;
  }
  b.max_x = b.max_x > b.min_x ? b.max_x : b.min_x;
  b.max_y = b.max_y > b.min_y ? b.max_y : b.min_y;
  return b;
}

void agx_scissor_record(const AgxPixelBounds& b, const AgxViewportBits& v, bool depth_clip, cs::Scissor* out) {
  out->min_x = b.min_x;
  out->max_x = b.max_x;
  out->min_y = b.min_y;
  out->max_y = b.max_y;
  out->min_z = depth_clip ? f32::kZero : f32_min(v.min_depth, v.max_depth);
  out->max_z = depth_clip ? f32::kOne : f32_max(v.min_depth, v.max_depth);
}

Status agx_region_clip_record(const AgxPixelBounds& b, cs::RegionClip* out) {
  return agx_region_clip(b.min_x, b.max_x, b.min_y, b.max_y, out) ? Status::Ok : Status::Invalid;
}

Status agx_depth_bias_record(const AgxRasterPipeline& p, uint32_t unorm_bits, cs::DepthBias* out, bool* is_int) {
  if (unorm_bits != 0 && unorm_bits != 16 && unorm_bits != 24) [[unlikely]] return Status::Invalid;
  uint32_t constant = p.depth_bias ? p.depth_bias_constant : 0;
  // On a unorm image the constant in units of the range: times 2^-bits, exact (the exponent field of 2^-bits is 127 - bits).
  if (unorm_bits) constant = f32::mul(constant, (127u - unorm_bits) << 23);
  out->depth_bias = constant;
  out->slope_scale = p.depth_bias ? p.depth_bias_slope : 0;
  out->clamp = p.depth_bias ? p.depth_bias_clamp : 0;
  *is_int = unorm_bits != 0;
  return Status::Ok;
}

}  // namespace hardware::agx
