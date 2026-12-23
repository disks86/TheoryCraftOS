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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Render.hpp"

namespace hardware::intel_gen3 {

namespace {

constexpr uint32_t kFormatBits = 0xF00u | 0xCu | 0x40u;   // colour format, depth format, W buffer

// The first `na` words of `a` against the first `nb` of `b`.
bool same(ArrayView<const uint32_t> a, uint32_t na, ArrayView<const uint32_t> b, uint32_t nb) {
  if (na != nb) return false;
  for (uint32_t i = 0; i < na; ++i)
    if (a[i] != b[i]) return false;
  return true;
}

void copy(ArrayView<uint32_t> to, ArrayView<const uint32_t> from, uint32_t n) {
  for (uint32_t i = 0; i < n; ++i) to[i] = from[i];
}

Status emit_words(intel_mem::IntelMemCommandWriter& w, ArrayView<const uint32_t> words, uint32_t n) {
  if (!w.room(n)) [[unlikely]] return Status::NoSpace;
  return w.emit(words.first(n)) ? Status::Ok : Status::NoSpace;
}

BlendFactor without_dst_alpha(BlendFactor f, bool alpha8) {
  if (f == BlendFactor::DstAlpha) return alpha8 ? BlendFactor::DstColor : BlendFactor::One;
  if (f == BlendFactor::InvDstAlpha) return alpha8 ? BlendFactor::InvDstColor : BlendFactor::Zero;
  return f;
}

}  // namespace

bool target_output_swizzle(TargetOrder order, Channel (&s)[4]) {
  switch (order) {
    case TargetOrder::Rgba:
    case TargetOrder::Rgbx: s[0] = Channel::Z, s[1] = Channel::Y, s[2] = Channel::X, s[3] = Channel::W; return true;
    case TargetOrder::Luminance8: s[0] = Channel::X, s[1] = Channel::X, s[2] = Channel::X, s[3] = Channel::W; return true;
    case TargetOrder::Alpha8: s[0] = Channel::W, s[1] = Channel::W, s[2] = Channel::W, s[3] = Channel::W; return true;
    default: return false;
  }
}

void adapt_to_target(TargetOrder order, PixelState* p, IndependentAlpha* a, uint32_t* blend_color) {
  switch (order) {
    case TargetOrder::Rgba:
    case TargetOrder::Rgbx: {
      const bool red = p->write_disable_red;
      p->write_disable_red = p->write_disable_blue;
      p->write_disable_blue = red;
      const uint32_t c = *blend_color;
      *blend_color = (c & 0xFF00FF00u) | ((c >> 16) & 0xFFu) | ((c & 0xFFu) << 16);
      break;
    }
    case TargetOrder::Alpha8:
      // The target keeps the green channel, which the output swizzle fills with alpha: its write mask is the alpha one.
      p->write_disable_green = p->write_disable_alpha;
      break;
    case TargetOrder::Luminance8:
      p->write_disable_green = p->write_disable_red;
      break;
    default: break;
  }
  const bool no_alpha = order == TargetOrder::Rgbx || order == TargetOrder::Xrgb;
  const bool alpha8 = order == TargetOrder::Alpha8;
  if (no_alpha || alpha8) {
    p->src_factor = without_dst_alpha(p->src_factor, alpha8);
    p->dst_factor = without_dst_alpha(p->dst_factor, alpha8);
    a->src = without_dst_alpha(a->src, alpha8);
    a->dst = without_dst_alpha(a->dst, alpha8);
  }
}

bool classic_early_depth(const Chip& chip, const RenderState& s) {
  return chip.class945() && s.has_depth && s.depth.tiling != Tiling::None && s.program != nullptr && !s.program->writes_depth;
}

void IntelGen3StateEmitter::invalidate() {
  invariant_sent_ = false;
  lis_ = dynamic_ = static_ = maps_ = program_ = rect_ = Group{};
}

Status IntelGen3StateEmitter::encode_lis(const RenderState& s, ArrayView<uint32_t> out, uint32_t* count) const {
  uint32_t s0 = 0, s1 = 0, s6 = 0;
  if (s.vertex_buffer != 0 && !s0_word(s.vertex_buffer, s.vertex_buffer_no_auto_invalidate, &s0)) [[unlikely]] return Status::BadArgument;
  const uint32_t width = vertex_dwords(s.vertex);
  if (!s1_word(width, width, s.vertex_max_index, &s1) || !s6_word(s.pixel, &s6)) [[unlikely]] return Status::BadArgument;
  const bool s7 = s.pixel.global_depth_offset;
  if (s7 && s.depth_offset_constant != s.depth_offset_constant) [[unlikely]] return Status::BadArgument;
  const uint8_t mask = s7 ? 0xFF : 0x7F;
  const uint32_t words[8] = {s0, s1, s2_word(s.vertex), s3_word(s.texcoord_flags), s4_word(s.raster, s.vertex), s5_word(s.pixel), s6,
                             float_bits(s.depth_offset_constant)};
  intel_mem::IntelMemCommandWriter w(out);
  const Status st = emit_load_state_immediate1(w, mask, ArrayView<const uint32_t>(words, s7 ? 8 : 7));
  *count = static_cast<uint32_t>(w.count());
  return st;
}

Status IntelGen3StateEmitter::encode_dynamic(const RenderState& s, ArrayView<uint32_t> out, uint32_t* count) const {
  intel_mem::IntelMemCommandWriter w(out);
  Status st = emit_modes4(w, s.logic_op, s.pixel.front.test_mask, s.pixel.front.write_mask);
  if (st == Status::Ok) st = emit_depth_offset_scale(w, s.depth_offset_scale);
  if (st == Status::Ok) st = emit_independent_alpha_blend(w, s.alpha);
  if (st == Status::Ok) st = emit_constant_blend_color(w, s.blend_color);
  if (st == Status::Ok) st = emit_back_stencil(w, s.two_sided_stencil, s.back);
  if (st == Status::Ok) st = emit_stipple(w, s.stipple_enable, s.stipple);
  if (st == Status::Ok) st = emit_scissor_enable(w, s.scissor);
  if (st == Status::Ok) st = emit_scissor_rectangle(w, s.scissor_xmin, s.scissor_ymin, s.scissor_xmax, s.scissor_ymax);
  *count = static_cast<uint32_t>(w.count());
  return st;
}

Status IntelGen3StateEmitter::encode_static(const RenderState& s, ArrayView<uint32_t> out, uint32_t* count) const {
  intel_mem::IntelMemCommandWriter w(out);
  Status st = Status::Ok;
  if (s.has_color) st = emit_buffer_info(chip_, w, BufferId::Color, s.color, color_format_bytes(s.color_format));
  if (st == Status::Ok && s.has_depth) st = emit_buffer_info(chip_, w, BufferId::Depth, s.depth, depth_format_bytes(s.depth_format));
  if (st == Status::Ok) {
    DestinationVariables v;
    v.color = s.color_format;
    v.depth = s.depth_format;
    v.dither = s.dither;
    v.classic_early_depth = classic_early_depth(chip_, s);
    st = emit_destination_variables(chip_, w, v);
  }
  *count = static_cast<uint32_t>(w.count());
  return st;
}

Status IntelGen3StateEmitter::encode_maps(const RenderState& s, ArrayView<uint32_t> out, uint32_t* count) const {
  intel_mem::IntelMemCommandWriter w(out);
  Status st = Status::Ok;
  if (s.map_count > 16 || s.sampler_count > 16) [[unlikely]] return Status::BadArgument;
  if (s.map_count) st = emit_map_state(chip_, w, ArrayView<const MapState>(s.maps, s.map_count));
  if (st == Status::Ok && s.sampler_count) st = emit_sampler_state(w, ArrayView<const SamplerWords>(s.samplers, s.sampler_count));
  *count = static_cast<uint32_t>(w.count());
  return st;
}

Status IntelGen3StateEmitter::encode_program(const RenderState& s, ArrayView<uint32_t> out, uint32_t* count) const {
  if (s.program == nullptr) [[unlikely]] return Status::BadArgument;   // the engine needs a program for every draw
  intel_mem::IntelMemCommandWriter w(out);
  Status st = emit_fragment_constants(w, *s.program);
  if (st == Status::Ok) st = emit_fragment_program(w, *s.program);
  *count = static_cast<uint32_t>(w.count());
  return st;
}

Status IntelGen3StateEmitter::emit(intel_mem::IntelMemCommandWriter& w, const RenderState& s) {
  if (!chip_.gen3()) [[unlikely]] return Status::Unsupported;
  // Encode every group first: a state that breaks a rule is refused before anything is written.
  uint32_t static_now[kStaticWords] = {}, static_count = 0;
  uint32_t rect_now[kDrawingRectangleDwords] = {};
  uint32_t lis_now[kLisWords] = {}, lis_count = 0;
  uint32_t dynamic_now[kDynamicWords] = {}, dynamic_count = 0;
  uint32_t maps_now[kMapWords] = {}, maps_count = 0;
  uint32_t program_count = 0;
  Status st = encode_static(s, static_now, &static_count);
  if (st == Status::Ok) {
    intel_mem::IntelMemCommandWriter rw{ArrayView<uint32_t>(rect_now)};
    st = emit_drawing_rectangle(rw, s.rect);
  }
  if (st == Status::Ok) st = encode_lis(s, lis_now, &lis_count);
  if (st == Status::Ok) st = encode_dynamic(s, dynamic_now, &dynamic_count);
  if (st == Status::Ok) st = encode_maps(s, maps_now, &maps_count);
  if (st == Status::Ok) st = encode_program(s, scratch_, &program_count);
  if (st != Status::Ok) [[unlikely]] return st;

  const bool static_changed = !static_.valid || !same(static_now, static_count, static_words_, static_.count);
  const bool rect_changed = !rect_.valid || !same(rect_now, kDrawingRectangleDwords, rect_words_, kDrawingRectangleDwords);
  const bool lis_changed = !lis_.valid || !same(lis_now, lis_count, lis_words_, lis_.count);
  const bool dynamic_changed = !dynamic_.valid || !same(dynamic_now, dynamic_count, dynamic_words_, dynamic_.count);
  const bool maps_changed = maps_count != 0 && (!maps_.valid || !same(maps_now, maps_count, map_words_, maps_.count));
  const bool program_changed = !program_.valid || !same(scratch_, program_count, program_words_, program_.count);
  const bool send_rect = rect_changed || static_changed;   // the drawing rectangle commits buffer changes (11.2)

  // 11.2 flush rules, against what was sent last.
  bool buffer_flush = false, pipeline_flush = false;
  if (static_.valid && static_changed) {
    // Buffer info words, or the format bits of the destination variables: a buffer change. Otherwise only bits such as early depth.
    const uint32_t vars_now = static_now[static_count - 1], vars_then = static_words_[static_.count - 1];
    const bool buffers = !same(static_now, static_count - 1, static_words_, static_.count - 1) || ((vars_now ^ vars_then) & kFormatBits) != 0;
    buffer_flush = buffers;
    pipeline_flush = !buffers;
  }
  if (rect_.valid && rect_now[4] != rect_words_[4]) pipeline_flush = true;   // the drawing origin moved
  if (buffer_flush) pipeline_flush = false;   // the full flush includes the pipeline flush

  const uint64_t total = (buffer_flush || pipeline_flush ? 1u : 0u) + (invariant_sent_ ? 0u : kInvariantDwords) +
                         (lis_changed ? lis_count : 0u) + (dynamic_changed ? dynamic_count : 0u) +
                         (static_changed ? static_count : 0u) + (maps_changed ? maps_count : 0u) +
                         (program_changed ? program_count : 0u) + (send_rect ? kDrawingRectangleDwords : 0u);
  if (!w.room(total)) [[unlikely]] {
    invalidate();   // the caller starts a new batch, whose state is unknown
    return Status::NoSpace;
  }
  if (buffer_flush) {
    st = emit_flush_for_buffer_change(w);
    ++buffer_flushes_;
  } else if (pipeline_flush) {
    st = emit_pipeline_flush(w);
    ++pipeline_flushes_;
  }
  if (st == Status::Ok && !invariant_sent_) st = emit_invariant_state(w);
  if (st == Status::Ok && lis_changed) st = emit_words(w, lis_now, lis_count);
  if (st == Status::Ok && dynamic_changed) st = emit_words(w, dynamic_now, dynamic_count);
  if (st == Status::Ok && static_changed) st = emit_words(w, static_now, static_count);
  if (st == Status::Ok && maps_changed) st = emit_words(w, maps_now, maps_count);
  if (st == Status::Ok && program_changed) st = emit_words(w, scratch_, program_count);
  if (st == Status::Ok && send_rect) st = emit_words(w, rect_now, kDrawingRectangleDwords);
  if (st != Status::Ok) [[unlikely]] {   // cannot happen after the room check; kept so that a writer fault is never hidden
    invalidate();
    return st;
  }
  invariant_sent_ = true;
  if (lis_changed) {
    copy(lis_words_, lis_now, lis_count);
    lis_ = {lis_count, true};
  }
  if (dynamic_changed) {
    copy(dynamic_words_, dynamic_now, dynamic_count);
    dynamic_ = {dynamic_count, true};
  }
  if (static_changed) {
    copy(static_words_, static_now, static_count);
    static_ = {static_count, true};
    color_format_ = s.color_format;
    depth_format_ = s.depth_format;
  }
  if (maps_changed) {
    copy(map_words_, maps_now, maps_count);
    maps_ = {maps_count, true};
  }
  if (program_changed) {
    copy(program_words_, scratch_, program_count);
    program_ = {program_count, true};
  }
  if (send_rect) {
    copy(rect_words_, rect_now, kDrawingRectangleDwords);
    rect_ = {kDrawingRectangleDwords, true};
  }
  return Status::Ok;
}

Status IntelGen3StateEmitter::clear(intel_mem::IntelMemCommandWriter& w, const ClearRequest& request, bool keep_stencil) {
  if (!static_.valid || !rect_.valid) [[unlikely]] return Status::NotReady;   // 11.12: the buffer packets must be current
  ClearRequest q = request;
  q.color_format = color_format_;
  q.depth_format = depth_format_;
  ClearRequest plan[2];
  const uint32_t n = clear_plan(q, keep_stencil, plan);
  if (n == 0) [[unlikely]] return Status::BadArgument;
  if (!w.room(n * (q.scissored ? 14u : 15u))) [[unlikely]] return Status::NoSpace;   // all sequences or none
  for (uint32_t i = 0; i < n; ++i) {
    const Status st = emit_clear(w, plan[i]);
    if (st != Status::Ok) [[unlikely]] {
      invalidate();
      return st;
    }
  }
  if (!q.scissored) dynamic_.valid = false;   // the clear turned the scissor off: the next emit() sends it again
  return Status::Ok;
}

}  // namespace hardware::intel_gen3
