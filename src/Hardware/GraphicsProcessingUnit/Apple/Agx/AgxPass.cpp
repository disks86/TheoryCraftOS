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

#include "AgxPass.hpp"
#include "AgxDescriptors.hpp"
#include "AgxHelper.hpp"
#include "AgxScratch.hpp"
#include "AgxSpilledTarget.hpp"
#include "AgxSubmit.hpp"
#include "AgxTiling.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::agx {

namespace {

constexpr uint64_t kCodeAlignment = 128;        // programs start on a cache line
constexpr uint64_t kUscBlockAlignment = 64;     // USC word blocks: address >> 6 (10.5, 11.1)
constexpr uint32_t kUscBlockBytes = 256;        // the largest block written here: 8 uniform records, texture, sampler, the rest
constexpr uint32_t kUniformRecordHalves = 64;   // one Uniform record loads at most 64 halves (11.2)

// The sampler-state count code for `count` samplers (11.2): compact groups of four.
bool sampler_states(uint32_t count, cs::SamplerStates* out) {
  constexpr cs::SamplerStates kCodes[] = {cs::SamplerStates::k0, cs::SamplerStates::k4Compact, cs::SamplerStates::k8Compact,
                                          cs::SamplerStates::k12Compact, cs::SamplerStates::k16Compact};
  const uint32_t groups = (count + 3) / 4;
  if (groups >= sizeof(kCodes) / sizeof(kCodes[0])) [[unlikely]] return false;
  *out = kCodes[groups];
  return true;
}

bool same_scissor(const cs::Scissor& a, const cs::Scissor& b) {
  return a.min_x == b.min_x && a.max_x == b.max_x && a.min_y == b.min_y && a.max_y == b.max_y && a.min_z == b.min_z && a.max_z == b.max_z;
}
bool same_layout(const AgxTilebufferLayout& a, const AgxTilebufferLayout& b) {
  bool same = a.sample_size == b.sample_size && a.samples == b.samples;
  for (uint32_t i = 0; i < kAgxMaxRenderTargets; ++i) {
    same &= a.present[i] == b.present[i] && a.spilled[i] == b.spilled[i] && a.offset[i] == b.offset[i] && a.bytes[i] == b.bytes[i];
  }
  return same;
}
bool same_bias(const cs::DepthBias& a, const cs::DepthBias& b) {
  return a.depth_bias == b.depth_bias && a.slope_scale == b.slope_scale && a.clamp == b.clamp;
}

// The uniform records of `halves` halves from `address` into registers from u0, at most 64 halves each.
Status uniform_records(AgxUscBuilder& b, uint32_t halves, uint64_t address) {
  for (uint32_t start = 0; start < halves; start += kUniformRecordHalves) {
    const uint32_t n = halves - start < kUniformRecordHalves ? halves - start : kUniformRecordHalves;
    const Status s = b.uniform(start, n, address + 2ull * start);
    if (s != Status::Ok) [[unlikely]] return s;
  }
  return Status::Ok;
}

}  // namespace

// ------------------------------------------------------------------------------------------------------------------- arena

Status AgxArena::allocate(uint64_t bytes, uint64_t alignment, ByteView* cpu, uint64_t* gpu) {
  *cpu = ByteView();
  *gpu = 0;
  if (bytes == 0 || alignment == 0 || (alignment & (alignment - 1)) != 0 || alignment > uapi::kPageBytes) [[unlikely]] return Status::Invalid;
  if (bytes > (1ull << 32)) [[unlikely]] return Status::OutOfMemory;
  for (UniquePointer<Chunk>& chunk : chunks_) {
    const uint64_t at = (chunk->used + alignment - 1) & ~(alignment - 1);
    if (at > chunk->cpu.size() || bytes > chunk->cpu.size() - at) continue;
    ByteView view = chunk->cpu.writable_view().subview(at, bytes);
    view.fill(0);
    chunk->used = at + bytes;
    *cpu = view;
    *gpu = chunk->buffer.gpu + at;
    return Status::Ok;
  }
  if (chunks_.count() >= kAgxArenaChunks) [[unlikely]] return Status::OutOfMemory;
  const uint64_t size = bytes > chunk_bytes_ ? (bytes + uapi::kPageBytes - 1) & ~(uapi::kPageBytes - 1) : chunk_bytes_;
  // Room in the list first, so that a buffer the client gave is never dropped.
  UniquePointer<Chunk> chunk = UniquePointer<Chunk>::make(allocator_, allocator_);
  if (!chunk || !chunk->cpu.put_zeros(size) || !chunks_.reserve(chunks_.count() + 1)) [[unlikely]] return Status::OutOfMemory;
  Status status = client_.allocate(size, heap_, false, &chunk->buffer);
  if (status != Status::Ok) [[unlikely]] return status;
  (void)chunks_.push_back(util::move(chunk));   // reserved above
  Chunk& c = *chunks_[chunks_.count() - 1];
  c.used = bytes;
  *cpu = c.cpu.writable_view().first(bytes);
  *gpu = c.buffer.gpu;
  return Status::Ok;
}

