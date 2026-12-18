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

#include "Graphics/Graphics3D/Gfx11/Gfx11Program.hpp"
#include "Graphics/Graphics3D/VertexFetch.hpp"
#include "Utility/AllocatedView.hpp"
#include "Utility/ByteStream.hpp"

namespace graphics::gfx11 {

namespace {

// A parsed shader copied whole (TgsiShader holds Lists, so it has no copy constructor).
bool copy_tgsi(const gcn::TgsiShader& from, gcn::TgsiShader* to) {
  to->fragment = from.fragment;
  to->color0_writes_all_cbufs = from.color0_writes_all_cbufs;
  to->inputs = from.inputs, to->outputs = from.outputs, to->consts = from.consts, to->temps = from.temps, to->samplers = from.samplers;
  for (uint32_t k = 0; k < gcn::TgsiShader::kMaxInputs; ++k)
    to->input_semantic[k] = from.input_semantic[k], to->input_semantic_index[k] = from.input_semantic_index[k], to->input_flat[k] = from.input_flat[k];
  for (uint32_t k = 0; k < gcn::TgsiShader::kMaxOutputs; ++k) to->output_semantic[k] = from.output_semantic[k], to->output_semantic_index[k] = from.output_semantic_index[k];
  for (uint32_t k = 0; k < gcn::TgsiShader::kMaxSamplers; ++k) to->sampler_target[k] = from.sampler_target[k];
  for (const gcn::TgsiInst& i : from.instructions)
    if (!to->instructions.push_back(i)) [[unlikely]] return false;
  for (const gcn::TgsiImmediate& i : from.immediates)
    if (!to->immediates.push_back(i)) [[unlikely]] return false;
  return true;
}

bool copy_words(const rdna3::Code& code, List<uint32_t>* to) {
  to->clear();
  for (const uint32_t w : code.words())
    if (!to->push_back(w)) [[unlikely]] return false;
  return true;
}

bool copy_words(const List<uint32_t>& from, List<uint32_t>* to) {
  to->clear();
  for (const uint32_t w : from)
    if (!to->push_back(w)) [[unlikely]] return false;
  return true;
}

// SQ_TEX_CLAMP_*: wrap 0, mirror 1, clamp to the last texel 2, mirror once then the last texel 3, the border colour 6.
uint8_t wrap_mode(AddressMode mode) {
  switch (mode) {
    case AddressMode::Repeat: return 0;
    case AddressMode::MirrorRepeat: return 1;
    case AddressMode::MirrorOnce: return 3;
    case AddressMode::ClampToBorder: return 6;
    default: return 2;
  }
}

// The blend factors in the API's order (zero, one, src colour, 1 - src colour, src alpha, 1 - src alpha, dst colour, 1 - dst colour, dst alpha,
// 1 - dst alpha, saturate) as the card numbers them (dst alpha 6, dst colour 8). The constant and second-source factors have no entry: the
// pipeline is refused (link_program).
constexpr uint32_t kCardBlendFactors = 11;
constexpr uint8_t kBlendFactor[kCardBlendFactors] = {0, 1, 2, 3, 4, 5, 8, 9, 6, 7, 10};
constexpr uint8_t kBlendOp[5] = {0, 1, 4, 2, 3};   // add, subtract (src - dst), reverse subtract (dst - src), min, max

bool blend_supported(const BlendState& b) {
  if (!b.custom || !b.enable) return true;
  const BlendFactor factors[4] = {b.src_color, b.dst_color, b.src_alpha, b.dst_alpha};
  for (const BlendFactor f : factors)
    if (static_cast<uint32_t>(f) >= kCardBlendFactors) return false;
  return static_cast<uint32_t>(b.color_op) < 5 && static_cast<uint32_t>(b.alpha_op) < 5;
}

hardware::Gfx11Blend translate_blend(const GraphicsPipelineDesc& d) {
  hardware::Gfx11Blend b;
  if (d.blend.custom) {
    b.enable = d.blend.enable;
    b.write_mask = d.blend.write_mask;
    if (b.enable) {
      b.color_src = kBlendFactor[static_cast<uint32_t>(d.blend.src_color)];
      b.color_dst = kBlendFactor[static_cast<uint32_t>(d.blend.dst_color)];
      b.color_op = kBlendOp[static_cast<uint32_t>(d.blend.color_op)];
      b.alpha_src = kBlendFactor[static_cast<uint32_t>(d.blend.src_alpha)];
      b.alpha_dst = kBlendFactor[static_cast<uint32_t>(d.blend.dst_alpha)];
      b.alpha_op = kBlendOp[static_cast<uint32_t>(d.blend.alpha_op)];
    }
  } else if (d.alpha_blend) {
    b.enable = true;   // source over destination, the alpha too (src + dst * (1 - src))
    b.color_src = 4;
    b.color_dst = 5;
    b.alpha_src = 1;
    b.alpha_dst = 5;
  }
  return b;
}

bool ensure(allocators::IAllocator& allocator, ByteView* view, uint64_t bytes) {
  if (view->size() >= bytes) return true;
  release_view(allocator, *view);
  *view = allocate_view<uint8_t>(allocator, bytes);
  return view->size() >= bytes;
}

}  // namespace

DrawScratch::~DrawScratch() { release_view(allocator, vertices); }

bool compile_stage(allocators::IAllocator& allocator, const char* tgsi, ShaderStage stage, Stage* out) {
  if (!tgsi || (stage != ShaderStage::Vertex && stage != ShaderStage::Fragment)) return false;
  gcn::TgsiShader shader(allocator);
  const char* error = nullptr;
  uint32_t line = 0;
  if (!gcn::parse_tgsi(allocator, StringView(tgsi), &shader, &error, &line)) return false;
  rdna3::Code code(allocator);
  rdna3::ShaderInfo info;
  if (!rdna3::compile_tgsi(shader, code, &info, &error) || !code.ok() || info.fragment != (stage == ShaderStage::Fragment)) return false;
  if (!copy_words(code, &out->code)) [[unlikely]] return false;
  out->stage = stage;
  out->info = info;
  const bool fragment = stage == ShaderStage::Fragment;
  out->registers = fragment ? shader.inputs : shader.outputs;
  for (uint32_t k = 0; k < out->registers; ++k) {
    out->semantic[k] = fragment ? shader.input_semantic[k] : shader.output_semantic[k];
    out->semantic_index[k] = fragment ? shader.input_semantic_index[k] : shader.output_semantic_index[k];
  }
  if (info.color0_broadcast) {
    out->shader.fragment = shader.fragment;
    out->shader.color0_writes_all_cbufs = true;
    if (!copy_tgsi(shader, &out->shader)) [[unlikely]] return false;
  }
  return true;
}

bool link_program(allocators::IAllocator& allocator, const Stage& vs, const Stage& fs, const GraphicsPipelineDesc& desc, Program* out) {
  if (vs.stage != ShaderStage::Vertex || fs.stage != ShaderStage::Fragment) return false;
  if (desc.color_target_count == 0 || desc.color_target_count > hardware::kGfx11MaxTargets || desc.independent_blend || desc.texture_count > rdna3::abi::kMaxSamplers ||
      desc.attribute_count > rdna3::abi::kMaxAttributes)
    return false;
  // The stages and state the card's pipeline does not have here: other shader stages, stream output, stores, depth and stencil (there are no
  // depth images), multisampling and coverage, other fills and rasterization rules, logic operations, clip distances, a near and far plane
  // that do not clip, and blend factors without a card number.
  if (desc.geometry_shader || desc.hull_shader || desc.domain_shader || desc.stream_output_count || desc.vertex_stores || desc.fragment_stores || desc.geometry_stores ||
      desc.tessellation_stores)
    return false;
  if (desc.depth_test || desc.depth_write || desc.stencil.enable) return false;
  if (desc.multisample || desc.alpha_to_coverage || desc.forced_samples > 1 || desc.conservative || desc.fill_mode != FillMode::Solid || desc.logic_op_enable ||
      desc.clip_distances || !desc.depth_clip)
    return false;
  if (!blend_supported(desc.blend)) return false;
  // (the vertices are handed to the card repacked - run_draw - so an attribute may be of any format, at any offset, in any of the vertex buffer slots; not stepped by instance)
  uint32_t locations = 0;
  for (uint32_t i = 0; i < desc.attribute_count; ++i) {
    const VertexAttribute& at = desc.attributes[i];
    if (at.location >= rdna3::abi::kMaxAttributes || at.per_instance || at.slot >= kMaxVertexBuffers || static_cast<uint32_t>(at.format) >= kVertexFormatCount ||
        (locations >> at.location & 1))
      return false;
    const uint32_t stride = at.slot == 0 ? desc.vertex_stride : desc.slot_strides[at.slot];
    if (stride == 0 || at.offset > stride || vertex_format_bytes(at.format) > stride - at.offset) return false;
    locations |= 1u << at.location;
  }
  if ((vs.info.attributes_used & ~locations) != 0) return false;   // (an input of the vertex shader that nothing feeds)
  // (a colour of the pixel shader for every target the pipeline draws into; a shader with more exports them to nothing)
  if ((fs.info.color_outputs < desc.color_target_count && !fs.info.color0_broadcast) || (fs.info.samplers_used >> desc.texture_count) != 0) return false;
  // Each input slot of the pixel shader reads the vertex shader's parameter of the same meaning (GENERIC[n] from GENERIC[n]), wherever the two
  // declare it; a pixel shader input the vertex shader does not write is refused.
  for (uint8_t& p : out->ps_param) p = 0;
  for (uint32_t k = 0; k < fs.registers; ++k) {
    const uint32_t attr = fs.info.input_attribute[k];
    if (attr == 0xFF) continue;
    if (attr >= rdna3::abi::kMaxParams) return false;
    uint32_t param = 0xFF;
    for (uint32_t o = 0; o < vs.registers && param == 0xFF; ++o)
      if (vs.semantic[o] == fs.semantic[k] && vs.semantic_index[o] == fs.semantic_index[k]) param = vs.info.output_param[o];
    if (param == 0xFF) return false;
    out->ps_param[attr] = static_cast<uint8_t>(param);
  }
  out->desc = desc;
  out->desc.vertex_shader = out->desc.fragment_shader = nullptr;   // (the code is copied: the stages may go first)
  if (!copy_words(vs.code, &out->vertex_code)) [[unlikely]] return false;
  out->vertex_info = vs.info;
  if (fs.info.color0_broadcast && desc.color_target_count > 1) {
    // (COLOR[0] to each of the pipeline's targets: the pixel shader again, with that many exports)
    rdna3::Code code(allocator);
    rdna3::ShaderInfo info;
    const char* error = nullptr;
    if (!rdna3::compile_tgsi(fs.shader, code, &info, &error, desc.color_target_count) || !code.ok()) [[unlikely]] return false;
    if (!copy_words(code, &out->pixel_code)) [[unlikely]] return false;
    out->pixel_info = info;
  } else {
    if (!copy_words(fs.code, &out->pixel_code)) [[unlikely]] return false;
    out->pixel_info = fs.info;
  }
  out->blend = translate_blend(desc);
  return true;
}

bool sampler_supported(const SamplerDesc& s) {
  return s.compare == CompareOp::Never && s.max_anisotropy <= 1 && !s.custom_border && (!s.separate_mag || s.mag_filter == s.filter) &&
         s.reduction == SamplerReduction::Weighted && !s.unnormalized && static_cast<uint32_t>(s.border) <= 2 && static_cast<uint32_t>(s.address_u) <= 4 &&
         static_cast<uint32_t>(s.address_v) <= 4;
}

const char* build_request(DrawScratch& scratch, const Program& program, const DrawInput& a, hardware::Gfx11DrawRequest* out) {
  const GraphicsPipelineDesc& pd = program.desc;
  hardware::Gfx11DrawRequest& r = *out;
  if (a.count == 0 || a.count % 3 != 0) [[unlikely]] return "a draw that is not a list of triangles";
  if (pd.color_target_count > a.target_count) [[unlikely]] return "a pipeline of more colour targets than the pass has";
  if (a.width == 0 || a.height == 0) [[unlikely]] return "an empty target";
  for (uint32_t n = 0; n < pd.color_target_count; ++n)
    if (a.targets[n].size() != uint64_t{a.width} * a.height) [[unlikely]] return "a target of another size";
  if (pd.attribute_count == 0) [[unlikely]] return "a pipeline without vertex attributes";

  r.vertex_code = ArrayView<const uint32_t>(program.vertex_code.view().data(), program.vertex_code.count());
  r.pixel_code = ArrayView<const uint32_t>(program.pixel_code.view().data(), program.pixel_code.count());
  r.vertex_info = program.vertex_info;
  r.pixel_info = program.pixel_info;
  r.width = a.width;
  r.height = a.height;
  r.target_count = pd.color_target_count;
  for (uint32_t n = 0; n < r.target_count; ++n) {
    r.targets[n] = a.targets[n];
    r.target_rgba[n] = a.target_rgba[n];
    r.target_address[n] = in_place(a.target_address[n], a.width) ? a.target_address[n] : 0;
  }
  r.blend = program.blend;
  r.cull = pd.cull_mode == CullMode::Back ? 2 : pd.cull_mode == CullMode::Front ? 1 : 0;
  r.front_clockwise = pd.front_face == FrontFace::Clockwise;
  r.viewport_x = a.viewport.x;
  r.viewport_y = a.viewport.y;
  r.viewport_width = a.viewport.width;
  r.viewport_height = a.viewport.height;
  r.min_depth = a.viewport.min_depth;
  r.max_depth = a.viewport.max_depth;
  r.scissor_x = static_cast<uint32_t>(a.scissor.x);
  r.scissor_y = static_cast<uint32_t>(a.scissor.y);
  r.scissor_width = a.scissor.width;
  r.scissor_height = a.scissor.height;
  for (uint32_t k = 0; k < rdna3::abi::kMaxParams; ++k) r.ps_param[k] = program.ps_param[k];   // (linked by meaning when the program was made)
  r.constants = a.constants;

  // The vertices. The card gets them repacked: one record for each vertex the draw reaches, in draw order (an indexed draw's indices
  // resolved here), with every input of the vertex shader as four 32-bit values one after the other (what the shader's input register
  // holds: read_vertex_attribute). So the attributes may be of any VertexFormat and come from any of the vertex buffer slots.
  uint32_t strides[kMaxVertexBuffers] = {};
  uint64_t reachable = ~uint64_t{0};   // vertices every slot in use has
  for (uint32_t i = 0; i < pd.attribute_count; ++i) {
    const uint32_t slot = pd.attributes[i].slot;
    if (strides[slot]) continue;
    if (a.streams[slot].empty()) [[unlikely]] return "a vertex buffer slot the pipeline reads has no buffer";
    strides[slot] = slot == 0 ? pd.vertex_stride : pd.slot_strides[slot];
    const uint64_t records = a.streams[slot].size() / strides[slot];
    if (records < reachable) reachable = records;
  }
  uint32_t inputs = 0;
  for (uint32_t location = 0; location < rdna3::abi::kMaxAttributes; ++location)
    if (program.vertex_info.attributes_used >> location & 1) inputs = location + 1;
  const uint32_t record_bytes = 16 * (inputs ? inputs : 1);
  if (a.count > (uint64_t{32} << 20) / record_bytes || !ensure(scratch.allocator, &scratch.vertices, uint64_t{a.count} * record_bytes)) [[unlikely]] return "out of memory";
  const uint32_t index_size = a.index_type == IndexType::Uint16 ? 2 : 4;
  {
    ByteWriter w(scratch.vertices.first(uint64_t{a.count} * record_bytes));
    for (uint32_t n = 0; n < a.count; ++n) {
      uint64_t vertex = 0;
      if (a.indexed) {
        const uint64_t at = uint64_t{a.first + uint64_t{n}} * index_size;
        if (at > a.indices.size() || a.indices.size() - at < index_size) [[unlikely]] return "an index beyond the index buffer";
        uint32_t v = a.indices[at] | (uint32_t{a.indices[at + 1]} << 8);
        if (index_size == 4) v |= (uint32_t{a.indices[at + 2]} << 16) | (uint32_t{a.indices[at + 3]} << 24);
        const int64_t with_base = int64_t{v} + a.base_vertex;
        if (with_base < 0 || static_cast<uint64_t>(with_base) >= reachable) [[unlikely]] return "an index beyond the vertex buffer";
        vertex = static_cast<uint64_t>(with_base);
      } else {
        vertex = uint64_t{a.first} + n;
        if (vertex >= reachable) [[unlikely]] return "a draw beyond the vertex buffer";
      }
      Vec4 values[rdna3::abi::kMaxAttributes] = {};
      for (uint32_t i = 0; i < pd.attribute_count; ++i) {
        const VertexAttribute& at = pd.attributes[i];
        values[at.location] = read_vertex_attribute(a.streams[at.slot], vertex * strides[at.slot] + at.offset, at.format);
      }
      for (uint32_t location = 0; location < record_bytes / 16; ++location) {
        const Vec4& value = values[location];
        w.le32(__builtin_bit_cast(uint32_t, value.x));
        w.le32(__builtin_bit_cast(uint32_t, value.y));
        w.le32(__builtin_bit_cast(uint32_t, value.z));
        w.le32(__builtin_bit_cast(uint32_t, value.w));
      }
    }
    if (!w.ok()) [[unlikely]] return "out of memory";
  }
  r.vertices = ConstByteView(scratch.vertices.data(), uint64_t{a.count} * record_bytes);
  r.vertex_stride = record_bytes;
  r.vertex_count = a.count;

  // The textures: 2D RGBA8, the rows as they are.
  for (uint32_t u = 0; u < pd.texture_count; ++u) {
    if (!(program.pixel_info.samplers_used >> u & 1)) continue;
    const DrawTexture& t = a.textures[u];
    if (t.pixels.empty() || t.width == 0 || t.height == 0 || t.pixels.size() != uint64_t{t.width} * t.height) [[unlikely]] return "a texture that is not bound";
    if (!sampler_supported(t.sampler)) [[unlikely]] return "a sampler the card does not have";
    hardware::Gfx11Texture& gt = r.textures[u];
    gt.pixels = t.pixels;
    gt.rgba = t.rgba;
    gt.address = in_place(t.address, t.width) ? t.address : 0;
    gt.width = t.width;
    gt.height = t.height;
    gt.linear = t.sampler.filter == Filter::Linear;
    gt.wrap_u = wrap_mode(t.sampler.address_u);
    gt.wrap_v = wrap_mode(t.sampler.address_v);
    gt.border = static_cast<uint8_t>(t.sampler.border);   // (BorderColor is numbered as the sampler's border colour type)
  }
  return nullptr;
}

const char* run_draw(hardware::AmdGfx11Rings& rings, DrawScratch& scratch, const Program& program, const DrawInput& input) {
  hardware::Gfx11DrawRequest r;
  if (const char* why = build_request(scratch, program, input, &r)) return why;
  switch (rings.draw(r)) {
    case hardware::AmdGfx11Rings::Error::None: return nullptr;
    case hardware::AmdGfx11Rings::Error::NoMemory: return "the draw does not fit the card's draw block";
    case hardware::AmdGfx11Rings::Error::Timeout: return "the card did not finish the draw";
    default: return "a draw the card cannot take";
  }
}

}  // namespace graphics::gfx11
