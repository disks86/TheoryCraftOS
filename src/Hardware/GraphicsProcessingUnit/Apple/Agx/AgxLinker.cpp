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

#include "AgxLinker.hpp"
#include "AgxDescriptors.hpp"
#include "AgxImage.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::agx {

namespace {

constexpr uint32_t kMaxGeneralHalves = 256;

Status status_of(gpu::ShaderError error) {
  switch (error) {
    case gpu::ShaderError::None: return Status::Ok;
    case gpu::ShaderError::OutOfMemory: return Status::OutOfMemory;
    case gpu::ShaderError::TooLarge: return Status::Range;
    case gpu::ShaderError::Unsupported: return Status::Unsupported;
    default: return Status::Invalid;
  }
}

// Writes `bytes` (2, 4 or 8) little-endian at uniform half `half` of `out`; false outside it.
bool put_uniform(ByteView out, uint32_t half, uint64_t value, uint32_t bytes) {
  const uint64_t at = uint64_t{half} * 2;
  if (at > out.size() || bytes > out.size() - at) [[unlikely]] return false;
  ByteWriter w(out.subview(at, bytes));
  if (bytes == 2) w.le16(static_cast<uint16_t>(value));
  else if (bytes == 4) w.le32(static_cast<uint32_t>(value));
  else w.le64(value);
  return w.ok();
}

uint32_t read_le32(ConstByteView bytes, uint64_t at) {
  if (at > bytes.size() || bytes.size() - at < 4) return 0;   // a constant past the block reads 0
  return ByteReader(bytes.subview(at, 4)).le32();
}

// The constants and layer counts every stage has after its convention block.
Status put_common(const AgxStageLayout& layout, ConstByteView constants, ArrayView<const uint32_t> layer_counts, ByteView out) {
  for (uint32_t row = 0; row < layout.constant_rows; ++row) {
    for (uint32_t c = 0; c < 4; ++c) {
      const uint32_t value = read_le32(constants, 16ull * row + 4ull * c);
      if (!put_uniform(out, layout.constant_base + 8 * row + 2 * c, value, 4)) [[unlikely]] return Status::Invalid;
    }
  }
  uint32_t samplers = layout.array_samplers;
  if (samplers != 0 && layout.layer_count_base == kAgxNoSlot) [[unlikely]] return Status::Invalid;
  while (samplers != 0) {
    const uint32_t i = static_cast<uint32_t>(__builtin_ctz(samplers));
    samplers &= samplers - 1;
    if (i >= layer_counts.size() || layer_counts[i] == 0) [[unlikely]] return Status::Invalid;
    if (!put_uniform(out, layout.layer_count_base + 2 * i, layer_counts[i], 4)) [[unlikely]] return Status::Invalid;
  }
  return Status::Ok;
}

Status start_uniforms(const AgxStageLayout& layout, ByteBuffer& out) {
  out.clear();
  if (layout.uniform_halves > kAgxMaxUniformHalves || layout.uniform_halves < layout.convention_halves) [[unlikely]] return Status::Invalid;
  if (!out.put_zeros(2ull * layout.uniform_halves)) [[unlikely]] return Status::OutOfMemory;
  return Status::Ok;
}

AgxStageLayout stage_of(const gpu::ShaderMetadata& m) {
  AgxStageLayout s;
  s.uniform_halves = m.target[kAgxTargetUniformHalves];
  s.constant_base = m.target[kAgxTargetConstantBase];
  s.constant_rows = m.constant_rows;
  s.layer_count_base = m.target[kAgxTargetLayerCountBase];
  s.array_samplers = m.target[kAgxTargetArraySamplers];
  s.texture_states = m.target[kAgxTargetTextureStates];
  s.sampler_states = m.target[kAgxTargetSamplerStates];
  return s;
}

bool same_formats(const AgxPassFormats& a, const AgxPassFormats& b) {
  bool same = a.samples == b.samples;
  for (uint32_t i = 0; i < kAgxMaxRenderTargets; ++i) same &= a.formats[i] == b.formats[i];
  return same;
}

// The descriptor bytes of a stage: whole records, at least the program's states, at most the hardware's.
bool descriptor_count(ConstByteView bytes, uint32_t record, uint32_t needed, uint32_t limit, uint32_t* count) {
  if (bytes.size() % record != 0) [[unlikely]] return false;
  *count = static_cast<uint32_t>(bytes.size() / record);
  return *count >= needed && *count <= limit;
}

}  // namespace