Status AgxArena::upload(ConstByteView bytes, uint64_t alignment, uint64_t* gpu) {
  ByteView cpu;
  const Status status = allocate(bytes.size(), alignment, &cpu, gpu);
  if (status != Status::Ok) [[unlikely]] return status;
  (void)cpu.copy_from(bytes);
  return Status::Ok;
}

Status AgxArena::flush() {
  for (const UniquePointer<Chunk>& chunk : chunks_) {
    if (chunk->used == 0) continue;
    const Status status = chunk->buffer.write(0, chunk->cpu.view().first(chunk->used));
    if (status != Status::Ok) [[unlikely]] return status;
  }
  return Status::Ok;
}

void AgxArena::reset() {
  for (UniquePointer<Chunk>& chunk : chunks_) chunk->used = 0;
}

void AgxArena::release() {
  for (UniquePointer<Chunk>& chunk : chunks_) client_.release(chunk->buffer);
  chunks_.clear();
}

uint64_t AgxArena::used() const {
  uint64_t total = 0;
  for (const UniquePointer<Chunk>& chunk : chunks_) total += chunk->used;
  return total;
}

bool AgxArena::view(uint64_t gpu, uint64_t bytes, ConstByteView* out) const {
  for (const UniquePointer<Chunk>& chunk : chunks_) {
    if (gpu < chunk->buffer.gpu || gpu - chunk->buffer.gpu > chunk->used || bytes > chunk->used - (gpu - chunk->buffer.gpu)) continue;
    *out = chunk->cpu.view().subview(gpu - chunk->buffer.gpu, bytes);
    return true;
  }
  return false;
}

// ------------------------------------------------------------------------------------------------------------------- render command

void agx_encode_render_command(const AgxRenderCommand& c, ByteView out) {
  out.first(out.size() < render::kUserCommandBytes ? out.size() : render::kUserCommandBytes).fill(0);
  ByteWriter w(out);
  w.le32(c.flags);
  w.le32(c.isp_zls_pixels);
  w.le64(c.vdm_ctrl_stream_base);
  const auto helper = [&w](const AgxHelperProgram& h) {
    w.le32(h.binary);
    w.le32(h.cfg);
    w.le64(h.data);
  };
  helper(c.vertex_helper);
  helper(c.fragment_helper);
  w.le64(c.isp_scissor_base);
  w.le64(c.isp_dbias_base);
  w.le64(c.isp_oclqry_base);
  const auto zls = [&w](const AgxZlsBuffer& z) {
    w.le64(z.base);
    w.le64(z.comp_base);
    w.le32(z.stride);
    w.le32(z.comp_stride);
  };
  zls(c.depth);
  zls(c.stencil);
  w.le64(c.zls_ctrl);
  w.le64(c.ppp_multisamplectl);
  w.le64(c.sampler_heap);
  w.le32(c.ppp_ctrl);
  w.le16(c.width);
  w.le16(c.height);
  w.le16(c.layers);
  w.le16(c.sampler_count);
  w.u8(c.utile_width);
  w.u8(c.utile_height);
  w.u8(c.samples);
  w.u8(c.sample_size);
  w.le32(c.isp_merge_upper_x);
  w.le32(c.isp_merge_upper_y);
  const auto program = [&w](const AgxBgEot& p) {
    w.le32(p.usc);
    w.le32(p.rsrc_spec);
  };
  program(c.bg);
  program(c.eot);
  program(c.partial_bg);
  program(c.partial_eot);
  w.le32(c.isp_bgobjdepth);
  w.le32(c.isp_bgobjvals);
  for (uint32_t word : c.ts_vertex) w.le32(word);
  for (uint32_t word : c.ts_fragment) w.le32(word);
}

// ------------------------------------------------------------------------------------------------------------------- pass

AgxPassEncoder::AgxPassEncoder(allocators::IAllocator& allocator, const AgxClient& client, AgxArena& general, AgxArena& usc)
    : allocator_(allocator), client_(client), general_(general), usc_(usc), stream_(general, AgxDataMaster::Vdm), scissors_(allocator),
      biases_(allocator) {}

