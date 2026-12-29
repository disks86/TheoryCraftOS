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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50ShaderLink.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Backend.hpp"

namespace hardware::nv_nv50 {

namespace d3 = mthd_d3;
namespace tw = nv_isa::target;
using gpu::ShaderLink;
using gcn::TgsiSemantic;

namespace {

// The largest o[] word a map byte can name: 0x40 and up are the constants.
constexpr uint32_t kMaxMappedWord = kNv50MapZero - 1;
// v[] is addressed in bytes up to 0x1fc (INTERP's address field), so at most 128 words.
constexpr uint32_t kMaxFragmentWords = 128;
constexpr uint32_t kFlagsKnown = nv_isa::kNv50FlagMultipleResults | nv_isa::kNv50FlagDepth | nv_isa::kNv50FlagKill | 0xff00u;

constexpr uint32_t if_depth(uint32_t flags) { return (flags >> 8) & 0xff; }

// The vertex output with this semantic, or null.
const ShaderLink* vertex_output(const gpu::ShaderMetadata& vp, TgsiSemantic semantic, uint8_t index) {
  for (uint32_t i = 0; i < vp.output_count; ++i) {
    const ShaderLink& l = vp.outputs[i];
    if (l.location != ShaderLink::kNoLocation && l.semantic == semantic && l.semantic_index == index) return &l;
  }
  return nullptr;
}

// The o[] word of component x of a vertex output, checked against the program's o[] words and the map's range.
Nv50GfxStatus output_word(const ShaderLink& l, uint32_t results, uint32_t* word) {
  const uint32_t location = l.location;
  if ((location & 0xf) != 0 || location / 4 + 4 > results) [[unlikely]] return Nv50GfxStatus::BadArgument;
  if (location / 4 + 3 > kMaxMappedWord) [[unlikely]] return Nv50GfxStatus::Unsupported;
  *word = location / 4;
  return Nv50GfxStatus::Ok;
}

// Four slots from `first`: the output's components, or (0, 0, 0, 1).
void map_vec4(uint8_t* map, uint32_t first, const uint32_t* word) {
  for (uint32_t c = 0; c < 4; ++c)
    map[first + c] = word != nullptr ? static_cast<uint8_t>(*word + c) : (c == 3 ? kNv50MapOne : kNv50MapZero);
}

Nv50GfxStatus link_vertex(const gpu::ShaderMetadata& vp, Nv50VertexProgram* out, uint32_t* builtins) {
  const uint32_t system_values = vp.target[tw::kNv50SystemValues];
  if (vp.stage != gpu::ShaderBackendStage::Vertex || vp.input_count > gpu::ShaderMetadata::kMaxInputs ||
      vp.output_count > gpu::ShaderMetadata::kMaxOutputs || (system_values & ~3u) != 0 || (vp.target[tw::kNv50Flags] & ~kFlagsKnown) != 0 ||
      vp.vector_registers == 0 || vp.vector_registers > 128 || vp.target[tw::kNv50Results] > 128) [[unlikely]]
    return Nv50GfxStatus::BadArgument;
  if (if_depth(vp.target[tw::kNv50Flags]) > kNv50MaxIfDepth) [[unlikely]] return Nv50GfxStatus::Unsupported;
  out->attr_enable[0] = vp.target[tw::kNv50AttrEnable0];
  out->attr_enable[1] = vp.target[tw::kNv50AttrEnable1];
  out->temps = vp.vector_registers;
  // At least one o[] word is allocated (Mesa's rule: a program without outputs still has a result area).
  out->results = vp.target[tw::kNv50Results] == 0 ? 1 : vp.target[tw::kNv50Results];
  // VERTEX_ID with the draw's first vertex added for non-indexed draws (TGSI's VERTEXID counts from the draw's start, as gallium defines
  // it), INSTANCE_ID. With no attribute and no built-in input the hardware draws nothing, so attribute 0 is enabled (Mesa's rule).
  *builtins = ((system_values & 1u) != 0 ? d3::VP_GP_BUILTIN_ATTR_EN_VERTEX_ID.encode(1) | d3::VP_GP_BUILTIN_ATTR_EN_VERTEX_ID_DRAW_ARRAYS_ADD_START.encode(1)
                                         : 0u) |
              ((system_values & 2u) != 0 ? d3::VP_GP_BUILTIN_ATTR_EN_INSTANCE_ID.encode(1) : 0u);
  if (out->attr_enable[0] == 0 && out->attr_enable[1] == 0 && *builtins == 0) out->attr_enable[0] = 0xf;
  return Nv50GfxStatus::Ok;
}

Nv50GfxStatus link_fragment(const gpu::ShaderMetadata& fp, const Nv50LinkOptions& options, Nv50FragmentProgram* out) {
  const uint32_t flags = fp.target[tw::kNv50Flags];
  const uint32_t position = fp.target[tw::kNv50PositionMask];
  const uint32_t count = fp.target[tw::kNv50Interpolants] & 0xffffu, non_flat = fp.target[tw::kNv50Interpolants] >> 16;
  const uint32_t position_words = static_cast<uint32_t>(__builtin_popcount(position & 0xfu));
  if (fp.stage != gpu::ShaderBackendStage::Fragment || fp.input_count > gpu::ShaderMetadata::kMaxInputs || position > 0xf ||
      (position & 0x8u) == 0 || non_flat > count || count > kMaxFragmentWords - position_words || (flags & ~kFlagsKnown) != 0 ||
      fp.vector_registers == 0 || fp.vector_registers > 128 || fp.target[tw::kNv50Results] == 0 || fp.target[tw::kNv50Results] > 0xff)
      [[unlikely]]
    return Nv50GfxStatus::BadArgument;
  if (if_depth(flags) > kNv50MaxIfDepth) [[unlikely]] return Nv50GfxStatus::Unsupported;
  out->offset = options.fp_offset;
  out->temps = fp.vector_registers;
  out->results = fp.target[tw::kNv50Results];
  out->multiple_results = (flags & nv_isa::kNv50FlagMultipleResults) != 0;
  out->exports_z = (flags & nv_isa::kNv50FlagDepth) != 0;
  out->uses_kill = (flags & nv_isa::kNv50FlagKill) != 0;
  out->interp_count = count;
  out->interp_offset = kNv50PositionSlots;
  out->interp_nonflat = non_flat;
  out->position_mask = position;
  out->multisample = options.multisample;
  return Nv50GfxStatus::Ok;
}

}  // namespace

Nv50GfxStatus nv50_link_programs(const gpu::ShaderMetadata& vp, const gpu::ShaderMetadata& fp, const Nv50LinkOptions& options,
                                 Nv50LinkedPrograms* out) {
  Nv50LinkedPrograms linked;
  linked.vp.offset = options.vp_offset;
  Nv50GfxStatus status = link_vertex(vp, &linked.vp, &linked.builtin_attr_en);
  if (status != Nv50GfxStatus::Ok) [[unlikely]] return status;
  status = link_fragment(fp, options, &linked.fp);
  if (status != Nv50GfxStatus::Ok) [[unlikely]] return status;

  uint8_t* map = linked.vp.result_map;
  for (uint32_t i = 0; i < kNv50MapSlots; ++i) map[i] = kNv50MapZero;
  // Slots 0-3: the position, all four components whatever the fragment program reads of it.
  {
    const ShaderLink* position = vertex_output(vp, TgsiSemantic::Position, 0);
    uint32_t word = 0;
    if (position != nullptr) {
      status = output_word(*position, linked.vp.results, &word);
      if (status != Nv50GfxStatus::Ok) [[unlikely]] return status;
    }
    map_vec4(map, 0, position != nullptr ? &word : nullptr);
  }
  // The fragment inputs from slot OFFSET, in v[] order. Every input the backend placed is a whole vec4.
  const uint32_t base = kNv50PositionSlots;
  const uint32_t position_words = static_cast<uint32_t>(__builtin_popcount(linked.fp.position_mask));
  const uint32_t count = linked.fp.interp_count;
  if (base + count > kNv50MapSlots) [[unlikely]] return Nv50GfxStatus::Unsupported;
  uint8_t claimed[kNv50MapSlots] = {};
  for (uint32_t i = 0; i < fp.input_count; ++i) {
    const ShaderLink& in = fp.inputs[i];
    if (in.location == ShaderLink::kNoLocation || in.semantic == TgsiSemantic::Position) continue;
    if (in.semantic == TgsiSemantic::Face) [[unlikely]] return Nv50GfxStatus::Unsupported;
    if (in.semantic == TgsiSemantic::Instance || in.semantic == TgsiSemantic::VertexId) [[unlikely]] return Nv50GfxStatus::BadArgument;
    if ((in.location & 3) != 0 || in.location / 4 < position_words) [[unlikely]] return Nv50GfxStatus::BadArgument;
    const uint32_t k = in.location / 4 - position_words;
    // Inside COUNT, on the side of COUNT_NONFLAT its interpolation says, and not over another input.
    if (k > count || count - k < 4 || (in.flat ? k < linked.fp.interp_nonflat : k + 4 > linked.fp.interp_nonflat)) [[unlikely]]
      return Nv50GfxStatus::BadArgument;
    for (uint32_t c = 0; c < 4; ++c) {
      if (claimed[base + k + c] != 0) [[unlikely]] return Nv50GfxStatus::BadArgument;
      claimed[base + k + c] = 1;
    }
    const ShaderLink* source = vertex_output(vp, in.semantic, in.semantic_index);
    uint32_t word = 0;
    if (source != nullptr) {
      status = output_word(*source, linked.vp.results, &word);
      if (status != Nv50GfxStatus::Ok) [[unlikely]] return status;
    }
    map_vec4(map, base + k, source != nullptr ? &word : nullptr);
    linked.constant_inputs |= source == nullptr ? 1u << i : 0u;
  }
  uint32_t slots = base + count;
  // The point size after the inputs.
  if (options.point_size_per_vertex) {
    const ShaderLink* size = vertex_output(vp, TgsiSemantic::PointSize, 0);
    if (size == nullptr || (size->location & 3) != 0 || size->location / 4 >= linked.vp.results) [[unlikely]] return Nv50GfxStatus::BadArgument;
    if (size->location / 4 > kMaxMappedWord) [[unlikely]] return Nv50GfxStatus::Unsupported;
    if (slots >= kNv50MapSlots) [[unlikely]] return Nv50GfxStatus::Unsupported;
    linked.semantic_ptsz = d3::SEMANTIC_PTSZ_PTSZ_EN.encode(1) | d3::SEMANTIC_PTSZ_PTSZ_ID.encode(slots);
    map[slots++] = static_cast<uint8_t>(size->location / 4);
  }
  for (uint32_t i = slots; i < kNv50MapSlots; ++i) map[i] = 0;   // bytes past VP_RESULT_MAP_SIZE are sent as 0
  linked.vp.map_size = slots;
  // No back-face colours: FFC0_ID == BFC0_ID (two-sided lighting off), no colour components named (no clamp). Clip distances would start
  // right after the position; there are none.
  linked.semantic_color = d3::SEMANTIC_COLOR_FFC0_ID.encode(base) | d3::SEMANTIC_COLOR_BFC0_ID.encode(base);
  linked.semantic_clip = d3::SEMANTIC_CLIP_CLIP_START.encode(kNv50PositionSlots);
  linked.relocate_vp = vp.target[tw::kNv50CodeTargets] != 0;
  linked.relocate_fp = fp.target[tw::kNv50CodeTargets] != 0;
  *out = linked;
  return Nv50GfxStatus::Ok;
}

Nv50GfxStatus nv50_emit_linked_programs(Nv50PushBuffer& push, const Nv50GfxClasses& classes, const Nv50LinkedPrograms& linked) {
  if (linked.vp.map_size < kNv50PositionSlots) [[unlikely]] return Nv50GfxStatus::BadArgument;   // not from nv50_link_programs
  const uint32_t start = push.size();
  Nv50GfxStatus status = nv50_emit_vertex_program(push, linked.vp);
  if (status == Nv50GfxStatus::Ok) status = nv50_emit_geometry_program(push, Nv50GeometryProgram{});
  if (status == Nv50GfxStatus::Ok) status = nv50_emit_fragment_program(push, classes, linked.fp);
  if (status != Nv50GfxStatus::Ok) [[unlikely]] {
    push.truncate(start);
    return status;
  }
  const uint32_t semantics[] = {0, linked.semantic_color, linked.semantic_clip, 0, linked.semantic_ptsz};   // GP_VIEWPORT_ID_ENABLE .. PTSZ
  const bool ok = push.single(kNv50Subc3d, d3::VP_GP_BUILTIN_ATTR_EN, linked.builtin_attr_en) &&
                  push.single(kNv50Subc3d, d3::SEMANTIC_PRIM_ID, 0) &&
                  push.increasing(kNv50Subc3d, d3::GP_VIEWPORT_ID_ENABLE, ArrayView<const uint32_t>(semantics, 5)) &&
                  push.single(kNv50Subc3d, d3::SEMANTIC_VIEWPORT, 0) && push.single(kNv50Subc3d, d3::LAYER, 0);
  if (!ok) [[unlikely]] {
    push.truncate(start);
    return Nv50GfxStatus::Overflow;
  }
  return Nv50GfxStatus::Ok;
}

}  // namespace hardware::nv_nv50
