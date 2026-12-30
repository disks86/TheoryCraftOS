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

// The fixed-function state of a draw (AgxPipelineState.hpp): the fragment program's facts from epilog keys, the PPP words a pipeline
// and a draw make (every field against Agx.md 11.1's rules, then written with agx_ppp_write and read back), the provoking vertex
// against agx_provoking_vertex, the viewport, scissor, region clip and depth bias records, and every refusal.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxPipelineDesc.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxPipelineState.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxTilebuffer.hpp"

using namespace hardware::agx;
namespace gpu = hardware::gpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t fbits(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}
float bitsf(uint32_t b) {
  float f;
  memcpy(&f, &b, 4);
  return f;
}

// --------------------------------------------------------------------------------------------------------------- fragment facts

AgxTilebufferLayout layout(uint32_t targets, uint32_t spilled_mask) {
  AgxTilebufferLayout tib;
  tib.target_count = targets;
  tib.samples = 1;
  uint32_t offset = 0;
  for (uint32_t i = 0; i < targets; ++i) {
    tib.present[i] = true;
    tib.spilled[i] = ((spilled_mask >> i) & 1) != 0;
    tib.bytes[i] = 4;
    if (!tib.spilled[i]) {
      tib.offset[i] = offset;
      offset += 4;
    }
  }
  tib.sample_size = offset < 8 ? 8 : offset;
  return tib;
}

gpu::ShaderMetadata metadata(uint32_t colours, bool sample_mask, bool depth) {
  gpu::ShaderMetadata md;
  md.stage = gpu::ShaderBackendStage::Fragment;
  md.target[kAgxTargetColorRegisters] = colours;
  md.target[kAgxTargetWritesSampleMask] = sample_mask;
  md.target[kAgxTargetWritesDepth] = depth;
  return md;
}

AgxEpilogTarget unorm_target() { return {true, static_cast<uint8_t>(AgxRenderFormat::kU8norm), 4, 0xF, AgxTargetNumbers::Unorm, {}}; }

void test_fragment_facts() {
  AgxTilebufferLayout tib = layout(2, 0);
  gpu::ShaderMetadata md = metadata(0x1, false, false);
  AgxEpilogKey key;
  key.layout = &tib;
  key.fragment = &md;
  key.targets[0] = unorm_target();
  AgxFragmentFacts f;

  // An opaque program: one tilebuffer store.
  CHECK(agx_fragment_facts(key, &f) == Status::Ok);
  CHECK(f.writes_tilebuffer && !f.writes_memory && !f.writes_sample_mask && !f.reads_tilebuffer && !f.writes_depth);
  CHECK(!f.tag_write_disable() && f.pass_type() == cs::PassType::kOpaque && f.early_z());

  // Blending source over destination reads the tilebuffer: translucent.
  key.targets[0].blend.enabled = true;
  key.targets[0].blend.rgb_src = key.targets[0].blend.alpha_src = AgxBlendFactor::SrcAlpha;
  key.targets[0].blend.rgb_dst = key.targets[0].blend.alpha_dst = AgxBlendFactor::OneMinusSrcAlpha;
  CHECK(agx_fragment_facts(key, &f) == Status::Ok);
  CHECK(f.reads_tilebuffer && f.pass_type() == cs::PassType::kTranslucent);
  // Blending that never reads the destination (One, Zero) does not.
  key.targets[0].blend.rgb_src = key.targets[0].blend.alpha_src = AgxBlendFactor::One;
  key.targets[0].blend.rgb_dst = key.targets[0].blend.alpha_dst = AgxBlendFactor::Zero;
  CHECK(agx_fragment_facts(key, &f) == Status::Ok);
  CHECK(!f.reads_tilebuffer);
  key.targets[0].blend = AgxBlend{};

  // Discards: punch through, no early Z; with blending, both.
  md = metadata(0x1, true, false);
  CHECK(agx_fragment_facts(key, &f) == Status::Ok);
  CHECK(f.writes_sample_mask && f.pass_type() == cs::PassType::kPunchThrough && !f.early_z());
  key.targets[0].blend.enabled = true;
  key.targets[0].blend.rgb_dst = AgxBlendFactor::One;
  CHECK(agx_fragment_facts(key, &f) == Status::Ok);
  CHECK(f.pass_type() == cs::PassType::kTranslucentPunchThrough);
  key.targets[0].blend = AgxBlend{};

  // A depth write counts as a sample mask write.
  md = metadata(0x1, false, true);
  CHECK(agx_fragment_facts(key, &f) == Status::Ok);
  CHECK(f.writes_depth && f.writes_sample_mask && f.pass_type() == cs::PassType::kPunchThrough);

  // A partial write mask on a format with per-channel masks is a masked store; on RGB10A2 a read-modify-write.
  md = metadata(0x1, false, false);
  key.targets[0].write_mask = 0x3;
  CHECK(agx_fragment_facts(key, &f) == Status::Ok);
  CHECK(!f.reads_tilebuffer && f.writes_tilebuffer);
  key.targets[0].render_format = static_cast<uint8_t>(AgxRenderFormat::kRgb10a2);
  CHECK(agx_fragment_facts(key, &f) == Status::Ok);
  CHECK(f.reads_tilebuffer && f.pass_type() == cs::PassType::kTranslucent);
  key.targets[0] = unorm_target();

  // No colour written, no discards: the program may be skipped (tag write disable, opaque).
  md = metadata(0x0, false, false);
  CHECK(agx_fragment_facts(key, &f) == Status::Ok);
  CHECK(f.tag_write_disable() && f.pass_type() == cs::PassType::kOpaque);
  // A write mask of zero writes nothing either.
  md = metadata(0x1, false, false);
  key.targets[0].write_mask = 0;
  CHECK(agx_fragment_facts(key, &f) == Status::Ok);
  CHECK(f.tag_write_disable());
  key.targets[0] = unorm_target();
  // A skipped program that blends is still opaque (it never runs).
  CHECK(AgxFragmentFacts{false, false, false, true, false}.pass_type() == cs::PassType::kOpaque);

  // A spilled target writes memory, not the tilebuffer; its read-back is not a tilebuffer read.
  tib = layout(2, 0x2);
  md = metadata(0x2, false, false);
  key.targets[1] = unorm_target();
  key.targets[1].blend.enabled = true;
  key.targets[1].blend.rgb_dst = AgxBlendFactor::One;
  key.txf_sampler_state = 3;
  CHECK(agx_fragment_facts(key, &f) == Status::Ok);
  CHECK(f.writes_memory && !f.writes_tilebuffer && !f.reads_tilebuffer && !f.tag_write_disable());
  CHECK(f.pass_type() == cs::PassType::kOpaque);
  // ... and needs the texel-fetch sampler like the epilog does.
  key.txf_sampler_state = kAgxNoSlot;
  CHECK(agx_fragment_facts(key, &f) == Status::Invalid);
  key.txf_sampler_state = 3;

  // Keys the epilog refuses.
  AgxEpilogKey bad = key;
  bad.fragment = nullptr;
  CHECK(agx_fragment_facts(bad, &f) == Status::Invalid);
  bad = key;
  bad.layout = nullptr;
  CHECK(agx_fragment_facts(bad, &f) == Status::Invalid);
  gpu::ShaderMetadata vertex = md;
  vertex.stage = gpu::ShaderBackendStage::Vertex;
  bad = key;
  bad.fragment = &vertex;
  CHECK(agx_fragment_facts(bad, &f) == Status::Invalid);
  bad = key;
  bad.targets[1].blend.rgb_op = static_cast<AgxBlendOp>(9);
  CHECK(agx_fragment_facts(bad, &f) == Status::Invalid);
  md = metadata(0x4, false, false);   // colour 2 bound but not in the layout
  bad = key;
  bad.targets[2] = unorm_target();
  CHECK(agx_fragment_facts(bad, &f) == Status::Invalid);
}