Status AgxPassEncoder::begin(const AgxPassSetup& setup) {
  if (status_ != Status::Ok) [[unlikely]] return status_;
  if (begun_) [[unlikely]] return fail(Status::Invalid);
  begun_ = true;
  setup_ = setup;
  if (setup.width == 0 || setup.height == 0 || setup.width > kAgxImageMaxDimension || setup.height > kAgxImageMaxDimension) [[unlikely]] {
    return fail(Status::Invalid);
  }
  if ((setup.occlusion_counters & 7) != 0 || (setup.occlusion_counters == 0) != (setup.occlusion_count == 0) ||
      setup.occlusion_count > kAgxMaxOcclusionCounters) [[unlikely]] {
    return fail(Status::Invalid);
  }
  // The tilebuffer (11.3).
  const AgxFormatInfo* formats[kAgxMaxRenderTargets] = {};
  for (uint32_t i = 0; i < kAgxMaxRenderTargets; ++i) {
    const AgxPassTarget& t = setup.targets[i];
    if (t.format == nullptr) continue;
    if (t.desc == nullptr || t.plan == nullptr || t.address == 0 || t.desc->samples != setup.samples || t.format->channels != t.desc->channels ||
        t.level >= t.plan->levels || t.layer >= t.plan->layer_count) [[unlikely]] {
      return fail(Status::Invalid);
    }
    // Each target covers the pass at its level.
    if (t.plan->level[t.level].width * t.plan->block_width < setup.width || t.plan->level[t.level].height * t.plan->block_height < setup.height) [[unlikely]] {
      return fail(Status::Invalid);
    }
    formats[i] = t.format;
  }
  Status status = agx_tilebuffer_layout(ArrayView<const AgxFormatInfo* const>(formats, kAgxMaxRenderTargets), setup.samples, &info_.layout);
  if (status != Status::Ok) [[unlikely]] return fail(status);
  status = agx_zls_setup(setup.zls, &zls_);
  if (status != Status::Ok) [[unlikely]] return fail(status);
  // The spilled-target heap (11.3 step 2, AgxSpilledTarget.hpp): a descriptor pair per target, filled for the spilled ones.
  bool spills = false;
  for (uint32_t i = 0; i < kAgxMaxRenderTargets; ++i) spills |= info_.layout.present[i] && info_.layout.spilled[i];
  if (spills) {
    ByteView heap;
    status = general_.allocate(uint64_t{kAgxSpillEntryBytes} * kAgxMaxRenderTargets, 64, &heap, &spilled_heap_);
    for (uint32_t i = 0; i < kAgxMaxRenderTargets && status == Status::Ok; ++i) {
      if (!info_.layout.present[i] || !info_.layout.spilled[i]) continue;
      const AgxPassTarget& t = setup.targets[i];
      AgxView view;
      view.dimension = setup.samples > 1 ? cs::TextureDimension::k2DMultisampled : cs::TextureDimension::k2D;
      view.format = t.format;
      view.first_level = t.level;
      view.first_layer = t.layer;
      status = agx_spilled_target_descriptors(*t.desc, *t.plan, t.address, view, heap.subview(agx_spill_texture_offset(i), kAgxSpillEntryBytes));
    }
    ByteView pointer;
    if (status == Status::Ok) status = general_.allocate(8, 8, &pointer, &spilled_heap_pointer_);
    if (status != Status::Ok) [[unlikely]] return fail(status);
    ByteWriter(pointer).le64(spilled_heap_);
  }
  // The stream's start (11.1): invalidate the USC cache, then Mesa's initial PPP record.
  status = stream_.begin();
  if (status == Status::Ok) status = stream_.vdm_barrier(kAgxVdmBarrierPassStart);
  if (status == Status::Ok) {
    const AgxPppState initial = agx_ppp_initial();
    uint32_t bytes = 0, words = 0;
    ByteView record;
    uint64_t address = 0;
    status = agx_ppp_bytes(initial, &bytes);
    if (status == Status::Ok) status = general_.allocate(bytes, 4, &record, &address);
    if (status == Status::Ok) status = agx_ppp_write(initial, record, &words);
    if (status == Status::Ok) status = stream_.ppp_state(address, words);
  }
  if (status != Status::Ok) [[unlikely]] return fail(status);
  info_.stream = stream_.start_address();
  return Status::Ok;
}