// ------------------------------------------------------------------------------------------------------------------- linking

gpu::ShaderError agx_link_vertex(const gpu::ShaderBinary& main, AgxVertexPrologKey prolog, ByteBuffer& code, AgxStageLayout* out,
                                 const char** message) {
  *out = AgxStageLayout();
  *message = "";
  code.clear();
  const gpu::ShaderMetadata& m = main.metadata;
  if (m.stage != gpu::ShaderBackendStage::Vertex || main.code.size() == 0) [[unlikely]] {
    *message = "not a vertex program";
    return gpu::ShaderError::BadArgument;
  }
  const uint32_t n = m.target[kAgxTargetAttributeCount];
  if (n > kAgxMaxAttributes || m.target[kAgxTargetUniformHalves] < agx_vertex_prolog_uniform_halves(n)) [[unlikely]] {
    *message = "the program's attributes do not follow the convention";
    return gpu::ShaderError::BadArgument;
  }
  prolog.attribute_count = n;
  for (uint32_t used = m.attributes_used; used != 0; used &= used - 1) {
    const uint32_t a = static_cast<uint32_t>(__builtin_ctz(used));
    if (a >= n || !prolog.attributes[a].enabled) [[unlikely]] {
      *message = "an attribute the program reads has no format";
      return gpu::ShaderError::BadArgument;
    }
  }
  uint32_t prolog_halves = 0;
  const gpu::ShaderError error = agx_vertex_prolog(prolog, code, &prolog_halves, message);
  if (error != gpu::ShaderError::None) [[unlikely]] {
    code.clear();
    return error;
  }
  if (!code.append(main.code.view())) [[unlikely]] {
    code.clear();
    *message = "out of memory";
    return gpu::ShaderError::OutOfMemory;
  }
  AgxStageLayout s = stage_of(m);
  const uint32_t main_halves = m.target[kAgxTargetGeneralHalves];
  s.general_halves = main_halves > prolog_halves ? main_halves : prolog_halves;
  if (s.general_halves > kMaxGeneralHalves) [[unlikely]] {
    code.clear();
    *message = "the linked vertex program needs more than 256 register halves";
    return gpu::ShaderError::TooLarge;
  }
  s.convention_halves = agx_vertex_prolog_uniform_halves(n);
  s.attribute_count = n;
  s.code_bytes = static_cast<uint32_t>(code.size());
  *out = s;
  return gpu::ShaderError::None;
}

gpu::ShaderError agx_link_fragment(ConstByteView main_code, const gpu::ShaderMetadata& main, AgxEpilogKey key, ByteBuffer& code,
                                   AgxFragmentLink* out, const char** message) {
  *out = AgxFragmentLink();
  *message = "";
  code.clear();
  if (main.stage != gpu::ShaderBackendStage::Fragment || main_code.size() == 0 || key.layout == nullptr) [[unlikely]] {
    *message = "not a fragment program and a tilebuffer layout";
    return gpu::ShaderError::BadArgument;
  }
  key.fragment = &main;
  AgxStageLayout s = stage_of(main);
  // A spilled target the program writes may be read back (blending, partial masks): that needs the texel-fetch sampler.
  const uint32_t colours = main.target[kAgxTargetColorRegisters];
  bool spills = false;
  for (uint32_t i = 0; i < kAgxMaxRenderTargets; ++i) {
    spills |= key.targets[i].bound & key.layout->present[i] & key.layout->spilled[i] & (((colours >> i) & 1) != 0);
  }
  key.txf_sampler_state = kAgxNoSlot;
  if (spills) {
    if (s.sampler_states >= kAgxMaxSamplerStates) [[unlikely]] {
      *message = "no sampler state is free for reading spilled targets back";
      return gpu::ShaderError::TooLarge;
    }
    key.txf_sampler_state = s.sampler_states;
  }
  if (!code.append(main_code)) [[unlikely]] {
    *message = "out of memory";
    return gpu::ShaderError::OutOfMemory;
  }
  uint32_t epilog_halves = 0, spilled = 0;
  const gpu::ShaderError error = agx_fragment_epilog(key, code, &epilog_halves, message, &spilled);
  if (error != gpu::ShaderError::None) [[unlikely]] {
    code.clear();
    return error;
  }
  AgxFragmentFacts facts;
  if (agx_fragment_facts(key, &facts) != Status::Ok) [[unlikely]] {
    code.clear();
    *message = "the epilog key has no facts";
    return gpu::ShaderError::BadArgument;
  }
  const uint32_t main_halves = main.target[kAgxTargetGeneralHalves];
  s.general_halves = main_halves > epilog_halves ? main_halves : epilog_halves;
  if (s.general_halves > kMaxGeneralHalves) [[unlikely]] {
    code.clear();
    *message = "the linked fragment program needs more than 256 register halves";
    return gpu::ShaderError::TooLarge;
  }
  s.convention_halves = kAgxFragmentUniformHalves;
  s.code_bytes = static_cast<uint32_t>(code.size());
  out->stage = s;
  out->facts = facts;
  out->spilled = spilled;
  out->txf_sampler_state = key.txf_sampler_state;
  return gpu::ShaderError::None;
}

