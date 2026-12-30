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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xQueries.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePacketTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xStateEmit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xStateRegisters.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_navi1x {

namespace {

namespace g10 = amd_core::packet::pm4_gfx10;
namespace ev = st::en::VgtEventType;
namespace pm4 = amd_core::pm4;
using amd_core::AmdCorePm4Writer;

static_assert(g10::event_write::kOpcode == 0x46 && g10::release_mem::kOpcode == 0x49 && g10::strmout_buffer_update::kOpcode == 0x34,
              "11.13 opcodes");
static_assert(ev::kZpassDone == 21 && ev::kSamplePipelinestat == 30 && ev::kSoVgtstreamoutFlush == 31 &&
                  ev::kSampleStreamoutstats == 32 && ev::kSampleStreamoutstats1 == 1 && ev::kSampleStreamoutstats3 == 3 &&
                  ev::kBottomOfPipeTs == 40,
              "11.13 event numbers");
static_assert(st::kDbCountControl == 0x028004 && st::kCpStrmoutCntl == 0x0300FC && st::kVgtStrmoutBufferSize0 == 0x028AD0 &&
                  st::kVgtStrmoutVtxStride0 == 0x028AD4 && st::kVgtStrmoutBufferSize1 == 0x028AE0 &&
                  st::kVgtStrmoutConfig + 4 == st::kVgtStrmoutBufferConfig,
              "11.13 registers");

constexpr uint64_t kAddressLimit = uint64_t{1} << 48;
constexpr uint32_t kTimestampEventIndex = 5;
constexpr uint32_t kBufferRegisterStride = 16;   // VGT_STRMOUT_BUFFER_SIZE_i / _VTX_STRIDE_i: 16 bytes per buffer
constexpr uint32_t kMaxStrideBytes = 4 * ((1u << 10) - 1);

uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

bool address_ok(uint64_t address, uint64_t alignment) { return address < kAddressLimit && (address & (alignment - 1)) == 0; }

// Checks the room for `words` words; refuses the writer when the request is invalid or does not fit. True: write the packet.
bool begin(AmdCorePm4Writer& writer, bool valid, uint32_t words) {
  if (!writer.ok()) [[unlikely]] return false;
  if (!valid || writer.room() < words) [[unlikely]] {
    writer.refuse();
    return false;
  }
  return true;
}

void put_event(AmdCorePm4Writer& writer, uint32_t type, uint32_t index) {
  writer.word(pm4::type3_header(g10::event_write::kOpcode, 0));
  writer.word(g10::event_write::kEventType.place(type) | g10::event_write::kEventIndex.place(index));
}

void put_sample_event(AmdCorePm4Writer& writer, uint32_t type, uint32_t index, uint64_t address) {
  writer.word(pm4::type3_header(g10::event_write::kOpcode, kSampleEventWords - 2));
  writer.word(g10::event_write::kEventType.place(type) | g10::event_write::kEventIndex.place(index));
  writer.word(lo(address));
  writer.word(hi(address));
}

bool binding_valid(const StreamoutBinding& b) {
  if (!b.bound) return true;
  const bool aligned = ((b.offset | b.size | b.stride) & 3u) == 0;
  const bool fits = b.size <= 0xFFFFFFFFu - b.offset;
  const bool stride = b.stride <= kMaxStrideBytes;
  const bool filled = !b.append || address_ok(b.filled_size_address, 4);
  return aligned & fits & stride & filled;
}

// Every binding valid, an address for the filled size of every bound buffer (the end stores it), and no stream naming a buffer that is
// not bound.
bool setup_valid(const StreamoutSetup& setup, bool need_filled_address) {
  uint32_t bound = 0;
  for (uint32_t i = 0; i < kStreamoutBuffers; ++i) {
    const StreamoutBinding& b = setup.buffers[i];
    if (!binding_valid(b)) [[unlikely]] return false;
    if (need_filled_address && b.bound && !address_ok(b.filled_size_address, 4)) [[unlikely]] return false;
    bound |= uint32_t{b.bound} << i;
  }
  for (uint8_t mask : setup.stream_buffers) {
    if ((mask & ~bound) != 0) [[unlikely]] return false;
  }
  return true;
}

uint32_t bound_count(const StreamoutSetup& setup) {
  uint32_t n = 0;
  for (const StreamoutBinding& b : setup.buffers) n += b.bound;
  return n;
}

uint32_t buffer_size_register(uint32_t i) { return st::kVgtStrmoutBufferSize0 + i * kBufferRegisterStride; }

// The two-register SET_CONTEXT_REG of VGT_STRMOUT_BUFFER_SIZE_i and _VTX_STRIDE_i (2 + 2 words), the single one of the size (2 + 1).
constexpr uint32_t kBufferRegistersWords = 4, kBufferSizeWords = 3, kConfigWords = 4;

void put_flush(AmdCorePm4Writer& writer) {
  writer.write_register(st::dword_index(st::kCpStrmoutCntl), 0, amd_core::CpEngine::kMe, false);
  put_event(writer, ev::kSoVgtstreamoutFlush, 0);
  writer.wait_register(st::dword_index(st::kCpStrmoutCntl), 1, st::kCpStrmoutCntl_OffsetUpdateDone.mask(), amd_core::WaitFunction::kEqual,
                       kStreamoutFlushPollInterval);
}

void put_buffer_update(AmdCorePm4Writer& writer, uint32_t control, uint64_t destination, uint32_t word4, uint32_t word5) {
  writer.word(pm4::type3_header(g10::strmout_buffer_update::kOpcode, kStrmoutBufferUpdateWords - 2));
  writer.word(control);
  writer.word(lo(destination));
  writer.word(hi(destination));
  writer.word(word4);
  writer.word(word5);
}

uint64_t read64(ByteReader& in) { return in.le64(); }

}  // namespace

// --- sampling events ----------------------------------------------------------------------------------------------------------------

Optional<uint32_t> sample_event_index(uint32_t type) {
  if (type == ev::kZpassDone) return 1u;
  if (type == ev::kSamplePipelinestat) return 2u;
  if (type == ev::kSampleStreamoutstats || (type >= ev::kSampleStreamoutstats1 && type <= ev::kSampleStreamoutstats3)) return 3u;
  return {};
}

void emit_sample_event(AmdCorePm4Writer& writer, DispatchQueue queue, uint32_t type, uint64_t address) {
  const Optional<uint32_t> index = sample_event_index(type);
  if (!begin(writer, index.has_value() && queue == DispatchQueue::kGraphics && address_ok(address, 8), kSampleEventWords)) [[unlikely]] {
    return;
  }
  put_sample_event(writer, type, *index, address);
}

// --- occlusion queries ------------------------------------------------------------------------------------------------------------------

Optional<uint32_t> db_count_control(const OcclusionState& s) {
  const bool power_of_two = s.samples != 0 && (s.samples & (s.samples - 1)) == 0;
  if (!power_of_two || s.samples > 16 || (s.conservative && s.exact)) [[unlikely]] return {};
  if (!s.active) return 0u;
  const uint32_t rate = static_cast<uint32_t>(__builtin_ctz(s.samples));
  const bool perfect = s.exact || !s.depth_test || (!s.depth_write && !s.colour_write);
  return st::kDbCountControl_ZpassEnable.place(1) | st::kDbCountControl_SliceEvenEnable.place(1) |
         st::kDbCountControl_SliceOddEnable.place(1) | st::kDbCountControl_SampleRate.place(rate) |
         st::kDbCountControl_PerfectZpassCounts.place(perfect) | st::kDbCountControl_DisableConservativeZpassCounts.place(!s.conservative);
}

uint32_t occlusion_buffer_bytes(uint32_t render_backends) {
  return render_backends <= kMaxRenderBackends ? render_backends * kOcclusionPairBytes : 0u;
}

bool preset_occlusion_buffer(ArrayView<uint8_t> buffer, uint32_t render_backends, uint32_t enabled_mask) {
  const uint32_t bytes = occlusion_buffer_bytes(render_backends);
  const uint64_t valid_mask = (uint64_t{1} << render_backends) - 1;
  if (bytes == 0 || buffer.size() < bytes || (enabled_mask & ~valid_mask) != 0) [[unlikely]] return false;
  ByteWriter out(buffer.first(bytes));
  for (uint32_t rb = 0; rb < render_backends; ++rb) {
    const uint64_t value = (enabled_mask >> rb & 1u) != 0 ? 0 : kOcclusionWritten;
    out.le64(value);
    out.le64(value);
  }
  return out.ok();
}

void emit_occlusion_begin(AmdCorePm4Writer& writer, uint64_t buffer_address) {
  emit_sample_event(writer, DispatchQueue::kGraphics, ev::kZpassDone, buffer_address);
}

void emit_occlusion_end(AmdCorePm4Writer& writer, uint64_t buffer_address) {
  if (buffer_address >= kAddressLimit) [[unlikely]] {
    writer.refuse();
    return;
  }
  emit_sample_event(writer, DispatchQueue::kGraphics, ev::kZpassDone, buffer_address + kOcclusionEndOffset);
}

Optional<uint64_t> occlusion_result(ArrayView<const uint8_t> buffer, uint32_t render_backends) {
  const uint32_t bytes = occlusion_buffer_bytes(render_backends);
  if (bytes == 0 || buffer.size() < bytes) [[unlikely]] return {};
  ByteReader in(buffer.first(bytes));
  uint64_t sum = 0;
  uint64_t written = kOcclusionWritten;
  for (uint32_t rb = 0; rb < render_backends; ++rb) {
    const uint64_t begin_value = read64(in);
    const uint64_t end_value = read64(in);
    written &= begin_value & end_value;
    sum += (end_value & ~kOcclusionWritten) - (begin_value & ~kOcclusionWritten);
  }
  // Not an error: the backends have not all written yet (the caller polls).
  if (written == 0) return {};
  return sum;
}

// --- pipeline statistics ----------------------------------------------------------------------------------------------------------------

void emit_pipeline_statistics(AmdCorePm4Writer& writer, uint64_t address) {
  emit_sample_event(writer, DispatchQueue::kGraphics, ev::kSamplePipelinestat, address);
}

Optional<PipelineStatistics> pipeline_statistics_result(ArrayView<const uint8_t> buffer, uint64_t begin_offset, uint64_t end_offset,
                                                        bool ngg) {
  ArrayView<const uint8_t> begin_bytes, end_bytes;
  if (!buffer.try_subview(begin_offset, kPipelineStatBytes, &begin_bytes) || !buffer.try_subview(end_offset, kPipelineStatBytes, &end_bytes))
      [[unlikely]] {
    return {};
  }
  ByteReader b(begin_bytes), e(end_bytes);
  PipelineStatistics result;
  result.valid_mask = ((1u << kPipelineStatCount) - 1) & ~(ngg ? kNggUncountedStats : 0u);
  for (uint32_t i = 0; i < kPipelineStatCount; ++i) {
    const uint64_t delta = read64(e) - read64(b);
    result.counter[i] = (result.valid_mask >> i & 1u) != 0 ? delta : 0;
  }
  return result;
}

// --- timestamps ---------------------------------------------------------------------------------------------------------------------

void emit_timestamp(AmdCorePm4Writer& writer, uint64_t address) {
  if (!begin(writer, address_ok(address, 8), kTimestampWords)) [[unlikely]] return;
  writer.word(pm4::type3_header(g10::release_mem::kOpcode, kTimestampWords - 2));
  writer.word(ev::kBottomOfPipeTs << g10::release_mem::kEventTypeShift | kTimestampEventIndex << g10::release_mem::kEventIndexShift);
  // DATA_SEL timestamp, INT_SEL 0 (none), DST_SEL 0 (memory).
  writer.word(kReleaseMemDataSelTimestamp << g10::release_mem::kDataSelShift);
  writer.word(lo(address));
  writer.word(hi(address));
  writer.word(0);
  writer.word(0);
  writer.word(0);
}

// --- streamout ----------------------------------------------------------------------------------------------------------------------

Optional<StreamoutConfig> streamout_config(const StreamoutSetup& setup) {
  if (!setup_valid(setup, false)) [[unlikely]] return {};
  uint32_t buffer_config = 0;
  for (uint32_t n = 0; n < kStreams; ++n) buffer_config |= uint32_t{setup.stream_buffers[n]} << (4 * n);
  const bool enabled = buffer_config != 0 || setup.primitives_generated_query;
  StreamoutConfig c;
  c.strmout_config = st::kVgtStrmoutConfig_Streamout0En.place(enabled) | st::kVgtStrmoutConfig_Streamout1En.place(enabled) |
                     st::kVgtStrmoutConfig_Streamout2En.place(enabled) | st::kVgtStrmoutConfig_Streamout3En.place(enabled) |
                     st::kVgtStrmoutConfig_RastStream.place(0);
  c.buffer_config = buffer_config;
  return c;
}

void emit_streamout_flush(AmdCorePm4Writer& writer) {
  if (!begin(writer, true, kStreamoutFlushWords)) [[unlikely]] return;
  put_flush(writer);
}

Optional<uint32_t> streamout_begin_words(const StreamoutSetup& setup) {
  if (!setup_valid(setup, false)) [[unlikely]] return {};
  return kStreamoutFlushWords + bound_count(setup) * (kBufferRegistersWords + kStrmoutBufferUpdateWords) + kConfigWords;
}

Optional<uint32_t> streamout_end_words(const StreamoutSetup& setup) {
  if (!setup_valid(setup, true)) [[unlikely]] return {};
  return kStreamoutFlushWords + bound_count(setup) * (kStrmoutBufferUpdateWords + kBufferSizeWords);
}

void emit_streamout_begin(AmdCorePm4Writer& writer, const StreamoutSetup& setup) {
  const Optional<uint32_t> words = streamout_begin_words(setup);
  const Optional<StreamoutConfig> config = streamout_config(setup);
  if (!begin(writer, words.has_value() && config.has_value(), words ? *words : 0u)) [[unlikely]] return;
  put_flush(writer);
  for (uint32_t i = 0; i < kStreamoutBuffers; ++i) {
    const StreamoutBinding& b = setup.buffers[i];
    if (!b.bound) continue;
    const RegisterValue registers[] = {{buffer_size_register(i), (b.offset + b.size) / 4},
                                       {buffer_size_register(i) + 4, st::kVgtStrmoutVtxStride0_Stride.place(b.stride / 4)}};
    emit_state(writer, ArrayView<const RegisterValue>(registers));
    if (b.append) {
      put_buffer_update(writer, strmout_update_control(i, StrmoutOffsetSource::kMemory, false, true), 0, lo(b.filled_size_address),
                        hi(b.filled_size_address));
    } else {
      put_buffer_update(writer, strmout_update_control(i, StrmoutOffsetSource::kPacket, false, true), 0, b.offset / 4, 0);
    }
  }
  const RegisterValue enables[] = {{st::kVgtStrmoutConfig, config->strmout_config}, {st::kVgtStrmoutBufferConfig, config->buffer_config}};
  emit_state(writer, ArrayView<const RegisterValue>(enables));
}

void emit_streamout_end(AmdCorePm4Writer& writer, const StreamoutSetup& setup) {
  const Optional<uint32_t> words = streamout_end_words(setup);
  if (!begin(writer, words.has_value(), words ? *words : 0u)) [[unlikely]] return;
  put_flush(writer);
  for (uint32_t i = 0; i < kStreamoutBuffers; ++i) {
    const StreamoutBinding& b = setup.buffers[i];
    if (!b.bound) continue;
    put_buffer_update(writer, strmout_update_control(i, StrmoutOffsetSource::kNone, true, false), b.filled_size_address, 0, 0);
    emit_state(writer, buffer_size_register(i), 0);
  }
}

Optional<uint32_t> streamout_stats_event(uint32_t stream) {
  constexpr uint32_t kEvents[kStreams] = {ev::kSampleStreamoutstats, ev::kSampleStreamoutstats1, ev::kSampleStreamoutstats2,
                                          ev::kSampleStreamoutstats3};
  if (stream >= kStreams) [[unlikely]] return {};
  return kEvents[stream];
}

void emit_streamout_statistics(AmdCorePm4Writer& writer, uint32_t stream, uint64_t address) {
  const Optional<uint32_t> event = streamout_stats_event(stream);
  if (!event) [[unlikely]] {
    writer.refuse();
    return;
  }
  emit_sample_event(writer, DispatchQueue::kGraphics, *event, address);
}

Optional<StreamoutStatistics> streamout_statistics_result(ArrayView<const uint8_t> buffer, uint64_t offset) {
  ArrayView<const uint8_t> pair;
  if (!buffer.try_subview(offset, 2 * kStreamoutStatsBytes, &pair)) [[unlikely]] return {};
  ByteReader in(pair);
  const uint64_t written_begin = read64(in), needed_begin = read64(in);
  const uint64_t written_end = read64(in), needed_end = read64(in);
  StreamoutStatistics s;
  s.primitives_written = written_end - written_begin;
  s.primitives_needed = needed_end - needed_begin;
  return s;
}

}  // namespace hardware::amd_navi1x