Status AgxPassEncoder::usc_block(const AgxPassDraw& d, bool fragment, uint64_t* block) {
  ByteView out;
  uint64_t address = 0;
  Status status = usc_.allocate(kUscBlockBytes, kUscBlockAlignment, &out, &address);
  if (status != Status::Ok) [[unlikely]] return status;
  AgxUscBuilder b(out);
  const ConstByteView uniforms = fragment ? d.fragment_uniforms : d.vertex_uniforms;
  if (uniforms.size() % 2 != 0 || uniforms.size() > 1024) [[unlikely]] return Status::Invalid;
  const uint32_t halves = static_cast<uint32_t>(uniforms.size() / 2);
  if (halves != 0) {
    ByteView copy;
    uint64_t at = 0;
    status = general_.allocate(uniforms.size(), 16, &copy, &at);
    if (status != Status::Ok) [[unlikely]] return status;
    (void)copy.copy_from(uniforms);
    // The fragment convention's u0..u3: the spilled-target heap (AgxShaderBackend.hpp).
    if (fragment && spilled_heap_ != 0) {
      if (copy.size() < 8) [[unlikely]] return Status::Invalid;
      ByteWriter(copy.first(8)).le64(spilled_heap_);
    }
    status = uniform_records(b, halves, at);
    if (status != Status::Ok) [[unlikely]] return status;
  } else if (fragment && spilled_heap_ != 0) [[unlikely]] {
    return Status::Invalid;   // a program that writes a spilled target reads u0..u3
  }
  const ConstByteView texture_bytes = fragment ? d.textures : d.vertex_textures;
  const ConstByteView sampler_bytes = fragment ? d.samplers : d.vertex_samplers;
  if (texture_bytes.size() % kAgxDescriptorBytes != 0 || sampler_bytes.size() % kAgxSamplerBytes != 0) [[unlikely]] return Status::Invalid;
  const uint32_t textures = static_cast<uint32_t>(texture_bytes.size() / kAgxDescriptorBytes);
  const uint32_t samplers = static_cast<uint32_t>(sampler_bytes.size() / kAgxSamplerBytes);
  if (textures != 0) {
    uint64_t at = 0;
    status = general_.upload(texture_bytes, 16, &at);
    if (status == Status::Ok) status = b.texture(0, textures, at);
    if (status != Status::Ok) [[unlikely]] return status;
  }
  if (samplers != 0) {
    uint64_t at = 0;
    status = general_.upload(sampler_bytes, 16, &at);
    if (status == Status::Ok) status = b.sampler(0, samplers, at);
    if (status != Status::Ok) [[unlikely]] return status;
  }
  // The Spill size bucket of the program's scratch (10.7; 0 without).
  const uint32_t dwords = fragment ? d.fragment_scratch_dwords : d.vertex_scratch_dwords;
  const uint32_t bucket = dwords != 0 ? agx_spill_size_bucket(dwords) : 0;
  if (fragment) {
    status = b.shared(info_.layout.shared);
    if (status == Status::Ok) status = b.shader(AgxUscKind::Fragment, d.fragment_code, d.cf_binding_count != 0);
    if (status == Status::Ok) status = b.registers(AgxUscKind::Fragment, d.fragment_general_halves, bucket, true);
    if (status == Status::Ok) status = b.fragment_properties(d.writes_sample_mask);
  } else {
    status = b.shared(agx_usc_shared_none());
    if (status == Status::Ok) status = b.shader(AgxUscKind::Vertex, d.vertex_code, false);
    if (status == Status::Ok) status = b.registers(AgxUscKind::Vertex, d.vertex_general_halves, bucket, true);
  }
  uint32_t bytes = 0;
  if (status == Status::Ok) status = b.finish(0, &bytes);
  if (status != Status::Ok) [[unlikely]] return status;
  uint32_t offset = 0;
  if (!client_.usc_offset(address, &offset)) [[unlikely]] return Status::Invalid;
  *block = offset;
  return Status::Ok;
}