Status agx_epilog_target(const AgxFormatInfo& format, const AgxTargetBlendState& state, AgxEpilogTarget* out) {
  *out = AgxEpilogTarget();
  if (format.render_format == kAgxNoRenderFormat || state.write_mask > 0xF) [[unlikely]] return Status::Unsupported;
  const AgxChannelGeometry* geometry = agx_channel_geometry(format.channels);
  if (geometry == nullptr || geometry->compressed) [[unlikely]] return Status::Unsupported;
  switch (static_cast<cs::TextureType>(format.type)) {
    case cs::TextureType::kUnorm: out->numbers = AgxTargetNumbers::Unorm; break;
    case cs::TextureType::kSnorm: out->numbers = AgxTargetNumbers::Snorm; break;
    case cs::TextureType::kFloat: out->numbers = AgxTargetNumbers::Float; break;
    case cs::TextureType::kUint: out->numbers = AgxTargetNumbers::Integer; break;
    case cs::TextureType::kSint:
      out->numbers = AgxTargetNumbers::Integer;
      out->integer_signed = true;
      break;
    default: return Status::Unsupported;
  }
  out->bound = true;
  out->render_format = format.render_format;
  out->components = format.api_components;
  out->write_mask = state.write_mask;
  out->blend = state.blend;
  if (out->numbers == AgxTargetNumbers::Integer) {
    // The stored widths in API channel order: the format's swizzle names the stored channel of each API channel.
    for (uint32_t c = 0; c < 4; ++c) {
      const uint8_t stored = format.swizzle[c];
      out->channel_bits[c] = stored < 4 && geometry->border_bits[stored] != 0 ? geometry->border_bits[stored] : 32;
    }
  }
  return Status::Ok;
}

// ------------------------------------------------------------------------------------------------------------------- varyings

Status agx_varying_state(const gpu::ShaderMetadata& vertex, const gpu::ShaderMetadata& fragment, uint32_t provoking_vertex, AgxVaryingState* out) {
  *out = AgxVaryingState();
  Status status = agx_link_varyings(vertex, fragment, provoking_vertex, &out->link);
  if (status != Status::Ok) [[unlikely]] return status;
  status = agx_write_cf_bindings(out->link.slots32, out->link.coefficient_registers,
                                 ArrayView<const AgxCoefficientBinding>(out->link.bindings, out->link.binding_count),
                                 ByteView(out->cf_table, sizeof(out->cf_table)), &out->cf_bytes);
  if (status != Status::Ok) [[unlikely]] return status;
  const uint32_t slots = vertex.target[kAgxTargetVertexOutputs];
  const bool psize = vertex.target[kAgxTargetPointSizeSlot] != kAgxNoSlot;
  const uint32_t user_slots = slots - 4 - (psize ? 1 : 0);   // agx_link_varyings checked slots >= 4 + psize
  out->output_select.varyings = user_slots != 0;
  out->output_select.point_size = psize;
  out->output_select.frag_coord_z = fragment.target[kAgxTargetReadsZ] != 0;
  out->counts_32.smooth = user_slots;
  out->output_size = slots;
  static constexpr cs::VDMVertex kVertex[3] = {cs::VDMVertex::k0, cs::VDMVertex::k1, cs::VDMVertex::k2};
  out->vertex_unknown.flat_shading_control = kVertex[provoking_vertex];   // agx_link_varyings checked it is below 3
  return Status::Ok;
}

