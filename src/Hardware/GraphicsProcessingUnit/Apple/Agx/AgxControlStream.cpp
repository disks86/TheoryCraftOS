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

#include "AgxControlStream.hpp"

namespace hardware::agx {

namespace {

constexpr uint32_t kTypeShift = 29;
constexpr uint32_t block_type(uint32_t word) { return word >> kTypeShift; }

// VDM block types (enumeration "VDM Block Type") and CDM block types.
constexpr uint32_t kVdmPpp = 0, kVdmBarrier = 1, kVdmState = 2, kVdmIndexList = 3, kVdmLink = 4, kVdmTessellate = 5, kVdmTerminate = 6;
constexpr uint32_t kCdmLaunch = 0, kCdmLink = 1, kCdmTerminate = 2, kCdmBarrier = 3, kCdmReturn = 4;
constexpr uint32_t kIndexListUnk1Present = 1u << 25, kIndexListUnk2Present = 1u << 27;
constexpr uint32_t kVdmBarrierReturns = 1u << 27;

// A small staging buffer for one block (the largest is the 40-byte G14X launch).
struct Block {
  uint8_t bytes[64] = {};
  uint32_t size = 0;
  bool ok = true;

  template <class S>
  void add(const S& value) {
    if (size + S::kBytes > sizeof(bytes)) [[unlikely]] {
      ok = false;
      return;
    }
    if (!cs::pack(value, ByteView(bytes + size, S::kBytes))) [[unlikely]] ok = false;
    size += S::kBytes;
  }
  void add_word(uint32_t word) {
    if (size + 4 > sizeof(bytes)) [[unlikely]] {
      ok = false;
      return;
    }
    for (uint32_t i = 0; i < 4; ++i) bytes[size + i] = static_cast<uint8_t>(word >> (8 * i));
    size += 4;
  }
  ConstByteView view() const { return ConstByteView(bytes, size); }
};

uint32_t read_word(ConstByteView bytes, uint32_t offset) {
  return static_cast<uint32_t>(bytes[offset]) | static_cast<uint32_t>(bytes[offset + 1]) << 8 |
         static_cast<uint32_t>(bytes[offset + 2]) << 16 | static_cast<uint32_t>(bytes[offset + 3]) << 24;
}

bool pipeline_ok(uint64_t pipeline) { return pipeline != 0 && (pipeline & 63) == 0 && pipeline < (1ull << 32); }

}  // namespace

bool agx_counts_word(const AgxResourceCounts& counts, uint32_t cf_bindings, uint32_t* out) {
  if (counts.uniform_halves > 512 || counts.texture_states > 256 || counts.preshader_registers > 256 || cf_bindings > 127 ||
      !cs::is_defined(counts.sampler_states)) [[unlikely]]
    return false;
  cs::FragmentShaderWord0 word;
  word.uniform_register_count = counts.uniform_halves;
  word.texture_state_register_count = counts.texture_states;
  word.sampler_state_register_count = counts.sampler_states;
  word.preshader_register_count = counts.preshader_registers;
  word.cf_binding_count = cf_bindings;
  uint8_t bytes[4];
  if (!cs::pack(word, ByteView(bytes, 4))) [[unlikely]] return false;
  *out = read_word(ConstByteView(bytes, 4), 0);
  return true;
}

// ---------------------------------------------------------------------------------------------------------------- writer

Status AgxStreamWriter::begin() {
  if (begun_) [[unlikely]] return fail(Status::Invalid);
  const Status status = new_chunk(false);
  if (status != Status::Ok) [[unlikely]] return status;
  begun_ = true;
  start_ = chunk_gpu_;
  return Status::Ok;
}

Status AgxStreamWriter::new_chunk(bool link_from_current) {
  ByteView cpu;
  uint64_t gpu = 0;
  const Status status = memory_.allocate(kAgxStreamChunkBytes, kAgxStreamChunkAlignment, &cpu, &gpu);
  if (status != Status::Ok) [[unlikely]] return fail(status);
  if (cpu.size() < kAgxStreamChunkBytes || (gpu & (kAgxStreamChunkAlignment - 1)) != 0 || gpu >= kAgxAddressLimit - kAgxStreamChunkBytes)
      [[unlikely]]
    return fail(Status::Invalid);
  cpu.fill(0);   // the VDM reads ahead past the terminate: the rest of the chunk must be zero
  if (link_from_current) {
    Block block;
    if (master_ == AgxDataMaster::Vdm) {
      cs::VDMStreamLink link;
      link.target_hi = gpu >> 32 & 0xff;
      link.target_lo = gpu & 0xffffffff;
      block.add(link);
    } else {
      cs::CDMStreamLink link;
      link.target_hi = gpu >> 32 & 0xff;
      link.target_lo = gpu & 0xffffffff;
      block.add(link);
    }
    if (!block.ok || !chunk_.subview(used_).copy_from(block.view())) [[unlikely]] return fail(Status::Invalid);
    linked_ = true;
  }
  chunk_ = cpu.first(kAgxStreamChunkBytes);
  chunk_gpu_ = gpu;
  used_ = 0;
  return Status::Ok;
}

Status AgxStreamWriter::room(uint32_t bytes) {
  if (status_ != Status::Ok) [[unlikely]] return status_;
  if (!begun_ || terminated_) [[unlikely]] return fail(Status::Invalid);
  if (bytes > kAgxStreamReserveBytes / 2) [[unlikely]] return fail(Status::Invalid);
  if (chunk_.size() - used_ < kAgxStreamReserveBytes) return new_chunk(true);
  return Status::Ok;
}

Status AgxStreamWriter::emit(ConstByteView bytes) {
  const Status status = room(static_cast<uint32_t>(bytes.size()));
  if (status != Status::Ok) [[unlikely]] return status;
  if (!chunk_.subview(used_).copy_from(bytes)) [[unlikely]] return fail(Status::Invalid);
  used_ += static_cast<uint32_t>(bytes.size());
  return Status::Ok;
}

Status AgxStreamWriter::ppp_state(uint64_t record, uint32_t words) {
  if (master_ != AgxDataMaster::Vdm || (record & 3) != 0 || record >= kAgxAddressLimit || words == 0 || words > 255) [[unlikely]]
    return fail(Status::Invalid);
  cs::PPPState block_value;
  block_value.pointer_hi = record >> 32;
  block_value.size_words = words;
  block_value.pointer_lo = record & 0xffffffff;
  Block block;
  block.add(block_value);
  if (!block.ok) [[unlikely]] return fail(Status::Invalid);
  return emit(block.view());
}

Status AgxStreamWriter::vdm_barrier(uint32_t word) {
  if (master_ != AgxDataMaster::Vdm || block_type(word) != kVdmBarrier) [[unlikely]] return fail(Status::Invalid);
  Block block;
  block.add_word(word);
  return emit(block.view());
}

Status AgxStreamWriter::vdm_state(const AgxVdmStateUpdate& update) {
  if (master_ != AgxDataMaster::Vdm) [[unlikely]] return fail(Status::Invalid);
  cs::VDMState header;
  header.restart_index_present = update.has_restart_index;
  header.vertex_shader_word_0_present = update.has_vertex_shader;
  header.vertex_shader_word_1_present = update.has_vertex_shader;
  header.vertex_outputs_present = update.has_outputs;
  header.tessellation_present = update.has_tessellation;
  header.vertex_unknown_present = update.has_vertex_unknown;
  header.tessellation_scale_present = update.has_tessellation_scale;
  Block block;
  block.add(header);
  if (update.has_restart_index) block.add_word(update.restart_index);
  if (update.has_vertex_shader) {
    uint32_t counts = 0;
    if (!agx_counts_word(update.counts, 0, &counts) || !pipeline_ok(update.pipeline)) [[unlikely]] return fail(Status::Invalid);
    block.add_word(counts);   // VDM State Vertex Shader Word 0 has the Counts layout without the binding count
    cs::VDMStateVertexShaderWord1 word1;
    word1.pipeline = update.pipeline;
    block.add(word1);
  }
  if (update.has_outputs) {
    if (update.output_count > 255) [[unlikely]] return fail(Status::Invalid);
    cs::VDMStateVertexOutputs outputs;
    outputs.output_count_1 = update.output_count;
    outputs.output_count_2 = update.output_count;
    block.add(outputs);
  }
  if (update.has_tessellation) block.add(update.tessellation);
  if (update.has_vertex_unknown) block.add(update.vertex_unknown);
  if (update.has_tessellation_scale) {
    if (update.tessellation_scale > 0xffff) [[unlikely]] return fail(Status::Invalid);
    cs::VDMStateTessellationScale scale;
    scale.scale = update.tessellation_scale;
    block.add(scale);
  } else if (block.size % 8 != 0) {
    block.add_word(0);   // padded to 8 bytes unless the tessellation scale ends the block (10.5)
  }
  if (!block.ok) [[unlikely]] return fail(Status::Invalid);
  return emit(block.view());
}

Status AgxStreamWriter::draw(const AgxDraw& draw) {
  if (master_ != AgxDataMaster::Vdm || !cs::is_defined(draw.primitive) || !cs::is_defined(draw.index_size)) [[unlikely]]
    return fail(Status::Invalid);
  const uint32_t index_bytes = 1u << static_cast<uint32_t>(draw.index_size);
  if (draw.indexed) {
    if (draw.index_buffer == 0 || draw.index_buffer >= kAgxAddressLimit || (draw.index_buffer & (index_bytes - 1)) != 0 ||
        draw.index_buffer_bytes == 0 || draw.index_buffer_bytes > 0xffffffffu - 3) [[unlikely]]
      return fail(Status::Invalid);
  } else if (draw.restart) [[unlikely]] {
    return fail(Status::Invalid);   // primitive restart applies to indices only
  }
  if (draw.indirect) {
    if (draw.indirect_buffer == 0 || draw.indirect_buffer >= kAgxAddressLimit || (draw.indirect_buffer & 3) != 0) [[unlikely]]
      return fail(Status::Invalid);
  } else if (draw.instances == 0) [[unlikely]] {
    return fail(Status::Invalid);
  }
  cs::IndexList header;
  header.index_buffer_hi = draw.indexed ? (draw.index_buffer >> 32) & 0xff : 0;
  header.primitive = draw.primitive;
  header.restart_enable = draw.restart;
  header.index_size = draw.index_size;
  header.index_buffer_size_present = draw.indexed;
  header.index_buffer_present = draw.indexed;
  header.index_count_present = !draw.indirect;
  header.instance_count_present = !draw.indirect;
  header.start_present = !draw.indirect;
  header.indirect_buffer_present = draw.indirect;
  Block block;
  block.add(header);
  if (draw.indexed) block.add_word(static_cast<uint32_t>(draw.index_buffer));
  if (!draw.indirect) {
    block.add_word(draw.count);
    block.add_word(draw.instances);
    block.add_word(draw.start);
  } else {
    cs::IndexListIndirectBuffer indirect;
    indirect.address_hi = draw.indirect_buffer >> 32 & 0xff;
    indirect.address_lo = draw.indirect_buffer & 0xffffffff;
    block.add(indirect);
  }
  if (draw.indexed) {
    cs::IndexListBufferSize size;
    size.size = (static_cast<uint64_t>(draw.index_buffer_bytes) + 3) & ~3ull;
    block.add(size);
  }
  if (!block.ok) [[unlikely]] return fail(Status::Invalid);
  return emit(block.view());
}

Status AgxStreamWriter::launch(const AgxCdmLaunch& launch) {
  if (master_ != AgxDataMaster::Cdm || !cs::is_defined(launch.mode) || !pipeline_ok(launch.pipeline)) [[unlikely]]
    return fail(Status::Invalid);
  const bool direct = launch.mode == cs::CDMMode::kDirect;
  if (launch.mode != cs::CDMMode::kIndirectLocal) {
    const uint64_t threads = static_cast<uint64_t>(launch.local[0]) * launch.local[1] * launch.local[2];
    if (threads == 0 || threads > 1024) [[unlikely]] return fail(Status::Invalid);   // workgroups up to 1024 threads (11.8)
  }
  if (direct) {
    if (launch.global[0] == 0 || launch.global[1] == 0 || launch.global[2] == 0) [[unlikely]] return fail(Status::Invalid);
  } else if (launch.indirect == 0 || launch.indirect >= kAgxAddressLimit || (launch.indirect & 3) != 0) [[unlikely]] {
    return fail(Status::Invalid);
  }
  uint32_t counts = 0;
  if (!agx_counts_word(launch.counts, 0, &counts)) [[unlikely]] return fail(Status::Invalid);
  // Word 0 is the Counts layout (without the binding count) plus the mode and the block type.
  cs::CDMLaunchWord0 word0;
  word0.uniform_register_count = launch.counts.uniform_halves;
  word0.texture_state_register_count = launch.counts.texture_states;
  word0.sampler_state_register_count = launch.counts.sampler_states;
  word0.preshader_register_count = launch.counts.preshader_registers;
  word0.mode = launch.mode;
  cs::CDMLaunchWord1 word1;
  word1.pipeline = launch.pipeline;
  Block block;
  block.add(word0);
  block.add(word1);
  if (launch.g14x) block.add(cs::CDMUnkG14X{});
  if (direct) {
    cs::CDMGlobalSize global;
    global.x = launch.global[0];
    global.y = launch.global[1];
    global.z = launch.global[2];
    block.add(global);
  } else {
    cs::CDMIndirect indirect;
    indirect.address_hi = launch.indirect >> 32 & 0xff;
    indirect.address_lo = launch.indirect & 0xffffffffu;
    block.add(indirect);
  }
  if (launch.mode != cs::CDMMode::kIndirectLocal) {
    cs::CDMLocalSize local;
    local.x = launch.local[0];
    local.y = launch.local[1];
    local.z = launch.local[2];
    block.add(local);
  }
  if (!block.ok) [[unlikely]] return fail(Status::Invalid);
  return emit(block.view());
}

Status AgxStreamWriter::cdm_barrier(uint32_t word) {
  if (master_ != AgxDataMaster::Cdm || block_type(word) != kCdmBarrier) [[unlikely]] return fail(Status::Invalid);
  Block block;
  block.add_word(word);
  return emit(block.view());
}

Status AgxStreamWriter::cdm_return() {
  if (master_ != AgxDataMaster::Cdm) [[unlikely]] return fail(Status::Invalid);
  Block block;
  block.add(cs::CDMStreamReturn{});
  return emit(block.view());
}

Status AgxStreamWriter::link(uint64_t target, bool with_return) {
  if ((target & 3) != 0 || target == 0 || target >= kAgxAddressLimit) [[unlikely]] return fail(Status::Invalid);
  Block block;
  if (master_ == AgxDataMaster::Vdm) {
    cs::VDMStreamLink link;
    link.target_hi = target >> 32 & 0xff;
    link.target_lo = target & 0xffffffff;
    link.with_return = with_return;
    block.add(link);
  } else {
    cs::CDMStreamLink link;
    link.target_hi = target >> 32 & 0xff;
    link.target_lo = target & 0xffffffff;
    link.with_return = with_return;
    block.add(link);
  }
  if (!block.ok) [[unlikely]] return fail(Status::Invalid);
  return emit(block.view());
}

Status AgxStreamWriter::terminate(uint64_t* end_address) {
  Block block;
  if (master_ == AgxDataMaster::Vdm) block.add(cs::VDMStreamTerminate{});
  else block.add(cs::CDMStreamTerminate{});
  if (!block.ok) [[unlikely]] return fail(Status::Invalid);
  const Status status = emit(block.view());
  if (status != Status::Ok) [[unlikely]] return status;
  terminated_ = true;
  if (end_address) *end_address = linked_ ? start_ + kAgxStreamChunkBytes : cursor_address();
  return Status::Ok;
}

// ---------------------------------------------------------------------------------------------------------------- walker

namespace {

struct Reader {
  const IAgxStreamReader& memory;
  uint8_t bytes[64] = {};