Status AgxPassEncoder::draw(const AgxPassDraw& d) {
  if (status_ != Status::Ok) [[unlikely]] return status_;
  if (!begun_ || finished_) [[unlikely]] return fail(Status::Invalid);
  if (d.vertex_code == 0 || d.fragment_code == 0) [[unlikely]] return fail(Status::Invalid);
  // The epilog stores at the offsets of the layout it was linked for.
  if (d.fragment_layout != nullptr && !same_layout(*d.fragment_layout, info_.layout)) [[unlikely]] return fail(Status::Invalid);
  // A visibility test names a counter of the pass's array.
  if (d.ppp.has_fragment_control && d.ppp.fragment_control.visibility_mode != cs::VisibilityMode::kNone &&
      (setup_.occlusion_counters == 0 || !d.ppp.has_occlusion_query || d.ppp.occlusion_query.index >= setup_.occlusion_count)) [[unlikely]] {
    return fail(Status::Invalid);
  }
  // Scratch needs the helper (10.7).
  if ((d.vertex_scratch_dwords | d.fragment_scratch_dwords) != 0 && setup_.helper == nullptr) [[unlikely]] return fail(Status::Invalid);
  // Scissor (the viewport cut by the API scissor and the pass) and depth bias records, each only when it changed.
  const AgxPixelBounds bounds = agx_viewport_bounds(d.viewport, d.has_scissor ? &d.scissor : nullptr, setup_.width, setup_.height);
  cs::Scissor scissor;
  agx_scissor_record(bounds, d.viewport, d.raster.depth_clip, &scissor);
  if (scissors_.count() == 0 || !same_scissor(scissors_[scissors_.count() - 1], scissor)) {
    if (scissors_.count() >= kAgxMaxStateRecords) [[unlikely]] return fail(Status::Range);
    if (!scissors_.push_back(scissor)) [[unlikely]] return fail(Status::OutOfMemory);
  }
  cs::DepthBias bias;
  bool is_int = false;
  Status status = agx_depth_bias_record(d.raster, setup_.depth_unorm_bits, &bias, &is_int);
  if (status != Status::Ok) [[unlikely]] return fail(status);
  if (d.raster.depth_bias) dbias_is_int |= is_int;
  if (biases_.count() == 0 || !same_bias(biases_[biases_.count() - 1], bias)) {
    if (biases_.count() >= kAgxMaxStateRecords) [[unlikely]] return fail(Status::Range);
    if (!biases_.push_back(bias)) [[unlikely]] return fail(Status::OutOfMemory);
  }
  // The two USC blocks and the coefficient table.
  uint64_t vertex_block = 0, fragment_block = 0, cf = 0;
  status = usc_block(d, false, &vertex_block);
  if (status == Status::Ok) status = usc_block(d, true, &fragment_block);
  if (status == Status::Ok && d.cf_bindings.size() != 0) {
    uint64_t at = 0;
    uint32_t offset = 0;
    status = usc_.upload(d.cf_bindings, 4, &at);
    if (status == Status::Ok && !client_.usc_offset(at, &offset)) [[unlikely]] status = Status::Invalid;
    cf = offset;
  }
  if (status != Status::Ok) [[unlikely]] return fail(status);
  // The PPP record of the draw.
  AgxPppState ppp = d.ppp;
  ppp.viewport_count = 1;
  ppp.has_viewport = true;
  agx_viewport_record(d.viewport, &ppp.viewport[0]);
  ppp.has_region_clip = true;
  status = agx_region_clip_record(bounds, &ppp.region_clip[0]);
  if (status != Status::Ok) [[unlikely]] return fail(status);
  ppp.has_depth_bias_scissor = true;
  ppp.depth_bias_scissor.scissor = scissors_.count() - 1;
  ppp.depth_bias_scissor.depth_bias = biases_.count() - 1;
  AgxResourceCounts counts;
  counts.uniform_halves = static_cast<uint32_t>(d.fragment_uniforms.size() / 2);
  counts.texture_states = static_cast<uint32_t>(d.textures.size() / kAgxDescriptorBytes);
  if (!sampler_states(static_cast<uint32_t>(d.samplers.size() / kAgxSamplerBytes), &counts.sampler_states)) [[unlikely]] return fail(Status::Invalid);
  uint32_t word0 = 0;
  uint8_t word0_bytes[4];
  if (!agx_counts_word(counts, d.cf_binding_count, &word0)) [[unlikely]] return fail(Status::Invalid);
  ByteWriter(ByteView(word0_bytes, 4)).le32(word0);
  if (!cs::unpack(ConstByteView(word0_bytes, 4), &ppp.fragment_shader_0)) [[unlikely]] return fail(Status::Invalid);
  ppp.has_fragment_shader = true;
  ppp.fragment_shader_1 = cs::FragmentShaderWord1();
  ppp.fragment_shader_1.pipeline = fragment_block;
  ppp.fragment_shader_2 = cs::FragmentShaderWord2();
  ppp.fragment_shader_2.cf_bindings = cf;
  ppp.fragment_shader_3 = cs::FragmentShaderWord3();
  uint32_t bytes = 0, words = 0;
  ByteView record;
  uint64_t record_address = 0;
  status = agx_ppp_bytes(ppp, &bytes);
  if (status == Status::Ok) status = general_.allocate(bytes, 4, &record, &record_address);
  if (status == Status::Ok) status = agx_ppp_write(ppp, record, &words);
  if (status != Status::Ok) [[unlikely]] return fail(status);
  // The vertex shader binding (10.5), the PPP state, the draw.
  AgxVdmStateUpdate update;
  update.has_vertex_shader = true;
  update.counts.uniform_halves = static_cast<uint32_t>(d.vertex_uniforms.size() / 2);
  update.counts.texture_states = static_cast<uint32_t>(d.vertex_textures.size() / kAgxDescriptorBytes);
  if (!sampler_states(static_cast<uint32_t>(d.vertex_samplers.size() / kAgxSamplerBytes), &update.counts.sampler_states)) [[unlikely]] {
    return fail(Status::Invalid);
  }
  update.pipeline = vertex_block;
  update.has_outputs = true;
  update.output_count = d.vertex_outputs;
  update.has_vertex_unknown = true;
  update.vertex_unknown = d.vertex_unknown;
  if (d.draw.restart) {
    update.has_restart_index = true;
    update.restart_index = d.draw.index_size == cs::IndexSize::kU32 ? 0xFFFFFFFFu : d.draw.index_size == cs::IndexSize::kU16 ? 0xFFFFu : 0xFFu;
  }
  status = stream_.vdm_state(update);
  if (status == Status::Ok) status = stream_.ppp_state(record_address, words);
  if (status == Status::Ok) status = stream_.draw(d.draw);
  if (status != Status::Ok) [[unlikely]] return fail(status);
  scratch_dwords_[0] = d.vertex_scratch_dwords > scratch_dwords_[0] ? d.vertex_scratch_dwords : scratch_dwords_[0];
  scratch_dwords_[1] = d.fragment_scratch_dwords > scratch_dwords_[1] ? d.fragment_scratch_dwords : scratch_dwords_[1];
  ++info_.draws;
  return Status::Ok;
}

