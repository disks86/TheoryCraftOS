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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenQueries.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenStateRegisters.hpp"

namespace hardware::amd_evergreen::query {

namespace st = reg::st;
using pm4::kMcAddressMask40;
using pm4::type3;

namespace {

constexpr uint32_t kEventIndexZpass = 1, kEventIndexPipelineStat = 2, kEventIndexStreamoutStats = 3, kEventIndexEos = 6;
// COPY_DW control (R600R700.md 10.2): bit 0 source is memory, bit 1 destination is memory.
constexpr uint32_t kPkt3CopyDw = 0x3B, kCopyDwSourceMemory = 1u << 0;
// VGT_DRAW_INITIATOR SOURCE_SELECT = DI_SRC_SEL_AUTO_INDEX (2; see the status file) and USE_OPAQUE.
constexpr uint32_t kDrawInitiatorAutoIndex = 2;
// WAIT_REG_MEM control: function in bits 2:0, memory space bit 4, PFP engine bit 8.
constexpr uint32_t kWaitFunctionEqual = 3, kWaitFunctionGreaterEqual = 5, kWaitMemorySpace = 1u << 4, kWaitEnginePfp = 1u << 8;
constexpr uint32_t kStreamoutFlushPoll = 4, kAppendFencePoll = 10;
// EVENT_WRITE_EOS data select (dword 3 bits 31:29).
constexpr uint32_t kEosAppendCounter = 0u << 29, kEosGds = 1u << 29, kEosValue = 2u << 29;

constexpr bool address_ok(uint64_t address, uint64_t alignment) {
  return (address & (alignment - 1)) == 0 && address <= kMcAddressMask40;
}
constexpr uint32_t low(uint64_t address) { return static_cast<uint32_t>(address); }
constexpr uint32_t high8(uint64_t address) { return static_cast<uint32_t>(address >> 32) & 0xFF; }

void write_event_address(AmdEvergreenWordWriter& out, uint32_t event, uint32_t index, uint64_t address) {
  out.write(type3(st::kPkt3EventWrite, 3));
  out.write(pm4::event_type(event, index));
  out.write(low(address));
  out.write(high8(address));
}

void write_eop(AmdEvergreenWordWriter& out, uint64_t address, uint32_t data_sel, uint32_t value) {
  out.write(type3(st::kPkt3EventWriteEop, 5));
  out.write(pm4::event_type(kEventBottomOfPipeTs, kEopTimestampEventIndex));
  out.write(low(address));
  out.write(high8(address) | data_sel);
  out.write(value);
  out.write(0);
}

void write_eos(AmdEvergreenWordWriter& out, bool compute, uint64_t address, uint32_t data_sel, uint32_t data) {
  out.write(type3(st::kPkt3EventWriteEos, 4));
  out.write(pm4::event_type(compute ? kEventCsDone : kEventPsDone, kEventIndexEos));
  out.write(low(address));
  out.write(high8(address) | data_sel);
  out.write(data);
}

void write_context_reg(AmdEvergreenWordWriter& out, uint32_t reg, uint32_t value) {
  out.write(type3(st::kPkt3SetContextReg, 2));
  out.write((reg - st::kEvergreenContextRegOffset) >> 2);
  out.write(value);
}

void write_buffer_update(AmdEvergreenWordWriter& out, uint32_t control, uint64_t store_address, uint32_t operand_low,
                         uint32_t operand_high) {
  out.write(type3(st::kPkt3StrmoutBufferUpdate, 5));
  out.write(control);
  out.write(low(store_address));
  out.write(high8(store_address));
  out.write(operand_low);
  out.write(operand_high);
}

constexpr uint32_t buffer_update_control(uint32_t buffer, OffsetSource source, bool store) {
  return (buffer << 8) | (static_cast<uint32_t>(source) << 1) | (store ? 1u : 0u);
}

// The 32-bit fence dword at 64-bit word `word` of a block (low half; the GPU writes it little-endian).
constexpr bool fence_at(ArrayView<const uint64_t> block, uint64_t word) {
  return word < block.size() && static_cast<uint32_t>(block[word]) == kQueryFenceValue;
}

}  // namespace

// --- occlusion ------------------------------------------------------------------------------------------------------------------

bool init_occlusion_block(ArrayView<uint64_t> block, uint32_t backends, uint32_t disabled_rb_mask) {
  if (backends == 0 || backends > kMaxBackends || block.size() < occlusion_block_words64(backends)) [[unlikely]] return false;
  for (uint64_t& word : block.first(occlusion_block_words64(backends))) word = 0;
  for (uint32_t rb = 0; rb < backends; ++rb) {
    const uint64_t mark = ((disabled_rb_mask >> rb) & 1u) != 0 ? kResultValidBit : 0;
    block[2 * rb] = mark;
    block[2 * rb + 1] = mark;
  }
  return true;
}

bool emit_occlusion_begin(AmdEvergreenWordWriter& out, uint64_t block_address) {
  if (!address_ok(block_address, 8) || out.room() < kOcclusionBeginWords) [[unlikely]] return false;
  write_event_address(out, kEventZpassDone, kEventIndexZpass, block_address);
  return true;
}

bool emit_occlusion_end(AmdEvergreenWordWriter& out, uint64_t block_address, uint32_t backends) {
  if (backends == 0 || backends > kMaxBackends) [[unlikely]] return false;
  if (!address_ok(block_address, 8) || block_address > kMcAddressMask40 + 1 - occlusion_block_bytes(backends)) [[unlikely]]
    return false;
  if (out.room() < kOcclusionEndWords) [[unlikely]] return false;
  write_event_address(out, kEventZpassDone, kEventIndexZpass, block_address + 8);
  write_eop(out, block_address + uint64_t{backends} * 16, kEopDataSel32, kQueryFenceValue);
  return true;
}

bool occlusion_block_complete(ArrayView<const uint64_t> block, uint32_t backends) {
  return backends != 0 && backends <= kMaxBackends && fence_at(block, uint64_t{backends} * 2);
}

bool accumulate_occlusion(ArrayView<const uint64_t> block, uint32_t backends, uint64_t* samples) {
  if (!occlusion_block_complete(block, backends)) [[unlikely]] return false;
  uint64_t sum = 0;
  for (uint32_t rb = 0; rb < backends; ++rb) {
    const uint64_t begin = block[2 * rb], end = block[2 * rb + 1];
    const bool valid = ((begin & end) & kResultValidBit) != 0;
    const uint64_t delta = (end & ~kResultValidBit) - (begin & ~kResultValidBit);
    sum += valid ? delta : 0;
  }
  *samples += sum;
  return true;
}

// --- timers ---------------------------------------------------------------------------------------------------------------------

bool emit_timer_sample(AmdEvergreenWordWriter& out, uint64_t address) {
  if (!address_ok(address, 8) || out.room() < kTimerSampleWords) [[unlikely]] return false;
  write_eop(out, address, kEopDataSelCounter64, 0);
  return true;
}

bool emit_query_fence(AmdEvergreenWordWriter& out, uint64_t address) {
  if (!address_ok(address, 4) || out.room() < kQueryFenceWords) [[unlikely]] return false;
  write_eop(out, address, kEopDataSel32, kQueryFenceValue);
  return true;
}

bool emit_time_elapsed_begin(AmdEvergreenWordWriter& out, uint64_t block_address) {
  if (block_address > kMcAddressMask40 + 1 - kTimeElapsedBlockBytes) [[unlikely]] return false;
  return emit_timer_sample(out, block_address);
}

bool emit_time_elapsed_end(AmdEvergreenWordWriter& out, uint64_t block_address) {
  if (!address_ok(block_address, 8) || block_address > kMcAddressMask40 + 1 - kTimeElapsedBlockBytes) [[unlikely]] return false;
  if (out.room() < kTimeElapsedEndWords) [[unlikely]] return false;
  write_eop(out, block_address + 8, kEopDataSelCounter64, 0);
  write_eop(out, block_address + 16, kEopDataSel32, kQueryFenceValue);
  return true;
}

bool emit_timestamp(AmdEvergreenWordWriter& out, uint64_t block_address) {
  if (!address_ok(block_address, 8) || block_address > kMcAddressMask40 + 1 - kTimestampBlockBytes) [[unlikely]] return false;
  if (out.room() < kTimestampWords) [[unlikely]] return false;
  write_eop(out, block_address, kEopDataSelCounter64, 0);
  write_eop(out, block_address + 8, kEopDataSel32, kQueryFenceValue);
  return true;
}

bool time_elapsed_ticks(ArrayView<const uint64_t> block, uint64_t* ticks) {
  if (!fence_at(block, 2) || block[1] < block[0]) [[unlikely]] return false;
  *ticks = block[1] - block[0];
  return true;
}

bool timestamp_ticks(ArrayView<const uint64_t> block, uint64_t* ticks) {
  if (!fence_at(block, 1)) [[unlikely]] return false;
  *ticks = block[0];
  return true;
}

uint64_t ticks_to_nanoseconds(uint64_t ticks, uint32_t crystal_khz) {
  if (crystal_khz == 0) [[unlikely]] return 0;
  // ns = ticks x 10^6 / kHz, in 128 bits so that no realistic counter overflows; saturate the rest.
  const unsigned __int128 ns = static_cast<unsigned __int128>(ticks) * 1000000u / crystal_khz;
  return ns > UINT64_MAX ? UINT64_MAX : static_cast<uint64_t>(ns);
}

// --- stream-out statistics ------------------------------------------------------------------------------------------------------

bool emit_streamout_stats_sample(AmdEvergreenWordWriter& out, uint32_t stream, uint64_t address) {
  if (stream >= kStreams || !address_ok(address, 8) || out.room() < kStreamoutStatsSampleWords) [[unlikely]] return false;
  write_event_address(out, streamout_stats_event(stream), kEventIndexStreamoutStats, address);
  return true;
}

bool streamout_stats(ArrayView<const uint64_t> block, StreamoutStats* out) {
  if (block.size() < 4) [[unlikely]] return false;
  const uint64_t begin_written = block[0], begin_needed = block[1], end_written = block[2], end_needed = block[3];
  if (end_written < begin_written || end_needed < begin_needed) [[unlikely]] return false;
  out->primitives_written = end_written - begin_written;
  out->primitives_generated = end_needed - begin_needed;
  out->overflow = out->primitives_written != out->primitives_generated;
  return true;
}

bool streamout_overflow_any(ArrayView<const uint64_t> blocks, bool* overflow) {
  if (blocks.size() < uint64_t{kStreams} * 4) [[unlikely]] return false;
  bool any = false;
  for (uint32_t stream = 0; stream < kStreams; ++stream) {
    StreamoutStats stats;
    if (!streamout_stats(blocks.subview(uint64_t{stream} * 4, 4), &stats)) [[unlikely]] return false;
    any |= stats.overflow;
  }
  *overflow = any;
  return true;
}

// --- pipeline statistics --------------------------------------------------------------------------------------------------------

bool emit_pipeline_stat_begin(AmdEvergreenWordWriter& out, uint64_t block_address) {
  if (!address_ok(block_address, 8) || block_address > kMcAddressMask40 + 1 - kPipelineStatBlockBytes) [[unlikely]] return false;
  if (out.room() < kPipelineStatSampleWords) [[unlikely]] return false;
  write_event_address(out, kEventSamplePipelineStat, kEventIndexPipelineStat, block_address);
  return true;
}

bool emit_pipeline_stat_end(AmdEvergreenWordWriter& out, uint64_t block_address) {
  if (!address_ok(block_address, 8) || block_address > kMcAddressMask40 + 1 - kPipelineStatBlockBytes) [[unlikely]] return false;
  if (out.room() < kPipelineStatEndWords) [[unlikely]] return false;
  write_event_address(out, kEventSamplePipelineStat, kEventIndexPipelineStat, block_address + kPipelineStatEndOffset);
  write_eop(out, block_address + kPipelineStatFenceOffset, kEopDataSel32, kQueryFenceValue);
  return true;
}

void emit_pipeline_stat_counting(AmdEvergreenWordWriter& out, bool start) {
  out.write(type3(st::kPkt3EventWrite, 1));
  out.write(pm4::event_type(start ? kEventPipelineStatStart : kEventPipelineStatStop, 0));
}

bool accumulate_pipeline_stats(ArrayView<const uint64_t> block, ArrayView<uint64_t> out) {
  constexpr uint64_t kEnd = kPipelineStatEndOffset / 8, kFence = kPipelineStatFenceOffset / 8;
  if (out.size() < kPipelineStatCounters || !fence_at(block, kFence)) [[unlikely]] return false;
  bool backwards = false;
  for (uint32_t i = 0; i < kPipelineStatCounters; ++i) backwards |= block[kEnd + i] < block[i];
  if (backwards) [[unlikely]] return false;
  for (uint32_t i = 0; i < kPipelineStatCounters; ++i) out[i] += block[kEnd + i] - block[i];
  return true;
}

// --- predication ----------------------------------------------------------------------------------------------------------------

bool emit_set_predication(AmdEvergreenWordWriter& out, uint64_t address, PredicateOp op, bool draw_visible, bool wait,
                          bool continued) {
  if (static_cast<uint32_t>(op) > 3) [[unlikely]] return false;
  if (op == PredicateOp::Clear ? address != 0 : !address_ok(address, 16)) [[unlikely]] return false;
  if (out.room() < kSetPredicationWords) [[unlikely]] return false;
  out.write(type3(st::kPkt3SetPredication, 2));
  out.write(low(address));
  out.write(high8(address) | (static_cast<uint32_t>(op) << 16) | (draw_visible ? kPredicateDrawVisible : 0) |
            (wait ? 0 : kPredicateHintNoWait) | (continued ? kPredicateContinue : 0));
  return true;
}

bool emit_predicate(AmdEvergreenWordWriter& out, ArrayView<const uint64_t> block_addresses, PredicateOp op, bool render_when_true,
                    bool wait) {
  if (block_addresses.size() == 0 || block_addresses.size() > 0xFFFF || op == PredicateOp::Clear ||
      static_cast<uint32_t>(op) > 3) [[unlikely]]
    return false;
  bool bad = false;
  for (uint64_t address : block_addresses) bad |= !address_ok(address, 16);
  if (bad || out.room() < predicate_words(static_cast<uint32_t>(block_addresses.size()))) [[unlikely]] return false;
  // Stream-out overflow: the hardware's "visible" is "no overflow", so the API's sense is inverted.
  const bool draw_visible = op == PredicateOp::PrimCount ? !render_when_true : render_when_true;
  bool continued = false;
  for (uint64_t address : block_addresses) {
    (void)emit_set_predication(out, address, op, draw_visible, wait, continued);
    continued = true;
  }
  return true;
}

bool emit_predicate_clear(AmdEvergreenWordWriter& out) {
  return emit_set_predication(out, 0, PredicateOp::Clear, false, true, false);
}

// --- stream-out -----------------------------------------------------------------------------------------------------------------

bool build_streamout_buffer(uint32_t buffer, uint64_t address, uint64_t bound_offset, uint64_t bound_size, uint32_t stride_dwords,
                            StateWrites* out) {
  if (buffer >= kStreamoutBuffers || stride_dwords == 0) [[unlikely]] return false;
  if (!address_ok(address, 256) || (bound_offset & 3) != 0 || (bound_size & 3) != 0) [[unlikely]] return false;
  if (bound_offset > (uint64_t{UINT32_MAX} << 2) || bound_size > (uint64_t{UINT32_MAX} << 2) - bound_offset) [[unlikely]]
    return false;
  if (bound_offset + bound_size > kMcAddressMask40 + 1 - address) [[unlikely]] return false;
  const uint32_t reg = st::kVgtStrmoutBufferSize0 + 16 * buffer;
  out->add(reg, static_cast<uint32_t>((bound_offset + bound_size) >> 2));
  out->add(reg + 4, stride_dwords);
  out->add(reg + 8, static_cast<uint32_t>(address >> 8));
  return !out->overflowed();
}

bool build_streamout_enable(uint32_t stream_mask, uint32_t rast_stream, const uint8_t (&stream_buffers)[kStreams],
                            StateWrites* out) {
  if (stream_mask > 0xF || rast_stream >= kStreams) [[unlikely]] return false;
  uint32_t buffer_config = 0;
  bool bad = false;
  for (uint32_t stream = 0; stream < kStreams; ++stream) {
    const uint32_t buffers = stream_buffers[stream];
    bad |= buffers > 0xF;
    bad |= buffers != 0 && ((stream_mask >> stream) & 1u) == 0;
    buffer_config |= (buffers & 0xF) << (4 * stream);
  }
  if (bad) [[unlikely]] return false;
  out->add(st::kVgtStrmoutConfig, stream_mask | st::kVgtStrmoutConfig_RastStream.place(rast_stream));
  out->add(st::kVgtStrmoutBufferConfig, buffer_config);
  return !out->overflowed();
}

bool emit_streamout_start_offset(AmdEvergreenWordWriter& out, uint32_t buffer, uint32_t offset_dwords) {
  if (buffer >= kStreamoutBuffers || out.room() < kStrmoutBufferUpdateWords) [[unlikely]] return false;
  write_buffer_update(out, buffer_update_control(buffer, OffsetSource::Packet, false), 0, offset_dwords, 0);
  return true;
}

bool emit_streamout_start_append(AmdEvergreenWordWriter& out, uint32_t buffer, uint64_t saved_address) {
  if (buffer >= kStreamoutBuffers || !address_ok(saved_address, 4) || saved_address == 0) [[unlikely]] return false;
  if (out.room() < kStrmoutBufferUpdateWords) [[unlikely]] return false;
  write_buffer_update(out, buffer_update_control(buffer, OffsetSource::Memory, false), 0, low(saved_address), high8(saved_address));
  return true;
}

bool emit_streamout_flush(AmdEvergreenWordWriter& out) {
  if (out.room() < kStreamoutFlushWords) [[unlikely]] return false;
  (void)pm4::emit_set_config_reg(out, st::kCpStrmoutCntl, 0);
  out.write(type3(st::kPkt3EventWrite, 1));
  out.write(pm4::event_type(kEventSoVgtStreamoutFlush, 0));
  const uint32_t done = st::kCpStrmoutCntl_OffsetUpdateDone.place(1);
  out.write(type3(st::kPkt3WaitRegMem, 6));
  out.write(kWaitFunctionEqual);   // register space, ME
  out.write(st::kCpStrmoutCntl >> 2);
  out.write(0);
  out.write(done);
  out.write(done);
  out.write(kStreamoutFlushPoll);
  return true;
}

uint32_t streamout_stop_words(uint32_t buffer_mask) {
  const uint32_t buffers = static_cast<uint32_t>(__builtin_popcount(buffer_mask & 0xF));
  return kStreamoutFlushWords + buffers * (kStrmoutBufferUpdateWords + 3);
}

bool emit_streamout_stop(AmdEvergreenWordWriter& out, uint32_t buffer_mask,
                         const uint64_t (&filled_size_addresses)[kStreamoutBuffers]) {
  if (buffer_mask == 0 || buffer_mask > 0xF) [[unlikely]] return false;
  bool bad = false;
  for (uint32_t n = 0; n < kStreamoutBuffers; ++n) {
    const bool used = ((buffer_mask >> n) & 1u) != 0;
    bad |= used && (filled_size_addresses[n] == 0 || !address_ok(filled_size_addresses[n], 4));
  }
  if (bad || out.room() < streamout_stop_words(buffer_mask)) [[unlikely]] return false;
  (void)emit_streamout_flush(out);
  for (uint32_t n = 0; n < kStreamoutBuffers; ++n) {
    if (((buffer_mask >> n) & 1u) == 0) continue;
    write_buffer_update(out, buffer_update_control(n, OffsetSource::None, true), filled_size_addresses[n], 0, 0);
  }
  for (uint32_t n = 0; n < kStreamoutBuffers; ++n) {
    if (((buffer_mask >> n) & 1u) == 0) continue;
    write_context_reg(out, st::kVgtStrmoutBufferSize0 + 16 * n, 0);
  }
  return true;
}

bool emit_draw_auto(AmdEvergreenWordWriter& out, uint32_t stride_dwords, uint64_t filled_size_address, bool predicate) {
  if (stride_dwords == 0 || filled_size_address == 0 || !address_ok(filled_size_address, 4)) [[unlikely]] return false;
  if (out.room() < kDrawAutoWords) [[unlikely]] return false;
  write_context_reg(out, st::kVgtStrmoutDrawOpaqueVertexStride, stride_dwords);
  out.write(type3(kPkt3CopyDw, 5));
  out.write(kCopyDwSourceMemory);
  out.write(low(filled_size_address));
  out.write(high8(filled_size_address));
  out.write(st::kVgtStrmoutDrawOpaqueBufferFilledSize >> 2);
  out.write(0);
  const uint32_t header = type3(st::kPkt3DrawIndexAuto, 2);
  out.write(predicate ? predicated(header) : header);
  out.write(0);
  out.write(st::kVgtDrawInitiator_SourceSelect.place(kDrawInitiatorAutoIndex) | st::kVgtDrawInitiator_UseOpaque.place(1));
  return true;
}

// --- GDS append counters --------------------------------------------------------------------------------------------------------

uint32_t append_counters_load_words(const AmdEvergreenChip& chip, uint32_t counters) {
  if (counters == 0) return 0;
  return chip.cayman_path() ? pm4::kCpDmaGdsLoadWords : counters * pm4::kSetAppendCntWords;
}

bool emit_append_counters_load(AmdEvergreenWordWriter& out, const AmdEvergreenChip& chip, uint32_t first,
                               ArrayView<const uint64_t> counter_addresses) {
  const uint64_t counters = counter_addresses.size();
  if (counters == 0 || first >= kMaxAppendCounters || counters > kMaxAppendCounters - first) [[unlikely]] return false;
  if (out.room() < append_counters_load_words(chip, static_cast<uint32_t>(counters))) [[unlikely]] return false;
  if (chip.cayman_path()) return pm4::emit_cp_dma_gds_load(out, counter_addresses[0], first, static_cast<uint32_t>(counters));
  bool bad = false;
  for (uint64_t address : counter_addresses) bad |= !address_ok(address, 4);
  if (bad) [[unlikely]] return false;
  for (uint32_t i = 0; i < counters; ++i) {
    (void)pm4::emit_set_append_cnt(out, first + i, pm4::AppendSource::Memory, counter_addresses[i]);
  }
  return true;
}

uint32_t append_counters_store_words(const AmdEvergreenChip& chip, uint32_t counters) {
  if (counters == 0) return 0;
  return chip.cayman_path() ? kEosWords : counters * kEosWords;
}

bool emit_append_counters_store(AmdEvergreenWordWriter& out, const AmdEvergreenChip& chip, bool compute, uint32_t first,
                                ArrayView<const uint64_t> counter_addresses) {
  const uint64_t counters = counter_addresses.size();
  if (counters == 0 || first >= kMaxAppendCounters || counters > kMaxAppendCounters - first) [[unlikely]] return false;
  if (out.room() < append_counters_store_words(chip, static_cast<uint32_t>(counters))) [[unlikely]] return false;
  if (chip.cayman_path()) {
    if (!address_ok(counter_addresses[0], 4) || counter_addresses[0] > kMcAddressMask40 + 1 - counters * 4) [[unlikely]]
      return false;
    write_eos(out, compute, counter_addresses[0], kEosGds, first | (static_cast<uint32_t>(counters) << 16));
    return true;
  }
  bool bad = false;
  for (uint64_t address : counter_addresses) bad |= !address_ok(address, 4);
  if (bad) [[unlikely]] return false;
  for (uint32_t i = 0; i < counters; ++i) {
    write_eos(out, compute, counter_addresses[i], kEosAppendCounter, (pm4::kGdsAppendCount0 + 4 * (first + i)) >> 2);
  }
  return true;
}

bool emit_append_counters_fence(AmdEvergreenWordWriter& out, bool compute, uint64_t fence_address, uint32_t value) {
  if (fence_address == 0 || !address_ok(fence_address, 4) || out.room() < kAppendFenceWords) [[unlikely]] return false;
  write_eos(out, compute, fence_address, kEosValue, value);
  out.write(type3(st::kPkt3WaitRegMem, 6));
  out.write(kWaitFunctionGreaterEqual | kWaitMemorySpace | kWaitEnginePfp);
  out.write(low(fence_address));
  out.write(high8(fence_address));
  out.write(value);
  out.write(0xFFFFFFFFu);
  out.write(kAppendFencePoll);
  return true;
}

}  // namespace hardware::amd_evergreen::query