// ------------------------------------------------------------------------------------------------------------------------ PPP words

// The pipeline translated, then its words.
Status ppp(const graphics::GraphicsPipelineDesc& p, const AgxFragmentFacts& f, const AgxDrawRaster& d, AgxPppState* s) {
  AgxRasterPipeline r;
  if (const Status status = agx_raster_pipeline(p, &r); status != Status::Ok) return status;
  return agx_pipeline_ppp(r, f, d, s);
}
Status bias_record(const graphics::GraphicsPipelineDesc& p, uint32_t bits, cs::DepthBias* out, bool* is_int) {
  AgxRasterPipeline r;
  if (const Status status = agx_raster_pipeline(p, &r); status != Status::Ok) return status;
  return agx_depth_bias_record(r, bits, out, is_int);
}

const AgxFragmentFacts kOpaque{true, false, false, false, false};

// Writes the state and reads it back: every word set is in the record, and the record parses to the same words.
void round_trip(const AgxPppState& s) {
  uint32_t bytes = 0;
  CHECK(agx_ppp_bytes(s, &bytes) == Status::Ok);
  uint8_t buffer[1024] = {};
  CHECK(bytes <= sizeof(buffer));
  uint32_t words = 0;
  CHECK(agx_ppp_write(s, ByteView(buffer, bytes), &words) == Status::Ok);
  CHECK(words * 4 == bytes);
  AgxPppState back;
  CHECK(agx_ppp_read(ConstByteView(buffer, bytes), &back) == Status::Ok);
  CHECK(back.has_fragment_control == s.has_fragment_control && back.has_fragment_control_2 == s.has_fragment_control_2);
  CHECK(back.has_cull == s.has_cull && back.has_cull_2 == s.has_cull_2 && back.has_occlusion_query == s.has_occlusion_query);
  CHECK(back.fragment_control.pass_type == s.fragment_control.pass_type);
  CHECK(back.fragment_control_2.pass_type == s.fragment_control_2.pass_type);
  CHECK(back.fragment_control_2.tag_write_disable == s.fragment_control_2.tag_write_disable);
  CHECK(back.fragment_control.two_sided_stencil == s.fragment_control.two_sided_stencil);
  CHECK(back.front_face.line_width == s.front_face.line_width && back.front_face.depth_function == s.front_face.depth_function);
  CHECK(back.back_face.stencil_reference == s.back_face.stencil_reference);
  CHECK(back.front_face_2.object_type == s.front_face_2.object_type);
  CHECK(back.back_stencil.compare == s.back_stencil.compare && back.back_stencil.depth_fail == s.back_stencil.depth_fail);
  CHECK(back.cull.flat_shading_vertex == s.cull.flat_shading_vertex && back.cull.front_face_ccw == s.cull.front_face_ccw);
  CHECK(back.cull.depth_clamp == s.cull.depth_clamp && back.cull_2.clamp_w == s.cull_2.clamp_w);
  CHECK(back.depth_bias_scissor.scissor == s.depth_bias_scissor.scissor && back.depth_bias_scissor.depth_bias == s.depth_bias_scissor.depth_bias);
  CHECK(back.occlusion_query.index == s.occlusion_query.index);
}