Status AgxPassEncoder::tile_program(bool end_of_tile, bool partial, uint64_t* block, AgxBgEot* out) {
  ByteBuffer code(allocator_);
  AgxTileProgramInfo info;
  const char* message = nullptr;
  gpu::ShaderError error = gpu::ShaderError::None;
  const AgxTilebufferLayout& layout = info_.layout;
  if (end_of_tile) {
    AgxEndOfTileKey key;
    key.layout = &layout;
    for (uint32_t i = 0; i < kAgxMaxRenderTargets; ++i) {
      const AgxPassTarget& t = setup_.targets[i];
      if (t.format == nullptr) continue;
      key.store[i] = t.store;
      key.targets[i].render_format = t.format->render_format;
      key.targets[i].components = t.format->api_components;
    }
    error = partial ? agx_partial_end_of_tile_program(key, code, &info, &message) : agx_end_of_tile_program(key, code, &info, &message);
  } else {
    AgxBackgroundKey key;
    key.layout = &layout;
    for (uint32_t i = 0; i < kAgxMaxRenderTargets; ++i) {
      const AgxPassTarget& t = setup_.targets[i];
      if (t.format == nullptr) continue;
      key.op[i] = t.op;
      key.targets[i].render_format = t.format->render_format;
      key.targets[i].components = t.format->api_components;
    }
    error = partial ? agx_partial_background_program(key, code, &info, &message) : agx_background_program(key, code, &info, &message);
  }
  if (error == gpu::ShaderError::OutOfMemory) [[unlikely]] return Status::OutOfMemory;
  if (error != gpu::ShaderError::None) [[unlikely]] return Status::Invalid;
  AgxTileProgramResources resources;
  uint64_t code_gpu = 0;
  Status status = usc_.upload(code.view(), kCodeAlignment, &code_gpu);
  if (status != Status::Ok) [[unlikely]] return status;
  if (!client_.usc_offset(code_gpu, &resources.code)) [[unlikely]] return Status::Invalid;
  if (info.uniform_halves != 0) {
    ByteView clears;
    status = general_.allocate(16ull * kAgxMaxRenderTargets, 16, &clears, &resources.uniforms);
    if (status != Status::Ok) [[unlikely]] return status;
    ByteWriter w(clears);
    for (const AgxPassTarget& t : setup_.targets)
      for (uint32_t word : t.clear) w.le32(word);
  }
  if (info.texture_states != 0) {
    ByteView descriptors;
    status = general_.allocate(uint64_t{kAgxDescriptorBytes} * info.texture_states, 16, &descriptors, &resources.textures);
    for (uint32_t i = 0; i < info.texture_states && status == Status::Ok; ++i) {
      const AgxPassTarget& t = setup_.targets[i];
      ByteView slot = descriptors.subview(uint64_t{kAgxDescriptorBytes} * i, kAgxDescriptorBytes);
      if (t.format == nullptr || layout.spilled[i]) {
        status = end_of_tile ? agx_null_pbe(client_.plan().scratch_page, slot) : agx_null_texture(client_.plan().zero_page, slot);
        continue;
      }
      AgxView view;
      view.dimension = setup_.samples > 1 ? cs::TextureDimension::k2DMultisampled : cs::TextureDimension::k2D;
      view.format = t.format;
      view.first_level = t.level;
      view.first_layer = t.layer;
      status = end_of_tile ? agx_pbe_descriptor(*t.desc, *t.plan, t.address, view, slot) : agx_texture_descriptor(*t.desc, *t.plan, t.address, view, slot);
    }
    if (status != Status::Ok) [[unlikely]] return status;
  }
  if (info.uses_sampler) {
    ByteView sampler;
    status = general_.allocate(kAgxSamplerBytes, 8, &sampler, &resources.sampler);
    if (status == Status::Ok) status = agx_txf_sampler(sampler);
    if (status != Status::Ok) [[unlikely]] return status;
  }
  if (info.uses_spilled_heap) resources.spilled_heap = spilled_heap_pointer_;
  ByteView usc;
  uint64_t usc_gpu = 0;
  uint32_t bytes = 0, offset = 0;
  status = usc_.allocate(kUscBlockBytes, kUscBlockAlignment, &usc, &usc_gpu);
  if (status == Status::Ok && !client_.usc_offset(usc_gpu, &offset)) [[unlikely]] status = Status::Invalid;
  if (status == Status::Ok) status = agx_tile_program_usc(info, layout, resources, usc, &bytes, &out->rsrc_spec);
  if (status == Status::Ok && !agx_tile_program_address(offset, &out->usc)) [[unlikely]] status = Status::Invalid;
  if (status != Status::Ok) [[unlikely]] return status;
  *block = usc_gpu;
  return Status::Ok;
}

