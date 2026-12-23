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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Requests.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Hw.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8PipeControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Registers.hpp"

namespace hardware::intel_gen8 {
namespace {

constexpr uint64_t k4G = 1ull << 32;
constexpr uint64_t k256T = 1ull << 48;

[[nodiscard]] MemStatus put(IntelMemCommandWriter& w, ArrayView<const uint32_t> dwords) {
  return w.emit(dwords) ? MemStatus::Ok : MemStatus::NoSpace;
}
template <uint64_t N>
[[nodiscard]] MemStatus put(IntelMemCommandWriter& w, const uint32_t (&dwords)[N]) {
  return put(w, ArrayView<const uint32_t>(dwords));
}

uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

// 10.8 step 2, render.
constexpr uint32_t kRenderInvalidate = pc::kCsStall | pc::kTlbInvalidate | pc::kInstructionCacheInvalidate | pc::kTextureCacheInvalidate |
                                       pc::kVfCacheInvalidate | pc::kConstantCacheInvalidate | pc::kStateCacheInvalidate |
                                       pc::kWriteImmediate | pc::kStoreDataIndex;
constexpr uint32_t kRenderFlush = pc::kCsStall | pc::kRenderTargetFlush | pc::kDepthCacheFlush | pc::kDcFlush | pc::kFlushEnable;
// 10.8 step 5, render.
constexpr uint32_t kRenderFinalFlush = pc::kCsStall | pc::kTlbInvalidate | pc::kRenderTargetFlush | pc::kDepthCacheFlush | pc::kDcFlush;
constexpr uint32_t kRenderFinalWrite = pc::kWriteImmediate | pc::kGlobalGtt | pc::kFlushEnable | pc::kCsStall;
// 16.1 barrier: both variants of step 2.
constexpr uint32_t kBarrier = kRenderInvalidate | kRenderFlush;

bool engine_on(Gen8Platform platform, Gen8Engine engine) {
  return static_cast<uint32_t>(engine) < kGen8EngineCount && !(platform == Gen8Platform::Cherryview && engine == Gen8Engine::Vcs1);
}

uint32_t flush_dwords(Gen8Engine engine) { return engine == Gen8Engine::Rcs ? 6u : 4u; }

}  // namespace

// ------------------------------------------------------------------------------------------------ 10.7
MemStatus IntelGen8IndirectCtx::build(IntelMemCommandWriter& w, Gen8Platform platform, uint32_t scratch_ggtt) {
  if ((w.count() & 15) != 0) [[unlikely]] return MemStatus::BadArgument;   // the batch starts on a cache line
  const uint32_t start = w.count();
  MemStatus s = put(w, {hw::kMiArbOnOff});
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if (platform == Gen8Platform::Broadwell) {
    if ((scratch_ggtt & 3) != 0) [[unlikely]] return MemStatus::BadArgument;
    const uint32_t flush[] = {
        hw::kMiStoreRegisterMem | hw::kMiGgtt, reg::kGen8L3sqcreg4, scratch_ggtt, 0,
        hw::mi_lri_header(1, false), reg::kGen8L3sqcreg4, 0x40400000u | hw::kL3sqcreg4FlushCoherentLines,
        hw::kPipeControl, pc::kCsStall | pc::kDcFlush, 0, 0, 0, 0,
        hw::kMiLoadRegisterMem | hw::kMiGgtt, reg::kGen8L3sqcreg4, scratch_ggtt, 0,
    };
    if ((s = put(w, flush)) != MemStatus::Ok) [[unlikely]] return s;
  }
  const uint32_t slm_clear[] = {hw::kPipeControl, pc::kFlushL3 | pc::kStoreDataIndex | pc::kCsStall | pc::kWriteImmediate,
                                hw::kPphwspScratchOffset, 0, 0, 0, hw::kMiArbOnOff | hw::kMiArbEnable};
  if ((s = put(w, slm_clear)) != MemStatus::Ok) [[unlikely]] return s;
  if (!w.pad_to(16)) [[unlikely]] return MemStatus::NoSpace;
  return w.count() - start <= kIndirectCtxMaxDwords ? MemStatus::Ok : MemStatus::Invalid;
}

MemStatus IntelGen8IndirectCtx::ctx_register(uint32_t ggtt_address, uint32_t bytes, uint32_t* value) {
  if ((ggtt_address & 63) != 0 || bytes == 0 || (bytes & 63) != 0 || bytes / 64 > 63) [[unlikely]] return MemStatus::BadArgument;
  *value = ggtt_address | (bytes / 64);
  return MemStatus::Ok;
}

// ------------------------------------------------------------------------------------------------ 10.8
MemStatus IntelGen8Requests::emit_flush(IntelMemCommandWriter& w, Gen8Engine engine, bool invalidate) {
  if (static_cast<uint32_t>(engine) >= kGen8EngineCount) [[unlikely]] return MemStatus::BadArgument;
  if (engine == Gen8Engine::Rcs)
    return put(w, {hw::kPipeControl, invalidate ? kRenderInvalidate : kRenderFlush, hw::kPphwspScratchOffset, 0, 0, 0});
  uint32_t header = hw::kMiFlushDw | hw::kMiFlushDwStoreIndex | hw::kMiFlushDwStoreDword;
  if (invalidate) {
    header |= hw::kMiFlushDwInvalidateTlb;
    if (engine == Gen8Engine::Vcs0 || engine == Gen8Engine::Vcs1) header |= hw::kMiFlushDwInvalidateVideo;
  }
  return put(w, {header, hw::kPphwspScratchOffset, 0, 0});
}

MemStatus IntelGen8Requests::emit_pdp_reload(IntelMemCommandWriter& w, Gen8Engine engine, const uint64_t (&pdp)[4]) {
  if (static_cast<uint32_t>(engine) >= kGen8EngineCount) [[unlikely]] return MemStatus::BadArgument;
  for (uint64_t a : pdp)
    if ((a & 0xFFFu) != 0 || a >= k256T) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t base = gen8_engine_info(engine).base;
  MemStatus s = put(w, {hw::kMiArbOnOff, hw::kMiNoop});
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if ((s = emit_flush(w, engine, false)) != MemStatus::Ok) [[unlikely]] return s;
  if ((s = emit_flush(w, engine, true)) != MemStatus::Ok) [[unlikely]] return s;
  uint32_t lri[17];
  lri[0] = hw::mi_lri_header(8, true);
  uint32_t n = 1;
  for (int32_t i = 3; i >= 0; --i) {
    const uint32_t ldw = base + reg::kGen8RingPdpLdw + static_cast<uint32_t>(i) * reg::kGen8RingPdpLdwStride;
    lri[n++] = ldw + 4;   // UDW
    lri[n++] = hi(pdp[i]);
    lri[n++] = ldw;
    lri[n++] = lo(pdp[i]);
  }
  if ((s = put(w, lri)) != MemStatus::Ok) [[unlikely]] return s;
  return put(w, {hw::kMiArbOnOff | hw::kMiArbEnable});
}

uint32_t IntelGen8Requests::request_dwords(const Gen8RequestParams& p) {
  const uint32_t flush = flush_dwords(p.engine);
  uint32_t n = 0;
  if (p.platform == Gen8Platform::Cherryview) n += 2 + 2 * flush + 17 + 1;
  n += flush;
  if (p.initial_breadcrumb) n += 6;
  n += 4;
  n += p.engine == Gen8Engine::Rcs ? 12 : 4;
  n += 2;
  if (p.busy_wait) n += 6;
  n += n & 1;   // the tail is 8-byte aligned
  return n + 2;
}

MemStatus IntelGen8Requests::emit_request(IntelMemCommandWriter& w, const Gen8RequestParams& p, Gen8RequestLayout* layout) {
  if (!engine_on(p.platform, p.engine)) [[unlikely]] return MemStatus::BadArgument;
  if ((w.count() & 1) != 0) [[unlikely]] return MemStatus::BadArgument;
  const bool render = p.engine == Gen8Engine::Rcs;
  if ((p.seqno_ggtt & 7) != 0 || (!render && (p.seqno_ggtt & 0x20) != 0)) [[unlikely]] return MemStatus::BadArgument;
  if ((p.batch_address & 3) != 0 || p.batch_address >= (p.batch_ppgtt ? k256T : k4G)) [[unlikely]] return MemStatus::BadArgument;
  if (p.busy_wait && (p.engine_hwsp_ggtt & 0xFFFu) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(request_dwords(p))) [[unlikely]] return MemStatus::NoSpace;
  Gen8RequestLayout l;
  l.head = w.count();
  MemStatus s = MemStatus::Ok;
  if (p.platform == Gen8Platform::Cherryview && (s = emit_pdp_reload(w, p.engine, p.pdp)) != MemStatus::Ok) [[unlikely]] return s;
  if ((s = emit_flush(w, p.engine, true)) != MemStatus::Ok) [[unlikely]] return s;
  if (p.initial_breadcrumb && (s = put(w, {hw::kMiStoreDataImm | hw::kMiGgtt, p.seqno_ggtt, 0, p.seqno - 1, hw::kMiNoop, hw::kMiArbCheck})) !=
                                  MemStatus::Ok) [[unlikely]]
    return s;
  l.batch = w.count() + 1;
  const uint32_t bbs = hw::kMiBatchBufferStart | (p.batch_ppgtt ? hw::kMiBatchPpgtt : 0u);
  if ((s = put(w, {hw::kMiArbOnOff, bbs, lo(p.batch_address), hi(p.batch_address)})) != MemStatus::Ok) [[unlikely]] return s;
  if (render) {
    s = put(w, {hw::kPipeControl, kRenderFinalFlush, 0, 0, 0, 0, hw::kPipeControl, kRenderFinalWrite, p.seqno_ggtt, 0, p.seqno, 0});
  } else {
    s = put(w, {hw::kMiFlushDw | hw::kMiFlushDwStoreDword, p.seqno_ggtt | hw::kMiFlushDwAddressGgtt, 0, p.seqno});
  }
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if ((s = put(w, {hw::kMiUserInterrupt, hw::kMiArbOnOff | hw::kMiArbEnable})) != MemStatus::Ok) [[unlikely]] return s;
  if (p.busy_wait) {
    const uint32_t wait[] = {hw::kMiArbCheck, hw::kMiSemaphoreWait | hw::kMiSemaphoreGgtt | hw::kMiSemaphorePoll | hw::kMiSemaphoreEqual, 0,
                             p.engine_hwsp_ggtt + hw::kHwspPreemptOffset, 0, hw::kMiNoop};
    if ((s = put(w, wait)) != MemStatus::Ok) [[unlikely]] return s;
  }
  if ((w.count() & 1) != 0 && !w.emit(hw::kMiNoop)) [[unlikely]] return MemStatus::NoSpace;
  l.tail = w.count();
  if ((s = put(w, {hw::kMiArbCheck, hw::kMiNoop})) != MemStatus::Ok) [[unlikely]] return s;
  l.end = w.count();
  if (layout) *layout = l;
  return MemStatus::Ok;
}

// ------------------------------------------------------------------------------------------------ 16.1
namespace {

struct WorkaroundBits {
  uint32_t offset;
  uint32_t set;     // bits set (masked)
  uint32_t clear;   // bits cleared (masked)
  uint32_t raw;     // a full value instead (GT_MODE), 0 if none
};

uint32_t workaround_bits(const Gen8DeviceInfo& d, WorkaroundBits (&out)[kMaxContextWorkarounds]) {
  const bool bdw = d.platform == Gen8Platform::Broadwell;
  uint32_t n = 0;
  out[n++] = {hw::kRcsInstpm, hw::kInstpmForceOrdering, 0, 0};
  out[n++] = {hw::kRcsMiMode, hw::kMiModeAsyncFlipPerfDisable, 0, 0};
  out[n++] = {reg::kGen8RowChicken, hw::kRowChickenPartialInstShootdownDisable | hw::kRowChickenStallDopGatingDisable, 0, 0};
  uint32_t hdc = hw::kHdcDoNotFetchWhenMasked | hw::kHdcForceNonCoherent;
  if (bdw) hdc |= hw::kHdcForceCsrNonCoherent;
  if (bdw && d.gt_level == 3) hdc |= hw::kHdcFenceDestToSlmDisable;
  out[n++] = {reg::kHdcChicken0, hdc, 0, 0};
  out[n++] = {reg::kCacheMode0Gen7, 0, hw::kCacheMode0HizRawStallOptDisable, 0};
  out[n++] = {reg::kCacheMode1, hw::kCacheMode1Stc4x4OptDisable, 0, 0};
  out[n++] = {reg::kGen7GtMode, 0, 0, hw::kGtModeHashing16x4};
  if (bdw) {
    out[n++] = {reg::kGen8RowChicken2, hw::kRowChicken2DopClockGatingDisable, 0, 0};
    out[n++] = {reg::kGen8HalfSliceChicken3, hw::kHalfSliceChicken3SamplerPowerBypassDisable, 0, 0};
  } else {
    out[n++] = {reg::kHizChicken, hw::kHizChicken8x8In1x, 0, 0};
  }
  return n;
}

uint32_t value_of(const WorkaroundBits& b) {
  return b.raw != 0 ? b.raw : hw::masked_set(b.set) | hw::masked_clear(b.clear);
}

}  // namespace

uint32_t IntelGen8ContextWorkarounds::list(const Gen8DeviceInfo& device, Gen8RegisterValue (&out)[kMaxContextWorkarounds]) {
  WorkaroundBits bits[kMaxContextWorkarounds];
  const uint32_t n = workaround_bits(device, bits);
  for (uint32_t i = 0; i < n; ++i) out[i] = {bits[i].offset, value_of(bits[i])};
  return n;
}

MemStatus IntelGen8ContextWorkarounds::emit(IntelMemCommandWriter& w, const Gen8DeviceInfo& device) {
  Gen8RegisterValue regs[kMaxContextWorkarounds];
  const uint32_t n = list(device, regs);
  if (!w.room(6 + 1 + 2 * n + 1 + 6)) [[unlikely]] return MemStatus::NoSpace;
  const uint32_t barrier[] = {hw::kPipeControl, kBarrier, hw::kPphwspScratchOffset, 0, 0, 0};
  MemStatus s = put(w, barrier);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if (!w.emit(hw::mi_lri_header(n, false))) [[unlikely]] return MemStatus::NoSpace;
  for (uint32_t i = 0; i < n; ++i)
    if (!w.emit(regs[i].offset) || !w.emit(regs[i].value)) [[unlikely]] return MemStatus::NoSpace;
  if (!w.emit(hw::kMiNoop)) [[unlikely]] return MemStatus::NoSpace;
  return put(w, barrier);
}

bool IntelGen8ContextWorkarounds::verify(const Gen8DeviceInfo& device, uint32_t offset, uint32_t read_value) {
  WorkaroundBits bits[kMaxContextWorkarounds];
  const uint32_t n = workaround_bits(device, bits);
  for (uint32_t i = 0; i < n; ++i) {
    const WorkaroundBits& b = bits[i];
    if (b.offset != offset) continue;
    if (b.raw != 0) {
      const uint32_t mask = b.raw >> 16;
      return (read_value & mask) == (b.raw & mask);
    }
    return (read_value & b.set) == b.set && (read_value & b.clear) == 0;
  }
  return false;
}

}  // namespace hardware::intel_gen8