void test_defaults() {
  // A default pipeline: back faces culled, counter-clockwise front, no depth test, no stencil.
  graphics::GraphicsPipelineDesc p;
  AgxDrawRaster draw;
  AgxPppState s;
  CHECK(ppp(p, kOpaque, draw, &s) == Status::Ok);
  CHECK(s.has_fragment_control && s.has_fragment_control_2 && s.has_front_face && s.has_back_face && s.has_front_face_2 &&
        s.has_back_face_2 && s.has_front_stencil && s.has_back_stencil && s.has_depth_bias_scissor && s.has_cull && s.has_cull_2 &&
        s.has_occlusion_query);
  CHECK(!s.has_viewport && !s.has_region_clip && !s.has_output_select && !s.has_fragment_shader);   // (not this function's words)
  CHECK(s.fragment_control.scissor_enable && !s.fragment_control.depth_bias_enable && !s.fragment_control.stencil_test_enable);
  CHECK(!s.fragment_control.disable_tri_merging && s.fragment_control.visibility_mode == cs::VisibilityMode::kNone);
  CHECK(s.fragment_control_2.pass_type == cs::PassType::kOpaque && !s.fragment_control_2.tag_write_disable);
  // Without a depth test: always, and no depth write, even when the pipeline asks for writes.
  CHECK(s.front_face.depth_function == cs::ZSFunc::kAlways && s.front_face.disable_depth_write);
  CHECK(s.front_face.line_width == 15 && s.front_face.polygon_mode == cs::PolygonMode::kFill);
  CHECK(s.front_face_2.depth_function == cs::ZSFunc::kAlways && s.front_face_2.disable_depth_write);
  CHECK(s.front_face_2.object_type == cs::ObjectType::kTriangle && s.front_face_2.conservative_depth == cs::ConservativeDepth::kUnchanged);
  CHECK(s.front_stencil.compare == cs::ZSFunc::kAlways && s.front_stencil.write_mask == 0xFF && s.front_stencil.read_mask == 0xFF);
  CHECK(s.front_stencil.depth_pass == cs::StencilOp::kKeep && s.front_stencil.depth_fail == cs::StencilOp::kKeep &&
        s.front_stencil.stencil_fail == cs::StencilOp::kKeep);
  CHECK(s.cull.cull_back && !s.cull.cull_front && s.cull.front_face_ccw && s.cull.depth_clip && !s.cull.depth_clamp);
  CHECK(s.cull.flat_shading_vertex == cs::PPPVertex::k0 && !s.cull.rasterizer_discard);
  CHECK(s.cull_2.clamp_w && !s.cull_2.needs_primitive_id && s.occlusion_query.index == 0);
  round_trip(s);

  p.depth_write = true;
  CHECK(ppp(p, kOpaque, draw, &s) == Status::Ok);
  CHECK(s.front_face.disable_depth_write);
}