Status AgxPassEncoder::tile_programs() {
  AgxRenderCommand& c = info_.command;
  Status status = tile_program(false, false, &info_.bg, &c.bg);
  if (status == Status::Ok) status = tile_program(true, false, &info_.eot, &c.eot);
  if (status == Status::Ok) status = tile_program(false, true, &info_.partial_bg, &c.partial_bg);
  if (status == Status::Ok) status = tile_program(true, true, &info_.partial_eot, &c.partial_eot);
  return status;
}

Status AgxPassEncoder::records(ByteView* scissors, ByteView* biases) {
  // A pass without draws still gets one record of each (the arrays are never empty).
  if (scissors_.count() == 0) {
    cs::Scissor whole;
    AgxPixelBounds bounds;
    bounds.max_x = setup_.width;
    bounds.max_y = setup_.height;
    AgxViewportBits viewport;
    agx_scissor_record(bounds, viewport, true, &whole);
    if (!scissors_.push_back(whole)) [[unlikely]] return Status::OutOfMemory;
  }
  if (biases_.count() == 0 && !biases_.push_back(cs::DepthBias())) [[unlikely]] return Status::OutOfMemory;
  Status status = general_.allocate(scissors_.count() * cs::Scissor::kBytes, 64, scissors, &info_.scissor_array);
  if (status == Status::Ok) status = general_.allocate(biases_.count() * cs::DepthBias::kBytes, 64, biases, &info_.dbias_array);
  if (status != Status::Ok) [[unlikely]] return status;
  for (uint64_t i = 0; i < scissors_.count(); ++i)
    if (!cs::pack(scissors_[i], scissors->subview(i * cs::Scissor::kBytes, cs::Scissor::kBytes))) [[unlikely]] return Status::Invalid;
  for (uint64_t i = 0; i < biases_.count(); ++i)
    if (!cs::pack(biases_[i], biases->subview(i * cs::DepthBias::kBytes, cs::DepthBias::kBytes))) [[unlikely]] return Status::Invalid;
  info_.scissors = static_cast<uint32_t>(scissors_.count());
  info_.depth_biases = static_cast<uint32_t>(biases_.count());
  return Status::Ok;
}