// ------------------------------------------------------------------------------------------------------------------- uniforms

Status agx_vertex_uniforms(const AgxStageLayout& layout, const AgxVertexUniformInputs& in, ByteBuffer& out) {
  Status status = start_uniforms(layout, out);
  if (status != Status::Ok) [[unlikely]] return status;
  const uint32_t n = layout.attribute_count;
  if (layout.convention_halves != agx_vertex_prolog_uniform_halves(n) || in.attributes.size() < n) [[unlikely]] {
    out.clear();
    return Status::Invalid;
  }
  if (in.draw_id > 0xFFFF) [[unlikely]] {
    out.clear();
    return Status::Range;
  }
  ByteView u = out.writable_view();
  bool ok = true;
  for (uint32_t a = 0; a < n; ++a) {
    ok &= put_uniform(u, 4 * a, in.attributes[a].base, 8);
    ok &= put_uniform(u, 4 * n + 2 * a, in.attributes[a].clamp, 4);
  }
  ok &= put_uniform(u, 6 * n, in.base_vertex, 4);
  ok &= put_uniform(u, 6 * n + 2, in.base_instance, 4);
  ok &= put_uniform(u, 6 * n + 4, in.draw_id, 2);
  status = ok ? put_common(layout, in.constants, in.layer_counts, u) : Status::Invalid;
  if (status != Status::Ok) [[unlikely]] out.clear();
  return status;
}

Status agx_fragment_uniforms(const AgxStageLayout& layout, const AgxFragmentUniformInputs& in, ByteBuffer& out) {
  Status status = start_uniforms(layout, out);
  if (status != Status::Ok) [[unlikely]] return status;
  if (layout.convention_halves != kAgxFragmentUniformHalves) [[unlikely]] {
    out.clear();
    return Status::Invalid;
  }
  ByteView u = out.writable_view();
  bool ok = true;
  for (uint32_t c = 0; c < 4; ++c) ok &= put_uniform(u, kAgxFragmentBlendUniform + 2 * c, in.blend_constants[c], 4);
  ok &= put_uniform(u, kAgxFragmentRootUniform, in.root_table, 8);
  status = ok ? put_common(layout, in.constants, in.layer_counts, u) : Status::Invalid;
  if (status != Status::Ok) [[unlikely]] out.clear();
  return status;
}

// ------------------------------------------------------------------------------------------------------------------- pipeline

AgxPassFormats agx_pass_formats(const AgxPassSetup& setup) {
  AgxPassFormats f;
  f.samples = setup.samples;
  for (uint32_t i = 0; i < kAgxMaxRenderTargets; ++i) f.formats[i] = setup.targets[i].format;
  return f;
}

Status AgxGraphicsPipeline::create(const AgxGraphicsPipelineDesc& desc, const char** message) {
  *message = "";
  if (created() || desc.vertex == nullptr || desc.fragment == nullptr) [[unlikely]] {
    *message = "no programs, or the pipeline exists";
    return Status::Invalid;
  }
  const gpu::ShaderMetadata& fm = desc.fragment->metadata;
  if (fm.stage != gpu::ShaderBackendStage::Fragment || desc.fragment->code.size() == 0) [[unlikely]] {
    *message = "not a fragment program";
    return Status::Invalid;
  }
  ByteBuffer code(allocator_);
  AgxStageLayout layout;
  Status status = status_of(agx_link_vertex(*desc.vertex, desc.prolog, code, &layout, message));
  if (status != Status::Ok) [[unlikely]] return status;
  AgxVaryingState varyings[3];
  for (uint32_t p = 0; p < 3 && status == Status::Ok; ++p) status = agx_varying_state(desc.vertex->metadata, fm, p, &varyings[p]);
  if (status != Status::Ok) [[unlikely]] {
    *message = "the fragment program reads a varying the vertex program does not write";
    return status;
  }
  fragment_code_.clear();
  if (!fragment_code_.append(desc.fragment->code.view())) [[unlikely]] {
    *message = "out of memory";
    return Status::OutOfMemory;
  }
  status = heap_.upload(code.view(), &vertex_code_);
  if (status != Status::Ok) [[unlikely]] {
    fragment_code_.clear();
    *message = "the code heap is full";
    return status;
  }
  vertex_layout_ = layout;
  vertex_metadata_ = desc.vertex->metadata;
  fragment_metadata_ = fm;
  raster_ = desc.raster;
  for (uint32_t i = 0; i < kAgxMaxRenderTargets; ++i) targets_[i] = desc.targets[i];
  for (uint32_t p = 0; p < 3; ++p) varyings_[p] = varyings[p];
  return Status::Ok;
}