void test_depth_stencil() {
  graphics::GraphicsPipelineDesc p;
  p.depth_test = true;
  p.depth_write = true;
  const struct {
    graphics::CompareOp op;
    cs::ZSFunc func;
  } compares[] = {{graphics::CompareOp::Never, cs::ZSFunc::kNever},      {graphics::CompareOp::Less, cs::ZSFunc::kLess},
                  {graphics::CompareOp::Equal, cs::ZSFunc::kEqual},      {graphics::CompareOp::LessEqual, cs::ZSFunc::kLequal},
                  {graphics::CompareOp::Greater, cs::ZSFunc::kGreater},  {graphics::CompareOp::NotEqual, cs::ZSFunc::kNotEqual},
                  {graphics::CompareOp::GreaterEqual, cs::ZSFunc::kGequal}, {graphics::CompareOp::Always, cs::ZSFunc::kAlways}};
  AgxPppState s;
  for (const auto& c : compares) {
    p.depth_compare = c.op;
    CHECK(ppp(p, kOpaque, AgxDrawRaster{}, &s) == Status::Ok);
    CHECK(s.front_face.depth_function == c.func && s.back_face.depth_function == c.func);
    CHECK(!s.front_face.disable_depth_write && !s.back_face.disable_depth_write);
    // Face 2 stays always / no write: Face alone decides.
    CHECK(s.front_face_2.depth_function == cs::ZSFunc::kAlways && s.front_face_2.disable_depth_write);
  }
  p.depth_write = false;
  CHECK(ppp(p, kOpaque, AgxDrawRaster{}, &s) == Status::Ok);
  CHECK(s.front_face.disable_depth_write);

  // One-sided stencil: both faces take the front state and reference.
  p.stencil.enable = true;
  p.stencil.compare = graphics::CompareOp::Equal;
  p.stencil.fail_op = graphics::StencilOp::Zero;
  p.stencil.depth_fail_op = graphics::StencilOp::DecrementWrap;
  p.stencil.pass_op = graphics::StencilOp::IncrementClamp;
  p.stencil.compare_mask = 0x0F;
  p.stencil.write_mask = 0xF0;
  p.stencil.reference = 0x42;
  p.back_stencil.compare = graphics::CompareOp::Greater;
  p.back_stencil.reference = 0x99;
  CHECK(ppp(p, kOpaque, AgxDrawRaster{}, &s) == Status::Ok);
  CHECK(s.fragment_control.stencil_test_enable && !s.fragment_control.two_sided_stencil);
  const cs::FragmentStencil* both[] = {&s.front_stencil, &s.back_stencil};
  for (const cs::FragmentStencil* st : both) {
    CHECK(st->compare == cs::ZSFunc::kEqual && st->read_mask == 0x0F && st->write_mask == 0xF0);
    CHECK(st->stencil_fail == cs::StencilOp::kZero && st->depth_fail == cs::StencilOp::kDecrWrap && st->depth_pass == cs::StencilOp::kIncrSat);
  }
  CHECK(s.front_face.stencil_reference == 0x42 && s.back_face.stencil_reference == 0x42);
  round_trip(s);

  // Two-sided: the back state and reference of back_stencil (its own enable is not looked at).
  p.separate_back_stencil = true;
  p.back_stencil.fail_op = graphics::StencilOp::Invert;
  p.back_stencil.pass_op = graphics::StencilOp::Replace;
  p.back_stencil.depth_fail_op = graphics::StencilOp::DecrementClamp;
  p.back_stencil.compare_mask = 0x3C;
  CHECK(ppp(p, kOpaque, AgxDrawRaster{}, &s) == Status::Ok);
  CHECK(s.fragment_control.two_sided_stencil);
  CHECK(s.back_stencil.compare == cs::ZSFunc::kGreater && s.back_stencil.stencil_fail == cs::StencilOp::kInvert &&
        s.back_stencil.depth_pass == cs::StencilOp::kReplace && s.back_stencil.depth_fail == cs::StencilOp::kDecrSat &&
        s.back_stencil.read_mask == 0x3C);
  CHECK(s.front_stencil.compare == cs::ZSFunc::kEqual);
  CHECK(s.front_face.stencil_reference == 0x42 && s.back_face.stencil_reference == 0x99);
  round_trip(s);

  // Stencil off: Mesa's neutral record whatever the state says, and no two-sided flag.
  p.stencil.enable = false;
  CHECK(ppp(p, kOpaque, AgxDrawRaster{}, &s) == Status::Ok);
  CHECK(!s.fragment_control.stencil_test_enable && !s.fragment_control.two_sided_stencil);
  CHECK(s.back_stencil.compare == cs::ZSFunc::kAlways && s.back_stencil.read_mask == 0xFF && s.back_stencil.stencil_fail == cs::StencilOp::kKeep);
}

