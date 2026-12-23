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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dJob.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dTiling.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::vc4_v3d {

const char* job_error_name(JobError error) {
  switch (error) {
    case JobError::None: return "none";
    case JobError::BadArguments: return "bad arguments";
    case JobError::NoBinSlot: return "no binner slot";
    case JobError::JobMemoryTooSmall: return "job memory too small";
    case JobError::BadBufferIndex: return "bad buffer index";
    case JobError::BclTruncated: return "binning list truncated";
    case JobError::BclBadPacket: return "packet not allowed in a binning list";
    case JobError::BclDuplicateConfig: return "second binning configuration";
    case JobError::BclStartBeforeConfig: return "START_TILE_BINNING before the configuration";
    case JobError::BclMissingConfig: return "no binning configuration and start";
    case JobError::BclBadConfig: return "bad binning configuration";
    case JobError::BclTooManyTiles: return "tile state data array too large";
    case JobError::BclBadShaderState: return "bad GL_SHADER_STATE";
    case JobError::BclTooManyShaderStates: return "more shader states than records";
    case JobError::BclDrawBeforeBinning: return "draw before binning started";
    case JobError::BclDrawBeforeShaderState: return "draw before a shader state";
    case JobError::BclBadPrimitive: return "bad primitive mode or index size";
    case JobError::BclNoIndexBuffer: return "indexed draw without an index buffer";
    case JobError::BclBadIndexRange: return "indices outside the index buffer";
    case JobError::BclArrayOverflow: return "array draw overflows";
    case JobError::BclBadEnd: return "binning list does not end in INCREMENT_SEMAPHORE, FLUSH";
    case JobError::RecordTruncated: return "shader records truncated";
    case JobError::NotShaderBuffer: return "shader not in a validated shader buffer";
    case JobError::BadShaderOffset: return "shader code offset not 0";
    case JobError::ThreadingMismatch: return "fragment shader threading flag mismatch";
    case JobError::ThreadedVertexShader: return "threaded vertex or coordinate shader";
    case JobError::UniformsTruncated: return "uniforms truncated";
    case JobError::BadTexture: return "bad texture access";
    case JobError::BadAttribute: return "attribute outside its buffer";
    case JobError::BadSurface: return "bad render surface";
    case JobError::BadTileRange: return "bad tile range";
    case JobError::NoWriteSurface: return "no write surface";
    case JobError::AddressOverflow: return "address overflow";
    case JobError::OutOfMemory: return "out of memory";
  }
  return "unknown";
}

uint32_t texture_type_bytes(uint32_t type) {
  // Section 10.6: RGBA8888, RGBX8888, RGBA32R take 4; RGBA4444, RGBA5551, RGB565, LUMALPHA, S16F, S16 take 2; LUMINANCE, ALPHA, S8 take 1; ETC1 8
  // per block. BW1 (12), A4 (13), A1 (14), RGBA64 (15) and YUV422R (17) are rejected.
  static constexpr uint8_t kBytes[18] = {4, 4, 2, 2, 2, 1, 1, 2, 8, 2, 1, 2, 0, 0, 0, 0, 4, 0};
  return type < 18 ? kBytes[type] : 0u;
}

namespace {

constexpr uint64_t align16(uint64_t v) { return (v + 15) & ~uint64_t{15}; }
constexpr uint64_t align4k(uint64_t v) { return (v + 4095) & ~uint64_t{4095}; }

bool read32(ConstByteView view, uint64_t offset, uint32_t* out) {
  if (offset > view.size() || view.size() - offset < 4) [[unlikely]] return false;
  *out = uint32_t{view[offset]} | uint32_t{view[offset + 1]} << 8 | uint32_t{view[offset + 2]} << 16 | uint32_t{view[offset + 3]} << 24;
  return true;
}
bool write32(ByteView view, uint64_t offset, uint32_t value) {
  if (offset > view.size() || view.size() - offset < 4) [[unlikely]] return false;
  for (uint32_t i = 0; i < 4; ++i) view[offset + i] = static_cast<uint8_t>(value >> (8 * i));
  return true;
}
// bus + offset as a 32-bit bus address, if it fits.
bool relocate(uint32_t bus, uint64_t offset, uint32_t* out) {
  const uint64_t address = uint64_t{bus} + offset;
  if (address > 0xffffffffull) [[unlikely]] return false;
  *out = static_cast<uint32_t>(address);
  return true;
}

struct ShaderState {
  uint32_t payload = 0;   // offset of the copied packet's payload in the job memory
  uint32_t low_bits = 0;  // the client's four bits (attribute count, extended)
  uint32_t attributes = 0;
  bool extended = false;
  uint32_t max_index = 0;
};

constexpr uint32_t record_bytes(const ShaderState& state) { return state.extended ? 100 + 4 * state.attributes : 36 + 8 * state.attributes; }

const Vc4V3dJobBuffer* buffer_at(const Vc4V3dSubmit& submit, uint32_t index) {
  return index < submit.buffers.size() ? &submit.buffers[index] : nullptr;
}

// The packets a binning list may hold (10.6).
constexpr bool bcl_allowed(uint8_t code) {
  switch (code) {
    case packet::kHalt: case packet::kNop: case packet::kFlush: case packet::kFlushAll: case packet::kStartTileBinning:
    case packet::kIncrementSemaphore: case packet::kGlIndexedPrimitive: case packet::kGlArrayPrimitive: case packet::kPrimitiveListFormat:
    case packet::kGlShaderState: case packet::kConfigurationBits: case packet::kFlatShadeFlags: case packet::kPointSize: case packet::kLineWidth:
    case packet::kRhtXBoundary: case packet::kDepthOffset: case packet::kClipWindow: case packet::kViewportOffset: case packet::kClipperXyScaling:
    case packet::kClipperZScaling: case packet::kTileBinningModeConfig: case packet::kGemHandles:
      return true;
    default:
      return false;
  }
}

class JobValidator {
 public:
  JobValidator(allocators::IAllocator& allocator, const Vc4V3dSubmit& submit, ByteView memory, uint32_t bus, const Vc4V3dBinSlot* slot,
               Vc4V3dValidatedJob& out)
      : submit_(submit), memory_(memory), bus_(bus), slot_(slot), out_(out), states_(allocator) {}

  JobError run() {
    if ((submit_.flags & ~uint32_t{0xf}) != 0 || submit_.width == 0 || submit_.height == 0 || submit_.width > kMaxRenderExtent ||
        submit_.height > kMaxRenderExtent) [[unlikely]]
      return JobError::BadArguments;
    const uint64_t bound = job_memory_bound(submit_);
    if (bound == 0) [[unlikely]] return JobError::BadArguments;
    if (memory_.size() < bound) [[unlikely]] return JobError::JobMemoryTooSmall;
    if (uint64_t{bus_} + memory_.size() > 0x100000000ull) [[unlikely]] return JobError::AddressOverflow;
    JobError error = JobError::None;
    if (!submit_.bin_cl.empty()) {
      if (!slot_ || slot_->memory.size() < kBinSlotBytes) [[unlikely]] return JobError::NoBinSlot;
      error = binning_list();
      if (error != JobError::None) [[unlikely]] return error;
    }
    error = records();
    if (error != JobError::None) [[unlikely]] return error;
    error = render_setup();
    if (error != JobError::None) [[unlikely]] return error;
    out_.used_bytes = static_cast<uint32_t>(cursor_);
    out_.records = static_cast<uint32_t>(states_.count());
    return JobError::None;
  }

 private:
  // ---- The binning list ----

  JobError binning_list() {
    const ConstByteView in = submit_.bin_cl;
    uint64_t at = 0, copied = 0;
    uint8_t last = 0xff, before_last = 0xff;
    bool config = false, started = false, have_handles = false;
    uint32_t handle0 = 0;
    while (at < in.size()) {
      const uint8_t code = in[at];
      if (!bcl_allowed(code)) [[unlikely]] return JobError::BclBadPacket;
      const uint8_t length = packet_length(code);
      if (in.size() - at < length) [[unlikely]] return JobError::BclTruncated;
      const ConstByteView payload = in.subview(at + 1, length - 1u);
      at += length;
      if (code == packet::kGemHandles) {   // consumed, not copied (Packets.md note 12)
        handle0 = static_cast<uint32_t>(packet_field_get(payload, packet::kGemHandles_Buffer0));
        have_handles = true;
        continue;
      }
      ByteView copy = memory_.subview(copied, length);   // inside: the bound covers the whole list
      (void)copy.copy_from(in.subview(at - length, length));
      ByteView out_payload = copy.subview(1);
      const uint64_t payload_offset = copied + 1;
      copied += length;
      before_last = last;
      last = code;
      switch (code) {
        case packet::kTileBinningModeConfig: {
          if (config) [[unlikely]] return JobError::BclDuplicateConfig;
          config = true;
          const JobError error = binning_config(payload, out_payload);
          if (error != JobError::None) [[unlikely]] return error;
          break;
        }
        case packet::kStartTileBinning:
          if (!config) [[unlikely]] return JobError::BclStartBeforeConfig;
          started = true;
          break;
        case packet::kGlShaderState: {
          const uint32_t word = static_cast<uint32_t>(packet_field_get(payload, packet::Field{0, 32}));
          if ((word & ~uint32_t{0xf}) != 0) [[unlikely]] return JobError::BclBadShaderState;
          if (states_.count() >= submit_.shader_rec_count) [[unlikely]] return JobError::BclTooManyShaderStates;
          ShaderState state;
          state.payload = static_cast<uint32_t>(payload_offset);
          state.low_bits = word;
          state.attributes = (word & 7) == 0 ? 8 : (word & 7);
          state.extended = (word & 8) != 0;
          if (!states_.push_back(state)) [[unlikely]] return JobError::OutOfMemory;
          break;
        }
        case packet::kGlIndexedPrimitive:
        case packet::kGlArrayPrimitive: {
          if (!started) [[unlikely]] return JobError::BclDrawBeforeBinning;
          if (states_.count() == 0) [[unlikely]] return JobError::BclDrawBeforeShaderState;
          const JobError error = code == packet::kGlIndexedPrimitive ? indexed_draw(payload, out_payload, have_handles, handle0) : array_draw(payload);
          if (error != JobError::None) [[unlikely]] return error;
          ++out_.draws;
          break;
        }
        default:
          break;
      }
      if (code == packet::kHalt) break;   // parsing stops at HALT
    }
    if (!config || !started) [[unlikely]] return JobError::BclMissingConfig;
    if (last != packet::kFlush || before_last != packet::kIncrementSemaphore) [[unlikely]] return JobError::BclBadEnd;
    out_.bcl_bytes = static_cast<uint32_t>(copied);
    out_.bcl_start = bus_;
    out_.bcl_end = bus_ + static_cast<uint32_t>(copied);
    cursor_ = copied;
    return JobError::None;
  }

  // The kernel's rewrite of TILE_BINNING_MODE_CONFIG: TSDA at the slot's start (zeroed), tile allocation after it to the slot's end, the flags forced.
  JobError binning_config(ConstByteView payload, ByteView out) {
    const uint32_t width = static_cast<uint32_t>(packet_field_get(payload, packet::kTileBinningModeConfig_WidthInTiles));
    const uint32_t height = static_cast<uint32_t>(packet_field_get(payload, packet::kTileBinningModeConfig_HeightInTiles));
    const uint32_t flags = static_cast<uint32_t>(packet_field_get(payload, packet::Field{112, 8}));
    if (width == 0 || height == 0 || (flags & (kBinDoubleBuffer | kBin64BitColor)) != 0) [[unlikely]] return JobError::BclBadConfig;
    const uint64_t tsda = align4k(uint64_t{48} * width * height);
    if (tsda >= kBinSlotBytes) [[unlikely]] return JobError::BclTooManyTiles;
    slot_->memory.first(tsda).fill(0);
    const uint8_t forced = static_cast<uint8_t>((flags & kBinMsaa4x) | kBinAutoInitTsda | kBinInitialBlock32 | kBinBlock128);
    const uint32_t tile_alloc = slot_->bus + static_cast<uint32_t>(tsda);
    bool ok = packet_field_set(out, packet::kTileBinningModeConfig_TileAllocationMemoryAddress, tile_alloc);
    ok &= packet_field_set(out, packet::kTileBinningModeConfig_TileAllocationMemorySize, kBinSlotBytes - tsda);
    ok &= packet_field_set(out, packet::kTileBinningModeConfig_TileStateDataArrayAddress, slot_->bus);
    ok &= packet_field_set(out, packet::Field{112, 8}, forced);
    if (!ok) [[unlikely]] return JobError::BclBadConfig;
    out_.bin_tiles_x = static_cast<uint8_t>(width);
    out_.bin_tiles_y = static_cast<uint8_t>(height);
    out_.bin_msaa = (flags & kBinMsaa4x) != 0;
    tile_alloc_base_ = tile_alloc;
    return JobError::None;
  }

  JobError indexed_draw(ConstByteView payload, ByteView out, bool have_handles, uint32_t handle0) {
    const uint32_t mode = static_cast<uint32_t>(packet_field_get(payload, packet::kGlIndexedPrimitive_PrimitiveMode));
    const uint32_t type = static_cast<uint32_t>(packet_field_get(payload, packet::kGlIndexedPrimitive_IndexType));
    if (mode > packet::kGlIndexedPrimitive_PrimitiveMode_TriangleFan || type > packet::kGlIndexedPrimitive_IndexType_V16Bit) [[unlikely]] return JobError::BclBadPrimitive;
    if (!have_handles) [[unlikely]] return JobError::BclNoIndexBuffer;
    const Vc4V3dJobBuffer* buffer = buffer_at(submit_, handle0);
    if (!buffer) [[unlikely]] return JobError::BadBufferIndex;
    const uint32_t index_bytes = type == 0 ? 1 : 2;
    const uint32_t offset = static_cast<uint32_t>(packet_field_get(payload, packet::kGlIndexedPrimitive_AddressOfIndicesList));
    const uint32_t length = static_cast<uint32_t>(packet_field_get(payload, packet::kGlIndexedPrimitive_Length));
    if (offset > buffer->bytes || (buffer->bytes - offset) / index_bytes < length) [[unlikely]] return JobError::BclBadIndexRange;
    uint32_t address = 0;
    if (!relocate(buffer->bus, offset, &address)) [[unlikely]] return JobError::AddressOverflow;
    if (!packet_field_set(out, packet::kGlIndexedPrimitive_AddressOfIndicesList, address)) [[unlikely]] return JobError::BclBadPacket;
    const uint32_t max_index = static_cast<uint32_t>(packet_field_get(payload, packet::kGlIndexedPrimitive_MaximumIndex));
    ShaderState& state = states_[states_.count() - 1];
    state.max_index = max_index > state.max_index ? max_index : state.max_index;
    return JobError::None;
  }

  JobError array_draw(ConstByteView payload) {
    const uint32_t mode = static_cast<uint32_t>(packet_field_get(payload, packet::kGlArrayPrimitive_PrimitiveMode));
    if (mode > packet::kGlIndexedPrimitive_PrimitiveMode_TriangleFan) [[unlikely]] return JobError::BclBadPrimitive;
    const uint64_t length = packet_field_get(payload, packet::kGlArrayPrimitive_Length);
    const uint64_t first = packet_field_get(payload, packet::kGlArrayPrimitive_IndexOfFirstVertex);
    if (length == 0) return JobError::None;   // nothing is fetched
    const uint64_t max_index = first + length - 1;
    if (max_index > 0xffffffffull) [[unlikely]] return JobError::BclArrayOverflow;
    ShaderState& state = states_[states_.count() - 1];
    state.max_index = static_cast<uint32_t>(max_index) > state.max_index ? static_cast<uint32_t>(max_index) : state.max_index;
    return JobError::None;
  }

  // ---- Shader records and uniform streams ----

  JobError records() {
    // Records at align(bcl, 16), each on a 16-byte boundary; the uniform streams after the last record.
    uint64_t record_at = align16(cursor_);
    uint64_t streams = record_at;
    for (const ShaderState& state : states_) streams = align16(streams) + record_bytes(state);
    streams = align16(streams);
    uniform_at_ = streams;
    uint64_t user_records = 0;   // read position in submit.shader_rec
    uint64_t user_uniforms = 0;  // read position in submit.uniforms
    for (ShaderState& state : states_) {
      record_at = align16(record_at);
      const uint32_t handles = 3 + state.attributes;
      const uint32_t bytes = record_bytes(state);
      if (submit_.shader_rec.size() < user_records || submit_.shader_rec.size() - user_records < uint64_t{handles} * 4 + bytes) [[unlikely]]
        return JobError::RecordTruncated;
      uint32_t index[3 + 8] = {};
      for (uint32_t i = 0; i < handles; ++i) (void)read32(submit_.shader_rec, user_records + 4u * i, &index[i]);
      user_records += uint64_t{handles} * 4;
      ByteView record = memory_.subview(record_at, bytes);
      (void)record.copy_from(submit_.shader_rec.subview(user_records, bytes));
      user_records += bytes;
      uint32_t record_bus = 0;
      if (!relocate(bus_, record_at, &record_bus)) [[unlikely]] return JobError::AddressOverflow;
      if (!write32(memory_, state.payload, record_bus | state.low_bits)) [[unlikely]] return JobError::BclBadShaderState;

      // FS, VS, CS: code at bytes 4, 16, 28 and uniforms at 8, 20, 32.
      static constexpr uint32_t kCode[3] = {4, 16, 28}, kUniforms[3] = {8, 20, 32};
      for (uint32_t s = 0; s < 3; ++s) {
        const Vc4V3dJobBuffer* buffer = buffer_at(submit_, index[s]);
        if (!buffer) [[unlikely]] return JobError::BadBufferIndex;
        if (!buffer->shader) [[unlikely]] return JobError::NotShaderBuffer;
        uint32_t code_offset = 0;
        (void)read32(record, kCode[s], &code_offset);
        if (code_offset != 0) [[unlikely]] return JobError::BadShaderOffset;
        const bool single_threaded = (record[0] & 1) != 0;
        if (s == 0 && buffer->shader->threaded == single_threaded) [[unlikely]] return JobError::ThreadingMismatch;
        if (s != 0 && buffer->shader->threaded) [[unlikely]] return JobError::ThreadedVertexShader;
        uint32_t code_bus = 0;
        if (!relocate(buffer->bus, buffer->shader_offset, &code_bus)) [[unlikely]] return JobError::AddressOverflow;
        (void)write32(record, kCode[s], code_bus);
        uint32_t stream_bus = 0;
        const JobError error = uniform_stream(*buffer->shader, &user_uniforms, &stream_bus);
        if (error != JobError::None) [[unlikely]] return error;
        (void)write32(record, kUniforms[s], stream_bus);
      }

      // Attributes: record i at 36 + 8i; in the extended form a stride word at 100 + 4i supplies bits 31:8.
      for (uint32_t i = 0; i < state.attributes; ++i) {
        const Vc4V3dJobBuffer* buffer = buffer_at(submit_, index[3 + i]);
        if (!buffer) [[unlikely]] return JobError::BadBufferIndex;
        const uint32_t at = 36 + 8 * i;
        uint32_t offset = 0;
        (void)read32(record, at, &offset);
        const uint64_t size = uint64_t{record[at + 4]} + 1;
        uint64_t stride = record[at + 5];
        if (state.extended) {
          uint32_t wide = 0;
          (void)read32(record, 100 + 4 * i, &wide);
          stride |= wide & ~uint32_t{0xff};
        }
        if (offset > buffer->bytes || size > buffer->bytes - offset) [[unlikely]] return JobError::BadAttribute;
        if (stride != 0 && (buffer->bytes - offset - size) / stride < state.max_index) [[unlikely]] return JobError::BadAttribute;
        uint32_t address = 0;
        if (!relocate(buffer->bus, offset, &address)) [[unlikely]] return JobError::AddressOverflow;
        (void)write32(record, at, address);
      }
      record_at += bytes;
    }
    cursor_ = uniform_at_;
    return JobError::None;
  }

  // One shader's stream: its texture buffer indices, then its uniforms (copied, then the textures relocated and the reset slots filled).
  JobError uniform_stream(const Vc4V3dValidatedShader& shader, uint64_t* user_at, uint32_t* stream_bus) {
    const uint64_t samples = shader.samples.count();
    const uint64_t need = samples * 4 + shader.uniforms_src_size;
    if (submit_.uniforms.size() < *user_at || submit_.uniforms.size() - *user_at < need) [[unlikely]] return JobError::UniformsTruncated;
    const uint64_t indices_at = *user_at;
    *user_at += need;
    ByteView stream = memory_.subview(uniform_at_, shader.uniforms_size);
    (void)stream.first(shader.uniforms_src_size).copy_from(submit_.uniforms.subview(indices_at + samples * 4, shader.uniforms_src_size));
    stream.subview(shader.uniforms_src_size).fill(0);
    if (!relocate(bus_, uniform_at_, stream_bus)) [[unlikely]] return JobError::AddressOverflow;
    for (uint64_t i = 0; i < samples; ++i) {
      uint32_t index = 0;
      (void)read32(submit_.uniforms, indices_at + 4 * i, &index);
      const Vc4V3dJobBuffer* buffer = buffer_at(submit_, index);
      if (!buffer) [[unlikely]] return JobError::BadBufferIndex;
      const JobError error = texture(shader.samples[i], *buffer, stream);
      if (error != JobError::None) [[unlikely]] return error;
    }
    for (uint32_t offset : shader.uniform_resets)
      if (!write32(stream, offset, *stream_bus)) [[unlikely]] return JobError::UniformsTruncated;
    uniform_at_ += shader.uniforms_size;
    return JobError::None;
  }

  JobError texture(const Vc4V3dTextureSample& sample, const Vc4V3dJobBuffer& buffer, ByteView stream) {
    uint32_t p[4] = {};
    for (uint32_t i = 0; i < sample.params && i < 4; ++i)
      if (!read32(stream, sample.p_offset[i], &p[i])) [[unlikely]] return JobError::UniformsTruncated;
    if (sample.direct) {
      // The base offset and the clamp limit: base <= size - 4, limit <= size - base - 4.
      if (buffer.bytes < 4 || p[0] > buffer.bytes - 4 || p[1] > buffer.bytes - p[0] - 4) [[unlikely]] return JobError::BadTexture;
      uint32_t address = 0;
      if (!relocate(buffer.bus, p[0], &address)) [[unlikely]] return JobError::AddressOverflow;
      (void)write32(stream, sample.p_offset[0], address);
      return JobError::None;
    }
    if (sample.params < 2) [[unlikely]] return JobError::BadTexture;
    const uint32_t type = ((p[0] >> 4) & 0xf) | ((p[1] >> 31) << 4);
    const uint32_t cpp = texture_type_bytes(type);
    if (cpp == 0) [[unlikely]] return JobError::BadTexture;
    const bool cube = (p[0] >> 9) & 1;
    const uint32_t levels = p[0] & 0xf;
    const uint64_t offset = p[0] & 0xfffff000u;
    uint32_t width = (p[1] >> 8) & 0x7ff, height = (p[1] >> 20) & 0x7ff;
    width = width ? width : 2048;
    height = height ? height : 2048;
    uint64_t cube_stride = 0;
    bool have_stride = false;
    for (uint32_t i = 2; i < sample.params; ++i) {
      if ((p[i] >> 30) != 1) continue;
      if (have_stride) [[unlikely]] return JobError::BadTexture;   // at most once
      have_stride = true;
      cube_stride = p[i] & 0x3ffff000u;
    }
    if (cube && !have_stride) [[unlikely]] return JobError::BadTexture;
    if (!cube) cube_stride = 0;
    if ((buffer.bus & 0xfff) != 0) [[unlikely]] return JobError::BadTexture;

    const bool etc1 = type == kTextureEtc1, raster = type == kTextureRgba32R;
    auto level_bytes = [&](uint32_t level) -> Optional<uint64_t> {
      const uint32_t w = element_extent(level_extent(width, level, LevelRule::Kernel), etc1);
      const uint32_t h = element_extent(level_extent(height, level, LevelRule::Kernel), etc1);
      Layout layout = Layout::Raster;
      if (!raster) {
        const Optional<Layout> tiled = tiled_level_layout(cpp, w, h);
        if (!tiled.has_value()) [[unlikely]] return {};
        layout = tiled.value();
      }
      const Optional<LevelSize> size = layout_size(layout, cpp, w, h);
      if (!size.has_value()) [[unlikely]] return {};
      return size.value().bytes;
    };
    const Optional<uint64_t> base = level_bytes(0);
    if (!base.has_value()) [[unlikely]] return JobError::BadTexture;
    if (offset + 5 * cube_stride + base.value() > buffer.bytes) [[unlikely]] return JobError::BadTexture;
    uint64_t below = offset;
    for (uint32_t level = 1; level <= levels; ++level) {
      const Optional<uint64_t> size = level_bytes(level);
      if (!size.has_value() || size.value() > below) [[unlikely]] return JobError::BadTexture;
      below -= size.value();
    }
    uint32_t address = 0;
    if (!relocate(buffer.bus, offset, &address)) [[unlikely]] return JobError::AddressOverflow;
    (void)write32(stream, sample.p_offset[0], address | (p[0] & 0xfffu));
    return JobError::None;
  }

  // ---- Render setup ----

  enum class SurfaceKind : uint8_t { ColorRead, ZsRead, ZsWrite, ColorWrite, Msaa };

  JobError surface(const Vc4V3dSubmitSurface& in, SurfaceKind kind, RenderSurface* out, uint32_t tile_pixels) {
    out->present = false;
    if (in.hindex == kNoSurface) return JobError::None;
    const Vc4V3dJobBuffer* buffer = buffer_at(submit_, in.hindex);
    if (!buffer) [[unlikely]] return JobError::BadBufferIndex;
    if ((in.offset & 0xf) != 0 || in.offset > buffer->bytes) [[unlikely]] return JobError::BadSurface;
    const bool reads = kind == SurfaceKind::ColorRead || kind == SurfaceKind::ZsRead;
    if ((in.flags & ~(reads ? kSurfaceReadIsFullRes : 0u)) != 0) [[unlikely]] return JobError::BadSurface;
    const bool full_res = kind == SurfaceKind::Msaa || (in.flags & kSurfaceReadIsFullRes) != 0;
    uint64_t bytes = 0;
    if (full_res) {
      if (in.bits != 0) [[unlikely]] return JobError::BadSurface;   // a full-resolution surface carries no load/store bits
      const Optional<uint64_t> last_tile = msaa_bounds_bytes(submit_.width, submit_.max_x_tile, submit_.max_y_tile);
      if (!last_tile.has_value()) [[unlikely]] return JobError::BadSurface;
      bytes = last_tile.value() + kMsaaTileBytes;   // the last tile's whole image
    } else if (kind == SurfaceKind::ColorWrite) {
      // The rendering-mode flags: only memory format, colour format, 4x MSAA and 4x decimate.
      constexpr uint16_t kAllowed = kRenderMsaa4x | (3u << kRenderColorFormatShift) | (3u << kRenderDecimateShift) | (3u << kRenderMemoryFormatShift);
      if ((in.bits & ~kAllowed) != 0) [[unlikely]] return JobError::BadSurface;
      const uint32_t decimate = (in.bits >> kRenderDecimateShift) & 3, format = (in.bits >> kRenderColorFormatShift) & 3;
      const uint32_t layout = (in.bits >> kRenderMemoryFormatShift) & 3;
      if (decimate > 1 || format > kRenderColorBgr565 || layout > static_cast<uint32_t>(Layout::Lt)) [[unlikely]] return JobError::BadSurface;
      const uint32_t cpp = format == kRenderColorRgba8888 ? 4 : 2;
      const Optional<LevelSize> size = layout_size(static_cast<Layout>(layout), cpp, submit_.width, submit_.height);
      if (!size.has_value()) [[unlikely]] return JobError::BadSurface;
      bytes = size.value().bytes;
    } else {
      // A general load/store: only the buffer, tiling and pixel-format fields; Z/stencil 4 bytes with format 0; colour 565 or 8888.
      constexpr uint16_t kAllowed = 0x7 | (3u << 4) | (3u << 8);
      if ((in.bits & ~kAllowed) != 0) [[unlikely]] return JobError::BadSurface;
      const uint32_t which = in.bits & 7, layout = (in.bits >> 4) & 3, format = (in.bits >> 8) & 3;
      const bool color = kind == SurfaceKind::ColorRead;
      if (which != (color ? kGeneralBufferColor : kGeneralBufferZStencil) || layout > static_cast<uint32_t>(Layout::Lt)) [[unlikely]]
        return JobError::BadSurface;
      if (!color && format != 0) [[unlikely]] return JobError::BadSurface;
      if (color && format > packet::kStoreTileBufferGeneral_PixelColorFormat_Bgr565NoDither) [[unlikely]] return JobError::BadSurface;
      const uint32_t cpp = (color && format != packet::kStoreTileBufferGeneral_PixelColorFormat_Rgba8888) ? 2 : 4;
      const Optional<LevelSize> size = layout_size(static_cast<Layout>(layout), cpp, submit_.width, submit_.height);
      if (!size.has_value()) [[unlikely]] return JobError::BadSurface;
      bytes = size.value().bytes;
    }
    (void)tile_pixels;
    if (bytes > buffer->bytes - in.offset) [[unlikely]] return JobError::BadSurface;
    uint32_t address = 0;
    if (!relocate(buffer->bus, in.offset, &address)) [[unlikely]] return JobError::AddressOverflow;
    out->present = true;
    out->address = address;
    out->bits = kind == SurfaceKind::Msaa ? 0 : in.bits;
    out->full_res = reads && full_res;
    return JobError::None;
  }

  JobError render_setup() {
    RenderFrame& f = out_.frame;
    f = RenderFrame{};
    f.width = submit_.width;
    f.height = submit_.height;
    f.min_x_tile = submit_.min_x_tile;
    f.min_y_tile = submit_.min_y_tile;
    f.max_x_tile = submit_.max_x_tile;
    f.max_y_tile = submit_.max_y_tile;
    const bool msaa = submit_.color_write.hindex != kNoSurface && (submit_.color_write.bits & kRenderMsaa4x) != 0;
    const uint32_t tile_pixels = msaa ? 32 : 64;
    if (f.min_x_tile > f.max_x_tile || f.min_y_tile > f.max_y_tile) [[unlikely]] return JobError::BadTileRange;
    if (f.max_x_tile >= (f.width + tile_pixels - 1) / tile_pixels || f.max_y_tile >= (f.height + tile_pixels - 1) / tile_pixels) [[unlikely]]
      return JobError::BadTileRange;
    if (out_.bcl_bytes != 0 && (f.max_x_tile >= out_.bin_tiles_x || f.max_y_tile >= out_.bin_tiles_y)) [[unlikely]] return JobError::BadTileRange;

    JobError error = surface(submit_.color_read, SurfaceKind::ColorRead, &f.color_read, tile_pixels);
    if (error == JobError::None) error = surface(submit_.zs_read, SurfaceKind::ZsRead, &f.zs_read, tile_pixels);
    if (error == JobError::None) error = surface(submit_.zs_write, SurfaceKind::ZsWrite, &f.zs_write, tile_pixels);
    RenderSurface color_write;
    if (error == JobError::None) error = surface(submit_.color_write, SurfaceKind::ColorWrite, &color_write, tile_pixels);
    if (error == JobError::None) error = surface(submit_.msaa_color_write, SurfaceKind::Msaa, &f.msaa_color_write, tile_pixels);
    if (error == JobError::None) error = surface(submit_.msaa_zs_write, SurfaceKind::Msaa, &f.msaa_zs_write, tile_pixels);
    if (error != JobError::None) [[unlikely]] return error;
    if (!color_write.present && !f.zs_write.present && !f.msaa_color_write.present && !f.msaa_zs_write.present) [[unlikely]]
      return JobError::NoWriteSurface;
    f.color_write = color_write.present;
    f.color_write_address = color_write.address;
    f.mode_flags = color_write.present ? submit_.color_write.bits : 0;
    f.clear = (submit_.flags & kSubmitUseClearColor) != 0;
    f.clear_color[0] = submit_.clear_color[0];
    f.clear_color[1] = submit_.clear_color[1];
    f.clear_z = submit_.clear_z & 0xffffff;
    f.clear_s = submit_.clear_s;
    f.fixed_order = (submit_.flags & kSubmitFixedRclOrder) != 0;
    f.increasing_x = (submit_.flags & kSubmitRclIncreasingX) != 0;
    f.increasing_y = (submit_.flags & kSubmitRclIncreasingY) != 0;
    f.has_bin = out_.bcl_bytes != 0;
    f.tile_alloc_base = tile_alloc_base_;
    f.bin_tiles_x = out_.bin_tiles_x;
    return JobError::None;
  }

  const Vc4V3dSubmit& submit_;
  ByteView memory_;
  uint32_t bus_;
  const Vc4V3dBinSlot* slot_;
  Vc4V3dValidatedJob& out_;
  List<ShaderState> states_;
  uint64_t cursor_ = 0;
  uint64_t uniform_at_ = 0;
  uint32_t tile_alloc_base_ = 0;
};

}  // namespace

uint64_t job_memory_bound(const Vc4V3dSubmit& submit) {
  // The binning list (GEM_HANDLES dropped, so never longer), its alignment, each record on a 16-byte boundary (never longer than the client's
  // indices plus record), each of a record's three streams at most one appended slot longer than the client's uniforms.
  const uint64_t count = submit.shader_rec_count;
  const uint64_t bound = align16(submit.bin_cl.size()) + submit.shader_rec.size() + 16 * count + 16 + submit.uniforms.size() + 12 * count;
  if (submit.bin_cl.size() > 0xffffffffull || submit.shader_rec.size() > 0xffffffffull || submit.uniforms.size() > 0xffffffffull ||
      count > 0xffffffu || bound > 0xffffffffull) [[unlikely]]
    return 0;
  return bound;
}

JobError validate_job(allocators::IAllocator& allocator, const Vc4V3dSubmit& submit, ByteView memory, uint32_t bus, const Vc4V3dBinSlot* slot,
                      Vc4V3dValidatedJob* out) {
  *out = Vc4V3dValidatedJob{};
  JobValidator validator(allocator, submit, memory, bus, slot, *out);
  return validator.run();
}

}  // namespace hardware::vc4_v3d