Status AgxGraphicsPipeline::variant(const AgxPassFormats& formats, const AgxFragmentVariant** out, const char** message) {
  *out = nullptr;
  *message = "";
  if (!created()) [[unlikely]] {
    *message = "the pipeline was not created";
    return Status::Invalid;
  }
  for (const UniquePointer<AgxFragmentVariant>& v : variants_) {
    if (same_formats(v->formats, formats)) {
      *out = v.get();
      return Status::Ok;
    }
  }
  if (variants_.count() >= kAgxMaxFragmentVariants) [[unlikely]] {
    *message = "too many pass formats for one pipeline";
    return Status::Range;
  }
  UniquePointer<AgxFragmentVariant> v = UniquePointer<AgxFragmentVariant>::make(allocator_);
  if (!v || !variants_.reserve(variants_.count() + 1)) [[unlikely]] {
    *message = "out of memory";
    return Status::OutOfMemory;
  }
  v->formats = formats;
  Status status = agx_tilebuffer_layout(ArrayView<const AgxFormatInfo* const>(formats.formats, kAgxMaxRenderTargets), formats.samples, &v->layout);
  if (status != Status::Ok) [[unlikely]] {
    *message = "the targets have no tilebuffer layout";
    return status;
  }
  AgxEpilogKey key;
  key.layout = &v->layout;
  for (uint32_t i = 0; i < kAgxMaxRenderTargets; ++i) {
    if (formats.formats[i] == nullptr) continue;
    status = agx_epilog_target(*formats.formats[i], targets_[i], &key.targets[i]);
    if (status != Status::Ok) [[unlikely]] {
      *message = "a target format cannot be rendered to";
      return status;
    }
  }
  ByteBuffer code(allocator_);
  status = status_of(agx_link_fragment(fragment_code_.view(), fragment_metadata_, key, code, &v->link, message));
  if (status != Status::Ok) [[unlikely]] return status;
  status = heap_.upload(code.view(), &v->code);
  if (status != Status::Ok) [[unlikely]] {
    *message = "the code heap is full";
    return status;
  }
  (void)variants_.push_back(util::move(v));   // reserved above
  *out = variants_[variants_.count() - 1].get();
  return Status::Ok;
}

bool AgxGraphicsPipeline::owns(const AgxFragmentVariant* variant) const {
  for (const UniquePointer<AgxFragmentVariant>& v : variants_)
    if (v.get() == variant) return true;
  return false;
}

void AgxGraphicsPipeline::release() {
  for (UniquePointer<AgxFragmentVariant>& v : variants_) (void)heap_.free(v->code);
  variants_.clear();
  (void)heap_.free(vertex_code_);
  fragment_code_.clear();
}

// ------------------------------------------------------------------------------------------------------------------- draws