void test_primitives() {
  graphics::GraphicsPipelineDesc p;
  AgxDrawRaster draw;
  AgxPppState s;

  // Lines: no triangle merging, the line object, width from the line mode.
  draw.primitive = AgxPrimitiveClass::Lines;
  CHECK(ppp(p, kOpaque, draw, &s) == Status::Ok);
  CHECK(s.fragment_control.disable_tri_merging && s.front_face_2.object_type == cs::ObjectType::kLine && s.front_face.line_width == 15);
  p.line_mode = graphics::LineMode::QuadrilateralWide;
  CHECK(ppp(p, kOpaque, draw, &s) == Status::Ok);
  CHECK(s.front_face.line_width == 21);   // trunc(1.4 x 16) - 1
  p.line_mode = graphics::LineMode::QuadrilateralNarrow;
  CHECK(ppp(p, kOpaque, draw, &s) == Status::Ok);
  CHECK(s.front_face.line_width == 15);
  p.line_mode = graphics::LineMode::AlphaAntialiased;
  CHECK(ppp(p, kOpaque, draw, &s) == Status::Unsupported);
  // ... which filled triangles do not use.
  draw.primitive = AgxPrimitiveClass::Triangles;
  CHECK(ppp(p, kOpaque, draw, &s) == Status::Ok);
  p.fill_mode = graphics::FillMode::Wireframe;
  CHECK(ppp(p, kOpaque, draw, &s) == Status::Unsupported);
  p.line_mode = graphics::LineMode::Aliased;
  CHECK(ppp(p, kOpaque, draw, &s) == Status::Ok);
  CHECK(s.front_face.polygon_mode == cs::PolygonMode::kLine && s.back_face.polygon_mode == cs::PolygonMode::kLine);
  CHECK(s.front_face_2.object_type == cs::ObjectType::kTriangle && !s.fragment_control.disable_tri_merging);
  p.fill_mode = graphics::FillMode::Point;
  CHECK(ppp(p, kOpaque, draw, &s) == Status::Ok);
  CHECK(s.front_face.polygon_mode == cs::PolygonMode::kPoint);
  // Different front and back fill modes do not work on G13; the same mode twice does.
  p.separate_back_fill = true;
  p.back_fill_mode = graphics::FillMode::Solid;
  CHECK(ppp(p, kOpaque, draw, &s) == Status::Unsupported);
  p.back_fill_mode = graphics::FillMode::Point;
  CHECK(ppp(p, kOpaque, draw, &s) == Status::Ok);
  p = graphics::GraphicsPipelineDesc{};

  // Points: sprite object types by the coordinate origin.
  draw.primitive = AgxPrimitiveClass::Points;
  CHECK(ppp(p, kOpaque, draw, &s) == Status::Ok);
  CHECK(s.front_face_2.object_type == cs::ObjectType::kPointSpriteUv01 && s.fragment_control.disable_tri_merging);
  p.points.lower_left = true;
  CHECK(ppp(p, kOpaque, draw, &s) == Status::Ok);
  CHECK(s.front_face_2.object_type == cs::ObjectType::kPointSpriteUv10 && s.back_face_2.object_type == cs::ObjectType::kPointSpriteUv10);
  round_trip(s);
  p = graphics::GraphicsPipelineDesc{};

  // Depth bias only for triangles, from either representation.
  draw.primitive = AgxPrimitiveClass::Triangles;
  p.depth_bias.constant = 2.0f;
  CHECK(ppp(p, kOpaque, draw, &s) == Status::Ok);
  CHECK(s.fragment_control.depth_bias_enable);
  draw.primitive = AgxPrimitiveClass::Lines;
  CHECK(ppp(p, kOpaque, draw, &s) == Status::Ok);
  CHECK(!s.fragment_control.depth_bias_enable);
  draw.primitive = AgxPrimitiveClass::Triangles;
  p.depth_bias.constant = -0.0f;   // (negative zero biases nothing)
  CHECK(ppp(p, kOpaque, draw, &s) == Status::Ok);
  CHECK(!s.fragment_control.depth_bias_enable);
  p.depth_bias_units = 1.0f;
  CHECK(ppp(p, kOpaque, draw, &s) == Status::Ok);
  CHECK(!s.fragment_control.depth_bias_enable);   // (depth_bias_modes says no primitive is biased)
  p.depth_bias_modes = 1;
  CHECK(ppp(p, kOpaque, draw, &s) == Status::Ok);
  CHECK(s.fragment_control.depth_bias_enable);
}

void test_cull_and_provoking() {
  graphics::GraphicsPipelineDesc p;
  AgxDrawRaster draw;
  AgxPppState s;
  p.cull_mode = graphics::CullMode::None;
  CHECK(ppp(p, kOpaque, draw, &s) == Status::Ok);
  CHECK(!s.cull.cull_front && !s.cull.cull_back);
  p.cull_mode = graphics::CullMode::Front;
  p.front_face = graphics::FrontFace::Clockwise;
  CHECK(ppp(p, kOpaque, draw, &s) == Status::Ok);
  CHECK(s.cull.cull_front && !s.cull.cull_back && !s.cull.front_face_ccw);
  p.depth_clip = false;
  CHECK(ppp(p, kOpaque, draw, &s) == Status::Ok);
  CHECK(!s.cull.depth_clip && s.cull.depth_clamp);

  // The provoking vertex is the one agx_link_varyings is given, for every combination.
  for (int last = 0; last < 2; ++last) {
    for (int fan = 0; fan < 2; ++fan) {
      p.provoking_last = last != 0;
      draw.triangle_fan = fan != 0;
      CHECK(ppp(p, kOpaque, draw, &s) == Status::Ok);
      CHECK(static_cast<uint32_t>(s.cull.flat_shading_vertex) == agx_provoking_vertex(last != 0, fan != 0) + 1);
    }
  }
  p.provoking_last = true;
  draw.triangle_fan = false;
  CHECK(ppp(p, kOpaque, draw, &s) == Status::Ok);
  CHECK(s.cull.flat_shading_vertex == cs::PPPVertex::k2);
  p.provoking_last = false;
  draw.triangle_fan = true;
  CHECK(ppp(p, kOpaque, draw, &s) == Status::Ok);
  CHECK(s.cull.flat_shading_vertex == cs::PPPVertex::k1);
  round_trip(s);

  // Rasterizer discard: in Cull and as tag write disable in control 2, not in control 1.
  draw.rasterizer_discard = true;
  draw.needs_primitive_id = true;
  CHECK(ppp(p, kOpaque, draw, &s) == Status::Ok);
  CHECK(s.cull.rasterizer_discard && s.fragment_control_2.tag_write_disable && !s.fragment_control.tag_write_disable);
  CHECK(s.cull_2.needs_primitive_id && !s.cull_2.rasterizer_discard);
  round_trip(s);
}