Status AgxPassEncoder::helpers() {
  // The stages whose programs need scratch get the helper and their scratch memory, large enough for the most any draw needs (10.7).
  AgxRenderCommand& c = info_.command;
  static constexpr AgxScratchStage kStages[2] = {AgxScratchStage::Vertex, AgxScratchStage::Fragment};
  AgxHelperProgram* fields[2] = {&c.vertex_helper, &c.fragment_helper};
  for (uint32_t s = 0; s < 2; ++s) {
    *fields[s] = AgxHelperProgram();
    if (scratch_dwords_[s] == 0) continue;
    Status status = setup_.helper->prepare(kStages[s], scratch_dwords_[s]);   // draw() refused scratch without a helper
    if (status == Status::Ok) status = setup_.helper->fields(kStages[s], fields[s]);
    if (status != Status::Ok) [[unlikely]] return status;
  }
  return Status::Ok;
}

Status AgxPassEncoder::finish(ByteBuffer& cmdbuf) {
  if (status_ != Status::Ok) [[unlikely]] return status_;
  if (!begun_ || finished_) [[unlikely]] return fail(Status::Invalid);
  finished_ = true;
  Status status = stream_.terminate(nullptr);
  ByteView scissors, biases;
  if (status == Status::Ok) status = records(&scissors, &biases);
  if (status == Status::Ok) status = tile_programs();
  if (status == Status::Ok) status = helpers();
  if (status != Status::Ok) [[unlikely]] return fail(status);
  AgxRenderCommand& c = info_.command;
  const AgxTilebufferLayout& layout = info_.layout;
  bool clears = setup_.zls.depth.present || setup_.zls.stencil.present;   // the ZLS unit clears what it does not load
  for (const AgxPassTarget& t : setup_.targets) clears |= t.format != nullptr && t.op == AgxBackgroundOp::Clear;
  c.flags = (clears ? tiling::kFlagProcessEmptyTiles : 0) | (dbias_is_int ? tiling::kFlagDbiasIsInt : 0) |
            (scratch_dwords_[0] != 0 ? tiling::kFlagVertexScratch : 0);
  c.isp_oclqry_base = setup_.occlusion_counters;
  c.isp_zls_pixels = zls_.isp_zls_pixels;
  c.vdm_ctrl_stream_base = info_.stream;
  c.isp_scissor_base = info_.scissor_array;
  c.isp_dbias_base = info_.dbias_array;
  c.depth = zls_.depth;
  c.stencil = zls_.stencil;
  c.zls_ctrl = zls_.zls_ctrl;
  if (!agx_sample_positions(setup_.samples, &c.ppp_multisamplectl)) [[unlikely]] return fail(Status::Invalid);
  c.ppp_ctrl = kAgxPppControl;
  c.width = static_cast<uint16_t>(setup_.width);
  c.height = static_cast<uint16_t>(setup_.height);
  c.layers = 1;
  c.utile_width = layout.utile_width_px;
  c.utile_height = layout.utile_height_px;
  c.samples = static_cast<uint8_t>(setup_.samples);
  c.sample_size = static_cast<uint8_t>(layout.sample_size);
  c.isp_merge_upper_x = agx_merge_upper(setup_.width);
  c.isp_merge_upper_y = agx_merge_upper(setup_.height);
  c.isp_bgobjdepth = zls_.isp_bgobjdepth;
  c.isp_bgobjvals = zls_.isp_bgobjvals;
  // The kernel's checks (10.14), before the bytes go out.
  AgxTileInfo tiles;
  status = agx_validate_render_command(c, client_.params().num_clusters_total, client_.chip_class() == ChipClass::G14X, &tiles);
  if (status != Status::Ok) [[unlikely]] return fail(status);
  status = general_.flush();
  if (status == Status::Ok) status = usc_.flush();
  if (status != Status::Ok) [[unlikely]] return fail(status);
  uint8_t bytes[submit::kHeaderBytes + render::kUserCommandBytes] = {};
  ByteWriter header(ByteView(bytes, submit::kHeaderBytes));
  header.le16(submit::kRender);
  header.le16(render::kUserCommandBytes);
  header.le16(submit::kNoBarrier);
  header.le16(submit::kNoBarrier);
  agx_encode_render_command(c, ByteView(bytes, sizeof(bytes)).subview(submit::kHeaderBytes));
  if (!cmdbuf.append(ConstByteView(bytes, sizeof(bytes)))) [[unlikely]] return fail(Status::OutOfMemory);
  return Status::Ok;
}

}  // namespace hardware::agx