  bool fetch(uint64_t address, uint32_t size) {
    if (size > sizeof(bytes) || address >= kAgxAddressLimit) [[unlikely]] return false;
    return memory.read(address, ByteView(bytes, size));
  }
  ConstByteView view(uint32_t offset, uint32_t size) const { return ConstByteView(bytes, sizeof(bytes)).subview(offset).first(size); }
};

AgxResourceCounts counts_of(uint64_t uniform, uint64_t texture, cs::SamplerStates sampler, uint64_t preshader) {
  AgxResourceCounts counts;
  counts.uniform_halves = static_cast<uint32_t>(uniform);
  counts.texture_states = static_cast<uint32_t>(texture);
  counts.sampler_states = sampler;
  counts.preshader_registers = static_cast<uint32_t>(preshader);
  return counts;
}

// Decodes the VDM block at `address` whose first word is `word0`; false if it is malformed.
bool decode_vdm(Reader& reader, uint64_t address, uint32_t word0, AgxStreamBlock* block) {
  switch (block_type(word0)) {
    case kVdmPpp: {
      cs::PPPState value;
      if (!reader.fetch(address, 8) || !cs::unpack(reader.view(0, 8), &value)) [[unlikely]] return false;
      block->kind = AgxBlockKind::PppState;
      block->bytes = 8;
      block->target = value.pointer_hi << 32 | value.pointer_lo;
      block->ppp_words = static_cast<uint32_t>(value.size_words);
      return block->ppp_words != 0 && (block->target & 3) == 0;
    }
    case kVdmBarrier:
      block->kind = AgxBlockKind::VdmBarrier;
      block->bytes = 4;
      return true;
    case kVdmState: {
      cs::VDMState header;
      if (!reader.fetch(address, 4) || !cs::unpack(reader.view(0, 4), &header)) [[unlikely]] return false;
      const bool vs0 = header.vertex_shader_word_0_present, vs1 = header.vertex_shader_word_1_present;
      if (vs0 != vs1) [[unlikely]] return false;   // the writer always binds both words
      uint32_t words = 1 + header.restart_index_present + vs0 + vs1 + header.vertex_outputs_present + header.tessellation_present +
                       header.vertex_unknown_present + header.tessellation_scale_present;
      uint32_t bytes = words * 4;
      if (!header.tessellation_scale_present && bytes % 8 != 0) bytes += 4;
      if ((word0 & 0x1fffff40u) != 0) [[unlikely]] return false;   // bits other than the presence bits and the type
      if (!reader.fetch(address, bytes)) [[unlikely]] return false;
      AgxVdmStateUpdate& state = block->state;
      uint32_t offset = 4;
      if (header.restart_index_present) {
        state.has_restart_index = true;
        state.restart_index = read_word(reader.view(0, bytes), offset);
        offset += 4;
      }
      if (vs0) {
        cs::VDMStateVertexShaderWord0 w0;
        cs::VDMStateVertexShaderWord1 w1;
        if (!cs::unpack(reader.view(offset, 4), &w0) || !cs::unpack(reader.view(offset + 4, 4), &w1)) [[unlikely]] return false;
        state.has_vertex_shader = true;
        state.counts = counts_of(w0.uniform_register_count, w0.texture_state_register_count, w0.sampler_state_register_count,
                                 w0.preshader_register_count);
        state.pipeline = w1.pipeline;
        offset += 8;
      }
      if (header.vertex_outputs_present) {
        cs::VDMStateVertexOutputs outputs;
        if (!cs::unpack(reader.view(offset, 4), &outputs)) [[unlikely]] return false;
        state.has_outputs = true;
        state.output_count = static_cast<uint32_t>(outputs.output_count_1);
        offset += 4;
      }
      if (header.tessellation_present) {
        if (!cs::unpack(reader.view(offset, 4), &state.tessellation)) [[unlikely]] return false;
        state.has_tessellation = true;
        offset += 4;
      }
      if (header.vertex_unknown_present) {
        if (!cs::unpack(reader.view(offset, 4), &state.vertex_unknown)) [[unlikely]] return false;
        state.has_vertex_unknown = true;
        offset += 4;
      }
      if (header.tessellation_scale_present) {
        state.has_tessellation_scale = true;
        state.tessellation_scale = read_word(reader.view(0, bytes), offset) & 0xffff;
      }
      block->kind = AgxBlockKind::VdmState;
      block->bytes = bytes;
      return true;
    }
    case kVdmIndexList: {
      cs::IndexList header;
      if ((word0 & (kIndexListUnk1Present | kIndexListUnk2Present)) != 0) [[unlikely]] return false;   // words of unknown length
      if (!reader.fetch(address, 4) || !cs::unpack(reader.view(0, 4), &header)) [[unlikely]] return false;
      if (!cs::is_defined(header.primitive) || !cs::is_defined(header.index_size) || (word0 & (1u << 28)) != 0) [[unlikely]] return false;
      const uint32_t bytes = 4 + 4 * header.index_buffer_present + 4 * header.index_count_present + 4 * header.instance_count_present +
                             4 * header.start_present + 8 * header.indirect_buffer_present + 4 * header.index_buffer_size_present;
      if (!reader.fetch(address, bytes)) [[unlikely]] return false;
      AgxDraw& draw = block->draw;
      ConstByteView all = reader.view(0, bytes);
      uint32_t offset = 4;
      draw.primitive = header.primitive;
      draw.index_size = header.index_size;
      draw.restart = header.restart_enable;
      draw.indexed = header.index_buffer_present;
      if (header.index_buffer_present) {
        draw.index_buffer = header.index_buffer_hi << 32 | read_word(all, offset);
        offset += 4;
      }
      draw.count = header.index_count_present ? read_word(all, offset) : 0;
      offset += 4 * header.index_count_present;
      draw.instances = header.instance_count_present ? read_word(all, offset) : 0;
      offset += 4 * header.instance_count_present;
      draw.start = header.start_present ? read_word(all, offset) : 0;
      offset += 4 * header.start_present;
      if (header.indirect_buffer_present) {
        cs::IndexListIndirectBuffer indirect;
        if (!cs::unpack(all.subview(offset).first(8), &indirect)) [[unlikely]] return false;
        draw.indirect = true;
        draw.indirect_buffer = indirect.address_hi << 32 | indirect.address_lo;
        offset += 8;
      }
      if (header.index_buffer_size_present) draw.index_buffer_bytes = read_word(all, offset) << 2;
      // A draw is either direct (count, instances and start) or indirect, never a mix.
      const bool direct = header.index_count_present && header.instance_count_present && header.start_present;
      const bool none = !header.index_count_present && !header.instance_count_present && !header.start_present;
      if (!(direct ^ draw.indirect) || !(direct || none) || header.index_buffer_present != header.index_buffer_size_present) [[unlikely]]
        return false;
      block->kind = AgxBlockKind::IndexList;
      block->bytes = bytes;
      return true;
    }
    case kVdmLink: {
      cs::VDMStreamLink link;
      if (!reader.fetch(address, 8) || !cs::unpack(reader.view(0, 8), &link)) [[unlikely]] return false;
      block->kind = AgxBlockKind::Link;
      block->bytes = 8;
      block->target = link.target_hi << 32 | link.target_lo;
      block->with_return = link.with_return;
      return (block->target & 3) == 0;
    }
    case kVdmTerminate: {
      // The word then seven zero words: the VDM reads ahead past the terminate, so the padding must be there and zero.
      if (!reader.fetch(address, kAgxVdmTerminateBytes)) [[unlikely]] return false;
      for (uint32_t offset = 4; offset < kAgxVdmTerminateBytes; offset += 4)
        if (read_word(reader.view(0, kAgxVdmTerminateBytes), offset) != 0) [[unlikely]] return false;
      block->kind = AgxBlockKind::Terminate;
      block->bytes = kAgxVdmTerminateBytes;
      return (word0 & 0x1fffffffu) == 0;
    }
    case kVdmTessellate:   // emitted by no driver; the order and length of its optional words are unverified (Agx.md 10.3)
    default:
      return false;
  }
}

bool decode_cdm(Reader& reader, uint64_t address, uint32_t word0, bool g14x, AgxStreamBlock* block) {
  switch (block_type(word0)) {
    case kCdmLaunch: {
      cs::CDMLaunchWord0 w0;
      if (!reader.fetch(address, 4) || !cs::unpack(reader.view(0, 4), &w0) || !cs::is_defined(w0.mode)) [[unlikely]] return false;
      const uint32_t extra = g14x ? 8 : 0;
      const uint32_t bytes = 8 + extra + (w0.mode == cs::CDMMode::kDirect ? 24 : w0.mode == cs::CDMMode::kIndirectGlobal ? 20 : 8);
      if (!reader.fetch(address, bytes)) [[unlikely]] return false;
      ConstByteView all = reader.view(0, bytes);
      cs::CDMLaunchWord1 w1;
      if (!cs::unpack(all.subview(4).first(4), &w1)) [[unlikely]] return false;
      if (g14x) {
        cs::CDMUnkG14X unk;
        if (!cs::unpack(all.subview(8).first(8), &unk)) [[unlikely]] return false;
      }
      AgxCdmLaunch& launch = block->launch;
      launch.counts = counts_of(w0.uniform_register_count, w0.texture_state_register_count, w0.sampler_state_register_count,
                                w0.preshader_register_count);
      launch.mode = w0.mode;
      launch.pipeline = w1.pipeline;
      launch.g14x = g14x;
      uint32_t offset = 8 + extra;
      if (w0.mode == cs::CDMMode::kDirect) {
        for (uint32_t i = 0; i < 3; ++i) launch.global[i] = read_word(all, offset + 4 * i);
        offset += 12;
      } else {
        cs::CDMIndirect indirect;
        if (!cs::unpack(all.subview(offset).first(8), &indirect)) [[unlikely]] return false;
        launch.indirect = indirect.address_hi << 32 | indirect.address_lo;
        offset += 8;
      }
      if (w0.mode != cs::CDMMode::kIndirectLocal)
        for (uint32_t i = 0; i < 3; ++i) launch.local[i] = read_word(all, offset + 4 * i);
      block->kind = AgxBlockKind::Launch;
      block->bytes = bytes;
      return true;
    }
    case kCdmLink: {
      cs::CDMStreamLink link;
      if (!reader.fetch(address, 8) || !cs::unpack(reader.view(0, 8), &link)) [[unlikely]] return false;
      block->kind = AgxBlockKind::Link;
      block->bytes = 8;
      block->target = link.target_hi << 32 | link.target_lo;
      block->with_return = link.with_return;
      return (block->target & 3) == 0;
    }
    case kCdmTerminate:
      if (!reader.fetch(address, kAgxCdmTerminateBytes) || read_word(reader.view(0, 8), 4) != 0) [[unlikely]] return false;
      block->kind = AgxBlockKind::Terminate;
      block->bytes = kAgxCdmTerminateBytes;
      return (word0 & 0x1fffffffu) == 0;
    case kCdmBarrier:
      block->kind = AgxBlockKind::CdmBarrier;
      block->bytes = 4;
      return true;
    case kCdmReturn:
      if (!reader.fetch(address, 8)) [[unlikely]] return false;
      block->kind = AgxBlockKind::CdmReturn;
      block->bytes = 8;
      return true;
    default:
      return false;
  }
}

}  // namespace

Status agx_walk_stream_impl(const IAgxStreamReader& memory, AgxDataMaster master, uint64_t start, const AgxWalkLimits& limits,
                            bool (*visit)(void* context, const AgxStreamBlock& block), void* context) {
  Reader reader{memory};
  uint64_t stack[kAgxMaxStreamDepth] = {};
  uint32_t depth = 0;
  uint64_t address = start;
  for (uint32_t count = 0; count < limits.max_blocks; ++count) {
    if ((address & 3) != 0 || !reader.fetch(address, 4)) [[unlikely]] return Status::Invalid;
    const uint32_t word0 = read_word(reader.view(0, 4), 0);
    AgxStreamBlock block{};
    block.address = address;
    block.word0 = word0;
    const bool ok = master == AgxDataMaster::Vdm ? decode_vdm(reader, address, word0, &block)
                                                 : decode_cdm(reader, address, word0, limits.g14x, &block);
    if (!ok) [[unlikely]] return Status::Invalid;
    if (!visit(context, block)) [[unlikely]] return Status::Invalid;
    const bool returns = (block.kind == AgxBlockKind::VdmBarrier && (word0 & kVdmBarrierReturns) != 0) ||
                         block.kind == AgxBlockKind::CdmReturn;
    if (block.kind == AgxBlockKind::Terminate) return Status::Ok;
    if (block.kind == AgxBlockKind::Link) {
      if (block.with_return) {
        if (depth == kAgxMaxStreamDepth) [[unlikely]] return Status::Invalid;
        stack[depth++] = address + 8;
      }
      address = block.target;
    } else if (returns) {
      if (depth == 0) [[unlikely]] return Status::Invalid;
      address = stack[--depth];
    } else {
      address += block.bytes;
    }
  }
  return Status::Invalid;   // no terminate within the block budget
}

}  // namespace hardware::agx