void test_fragment_words_and_indices() {
  graphics::GraphicsPipelineDesc p;
  AgxDrawRaster draw;
  AgxPppState s;
  // Control 2 from the program's facts.
  const AgxFragmentFacts memory{false, true, false, false, false};
  CHECK(ppp(p, memory, draw, &s) == Status::Ok);
  CHECK(!s.fragment_control_2.tag_write_disable && s.fragment_control_2.disable_tri_merging &&
        s.fragment_control_2.pass_type == cs::PassType::kOpaque);
  const AgxFragmentFacts depth{true, false, true, true, true};
  CHECK(ppp(p, depth, draw, &s) == Status::Ok);
  CHECK(s.fragment_control_2.pass_type == cs::PassType::kTranslucentPunchThrough && !s.fragment_control_2.disable_tri_merging);
  CHECK(s.front_face_2.conservative_depth == cs::ConservativeDepth::kAny);
  const AgxFragmentFacts none{};
  CHECK(ppp(p, none, draw, &s) == Status::Ok);
  CHECK(s.fragment_control_2.tag_write_disable);

  // Visibility and the indices.
  draw.visibility = cs::VisibilityMode::kCounting;
  draw.occlusion_index = kAgxMaxOcclusionCounters - 1;
  draw.scissor_index = 0xFFFF;
  draw.depth_bias_index = 0x1234;
  CHECK(ppp(p, kOpaque, draw, &s) == Status::Ok);
  CHECK(s.fragment_control.visibility_mode == cs::VisibilityMode::kCounting && s.occlusion_query.index == kAgxMaxOcclusionCounters - 1);
  CHECK(s.depth_bias_scissor.scissor == 0xFFFF && s.depth_bias_scissor.depth_bias == 0x1234);
  round_trip(s);
  draw.visibility = cs::VisibilityMode::kBoolean;
  CHECK(ppp(p, kOpaque, draw, &s) == Status::Ok);
  CHECK(s.fragment_control.visibility_mode == cs::VisibilityMode::kBoolean);
  // Without a query the index is not looked at.
  draw.visibility = cs::VisibilityMode::kNone;
  draw.occlusion_index = 0xFFFFFFFF;
  CHECK(ppp(p, kOpaque, draw, &s) == Status::Ok);
  CHECK(s.occlusion_query.index == 0);

  // Refusals.
  draw = AgxDrawRaster{};
  AgxDrawRaster bad = draw;
  bad.visibility = cs::VisibilityMode::kCounting;
  bad.occlusion_index = kAgxMaxOcclusionCounters;
  CHECK(ppp(p, kOpaque, bad, &s) == Status::Invalid);
  bad = draw;
  bad.visibility = static_cast<cs::VisibilityMode>(1);
  CHECK(ppp(p, kOpaque, bad, &s) == Status::Invalid);
  bad = draw;
  bad.scissor_index = kAgxMaxStateRecords;
  CHECK(ppp(p, kOpaque, bad, &s) == Status::Invalid);
  bad = draw;
  bad.depth_bias_index = kAgxMaxStateRecords;
  CHECK(ppp(p, kOpaque, bad, &s) == Status::Invalid);
  bad = draw;
  bad.primitive = static_cast<AgxPrimitiveClass>(3);
  CHECK(ppp(p, kOpaque, bad, &s) == Status::Invalid);
  graphics::GraphicsPipelineDesc q = p;
  q.depth_compare = static_cast<graphics::CompareOp>(8);
  CHECK(ppp(q, kOpaque, draw, &s) == Status::Invalid);
  q = p;
  q.stencil.pass_op = static_cast<graphics::StencilOp>(8);
  CHECK(ppp(q, kOpaque, draw, &s) == Status::Invalid);
  q = p;
  q.back_stencil.compare = static_cast<graphics::CompareOp>(9);
  CHECK(ppp(q, kOpaque, draw, &s) == Status::Invalid);
  q = p;
  q.fill_mode = static_cast<graphics::FillMode>(3);
  CHECK(ppp(q, kOpaque, draw, &s) == Status::Invalid);
  q = p;
  q.cull_mode = static_cast<graphics::CullMode>(3);
  CHECK(ppp(q, kOpaque, draw, &s) == Status::Invalid);
  q = p;
  q.alpha_to_coverage = true;
  CHECK(ppp(q, kOpaque, draw, &s) == Status::Unsupported);
  q = p;
  q.conservative = true;
  CHECK(ppp(q, kOpaque, draw, &s) == Status::Unsupported);
  q = p;
  q.forced_samples = 4;
  CHECK(ppp(q, kOpaque, draw, &s) == Status::Unsupported);
  q.forced_samples = 1;
  CHECK(ppp(q, kOpaque, draw, &s) == Status::Ok);
  CHECK(agx_line_sixteenths(static_cast<graphics::LineMode>(7)) == 0);

  // The unit's own state: enumerations out of range, lines the hardware cannot draw, a width past the field.
  AgxRasterPipeline r;
  CHECK(agx_pipeline_ppp(r, kOpaque, draw, &s) == Status::Ok);
  AgxRasterPipeline rb = r;
  rb.front_fill = static_cast<cs::PolygonMode>(3);
  rb.back_fill = rb.front_fill;
  CHECK(agx_pipeline_ppp(rb, kOpaque, draw, &s) == Status::Invalid);
  rb = r;
  rb.depth_function = static_cast<cs::ZSFunc>(8);
  CHECK(agx_pipeline_ppp(rb, kOpaque, draw, &s) == Status::Invalid);
  rb = r;
  rb.back.depth_fail = static_cast<cs::StencilOp>(8);
  CHECK(agx_pipeline_ppp(rb, kOpaque, draw, &s) == Status::Invalid);
  rb = r;
  rb.back_fill = cs::PolygonMode::kLine;
  CHECK(agx_pipeline_ppp(rb, kOpaque, draw, &s) == Status::Unsupported);
  rb = r;
  rb.line_sixteenths = 0;
  CHECK(agx_pipeline_ppp(rb, kOpaque, draw, &s) == Status::Ok);   // (no lines drawn)
  AgxDrawRaster lines = draw;
  lines.primitive = AgxPrimitiveClass::Lines;
  CHECK(agx_pipeline_ppp(rb, kOpaque, lines, &s) == Status::Unsupported);
  rb.line_sixteenths = 300;
  CHECK(agx_pipeline_ppp(rb, kOpaque, lines, &s) == Status::Ok);
  CHECK(s.front_face.line_width == 255);
}

