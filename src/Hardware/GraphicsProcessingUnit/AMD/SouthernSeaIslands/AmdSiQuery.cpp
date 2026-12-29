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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiQuery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiStateRegisters.hpp"

namespace hardware::amd_si {

namespace {

namespace s6 = state::gfx6;
namespace s7 = state::gfx7;
namespace en = state::enums;
namespace r6 = reg::gfx6;
namespace r7 = reg::gfx7;

static_assert(s6::kVgtStrmoutVtxStride0 == s6::kVgtStrmoutBufferSize0 + 4 &&
              s6::kVgtStrmoutBufferSize1 == s6::kVgtStrmoutBufferSize0 + kStreamoutBufferStride);
static_assert(s6::kVgtStrmoutBufferConfig == s6::kVgtStrmoutConfig + 4);

// 11.8 STRMOUT_BUFFER_UPDATE control word.
constexpr uint32_t kStoreFilledSize = 1u << 0;
constexpr uint32_t kOffsetSourceShift = 1;      // bits 2:1
constexpr uint32_t kOffsetFromPacket = 0;
constexpr uint32_t kOffsetFromMemory = 2;
constexpr uint32_t kOffsetNone = 3;
constexpr uint32_t kDataTypeBytes = 1u << 7;
constexpr uint32_t kBufferSelectShift = 8;      // bits 9:8
// COPY_DATA control word (status file: resolved from AMD's PM4 definitions): source select bits 3:0 (1 memory), destination select
// bits 11:8 (0 register), write confirm bit 20.
constexpr uint32_t kCopySourceMemory = 1;
constexpr uint32_t kCopyDestinationRegister = 0u << 8;
constexpr uint32_t kCopyWriteConfirm = 1u << 20;
// 10.4 end-of-pipe word fields.
constexpr uint32_t kDataSelGpuClock = 3u << 29;
// 11.9 SET_PREDICATION word 2.
constexpr uint32_t kPredDrawVisibleShift = 8;
constexpr uint32_t kPredHintShift = 12;
constexpr uint32_t kPredOpShift = 16;
constexpr uint32_t kPredContinueShift = 31;
// 11.9: the valid flag of the RB and VGT counters.
constexpr uint64_t kValid = uint64_t{1} << 63;
constexpr uint32_t kValidHigh = 0x80000000u;

bool fits(const AmdSiPm4Writer& writer, uint32_t words) { return writer.ok() && writer.remaining() >= words; }

uint64_t address_limit(Generation generation) {
  return generation == Generation::Gfx7 ? kGfx7PacketAddressLimit : kGfx6PacketAddressLimit;
}

bool address_ok(const AmdSiPm4Writer& writer, uint64_t address, uint64_t alignment) {
  return (address & (alignment - 1)) == 0 && address < address_limit(writer.generation());
}

uint32_t low(uint64_t v) { return static_cast<uint32_t>(v); }
uint32_t high(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

uint32_t strmout_cntl(Generation generation) { return generation == Generation::Gfx6 ? s6::kCpStrmoutCntl : s7::kCpStrmoutCntl; }

constexpr uint32_t kFlushWords = 3 + 2 + 7;   // CP_STRMOUT_CNTL = 0, the event, WAIT_REG_MEM

void flush(AmdSiPm4Writer& writer) {
  const Generation generation = writer.generation();
  writer.set_register(generation == Generation::Gfx6 ? RegisterRange::Config : RegisterRange::Uconfig, strmout_cntl(generation), 0);
  writer.event_write(en::kVgtEventType_SoVgtstreamoutFlush, kEventIndexOther);
  Pm4WaitRegMem wait;
  wait.function = WaitFunction::Equal;
  wait.memory = false;
  wait.engine = Pm4Engine::Me;
  wait.address = strmout_cntl(generation);
  wait.reference = s6::kCpStrmoutCntl_OffsetUpdateDone.place(1);
  wait.mask = s6::kCpStrmoutCntl_OffsetUpdateDone.mask();
  wait.interval = 4;
  writer.wait_reg_mem(wait);
}

void buffer_update(AmdSiPm4Writer& writer, uint32_t control, uint64_t destination, uint64_t source) {
  const uint32_t body[5] = {control, low(destination), high(destination), low(source), high(source)};
  writer.type3(r6::kPacket3StrmoutBufferUpdate, body);
}

DrawStatus check_buffers(const AmdSiPm4Writer& writer, const StreamoutBuffer (&buffers)[kStreamoutBuffers], bool end) {
  for (const StreamoutBuffer& b : buffers) {
    if (!b.bound) continue;
    if (((b.offset | b.size) & 3) != 0 || b.size > 0xFFFFFFFFu - b.offset ||
        b.stride_words > (s6::kVgtStrmoutVtxStride0_Stride.mask() >> s6::kVgtStrmoutVtxStride0_Stride.shift)) [[unlikely]] {
      return DrawStatus::BadArgument;
    }
    if ((end || b.append) && !address_ok(writer, b.filled_size, 4)) [[unlikely]] return DrawStatus::BadAddress;
  }
  return DrawStatus::Ok;
}

uint32_t bound_count(const StreamoutBuffer (&buffers)[kStreamoutBuffers]) {
  uint32_t n = 0;
  for (const StreamoutBuffer& b : buffers) n += b.bound;
  return n;
}

}  // namespace

// --- 11.8 ---

DrawStatus write_streamout_config(AmdSiPm4Writer& writer, bool active, uint32_t bound_mask, uint32_t rast_stream) {
  if (bound_mask > 0xF || rast_stream > 3) [[unlikely]] return DrawStatus::BadArgument;
  if (!fits(writer, 4)) [[unlikely]] return DrawStatus::NoRoom;
  uint32_t config = s6::kVgtStrmoutConfig_RastStream.place(rast_stream);
  uint32_t buffer_config = 0;
  if (active) {
    config |= s6::kVgtStrmoutConfig_Streamout0En.place(1) | s6::kVgtStrmoutConfig_Streamout1En.place(1) |
              s6::kVgtStrmoutConfig_Streamout2En.place(1) | s6::kVgtStrmoutConfig_Streamout3En.place(1);
    buffer_config = bound_mask | bound_mask << 4 | bound_mask << 8 | bound_mask << 12;
  }
  const uint32_t values[2] = {config, buffer_config};
  writer.set_registers(RegisterRange::Context, s6::kVgtStrmoutConfig, values);
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

DrawStatus write_streamout_flush(AmdSiPm4Writer& writer) {
  if (!fits(writer, kFlushWords)) [[unlikely]] return DrawStatus::NoRoom;
  flush(writer);
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

DrawStatus write_streamout_begin(AmdSiPm4Writer& writer, const StreamoutBuffer (&buffers)[kStreamoutBuffers]) {
  const DrawStatus status = check_buffers(writer, buffers, false);
  if (status != DrawStatus::Ok) [[unlikely]] return status;
  if (!fits(writer, kFlushWords + bound_count(buffers) * (4 + 6))) [[unlikely]] return DrawStatus::NoRoom;
  flush(writer);
  for (uint32_t n = 0; n < kStreamoutBuffers; ++n) {
    const StreamoutBuffer& b = buffers[n];
    if (!b.bound) continue;
    const uint32_t values[2] = {(b.offset + b.size) / 4, s6::kVgtStrmoutVtxStride0_Stride.place(b.stride_words)};
    writer.set_registers(RegisterRange::Context, s6::kVgtStrmoutBufferSize0 + n * kStreamoutBufferStride, values);
    if (b.append) {
      // The saved filled size is in bytes (written by the end with the byte data type), so it is read back as bytes.
      buffer_update(writer, kOffsetFromMemory << kOffsetSourceShift | kDataTypeBytes | n << kBufferSelectShift, 0, b.filled_size);
    } else {
      buffer_update(writer, kOffsetFromPacket << kOffsetSourceShift | n << kBufferSelectShift, 0, b.offset / 4);
    }
  }
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

DrawStatus write_streamout_end(AmdSiPm4Writer& writer, const StreamoutBuffer (&buffers)[kStreamoutBuffers]) {
  const DrawStatus status = check_buffers(writer, buffers, true);
  if (status != DrawStatus::Ok) [[unlikely]] return status;
  if (!fits(writer, kFlushWords + bound_count(buffers) * (6 + 3))) [[unlikely]] return DrawStatus::NoRoom;
  flush(writer);
  for (uint32_t n = 0; n < kStreamoutBuffers; ++n) {
    const StreamoutBuffer& b = buffers[n];
    if (!b.bound) continue;
    buffer_update(writer, kStoreFilledSize | kOffsetNone << kOffsetSourceShift | kDataTypeBytes | n << kBufferSelectShift, b.filled_size, 0);
    // No primitives-written counting while the buffer is unbound.
    writer.set_register(RegisterRange::Context, s6::kVgtStrmoutBufferSize0 + n * kStreamoutBufferStride, 0);
  }
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

DrawStatus write_draw_streamout(AmdSiPm4Writer& writer, Chip chip, uint32_t stride, uint64_t filled_size, const DrawOptions& options) {
  if (stride == 0 || stride > (s6::kVgtStrmoutDrawOpaqueVertexStride_VertexStride.mask() >> s6::kVgtStrmoutDrawOpaqueVertexStride_VertexStride.shift))
      [[unlikely]] {
    return DrawStatus::BadArgument;
  }
  if (!address_ok(writer, filled_size, 4)) [[unlikely]] return DrawStatus::BadAddress;
  const uint32_t draw_words = 3 + (chip == Chip::Hawaii && options.streamout_enabled ? 2 : 0);
  if (!fits(writer, 3 + 6 + 3 + draw_words)) [[unlikely]] return DrawStatus::NoRoom;
  writer.set_register(RegisterRange::Context, s6::kVgtStrmoutDrawOpaqueVertexStride, stride);
  const uint32_t copy[5] = {kCopySourceMemory | kCopyDestinationRegister | kCopyWriteConfirm, low(filled_size), high(filled_size),
                            s6::kVgtStrmoutDrawOpaqueBufferFilledSize >> 2, 0};
  writer.type3(r6::kPacket3CopyData, copy);
  writer.set_register(RegisterRange::Context, s6::kVgtStrmoutDrawOpaqueOffset, 0);
  const DrawStatus draw = write_draw_auto(writer, chip, 0, true, options);
  if (draw != DrawStatus::Ok) [[unlikely]] return draw;
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

// --- 11.9 ---

uint32_t max_render_backends(Chip chip) {
  const Geometry& g = chip_info(chip).geometry;
  return uint32_t{g.shader_engines} * g.rbs_per_se;
}

uint32_t occlusion_slot_bytes(Chip chip) { return 16 * max_render_backends(chip) + 16; }

DrawStatus occlusion_count_control(Generation generation, bool enable, uint32_t samples, uint32_t* value) {
  if (samples == 0 || samples > 16 || (samples & (samples - 1)) != 0) [[unlikely]] return DrawStatus::BadArgument;
  if (!enable) {
    *value = generation == Generation::Gfx6 ? s6::kDbCountControl_ZpassIncrementDisable.place(1) : 0;
    return DrawStatus::Ok;
  }
  uint32_t v = s6::kDbCountControl_PerfectZpassCounts.place(1) | s6::kDbCountControl_SampleRate.place(static_cast<uint32_t>(__builtin_ctz(samples)));
  if (generation == Generation::Gfx7) {
    v |= s7::kDbCountControl_ZpassEnable.place(1) | s7::kDbCountControl_SliceEvenEnable.place(1) | s7::kDbCountControl_SliceOddEnable.place(1);
  }
  *value = v;
  return DrawStatus::Ok;
}

DrawStatus write_occlusion_counting(AmdSiPm4Writer& writer, bool enable, uint32_t samples) {
  uint32_t value = 0;
  const DrawStatus status = occlusion_count_control(writer.generation(), enable, samples, &value);
  if (status != DrawStatus::Ok) [[unlikely]] return status;
  if (!fits(writer, 3)) [[unlikely]] return DrawStatus::NoRoom;
  writer.set_register(RegisterRange::Context, s6::kDbCountControl, value);
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

bool prepare_occlusion_slot(Chip chip, uint32_t enabled_rb_mask, ArrayView<uint32_t> slot) {
  const uint32_t words = occlusion_slot_bytes(chip) / 4;
  if (slot.size() < words) [[unlikely]] return false;
  slot.first(words).fill(0);
  const uint32_t rbs = max_render_backends(chip);
  for (uint32_t rb = 0; rb < rbs; ++rb) {
    if ((enabled_rb_mask >> rb) & 1) continue;
    slot[rb * 4 + 1] = kValidHigh;   // begin, high word
    slot[rb * 4 + 3] = kValidHigh;   // end, high word
  }
  return true;
}

namespace {

DrawStatus event_with_address(AmdSiPm4Writer& writer, uint32_t event, uint32_t index, uint64_t address, uint64_t alignment) {
  if (!address_ok(writer, address, alignment)) [[unlikely]] return DrawStatus::BadAddress;
  if (!fits(writer, 4)) [[unlikely]] return DrawStatus::NoRoom;
  const uint32_t body[3] = {event << r6::kPacket3EventWrite_EventTypeShift | index << r6::kPacket3EventWrite_EventIndexShift, low(address),
                            high(address) & 0xFFFF};
  writer.type3(r6::kPacket3EventWrite, body);
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

uint64_t value64(ArrayView<const uint32_t> words, uint32_t index) { return uint64_t{words[index]} | uint64_t{words[index + 1]} << 32; }

}  // namespace

DrawStatus write_occlusion_sample(AmdSiPm4Writer& writer, uint64_t slot, bool end) {
  if ((slot & 15) != 0) [[unlikely]] return DrawStatus::BadAddress;
  return event_with_address(writer, en::kVgtEventType_ZpassDone, kEventIndexZpassDone, slot + (end ? 8 : 0), 8);
}

bool occlusion_result(Chip chip, ArrayView<const uint32_t> slot, uint64_t* samples) {
  const uint32_t rbs = max_render_backends(chip);
  if (slot.size() < rbs * 4) [[unlikely]] return false;
  uint64_t sum = 0;
  for (uint32_t rb = 0; rb < rbs; ++rb) {
    const uint64_t begin = value64(slot, rb * 4);
    const uint64_t end = value64(slot, rb * 4 + 2);
    if ((begin & end & kValid) == 0) return false;   // not written yet: an ordinary outcome while the query runs
    sum += (end & ~kValid) - (begin & ~kValid);
  }
  *samples = sum;
  return true;
}

DrawStatus write_pipeline_stats_sample(AmdSiPm4Writer& writer, uint64_t slot, bool end) {
  if ((slot & 7) != 0) [[unlikely]] return DrawStatus::BadAddress;
  return event_with_address(writer, en::kVgtEventType_SamplePipelinestat, kEventIndexSamplePipelineStat, slot + (end ? kPipelineStatEndOffset : 0), 8);
}

DrawStatus write_pipeline_stats_enable(AmdSiPm4Writer& writer, bool enable) {
  if (!fits(writer, 2)) [[unlikely]] return DrawStatus::NoRoom;
  writer.event_write(enable ? en::kVgtEventType_PipelinestatStart : en::kVgtEventType_PipelinestatStop, kEventIndexOther);
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

bool pipeline_statistics(ArrayView<const uint64_t> slot, PipelineStatistics* out) {
  if (slot.size() < 2 * kPipelineStatCounters) [[unlikely]] return false;
  uint64_t d[kPipelineStatCounters];
  for (uint32_t i = 0; i < kPipelineStatCounters; ++i) d[i] = slot[kPipelineStatCounters + i] - slot[i];
  *out = {d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7], d[8], d[9], d[10]};
  return true;
}

DrawStatus write_streamout_stats_sample(AmdSiPm4Writer& writer, uint32_t stream, uint64_t slot, bool end) {
  constexpr uint32_t kEvents[kStreamoutBuffers] = {en::kVgtEventType_SampleStreamoutstats, en::kVgtEventType_SampleStreamoutstats1,
                                                    en::kVgtEventType_SampleStreamoutstats2, en::kVgtEventType_SampleStreamoutstats3};
  if (stream >= kStreamoutBuffers) [[unlikely]] return DrawStatus::BadArgument;
  if ((slot & 7) != 0) [[unlikely]] return DrawStatus::BadAddress;
  return event_with_address(writer, kEvents[stream], kEventIndexSampleStreamoutStats, slot + (end ? 16 : 0), 8);
}

bool streamout_statistics(ArrayView<const uint64_t> slot, StreamoutStatistics* out) {
  if (slot.size() < 4) [[unlikely]] return false;
  if ((slot[0] & slot[1] & slot[2] & slot[3] & kValid) == 0) return false;   // not written yet
  out->generated = (slot[2] & ~kValid) - (slot[0] & ~kValid);
  out->written = (slot[3] & ~kValid) - (slot[1] & ~kValid);
  out->overflow = out->generated != out->written;
  return true;
}

DrawStatus write_timestamp(AmdSiPm4Writer& writer, RingKind ring, uint64_t address) {
  const Generation generation = writer.generation();
  if (!address_ok(writer, address, 8)) [[unlikely]] return DrawStatus::BadAddress;
  const uint32_t event = en::kVgtEventType_BottomOfPipeTs | kEventIndexEndOfPipe << r6::kPacket3EventWrite_EventIndexShift;
  const bool release_mem = generation == Generation::Gfx7 && ring == RingKind::Compute;
  if (!fits(writer, release_mem ? 7 : 6)) [[unlikely]] return DrawStatus::NoRoom;
  if (release_mem) {
    const uint32_t body[6] = {event, kDataSelGpuClock, low(address), high(address) & 0xFFFF, 0, 0};
    writer.type3(r7::kPacket3ReleaseMem, body);
  } else {
    const uint32_t high_mask = generation == Generation::Gfx6 ? 0xFF : 0xFFFF;
    const uint32_t body[5] = {event, low(address), (high(address) & high_mask) | kDataSelGpuClock, 0, 0};
    writer.type3(r6::kPacket3EventWriteEop, body);
  }
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

DrawStatus write_set_predication(AmdSiPm4Writer& writer, const Predication& predication) {
  const uint32_t op = static_cast<uint32_t>(predication.op);
  if (op > 3) [[unlikely]] return DrawStatus::BadArgument;
  const uint64_t address = predication.op == PredicationOp::Clear ? 0 : predication.address;
  if ((address & 15) != 0 || address >= kGfx6PacketAddressLimit) [[unlikely]] return DrawStatus::BadAddress;
  if (!fits(writer, 3)) [[unlikely]] return DrawStatus::NoRoom;
  const uint32_t body[2] = {low(address), (high(address) & 0xFF) | uint32_t{predication.draw_if_visible} << kPredDrawVisibleShift |
                                              uint32_t{!predication.wait} << kPredHintShift | op << kPredOpShift |
                                              uint32_t{predication.continue_previous} << kPredContinueShift};
  writer.type3(r6::kPacket3SetPredication, body);
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

// --- 11.10 ---

bool depth_fast_clear_allowed(bool has_htile, bool whole_surface) { return has_htile && whole_surface; }

bool color_fast_clear_allowed(bool tiled, bool has_cmask, uint32_t level, bool whole_level, uint32_t samples, uint32_t width, uint32_t height) {
  // Mesa skips small single-sampled surfaces, where the elimination pass costs more than the clear saves.
  const bool small = samples <= 1 && uint64_t{width} * height <= 512u * 512u;
  return tiled && has_cmask && level == 0 && whole_level && !small;
}

namespace {

uint32_t override2_base(uint32_t log2_samples, bool has_htile) {
  return s6::kDbRenderOverride2_DecompressZOnFlush.place(has_htile && log2_samples >= 2 ? 1 : 0);
}

}  // namespace

DrawStatus write_depth_clear_begin(AmdSiPm4Writer& writer, const DepthClear& clear) {
  if (!(clear.depth || clear.stencil) || clear.stencil_value > 0xFF || clear.log2_samples > 3) [[unlikely]] return DrawStatus::BadArgument;
  if (!fits(writer, 4 + 3 + 3)) [[unlikely]] return DrawStatus::NoRoom;
  const uint32_t values[2] = {clear.stencil_value, clear.depth_bits};
  writer.set_registers(RegisterRange::Context, s6::kDbStencilClear, values);
  const uint32_t override2 = override2_base(clear.log2_samples, true) |
                             s6::kDbRenderOverride2_DisableZmaskExpclearOptimization.place(clear.depth && clear.depth_changed) |
                             s6::kDbRenderOverride2_DisableSmemExpclearOptimization.place(clear.stencil && clear.stencil_changed);
  writer.set_register(RegisterRange::Context, s6::kDbRenderOverride2, override2);
  writer.set_register(RegisterRange::Context, s6::kDbRenderControl,
                      s6::kDbRenderControl_DepthClearEnable.place(clear.depth) | s6::kDbRenderControl_StencilClearEnable.place(clear.stencil));
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

DrawStatus write_depth_pass_end(AmdSiPm4Writer& writer, uint32_t log2_samples, bool has_htile) {
  if (log2_samples > 3) [[unlikely]] return DrawStatus::BadArgument;
  if (!fits(writer, 6)) [[unlikely]] return DrawStatus::NoRoom;
  writer.set_register(RegisterRange::Context, s6::kDbRenderControl, 0);
  writer.set_register(RegisterRange::Context, s6::kDbRenderOverride2, override2_base(log2_samples, has_htile));
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

DrawStatus write_depth_decompress_begin(AmdSiPm4Writer& writer, bool depth, bool stencil) {
  if (!(depth || stencil)) [[unlikely]] return DrawStatus::BadArgument;
  if (!fits(writer, 3)) [[unlikely]] return DrawStatus::NoRoom;
  writer.set_register(RegisterRange::Context, s6::kDbRenderControl,
                      s6::kDbRenderControl_DepthCompressDisable.place(depth) | s6::kDbRenderControl_StencilCompressDisable.place(stencil));
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

DrawStatus write_depth_copy_begin(AmdSiPm4Writer& writer, bool depth, bool stencil, uint32_t sample) {
  if (!(depth || stencil) || sample > 15) [[unlikely]] return DrawStatus::BadArgument;
  if (!fits(writer, 3)) [[unlikely]] return DrawStatus::NoRoom;
  writer.set_register(RegisterRange::Context, s6::kDbRenderControl,
                      s6::kDbRenderControl_DepthCopy.place(depth) | s6::kDbRenderControl_StencilCopy.place(stencil) |
                          s6::kDbRenderControl_CopyCentroid.place(1) | s6::kDbRenderControl_CopySample.place(sample));
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

DrawStatus write_cb_pass_begin(AmdSiPm4Writer& writer, CbPass pass) {
  const bool fmask = pass == CbPass::FmaskDecompress;
  if (!fmask && pass != CbPass::EliminateFastClear) [[unlikely]] return DrawStatus::BadArgument;
  if (!fits(writer, (fmask ? 2 : 0) + 3 + 3 + 3)) [[unlikely]] return DrawStatus::NoRoom;
  if (fmask) writer.event_write(en::kVgtEventType_FlushAndInvCbMeta, kEventIndexOther);
  const uint32_t mode = fmask ? en::kCbmode_CbFmaskDecompress : en::kCbmode_CbEliminateFastClear;
  writer.set_register(RegisterRange::Context, s6::kCbColorControl, s6::kCbColorControl_Mode.place(mode) | s6::kCbColorControl_Rop3.place(en::kRop3_Rop3Copy));
  writer.set_register(RegisterRange::Context, s6::kCbBlend0Control, 0);
  writer.set_register(RegisterRange::Context, s6::kCbTargetMask, s6::kCbTargetMask_Target0Enable.place(0xF));
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

DrawStatus write_cb_pass_end(AmdSiPm4Writer& writer, CbPass pass) {
  const bool fmask = pass == CbPass::FmaskDecompress;
  if (!fmask && pass != CbPass::EliminateFastClear) [[unlikely]] return DrawStatus::BadArgument;
  if (!fits(writer, (fmask ? 2 : 0) + 3)) [[unlikely]] return DrawStatus::NoRoom;
  // 11.10: the CB's FMASK cache can write corrupt lines once their context retired: flush right after the draw.
  if (fmask) writer.event_write(en::kVgtEventType_FlushAndInvCbMeta, kEventIndexOther);
  writer.set_register(RegisterRange::Context, s6::kCbColorControl,
                      s6::kCbColorControl_Mode.place(en::kCbmode_CbNormal) | s6::kCbColorControl_Rop3.place(en::kRop3_Rop3Copy));
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

DrawStatus write_flush_for_texture_read(AmdSiPm4Writer& writer, RingKind ring, uint32_t vmid) {
  const Generation generation = writer.generation();
  if (vmid > 15) [[unlikely]] return DrawStatus::BadArgument;
  const uint32_t sync_words = generation == Generation::Gfx6 ? 8 : (ring == RingKind::Graphics ? 5 : 7);
  if (!fits(writer, 2 + 2 + 2 + sync_words)) [[unlikely]] return DrawStatus::NoRoom;
  writer.event_write(en::kVgtEventType_FlushAndInvDbMeta, kEventIndexOther);
  writer.event_write(en::kVgtEventType_FlushAndInvCbMeta, kEventIndexOther);
  writer.event_write(en::kVgtEventType_CacheFlushAndInvEvent, kEventIndexCacheFlush);
  writer.flush_shader_caches(ring, vmid);
  return writer.ok() ? DrawStatus::Ok : DrawStatus::NoRoom;
}

}  // namespace hardware::amd_si