Status agx_resolve_draw(const AgxGraphicsPipeline& pipeline, const AgxFragmentVariant& variant, const AgxDrawBindings& b, AgxResolvedDraw* out) {
  out->draw = AgxPassDraw();
  if (!pipeline.created() || !pipeline.owns(&variant)) [[unlikely]] return Status::Invalid;
  const AgxStageLayout& vl = pipeline.vertex_layout();
  const AgxFragmentLink& fl = variant.link;
  // Descriptors: the programs' state registers must all be loaded.
  uint32_t vertex_textures = 0, vertex_samplers = 0, fragment_textures = 0, fragment_samplers = 0;
  if (!descriptor_count(b.vertex_textures, kAgxDescriptorBytes, vl.texture_states, kAgxMaxTextureStates, &vertex_textures) ||
      !descriptor_count(b.vertex_samplers, kAgxSamplerBytes, vl.sampler_states, kAgxMaxSamplerStates, &vertex_samplers) ||
      !descriptor_count(b.fragment_textures, kAgxDescriptorBytes, fl.stage.texture_states, kAgxMaxTextureStates, &fragment_textures) ||
      !descriptor_count(b.fragment_samplers, kAgxSamplerBytes, fl.stage.sampler_states, kAgxMaxSamplerStates, &fragment_samplers))
      [[unlikely]] {
    return Status::Invalid;
  }
  // The uniforms of both stages.
  AgxVertexUniformInputs vi;
  vi.attributes = b.attributes;
  vi.base_vertex = b.base_vertex;
  vi.base_instance = b.base_instance;
  vi.draw_id = b.draw_id;
  vi.constants = b.vertex_constants;
  vi.layer_counts = b.vertex_layer_counts;
  Status status = agx_vertex_uniforms(vl, vi, out->vertex_uniforms);
  if (status == Status::Ok) status = agx_fragment_uniforms(fl.stage, b.fragment, out->fragment_uniforms);
  if (status != Status::Ok) [[unlikely]] return status;
  // The fragment samplers, with the read-back sampler where the variant wants it.
  out->fragment_samplers.clear();
  uint32_t samplers = fragment_samplers;
  if (fl.txf_sampler_state != kAgxNoSlot && fl.txf_sampler_state + 1 > samplers) samplers = fl.txf_sampler_state + 1;
  if (samplers > kAgxMaxSamplerStates) [[unlikely]] return Status::Invalid;
  if (!out->fragment_samplers.append(b.fragment_samplers) ||
      !out->fragment_samplers.put_zeros(uint64_t{samplers - fragment_samplers} * kAgxSamplerBytes)) [[unlikely]] {
    return Status::OutOfMemory;
  }
  if (fl.txf_sampler_state != kAgxNoSlot) {
    status = agx_txf_sampler(out->fragment_samplers.writable_view().subview(uint64_t{fl.txf_sampler_state} * kAgxSamplerBytes, kAgxSamplerBytes));
    if (status != Status::Ok) [[unlikely]] return status;
  }
  // The varyings of the draw's provoking vertex, and the fixed-function words.
  const AgxRasterPipeline& raster = pipeline.raster();
  const AgxVaryingState* varyings = pipeline.varyings(agx_provoking_vertex(raster.provoking_last, b.raster.triangle_fan));
  AgxPassDraw& d = out->draw;
  status = agx_pipeline_ppp(raster, fl.facts, b.raster, &d.ppp);
  if (status != Status::Ok) [[unlikely]] return status;
  d.ppp.has_output_select = true;
  d.ppp.output_select = varyings->output_select;
  d.ppp.has_varying_counts_32 = d.ppp.has_varying_counts_16 = true;
  d.ppp.varying_counts_32 = varyings->counts_32;
  d.ppp.varying_counts_16 = varyings->counts_16;
  d.ppp.has_output_size = true;
  d.ppp.output_size = varyings->output_size;
  d.vertex_code = pipeline.vertex_code().usc_offset;
  d.vertex_general_halves = vl.general_halves;
  d.vertex_uniforms = out->vertex_uniforms.view();
  d.vertex_textures = b.vertex_textures;
  d.vertex_samplers = b.vertex_samplers;
  d.vertex_outputs = varyings->output_size;
  d.vertex_unknown = varyings->vertex_unknown;
  d.vertex_scratch_dwords = b.vertex_scratch_dwords;
  d.fragment_code = variant.code.usc_offset;
  d.fragment_general_halves = fl.stage.general_halves;
  d.fragment_uniforms = out->fragment_uniforms.view();
  d.textures = b.fragment_textures;
  d.samplers = out->fragment_samplers.view();
  d.cf_bindings = varyings->table();
  d.cf_binding_count = varyings->link.binding_count;
  d.writes_sample_mask = fl.facts.writes_sample_mask;
  d.fragment_layout = &variant.layout;
  d.fragment_scratch_dwords = b.fragment_scratch_dwords;
  d.raster = raster;
  d.viewport = b.viewport;
  d.has_scissor = b.has_scissor;
  d.scissor = b.scissor;
  d.draw = b.draw;
  return Status::Ok;
}

}  // namespace hardware::agx