// ------------------------------------------------------------------------------------------------------------- per-viewport records

void test_viewport_records() {
  graphics::Viewport v;
  v.x = 10;
  v.y = 20;
  v.width = 300;
  v.height = 200;
  v.min_depth = 0.25f;
  v.max_depth = 0.75f;
  cs::Viewport r;
  agx_viewport_record(agx_viewport_bits(v), &r);
  CHECK(bitsf(r.translate_x) == 160.0f && bitsf(r.scale_x) == 150.0f);
  CHECK(bitsf(r.translate_y) == 120.0f && bitsf(r.scale_y) == 100.0f);
  CHECK(bitsf(r.translate_z) == 0.25f && bitsf(r.scale_z) == 0.5f);
  // Clip (-1, -1, 0) maps to the top left corner and the near depth, (1, 1, 1) to the bottom right and the far depth.
  CHECK(bitsf(r.translate_x) - bitsf(r.scale_x) == 10.0f && bitsf(r.translate_y) - bitsf(r.scale_y) == 20.0f);
  CHECK(bitsf(r.translate_x) + bitsf(r.scale_x) == 310.0f && bitsf(r.translate_y) + bitsf(r.scale_y) == 220.0f);
  CHECK(bitsf(r.translate_z) + bitsf(r.scale_z) == 0.75f);
  // A flipped viewport (negative height) has a negative scale.
  v.height = -200;
  v.y = 220;
  agx_viewport_record(agx_viewport_bits(v), &r);
  CHECK(bitsf(r.scale_y) == -100.0f && bitsf(r.translate_y) == 120.0f);

  // Bounds: the viewport either way round, widened to whole pixels, clamped to the render area.
  AgxPixelBounds b = agx_viewport_bounds(agx_viewport_bits(v), nullptr, 1000, 1000);
  CHECK(b.min_x == 10 && b.max_x == 310 && b.min_y == 20 && b.max_y == 220);
  v.x = 10.5f;
  v.width = 99.25f;   // [10.5, 109.75)
  b = agx_viewport_bounds(agx_viewport_bits(v), nullptr, 1000, 1000);
  CHECK(b.min_x == 10 && b.max_x == 110);
  v.x = -50;
  v.width = 2000;
  b = agx_viewport_bounds(agx_viewport_bits(v), nullptr, 640, 480);
  CHECK(b.min_x == 0 && b.max_x == 640 && b.min_y == 20 && b.max_y == 220);
  // With a scissor: the intersection; a scissor reaching past the area or starting below 0 is clamped.
  AgxScissorRect sc{100, -5, 50, 100};
  b = agx_viewport_bounds(agx_viewport_bits(v), &sc, 640, 480);
  CHECK(b.min_x == 100 && b.max_x == 150 && b.min_y == 20 && b.max_y == 95);
  sc = {600, 0, 0xFFFFFFFFu, 0xFFFFFFFFu};
  b = agx_viewport_bounds(agx_viewport_bits(v), &sc, 640, 480);
  CHECK(b.min_x == 600 && b.max_x == 640 && b.min_y == 20 && b.max_y == 220);
  // Disjoint: empty (max = min).
  sc = {0, 300, 10, 10};
  b = agx_viewport_bounds(agx_viewport_bits(v), &sc, 640, 480);
  CHECK(b.max_y == b.min_y);
  // NaN viewport edges draw nothing past the area.
  v.x = bitsf(0x7FC00000);
  b = agx_viewport_bounds(agx_viewport_bits(v), nullptr, 640, 480);
  CHECK(b.min_x <= b.max_x && b.max_x <= 640);
  v.x = 0;
  v.width = 64;
  v.y = 0;
  v.height = 64;

  // Scissor record: depth [0, 1] when depth is clipped, the viewport's range (either way round) when clamped.
  b = agx_viewport_bounds(agx_viewport_bits(v), nullptr, 640, 480);
  cs::Scissor scissor;
  agx_scissor_record(b, agx_viewport_bits(v), true, &scissor);
  CHECK(scissor.min_x == 0 && scissor.max_x == 64 && scissor.min_y == 0 && scissor.max_y == 64);
  CHECK(bitsf(scissor.min_z) == 0.0f && bitsf(scissor.max_z) == 1.0f);
  v.min_depth = 0.9f;
  v.max_depth = 0.1f;
  agx_scissor_record(b, agx_viewport_bits(v), false, &scissor);
  CHECK(bitsf(scissor.min_z) == 0.1f && bitsf(scissor.max_z) == 0.9f);

  // Region clip: 32-pixel units, min floor, max ceil.
  cs::RegionClip clip;
  CHECK(agx_region_clip_record(AgxPixelBounds{33, 65, 0, 0}, &clip) == Status::Ok);
  CHECK(clip.enable && clip.min_x == 1 && clip.max_x == 3 && clip.min_y == 0 && clip.max_y == 1);
  CHECK(agx_region_clip_record(AgxPixelBounds{0, 16385, 0, 1}, &clip) == Status::Invalid);
}

