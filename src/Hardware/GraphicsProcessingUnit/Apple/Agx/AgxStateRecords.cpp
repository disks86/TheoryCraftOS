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

#include "AgxStateRecords.hpp"
#include "AgxFloat.hpp"

namespace hardware::agx {

namespace {

// Writes or reads the parts of a PPP record in header order. One walker serves the size computation, the writer and the reader, so the
// three cannot disagree about the order.
class PppCursor {
 public:
  enum class Mode : uint8_t { Size, Write, Read };
  PppCursor(Mode mode, ByteView write, ConstByteView read) : mode_(mode), write_(write), read_(read) {}

  template <class S>
  void part(bool present, S& value) {
    if (!present || !ok_) return;
    if (mode_ == Mode::Write) {
      ByteView window;
      if (!write_.try_subview(offset_, S::kBytes, &window) || !cs::pack(value, window)) [[unlikely]] ok_ = false;
    } else if (mode_ == Mode::Read) {
      ConstByteView window;
      if (!read_.try_subview(offset_, S::kBytes, &window) || !cs::unpack(window, &value)) [[unlikely]] ok_ = false;
    }
    offset_ += S::kBytes;
  }

  uint32_t offset() const { return offset_; }
  bool ok() const { return ok_; }

 private:
  Mode mode_;
  ByteView write_;
  ConstByteView read_;
  uint32_t offset_ = 0;
  bool ok_ = true;
};

cs::PPPHeader header_of(const AgxPppState& s) {
  cs::PPPHeader h;
  h.fragment_control = s.has_fragment_control;
  h.fragment_control_2 = s.has_fragment_control_2;
  h.fragment_front_face = s.has_front_face;
  h.fragment_front_face_2 = s.has_front_face_2;
  h.fragment_front_stencil = s.has_front_stencil;
  h.fragment_back_face = s.has_back_face;
  h.fragment_back_face_2 = s.has_back_face_2;
  h.fragment_back_stencil = s.has_back_stencil;
  h.depth_bias_scissor = s.has_depth_bias_scissor;
  h.region_clip = s.has_region_clip;
  h.viewport = s.has_viewport;
  h.viewport_count = (s.has_region_clip || s.has_viewport) ? s.viewport_count : 1;
  h.w_clamp = s.has_w_clamp;
  h.output_select = s.has_output_select;
  h.varying_counts_32 = s.has_varying_counts_32;
  h.varying_counts_16 = s.has_varying_counts_16;
  h.cull = s.has_cull;
  h.cull_2 = s.has_cull_2;
  h.fragment_shader = s.has_fragment_shader;
  h.occlusion_query = s.has_occlusion_query;
  h.occlusion_query_2 = s.has_occlusion_query_2;
  h.output_unknown = s.has_output_unknown;
  h.output_size = s.has_output_size;
  h.varying_word_2 = s.has_varying_word_2;
  return h;
}

void state_of(const cs::PPPHeader& h, AgxPppState* s) {
  s->has_fragment_control = h.fragment_control;
  s->has_fragment_control_2 = h.fragment_control_2;
  s->has_front_face = h.fragment_front_face;
  s->has_front_face_2 = h.fragment_front_face_2;
  s->has_front_stencil = h.fragment_front_stencil;
  s->has_back_face = h.fragment_back_face;
  s->has_back_face_2 = h.fragment_back_face_2;
  s->has_back_stencil = h.fragment_back_stencil;
  s->has_depth_bias_scissor = h.depth_bias_scissor;
  s->has_region_clip = h.region_clip;
  s->has_viewport = h.viewport;
  s->viewport_count = static_cast<uint32_t>(h.viewport_count);
  s->has_w_clamp = h.w_clamp;
  s->has_output_select = h.output_select;
  s->has_varying_counts_32 = h.varying_counts_32;
  s->has_varying_counts_16 = h.varying_counts_16;
  s->has_cull = h.cull;
  s->has_cull_2 = h.cull_2;
  s->has_fragment_shader = h.fragment_shader;
  s->has_occlusion_query = h.occlusion_query;
  s->has_occlusion_query_2 = h.occlusion_query_2;
  s->has_output_unknown = h.output_unknown;
  s->has_output_size = h.output_size;
  s->has_varying_word_2 = h.varying_word_2;
}

// Walks every part after the header.
void walk_parts(PppCursor& c, AgxPppState& s) {
  c.part(s.has_fragment_control, s.fragment_control);
  c.part(s.has_fragment_control_2, s.fragment_control_2);
  c.part(s.has_front_face, s.front_face);
  c.part(s.has_front_face_2, s.front_face_2);
  c.part(s.has_front_stencil, s.front_stencil);
  c.part(s.has_back_face, s.back_face);
  c.part(s.has_back_face_2, s.back_face_2);
  c.part(s.has_back_stencil, s.back_stencil);
  c.part(s.has_depth_bias_scissor, s.depth_bias_scissor);
  for (uint32_t i = 0; i < s.viewport_count && i < kAgxMaxViewports; ++i) c.part(s.has_region_clip, s.region_clip[i]);
  cs::ViewportControl control;
  c.part(s.has_viewport, control);
  for (uint32_t i = 0; i < s.viewport_count && i < kAgxMaxViewports; ++i) c.part(s.has_viewport, s.viewport[i]);
  cs::WClamp w_clamp;
  w_clamp.w_clamp = s.w_clamp;
  c.part(s.has_w_clamp, w_clamp);
  s.w_clamp = w_clamp.w_clamp;
  c.part(s.has_output_select, s.output_select);
  c.part(s.has_varying_counts_32, s.varying_counts_32);
  c.part(s.has_varying_counts_16, s.varying_counts_16);
  c.part(s.has_cull, s.cull);
  c.part(s.has_cull_2, s.cull_2);
  c.part(s.has_fragment_shader, s.fragment_shader_0);
  c.part(s.has_fragment_shader, s.fragment_shader_1);
  c.part(s.has_fragment_shader, s.fragment_shader_2);
  c.part(s.has_fragment_shader, s.fragment_shader_3);
  c.part(s.has_occlusion_query, s.occlusion_query);
  c.part(s.has_occlusion_query_2, s.occlusion_query_2);
  cs::OutputUnknown unknown;
  c.part(s.has_output_unknown, unknown);
  cs::OutputSize size;
  size.count = s.output_size;
  c.part(s.has_output_size, size);
  s.output_size = static_cast<uint32_t>(size.count);
  cs::Varying2 varying2;
  c.part(s.has_varying_word_2, varying2);
}

bool viewport_count_ok(const AgxPppState& s) {
  return !(s.has_region_clip || s.has_viewport) || (s.viewport_count >= 1 && s.viewport_count <= kAgxMaxViewports);
}

}  // namespace

Status agx_ppp_bytes(const AgxPppState& state, uint32_t* bytes) {
  if (!viewport_count_ok(state)) [[unlikely]] return Status::Invalid;
  AgxPppState copy = state;
  PppCursor cursor(PppCursor::Mode::Size, ByteView(), ConstByteView());
  walk_parts(cursor, copy);
  *bytes = 4 + cursor.offset();
  return Status::Ok;
}

Status agx_ppp_write(const AgxPppState& state, ByteView out, uint32_t* words) {
  uint32_t bytes = 0;
  const Status status = agx_ppp_bytes(state, &bytes);
  if (status != Status::Ok) [[unlikely]] return status;
  if (out.size() < bytes || bytes / 4 > 255) [[unlikely]] return Status::Invalid;
  if (!cs::pack(header_of(state), out.first(4))) [[unlikely]] return Status::Invalid;
  AgxPppState copy = state;
  PppCursor cursor(PppCursor::Mode::Write, out.subview(4), ConstByteView());
  walk_parts(cursor, copy);
  if (!cursor.ok()) [[unlikely]] return Status::Invalid;
  *words = bytes / 4;
  return Status::Ok;
}

Status agx_ppp_read(ConstByteView record, AgxPppState* out) {
  cs::PPPHeader header;
  if (record.size() < 4 || !cs::unpack(record.first(4), &header)) [[unlikely]] return Status::Invalid;
  // Bits 9, 20 and 29..31 name no word: a record with them set has a layout nobody knows.
  const uint32_t word = static_cast<uint32_t>(record[0]) | static_cast<uint32_t>(record[1]) << 8 | static_cast<uint32_t>(record[2]) << 16 |
                        static_cast<uint32_t>(record[3]) << 24;
  if ((word & (1u << 9 | 1u << 20 | 0xe0000000u)) != 0) [[unlikely]] return Status::Invalid;
  AgxPppState state;
  state_of(header, &state);
  PppCursor cursor(PppCursor::Mode::Read, ByteView(), record.subview(4));
  walk_parts(cursor, state);
  if (!cursor.ok() || 4 + cursor.offset() != record.size()) [[unlikely]] return Status::Invalid;
  *out = state;
  return Status::Ok;
}

AgxPppState agx_ppp_initial() {
  AgxPppState state;
  state.has_w_clamp = true;
  state.w_clamp = kAgxWClampDefault;
  state.has_occlusion_query_2 = true;
  state.has_output_unknown = true;
  state.has_varying_word_2 = true;
  return state;
}

bool agx_line_width(uint32_t sixteenths, uint32_t* out) {
  if (sixteenths == 0) [[unlikely]] return false;
  *out = sixteenths - 1 < 255 ? sixteenths - 1 : 255;
  return true;
}

bool agx_region_clip(uint32_t min_x, uint32_t max_x, uint32_t min_y, uint32_t max_y, cs::RegionClip* out) {
  if (min_x > max_x || min_y > max_y || max_x > 16384 || max_y > 16384) [[unlikely]] return false;
  cs::RegionClip clip;
  clip.enable = true;
  clip.min_x = min_x / 32;
  clip.min_y = min_y / 32;
  const uint32_t mx = max_x > 1 ? max_x : 1, my = max_y > 1 ? max_y : 1;
  clip.max_x = (mx + 31) / 32;   // stored minus one by the structure
  clip.max_y = (my + 31) / 32;
  *out = clip;
  return true;
}

uint32_t agx_merge_upper(uint32_t size) {
  constexpr uint32_t kSqrt3 = 0x3fddb3d9;   // 1.732051f
  return size == 0 ? 0 : f32::div(kSqrt3, f32::from_int(size));
}

bool agx_sample_positions(uint32_t samples, uint64_t* out) {
  switch (samples) {
    case 1: *out = kAgxSamplePositions1x; return true;
    case 2: *out = kAgxSamplePositions2x; return true;
    case 4: *out = kAgxSamplePositions4x; return true;
    default: return false;
  }
}

// ---------------------------------------------------------------------------------------------------------------- USC

Status AgxUscBuilder::advance(Stage stage) {
  if (status_ != Status::Ok) [[unlikely]] return status_;
  if (stage < stage_ || stage_ == kDone) [[unlikely]] return fail(Status::Invalid);
  stage_ = stage;
  return Status::Ok;
}

template <class S>
Status AgxUscBuilder::put(const S& record) {
  ByteView window;
  if (!out_.try_subview(used_, S::kBytes, &window) || !cs::pack(record, window)) [[unlikely]] return fail(Status::Invalid);
  used_ += S::kBytes;
  return Status::Ok;
}

Status AgxUscBuilder::uniform(uint32_t start, uint32_t halves, uint64_t address) {
  Status status = advance(kUniforms);
  if (status != Status::Ok) [[unlikely]] return status;
  // A record copies into one bank of 256 registers; a range that would cross into the next is refused.
  const uint32_t bank_start = start & 0xff;
  if (start >= 512 || halves == 0 || halves > 64 || bank_start + halves > 256 || (address & 3) != 0 || address >= (1ull << 40)) [[unlikely]]
    return fail(Status::Invalid);
  if (start >= 256) {
    cs::USCUniformHigh record;
    record.start_halfs = bank_start;
    record.size_halfs = halves;
    record.buffer = address;
    return put(record);
  }
  cs::USCUniform record;
  record.start_halfs = start;
  record.size_halfs = halves;
  record.buffer = address;
  return put(record);
}

Status AgxUscBuilder::texture(uint32_t start, uint32_t count, uint64_t address) {
  Status status = advance(kTextures);
  if (status != Status::Ok) [[unlikely]] return status;
  if (start > 255 || count == 0 || count > 127 || (address & 7) != 0 || address >= (1ull << 39)) [[unlikely]] return fail(Status::Invalid);
  cs::USCTexture record;
  record.start = start;
  record.count = count;
  record.buffer = address;
  return put(record);
}

Status AgxUscBuilder::sampler(uint32_t start, uint32_t count, uint64_t address) {
  Status status = advance(kSamplers);
  if (status != Status::Ok) [[unlikely]] return status;
  if (start > 255 || count == 0 || count > 127 || (address & 7) != 0 || address >= (1ull << 39)) [[unlikely]] return fail(Status::Invalid);
  cs::USCSampler record;
  record.start = start;
  record.count = count;
  record.buffer = address;
  return put(record);
}

Status AgxUscBuilder::shared(const cs::USCShared& shared) {
  Status status = advance(kShared);
  if (status != Status::Ok) [[unlikely]] return status;
  if (!cs::is_defined(shared.layout)) [[unlikely]] return fail(Status::Invalid);
  stage_ = kShader;   // one Shared record
  return put(shared);
}

Status AgxUscBuilder::shader(AgxUscKind kind, uint32_t code, bool loads_varyings) {
  Status status = advance(kShader);
  if (status != Status::Ok) [[unlikely]] return status;
  if (has_shader_ || code == 0 || (loads_varyings && kind != AgxUscKind::Fragment)) [[unlikely]] return fail(Status::Invalid);
  cs::USCShader record;
  record.loads_varyings = loads_varyings;
  record.unk_2 = kind == AgxUscKind::Fragment ? 2 : 3;
  record.code = code;
  has_shader_ = true;
  stage_ = kRegisters;
  return put(record);
}

Status AgxUscBuilder::registers(AgxUscKind kind, uint32_t halves, uint32_t spill_bucket, bool linked_api_shader) {
  Status status = advance(kRegisters);
  if (status != Status::Ok) [[unlikely]] return status;
  if (!has_shader_ || halves > 256 || spill_bucket > 15 || (kind == AgxUscKind::BackgroundOrEndOfTile && spill_bucket != 0)) [[unlikely]]
    return fail(Status::Invalid);   // background and end-of-tile programs must not spill
  cs::USCRegisters record;
  record.register_count = halves;
  record.unk_1 = linked_api_shader && kind == AgxUscKind::Fragment;
  record.spill_size = spill_bucket;
  record.unk_4 = linked_api_shader ? 1 : 0;
  stage_ = kProperties;
  return put(record);
}

Status AgxUscBuilder::fragment_properties(bool writes_sample_mask) {
  Status status = advance(kProperties);
  if (status != Status::Ok) [[unlikely]] return status;
  if (!has_shader_ || has_properties_) [[unlikely]] return fail(Status::Invalid);
  cs::USCFragmentProperties record;
  record.early_z_testing = !writes_sample_mask;
  record.unk_2 = true;
  record.unk_3 = 0xf;
  record.unk_4 = 2;
  record.unk_5 = 0;
  stage_ = kDone;   // the last record before the end record: a second one is refused by advance()
  status = put(record);
  if (status == Status::Ok) {
    stage_ = kProperties;
    has_properties_ = true;
  }
  return status;
}

Status AgxUscBuilder::finish(uint32_t preshader_code, uint32_t* bytes) {
  if (status_ != Status::Ok) [[unlikely]] return status_;
  if (!has_shader_ || finished_) [[unlikely]] return fail(Status::Invalid);
  Status status;
  if (preshader_code != 0) {
    cs::USCPreshader record;
    record.code = preshader_code;
    status = put(record);
  } else {
    status = put(cs::USCNoPreshader{});
  }
  if (status != Status::Ok) [[unlikely]] return status;
  stage_ = kDone;
  finished_ = true;
  *bytes = used_;
  return Status::Ok;
}

cs::USCShared agx_usc_shared_none() {
  cs::USCShared shared;
  shared.uses_shared_memory = false;
  shared.layout = cs::SharedLayout::kVertexCompute;
  shared.bytes_per_threadgroup = 65536;
  return shared;
}

bool agx_usc_shared_local(uint32_t bytes, cs::USCShared* out) {
  if (bytes == 0) {
    *out = agx_usc_shared_none();
    return true;
  }
  if (bytes > 65536) [[unlikely]] return false;
  cs::USCShared shared;
  shared.uses_shared_memory = true;
  shared.layout = cs::SharedLayout::kVertexCompute;
  shared.bytes_per_threadgroup = bytes;   // units of 256, rounded up by the encoding; 65536 is stored as 0
  *out = shared;
  return true;
}

bool agx_usc_shared_image_block(uint32_t bytes_per_thread, cs::USCShared* out) {
  const uint32_t stride = (bytes_per_thread + 7) / 8;
  if (stride == 0 || stride > 8) [[unlikely]] return false;   // stride x 8 x 1024 must fit 65536 bytes
  cs::USCShared shared;
  shared.uses_shared_memory = true;
  shared.layout = cs::SharedLayout::k32x32;
  shared.sample_count = 1;
  shared.sample_stride_in_8_bytes = stride;
  shared.bytes_per_threadgroup = stride * 8 * 1024;
  *out = shared;
  return true;
}

uint32_t agx_scratch_bucket(uint32_t dwords_per_thread) {
  if (dwords_per_thread == 0) return 0;
  const uint32_t units = dwords_per_thread / 8 + (dwords_per_thread % 8 != 0);
  const uint32_t log2 = units <= 1 ? 0 : 32 - static_cast<uint32_t>(__builtin_clz(units - 1));
  const uint32_t bucket = 1 + log2;
  return bucket < 15 ? bucket : 15;
}

Status agx_walk_usc_impl(ConstByteView block, bool (*visit)(void* context, const AgxUscEntry& entry, ConstByteView record), void* context,
                         uint32_t* bytes) {
  uint32_t offset = 0;
  while (offset < block.size()) {
    const uint8_t tag = block[offset];
    AgxUscEntry entry{AgxUscRecord::Uniform, offset, 0};
    bool end = false;
    bool ok = false;
    ConstByteView record;
    switch (static_cast<cs::USCControl>(tag)) {
      case cs::USCControl::kUniform: entry = {AgxUscRecord::Uniform, offset, 8}; break;
      case cs::USCControl::kUniformHigh: entry = {AgxUscRecord::UniformHigh, offset, 8}; break;
      case cs::USCControl::kTexture: entry = {AgxUscRecord::Texture, offset, 8}; break;
      case cs::USCControl::kSampler: entry = {AgxUscRecord::Sampler, offset, 8}; break;
      case cs::USCControl::kShared: entry = {AgxUscRecord::Shared, offset, 4}; break;
      case cs::USCControl::kShader: entry = {AgxUscRecord::Shader, offset, 6}; break;
      case cs::USCControl::kRegisters: entry = {AgxUscRecord::Registers, offset, 4}; break;
      case cs::USCControl::kFragmentProperties: entry = {AgxUscRecord::FragmentProperties, offset, 4}; break;
      case cs::USCControl::kPreshader: entry = {AgxUscRecord::Preshader, offset, 8}; end = true; break;
      case cs::USCControl::kNoPreshader: entry = {AgxUscRecord::NoPreshader, offset, 2}; end = true; break;
      default: return Status::Invalid;
    }
    if (!block.try_subview(offset, entry.bytes, &record)) [[unlikely]] return Status::Invalid;
    // Each record must also parse as its structure (fixed tag and values such as the Preshader's 0xC08000).
    switch (entry.kind) {
      case AgxUscRecord::Uniform: { cs::USCUniform v; ok = cs::unpack(record, &v); break; }
      case AgxUscRecord::UniformHigh: { cs::USCUniformHigh v; ok = cs::unpack(record, &v); break; }
      case AgxUscRecord::Texture: { cs::USCTexture v; ok = cs::unpack(record, &v); break; }
      case AgxUscRecord::Sampler: { cs::USCSampler v; ok = cs::unpack(record, &v); break; }
      case AgxUscRecord::Shared: { cs::USCShared v; ok = cs::unpack(record, &v) && cs::is_defined(v.layout); break; }
      case AgxUscRecord::Shader: { cs::USCShader v; ok = cs::unpack(record, &v); break; }
      case AgxUscRecord::Registers: { cs::USCRegisters v; ok = cs::unpack(record, &v); break; }
      case AgxUscRecord::FragmentProperties: { cs::USCFragmentProperties v; ok = cs::unpack(record, &v); break; }
      case AgxUscRecord::Preshader: { cs::USCPreshader v; ok = cs::unpack(record, &v); break; }
      case AgxUscRecord::NoPreshader: { cs::USCNoPreshader v; ok = cs::unpack(record, &v); break; }
    }
    if (!ok || !visit(context, entry, record)) [[unlikely]] return Status::Invalid;
    offset += entry.bytes;
    if (end) {
      if (bytes) *bytes = offset;
      return Status::Ok;
    }
  }
  return Status::Invalid;   // no end record
}

Status agx_write_cf_bindings(uint32_t slots32, uint32_t coefficient_registers, ArrayView<const AgxCoefficientBinding> bindings, ByteView out,
                             uint32_t* bytes) {
  if (slots32 == 0 || slots32 > 255 || coefficient_registers > 255 || bindings.size() > 127) [[unlikely]] return Status::Invalid;
  const uint64_t total = 4 + 4 * bindings.size();
  if (out.size() < total) [[unlikely]] return Status::Invalid;
  cs::CFBindingHeader header;
  header.number_of_32_bit_slots = slots32;
  header.number_of_coefficient_registers = coefficient_registers;
  if (!cs::pack(header, out.first(4))) [[unlikely]] return Status::Invalid;
  uint32_t offset = 4;
  for (const AgxCoefficientBinding& binding : bindings) {
    if (binding.components == 0 || binding.components > 4 || !cs::is_defined(binding.shade) || !cs::is_defined(binding.source)) [[unlikely]]
      return Status::Invalid;
    cs::CFBinding value;
    value.components = binding.components;
    value.shade_model = binding.shade;
    value.source = binding.source;
    value.base_slot = binding.base_slot;
    value.base_coefficient_register = binding.base_register;
    if (!cs::pack(value, out.subview(offset).first(4))) [[unlikely]] return Status::Invalid;
    offset += 4;
  }
  *bytes = offset;
  return Status::Ok;
}

}  // namespace hardware::agx
