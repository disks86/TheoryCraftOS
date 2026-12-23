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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardPass.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardJobs.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardTexture.hpp"

namespace hardware::mali_midgard::pass {

namespace {

constexpr uint64_t kVaLimit = uint64_t{1} << 48;
constexpr uint32_t kRecordBytes = attributes::kRecordWords * 4;   // 8
constexpr uint32_t kBufferBytes = attributes::kBufferWords * 4;   // 16
constexpr uint32_t kVertexRecords = kInstanceIdRecord + 1;        // 18
constexpr uint32_t kFragmentFixedRecords = kFirstLinkedRecord;    // 0, 1, 2

// The format words of the fixed records (Formats companion): fp32 vec4 for the position, the linked varyings and the fragment
// coordinate; fp16 for the point size; 32-bit unsigned for the vertex and instance IDs; 32-bit signed for the front-facing flag.
struct FixedFormats {
  uint32_t vec4 = 0, half = 0, uint = 0, sint = 0;
  bool ok = false;
};
FixedFormats fixed_formats() {
  FixedFormats f;
  const formats::FormatInfo* vec4 = formats::find_format("R32G32B32A32_FLOAT", 18);
  const formats::FormatInfo* half = formats::find_format("R16_FLOAT", 9);
  const formats::FormatInfo* uint = formats::find_format("R32_UINT", 8);
  const formats::FormatInfo* sint = formats::find_format("R32_SINT", 8);
  if (vec4 == nullptr || half == nullptr || uint == nullptr || sint == nullptr) [[unlikely]] return f;
  f.vec4 = formats::format_word(*vec4);
  f.half = formats::format_word(*half);
  f.uint = formats::format_word(*uint);
  f.sint = formats::format_word(*sint);
  f.ok = true;
  return f;
}

bool valid_viewport(const Viewport& v) {
  return v.scissor_min_x <= v.scissor_max_x && v.scissor_min_y <= v.scissor_max_y;
}

bool encode_viewport(Words w, const Viewport& v) {
  namespace V = desc::Viewport;
  bool ok = pack(w, V::kMinimumX, v.min_x);
  ok &= pack(w, V::kMinimumY, v.min_y);
  ok &= pack(w, V::kMaximumX, v.max_x);
  ok &= pack(w, V::kMaximumY, v.max_y);
  ok &= pack(w, V::kMinimumZ, v.min_z);
  ok &= pack(w, V::kMaximumZ, v.max_z);
  ok &= pack(w, V::kScissorMinimumX, v.scissor_min_x);
  ok &= pack(w, V::kScissorMinimumY, v.scissor_min_y);
  ok &= pack(w, V::kScissorMaximumX, v.scissor_max_x);
  ok &= pack(w, V::kScissorMaximumY, v.scissor_max_y);
  return ok;
}

}  // namespace

const char* status_name(Status status) {
  switch (status) {
    case Status::kOk: return "ok";
    case Status::kBadArgument: return "bad argument";
    case Status::kArenaFull: return "arena full";
    case Status::kRefused: return "refused by an encoder";
  }
  return "unknown";
}

bool Arena::take(uint64_t bytes, uint32_t alignment, Words* out, uint64_t* va) {
  if (alignment < 4 || alignment > 4096 || (alignment & (alignment - 1)) != 0 || bytes == 0) [[unlikely]] return false;
  if (va_ == 0 || (va_ & 3) != 0 || va_ >= kVaLimit) [[unlikely]] return false;
  const uint64_t here = va_ + uint64_t{used_} * 4;
  const uint64_t start = (here + alignment - 1) & ~uint64_t{alignment - 1};
  const uint64_t start_word = (start - va_) / 4;
  const uint64_t count = (bytes + 3) / 4;
  if (start_word > words_.size() || count > words_.size() - start_word) [[unlikely]] return false;
  Words view = words_.subview(start_word, count);
  for (uint32_t& word : view) word = 0;
  used_ = static_cast<uint32_t>(start_word + count);
  *out = view;
  *va = start;
  return true;
}

Status PassBuilder::stage_resources(Arena& arena, const StageResources& stage, draw::DrawDescriptor* d) {
  const rsd::ShaderState& s = stage.shader;
  // Push uniforms: uniform_count rows of four words.
  const uint64_t push_words = uint64_t{s.uniform_count} * 4;
  if (stage.push.size() != push_words) [[unlikely]] return Status::kBadArgument;
  if (push_words != 0) {
    Words w;
    uint64_t va = 0;
    if (!arena.take(push_words * 4, 16, &w, &va)) [[unlikely]] return Status::kArenaFull;
    if (!w.copy_from(stage.push)) [[unlikely]] return Status::kBadArgument;
    d->push_uniforms = va;
  }
  // The constant uniform buffer (record 0).
  if (s.uniform_buffers > 1) [[unlikely]] return Status::kBadArgument;
  if (s.uniform_buffers == 1) {
    const bool rows_ok = stage.constant_rows != 0 && stage.constant_rows <= 4096;
    if (!rows_ok || stage.constant_buffer == 0 || (stage.constant_buffer & 15) != 0) [[unlikely]] return Status::kBadArgument;
    Words w;
    uint64_t va = 0;
    if (!arena.take(desc::UniformBuffer::kBytes, desc::UniformBuffer::kAlignment, &w, &va)) [[unlikely]] return Status::kArenaFull;
    bool ok = pack(w, desc::UniformBuffer::kEntries, stage.constant_rows - 1);
    ok &= pack(w, desc::UniformBuffer::kPointer, stage.constant_buffer >> 4);
    if (!ok) [[unlikely]] return Status::kRefused;
    d->uniform_buffers = va;
  }
  // Textures: an array of 64-bit descriptor pointers; samplers: 32-byte descriptors.
  if (s.textures > kMaxTextureUnits || s.samplers > kMaxTextureUnits) [[unlikely]] return Status::kBadArgument;
  if (stage.textures.size() != s.textures || stage.samplers.size() != uint64_t{s.samplers} * texture::kSamplerWords) [[unlikely]]
    return Status::kBadArgument;
  if (s.textures != 0) {
    Words w;
    uint64_t va = 0;
    if (!arena.take(uint64_t{s.textures} * 8, 64, &w, &va)) [[unlikely]] return Status::kArenaFull;
    for (uint32_t i = 0; i < s.textures; ++i) {
      const uint64_t t = stage.textures[i];
      if (t == 0 || (t & 63) != 0 || t >= kVaLimit) [[unlikely]] return Status::kBadArgument;
      w[2 * i] = static_cast<uint32_t>(t);
      w[2 * i + 1] = static_cast<uint32_t>(t >> 32);
    }
    d->textures = va;
  }
  if (s.samplers != 0) {
    Words w;
    uint64_t va = 0;
    if (!arena.take(uint64_t{s.samplers} * desc::Sampler::kBytes, desc::Sampler::kAlignment, &w, &va)) [[unlikely]] return Status::kArenaFull;
    if (!w.copy_from(stage.samplers)) [[unlikely]] return Status::kBadArgument;
    d->samplers = va;
  }
  return Status::kOk;
}

Status PassBuilder::add_draw(Arena& arena, const DrawCall& c, uint64_t fbd) {
  const uint8_t arch = architecture_;
  // Arguments.
  if (c.vertex.shader.stage != rsd::Stage::kVertex) [[unlikely]] return Status::kBadArgument;
  if (c.has_fragment && c.fragment.shader.stage != rsd::Stage::kFragment) [[unlikely]] return Status::kBadArgument;
  if (c.attribute_count > kMaxVertexAttributes || c.buffer_count > kMaxVertexBuffers || c.linked_varyings > kMaxLinkedVaryings) [[unlikely]]
    return Status::kBadArgument;
  if (c.vertex_count == 0 || c.instance_count == 0 || !valid_viewport(c.viewport)) [[unlikely]] return Status::kBadArgument;
  if (c.vertex.shader.attributes > kVertexRecords) [[unlikely]] return Status::kBadArgument;
  const bool indexed = c.index_type != desc::enums::IndexType::kNone;
  if (indexed && (c.indices == 0 || c.index_count == 0)) [[unlikely]] return Status::kBadArgument;
  const FixedFormats formats = fixed_formats();
  if (!formats.ok) [[unlikely]] return Status::kRefused;

  // Invocations: (1, vertex count, instances) when instanced over the padded count (11.2, 11.3).
  const bool instanced = c.instance_count > 1;
  const uint32_t padded = instanced ? draw::padded_vertex_count(c.vertex_count) : 0;
  const Optional<draw::Invocation> invocation = draw::vertex_invocation(instanced ? padded : c.vertex_count, c.instance_count);
  if (!invocation.has_value()) [[unlikely]] return Status::kRefused;
  const uint64_t invocations = instanced ? uint64_t{padded} * c.instance_count : c.vertex_count;
  if (invocations > 0xFFFF'FFFFull / kVaryingStride) [[unlikely]] return Status::kBadArgument;
  const uint32_t vertices = static_cast<uint32_t>(invocations);

  draw::DrawDescriptor vd;   // vertex job
  draw::DrawDescriptor td;   // tiler job
  vd.thread_storage = fbd;
  td.thread_storage = fbd;
  vd.offset_start = static_cast<int32_t>(c.vertex_start);
  td.offset_start = static_cast<int32_t>(c.vertex_start);
  if (instanced) {
    vd.instance_size = padded;
    td.instance_size = padded;
  }
  td.front_face_ccw = c.front_ccw;
  td.cull_front_face = c.cull_front;
  td.cull_back_face = c.cull_back;
  td.flat_shading_vertex = c.flat_last ? 1 : 0;

  // Renderer state: the vertex shader's RSD; the fragment RSD and its Blend array (v5).
  {
    Words w;
    uint64_t va = 0;
    if (!arena.take(desc::v4::RendererState::kBytes, desc::v4::RendererState::kAlignment, &w, &va)) [[unlikely]] return Status::kArenaFull;
    if (!rsd::encode_shader(w, arch, c.vertex.shader)) [[unlikely]] return Status::kRefused;
    vd.state = va;
    const uint32_t words = rsd::descriptor_words(arch, c.fragment_state.target_count);
    if (!arena.take(uint64_t{words} * 4, desc::v4::RendererState::kAlignment, &w, &va)) [[unlikely]] return Status::kArenaFull;
    if (!rsd::encode_fragment(w, arch, c.has_fragment ? &c.fragment.shader : nullptr, c.fragment_state)) [[unlikely]] return Status::kRefused;
    td.state = va;
  }

  // Vertex inputs: the input buffers, then the vertex-ID and instance-ID records; attribute records 0 .. shader.attributes - 1.
  {
    Words buffers;
    uint64_t buffers_va = 0;
    // Each input buffer may need two records (NPOT divisor), at an even index; the IDs two more.
    const uint32_t capacity = 2 * c.buffer_count + 2;
    if (!arena.take(uint64_t{capacity} * kBufferBytes, desc::AttributeBuffer::kAlignment, &buffers, &buffers_va)) [[unlikely]]
      return Status::kArenaFull;
    uint32_t index_of[kMaxVertexBuffers] = {};
    uint32_t adjust_of[kMaxVertexBuffers] = {};
    uint32_t next = 0;
    for (uint32_t b = 0; b < c.buffer_count; ++b) {
      const attributes::Buffer& buffer = c.buffers[b];
      const bool npot = instanced && buffer.rate == attributes::Rate::kPerInstance;
      next += npot ? (next & 1) : 0;   // a record with a continuation sits at an even index
      attributes::BufferEncoding enc;
      if (!attributes::encode_buffer(buffers.subview(uint64_t{next} * attributes::kBufferWords), next, buffer, instanced, padded, &enc))
        [[unlikely]]
        return Status::kRefused;
      index_of[b] = next;
      adjust_of[b] = enc.offset_adjust;
      next += enc.records;
    }
    const uint32_t vertex_id_buffer = next;
    const uint32_t instance_id_buffer = next + 1;
    if (!attributes::encode_vertex_id(buffers.subview(uint64_t{vertex_id_buffer} * attributes::kBufferWords, attributes::kBufferWords), instanced,
                                      padded) ||
        !attributes::encode_instance_id(buffers.subview(uint64_t{instance_id_buffer} * attributes::kBufferWords, attributes::kBufferWords),
                                        instanced, padded)) [[unlikely]]
      return Status::kRefused;
    vd.attribute_buffers = buffers_va;

    const uint32_t records = c.vertex.shader.attributes;
    if (records != 0) {
      Words w;
      uint64_t va = 0;
      if (!arena.take(uint64_t{records} * kRecordBytes, desc::Attribute::kAlignment, &w, &va)) [[unlikely]] return Status::kArenaFull;
      for (uint32_t k = 0; k < records; ++k) {
        attributes::Record r;
        if (k < c.attribute_count) {
          r = c.attributes[k];
          if (r.buffer_index >= c.buffer_count) [[unlikely]] return Status::kBadArgument;
          const int64_t offset = int64_t{r.offset} + adjust_of[r.buffer_index];
          if (offset > 0x7FFF'FFFF) [[unlikely]] return Status::kBadArgument;
          r.offset = static_cast<int32_t>(offset);
          r.buffer_index = index_of[r.buffer_index];
        } else if (k == kVertexIdRecord) {
          r.buffer_index = vertex_id_buffer;
          r.format = formats.uint;
        } else if (k == kInstanceIdRecord) {
          r.buffer_index = instance_id_buffer;
          r.format = formats.uint;
        } else {
          continue;   // not read by the shader (it declares no such input): left zero
        }
        if (!attributes::encode_record(w.subview(uint64_t{k} * attributes::kRecordWords, attributes::kRecordWords), r)) [[unlikely]]
          return Status::kRefused;
      }
      vd.attributes = va;
    }
  }

  // Varyings: the position, point-size and linked buffers in GPU memory; the vertex job's and the tiler job's record arrays.
  {
    const uint32_t buffer_count = kFirstLinkedRecord + c.linked_varyings;
    Words vertex_buffers, fragment_buffers, vertex_records, fragment_records;
    uint64_t vb_va = 0, fb_va = 0, vr_va = 0, fr_va = 0;
    if (!arena.take(uint64_t{buffer_count} * kBufferBytes, desc::AttributeBuffer::kAlignment, &vertex_buffers, &vb_va) ||
        !arena.take(uint64_t{buffer_count} * kBufferBytes, desc::AttributeBuffer::kAlignment, &fragment_buffers, &fb_va) ||
        !arena.take(uint64_t{buffer_count} * kRecordBytes, desc::Attribute::kAlignment, &vertex_records, &vr_va) ||
        !arena.take(uint64_t{buffer_count} * kRecordBytes, desc::Attribute::kAlignment, &fragment_records, &fr_va)) [[unlikely]]
      return Status::kArenaFull;
    auto buffer_at = [](Words w, uint32_t i) { return w.subview(uint64_t{i} * attributes::kBufferWords, attributes::kBufferWords); };
    auto record_at = [](Words w, uint32_t i) { return w.subview(uint64_t{i} * attributes::kRecordWords, attributes::kRecordWords); };
    bool ok = true;

    // Position (fp32 vec4) and point size (fp16).
    const Optional<uint32_t> position_bytes = attributes::varying_buffer_bytes(vertices, attributes::kPositionStride);
    if (!position_bytes.has_value()) [[unlikely]] return Status::kBadArgument;
    Words memory;
    uint64_t position = 0;
    if (!arena.take(position_bytes.value(), attributes::kBufferPointerAlignment, &memory, &position)) [[unlikely]] return Status::kArenaFull;
    ok &= attributes::encode_varying_buffer(buffer_at(vertex_buffers, kPositionRecord), position, attributes::kPositionStride,
                                            position_bytes.value());
    ok &= attributes::encode_record(record_at(vertex_records, kPositionRecord), {kPositionRecord, formats.vec4, 0});
    td.position = position;
    uint64_t point_sizes = 0;
    if (c.point_size) {
      const Optional<uint32_t> bytes = attributes::varying_buffer_bytes(vertices, attributes::kPointSizeStride);
      if (!bytes.has_value()) [[unlikely]] return Status::kBadArgument;
      if (!arena.take(bytes.value(), attributes::kBufferPointerAlignment, &memory, &point_sizes)) [[unlikely]] return Status::kArenaFull;
      ok &= attributes::encode_varying_buffer(buffer_at(vertex_buffers, kPointSizeRecord), point_sizes, attributes::kPointSizeStride,
                                              bytes.value());
      ok &= attributes::encode_record(record_at(vertex_records, kPointSizeRecord), {kPointSizeRecord, formats.half, 0});
    }
    // The fragment shader's special inputs.
    ok &= attributes::encode_special_input(buffer_at(fragment_buffers, kPositionRecord), attributes::SpecialInput::kFragCoord);
    ok &= attributes::encode_special_input(buffer_at(fragment_buffers, kPointSizeRecord), attributes::SpecialInput::kPointCoord, c.point_origin_lower_left);
    ok &= attributes::encode_special_input(buffer_at(fragment_buffers, kFrontFacingRecord), attributes::SpecialInput::kFrontFacing);
    ok &= attributes::encode_record(record_at(fragment_records, kPositionRecord), {kPositionRecord, formats.vec4, 0});
    ok &= attributes::encode_record(record_at(fragment_records, kPointSizeRecord), {kPointSizeRecord, formats.vec4, 0});
    ok &= attributes::encode_record(record_at(fragment_records, kFrontFacingRecord), {kFrontFacingRecord, formats.sint, 0});
    static_assert(kFragmentFixedRecords == 3);
    // Linked varyings: one fp32 vec4 buffer each, shared by both record arrays.
    const Optional<uint32_t> linked_bytes = attributes::varying_buffer_bytes(vertices, kVaryingStride);
    if (!linked_bytes.has_value()) [[unlikely]] return Status::kBadArgument;
    for (uint32_t i = 0; i < c.linked_varyings; ++i) {
      const uint32_t r = kFirstLinkedRecord + i;
      uint64_t va = 0;
      if (!arena.take(linked_bytes.value(), attributes::kBufferPointerAlignment, &memory, &va)) [[unlikely]] return Status::kArenaFull;
      ok &= attributes::encode_varying_buffer(buffer_at(vertex_buffers, r), va, kVaryingStride, linked_bytes.value());
      ok &= attributes::encode_varying_buffer(buffer_at(fragment_buffers, r), va, kVaryingStride, linked_bytes.value());
      ok &= attributes::encode_record(record_at(vertex_records, r), {r, formats.vec4, 0});
      ok &= attributes::encode_record(record_at(fragment_records, r), {r, formats.vec4, 0});
    }
    if (!ok) [[unlikely]] return Status::kRefused;
    vd.varying_buffers = vb_va;
    vd.varyings = vr_va;
    td.varying_buffers = fb_va;
    td.varyings = fr_va;

    // Viewport (tiler only).
    Words w;
    uint64_t va = 0;
    if (!arena.take(desc::Viewport::kBytes, desc::Viewport::kAlignment, &w, &va)) [[unlikely]] return Status::kArenaFull;
    if (!encode_viewport(w, c.viewport)) [[unlikely]] return Status::kRefused;
    td.viewport = va;

    // Each shader's uniforms, textures and samplers.
    Status s = stage_resources(arena, c.vertex, &vd);
    if (s != Status::kOk) [[unlikely]] return s;
    if (c.has_fragment) {
      s = stage_resources(arena, c.fragment, &td);
      if (s != Status::kOk) [[unlikely]] return s;
    }

    // The jobs.
    chain::Job vertex_job, tiler_job;
    if (!chain_.add_draw(draw::compute_job_words(arch), draw::kTilerJobWords, &vertex_job, &tiler_job)) [[unlikely]] return Status::kArenaFull;
    draw::PrimitiveState primitive;
    primitive.draw_mode = c.draw_mode;
    primitive.index_type = c.index_type;
    primitive.index_count = indexed ? c.index_count : c.vertex_count;
    primitive.indices = indexed ? c.indices : 0;
    // The tiler reads the vertex job's outputs by index - vertex_start (11.4: index bias minus the first vertex).
    const int64_t bias = indexed ? int64_t{c.index_bias} - c.vertex_start : 0;
    if (bias < -0x8000'0000ll || bias > 0x7FFF'FFFFll) [[unlikely]] return Status::kBadArgument;
    primitive.base_vertex_offset = static_cast<int32_t>(bias);
    primitive.point_size_array_format = c.point_size ? desc::enums::PointSizeArrayFormat::kFp16 : desc::enums::PointSizeArrayFormat::kNone;
    draw::PrimitiveSize size;
    size.fixed_size_bits = c.point_size_bits;
    size.size_array = point_sizes;
    if (!draw::encode_shader_job_payload(vertex_job.words, arch, invocation.value(), draw::kVertexJobTaskSplit, vd) ||
        !draw::encode_tiler_job_payload(tiler_job.words, arch, invocation.value(), primitive, td, size)) [[unlikely]]
      return Status::kRefused;
  }
  return Status::kOk;
}

Status PassBuilder::build(Arena& arena, framebuffer::Pass pass, ArrayView<const DrawCall> draws, uint64_t heap_start, uint64_t heap_end,
                          Built* out) {
  const uint8_t arch = architecture_;
  if ((arch != 4 && arch != 5) || draws.size() > kMaxDraws) [[unlikely]] return Status::kBadArgument;
  if (pass.width == 0 || pass.height == 0 || pass.width > tiler::kMaxDimension || pass.height > tiler::kMaxDimension) [[unlikely]]
    return Status::kBadArgument;
  const bool has_draws = draws.size() != 0;
  if (has_draws && (heap_start == 0 || heap_end <= heap_start || heap_end > kVaLimit)) [[unlikely]] return Status::kBadArgument;

  // The tiler plan: the vertex count of the pass for the hierarchy heuristic (10.6).
  uint64_t vertices = 0;
  for (const DrawCall& d : draws) {
    const uint64_t per_instance = d.index_type != desc::enums::IndexType::kNone ? d.index_count : d.vertex_count;
    vertices += per_instance * d.instance_count;
  }
  const Optional<tiler::Plan> plan = tiler::plan(hierarchical_, pass.width, pass.height, has_draws, vertices);
  if (!plan.has_value()) [[unlikely]] return Status::kRefused;
  Words list;
  uint64_t list_va = 0;
  if (!arena.take(plan.value().allocation_bytes, 64, &list, &list_va)) [[unlikely]] return Status::kArenaFull;
  if (!has_draws && !hierarchical_) {
    // The CPU-initialised empty list of flat parts (tiler::initialize_empty_list): 0xA0000000 at byte 512; the rest is zero (Arena::take).
    if (list.size() <= tiler::kDisabledListBytes / 4) [[unlikely]] return Status::kRefused;
    list[tiler::kDisabledListBytes / 4] = tiler::kFlatEmptyListWord;
  }
  pass.tiler = plan.value();
  pass.polygon_list = list_va;
  pass.heap_start = has_draws ? heap_start : list_va;
  pass.heap_end = has_draws ? heap_end : list_va;

  // The framebuffer descriptor.
  Words fbd;
  uint64_t fbd_va = 0;
  const uint64_t fbd_bytes = arch == 4 ? uint64_t{framebuffer::kSfbdWords} * 4 : framebuffer::mfbd_bytes(pass.color_count, true);
  if (pass.color_count == 0 || pass.color_count > framebuffer::kMaxRenderTargets) [[unlikely]] return Status::kBadArgument;
  if (!arena.take(fbd_bytes, 64, &fbd, &fbd_va)) [[unlikely]] return Status::kArenaFull;
  framebuffer::Encoded encoded;
  const bool fb_ok = arch == 4 ? framebuffer::encode_sfbd(fbd, fbd_va, pass, &encoded)
                               : framebuffer::encode_mfbd(fbd, fbd_va, pass, colour_budget_, depth_budget_, &encoded);
  if (!fb_ok) [[unlikely]] return Status::kRefused;

  // The vertex/tiler chain.
  Built built;
  if (has_draws) {
    const uint64_t job_words = uint64_t{draws.size()} * (draw::compute_job_words(arch) + draw::kTilerJobWords + 2 * chain::kBlockWords) +
                               2 * chain::kBlockWords;
    Words jobs;
    uint64_t jobs_va = 0;
    if (!arena.take(job_words * 4, jobs::kJobAlignment, &jobs, &jobs_va)) [[unlikely]] return Status::kArenaFull;
    chain_.reset(jobs, jobs_va);
    for (const DrawCall& d : draws) {
      const Status s = add_draw(arena, d, encoded.pointer);
      if (s != Status::kOk) [[unlikely]] return s;
    }
    if (!chain_.finish(list_va, &built.vertex_tiler_head)) [[unlikely]] return Status::kRefused;
  }

  // The fragment chain over the whole frame.
  const uint32_t fragment_words = arch == 4 ? jobs::kFragmentJobWordsV4 : jobs::kFragmentJobWordsV5;
  Words fragment;
  uint64_t fragment_va = 0;
  if (!arena.take(uint64_t{fragment_words} * 4, jobs::kJobAlignment, &fragment, &fragment_va)) [[unlikely]] return Status::kArenaFull;
  jobs::FragmentJob job;
  job.max_x = static_cast<uint16_t>((pass.width - 1) >> 4);
  job.max_y = static_cast<uint16_t>((pass.height - 1) >> 4);
  job.framebuffer = encoded.pointer;
  if (!chain::encode_fragment_chain(fragment, arch, job)) [[unlikely]] return Status::kRefused;

  built.fragment_head = fragment_va;
  built.fragment_job = fragment;
  built.framebuffer = encoded.pointer;
  built.polygon_list = list_va;
  built.tiler = plan.value();
  built.draws = static_cast<uint32_t>(draws.size());
  built.tile_pixels = encoded.tile_pixels;
  *out = built;
  return Status::kOk;
}

}  // namespace hardware::mali_midgard::pass