void test_depth_bias_record() {
  graphics::GraphicsPipelineDesc p;
  cs::DepthBias r;
  bool is_int = true;
  // Nothing biases: zeros, float.
  CHECK(!agx_pipeline_biases(p));
  CHECK(bias_record(p, 0, &r, &is_int) == Status::Ok);
  CHECK(r.depth_bias == 0 && r.slope_scale == 0 && r.clamp == 0 && !is_int);
  // The API's DepthBias on a float depth image: as given.
  p.depth_bias.constant = 4.0f;
  p.depth_bias.slope = 1.5f;
  p.depth_bias.clamp = -0.25f;
  CHECK(agx_pipeline_biases(p));
  CHECK(bias_record(p, 0, &r, &is_int) == Status::Ok);
  CHECK(bitsf(r.depth_bias) == 4.0f && bitsf(r.slope_scale) == 1.5f && bitsf(r.clamp) == -0.25f && !is_int);
  // On a 16-bit unorm image: the constant in units of the range, DBIAS_IS_INT.
  CHECK(bias_record(p, 16, &r, &is_int) == Status::Ok);
  CHECK(bitsf(r.depth_bias) == 4.0f / 65536.0f && bitsf(r.slope_scale) == 1.5f && is_int);
  CHECK(bias_record(p, 24, &r, &is_int) == Status::Ok);
  CHECK(bitsf(r.depth_bias) == ldexpf(4.0f, -24) && is_int);
  // glPolygonOffset's form when the API's does not bias and triangles are named.
  p.depth_bias = graphics::DepthBias{};
  p.depth_bias_units = -3.0f;
  p.depth_bias_slope = 2.0f;
  CHECK(!agx_pipeline_biases(p));
  p.depth_bias_modes = 1;
  CHECK(agx_pipeline_biases(p));
  CHECK(bias_record(p, 0, &r, &is_int) == Status::Ok);
  CHECK(bitsf(r.depth_bias) == -3.0f && bitsf(r.slope_scale) == 2.0f && r.clamp == 0);
  CHECK(bias_record(p, 16, &r, &is_int) == Status::Ok);
  CHECK(bitsf(r.depth_bias) == -3.0f / 65536.0f);
  CHECK(fbits(bitsf(r.depth_bias)) == r.depth_bias);
  // A pipeline that does not bias writes zeros whatever its values say.
  AgxRasterPipeline off;
  off.depth_bias_constant = fbits(5.0f);
  CHECK(agx_depth_bias_record(off, 16, &r, &is_int) == Status::Ok);
  CHECK(r.depth_bias == 0 && r.slope_scale == 0 && is_int);
  // Other widths are refused.
  CHECK(bias_record(p, 32, &r, &is_int) == Status::Invalid);
  CHECK(bias_record(p, 8, &r, &is_int) == Status::Invalid);
}

}  // namespace

int main() {
  test_fragment_facts();
  test_defaults();
  test_depth_stencil();
  test_primitives();
  test_cull_and_provoking();
  test_fragment_words_and_indices();
  test_viewport_records();
  test_depth_bias_record();
  if (g_failed) {
    printf("AgxPipelineStateTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxPipelineStateTest: all passed\n");
  return 0;
}
