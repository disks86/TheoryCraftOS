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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8PipeControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Hw.hpp"

namespace hardware::intel_gen8 {
namespace {

constexpr uint32_t kCsCompanions =
    pc::kRenderTargetFlush | pc::kDepthCacheFlush | pc::kStallAtScoreboard | pc::kDepthStall | pc::kPostSyncMask | pc::kDcFlush;
constexpr uint32_t kGpgpuNeedsCs =
    pc::kPostSyncMask | pc::kNotify | pc::kDepthStall | pc::kRenderTargetFlush | pc::kDepthCacheFlush | pc::kDcFlush;
constexpr uint32_t kNeedsCs = pc::kTlbInvalidate | pc::kMediaStateClear | pc::kIndirectStateDisable | pc::kStateCacheInvalidate;
constexpr uint32_t kAnyFlush = pc::kRenderTargetFlush | pc::kDepthCacheFlush | pc::kDcFlush;

constexpr PipeControlCheck broke(uint32_t rule) { return {MemStatus::BadArgument, rule}; }

uint32_t post_sync(uint32_t flags) { return flags & pc::kPostSyncMask; }

}  // namespace

PipeControlCheck IntelGen8PipeControl::check(const PipeControl& p, Gen8Pipeline pipeline) {
  const uint32_t f = p.flags;
  if ((f & ~pc::kKnownBits) != 0 || (f & pc::kGlobalSnapshotReset) != 0) [[unlikely]] return broke(12);
  if ((f & pc::kCsStall) != 0 && (f & kCsCompanions) == 0) [[unlikely]] return broke(1);
  if ((f & pc::kStateCacheInvalidate) != 0 && (f & pc::kCsStall) == 0) [[unlikely]] return broke(2);
  if ((f & pc::kVfCacheInvalidate) != 0 && post_sync(f) == 0) [[unlikely]] return broke(3);
  if ((f & (pc::kTlbInvalidate | pc::kMediaStateClear | pc::kIndirectStateDisable)) != 0 && (f & pc::kCsStall) == 0) [[unlikely]]
    return broke(4);
  if ((f & pc::kStoreDataIndex) != 0 && post_sync(f) == 0) [[unlikely]] return broke(5);
  if ((f & pc::kDepthStall) != 0 && (f & pc::kStallAtScoreboard) != 0) [[unlikely]] return broke(6);
  // A pure stall: depth stall with a render target flush and nothing else that writes.
  if ((f & pc::kDepthStall) != 0 && (f & pc::kRenderTargetFlush) != 0 && post_sync(f) == 0 &&
      (f & (pc::kDepthCacheFlush | pc::kDcFlush)) == 0) [[unlikely]]
    return broke(6);
  const uint32_t op = post_sync(f);
  if ((op == pc::kWriteDepthCount || op == pc::kWriteTimestamp) && (f & (pc::kRenderTargetFlush | pc::kStallAtScoreboard)) != 0) [[unlikely]]
    return broke(6);
  if (pipeline == Gen8Pipeline::Gpgpu && (f & kGpgpuNeedsCs) != 0 && (f & pc::kCsStall) == 0) [[unlikely]] return broke(7);
  if (op != 0 && (f & pc::kLriPostSync) == 0 && (p.address & 7) != 0) [[unlikely]] return broke(11);
  return {};
}

PipeControlCheck IntelGen8PipeControl::fix_up(PipeControl& p, Gen8Pipeline pipeline, uint64_t scratch) {
  uint32_t f = p.flags;
  if ((f & pc::kVfCacheInvalidate) != 0 && post_sync(f) == 0) {   // rule 3
    if ((scratch & 7) != 0) [[unlikely]] return broke(3);
    f |= pc::kWriteImmediate;
    p.address = scratch;
    p.data = 0;
  }
  if (pipeline == Gen8Pipeline::Gpgpu && (f & kGpgpuNeedsCs) != 0) f |= pc::kCsStall;   // rule 7
  if ((f & kNeedsCs) != 0) f |= pc::kCsStall;                                         // rules 2 and 4
  if ((f & pc::kCsStall) != 0 && (f & kCsCompanions) == 0) f |= pc::kStallAtScoreboard;   // rule 1
  p.flags = f;
  return check(p, pipeline);
}

MemStatus IntelGen8PipeControl::emit(IntelMemCommandWriter& w, const PipeControl& p) {
  if (post_sync(p.flags) != 0 && (p.flags & pc::kLriPostSync) == 0 && (p.address & 7) != 0) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t dwords[6] = {hw::kPipeControl, p.flags, static_cast<uint32_t>(p.address), static_cast<uint32_t>(p.address >> 32),
                              static_cast<uint32_t>(p.data), static_cast<uint32_t>(p.data >> 32)};
  return w.emit(ArrayView<const uint32_t>(dwords)) ? MemStatus::Ok : MemStatus::NoSpace;
}

MemStatus IntelGen8PipeControl::emit_checked(IntelMemCommandWriter& w, PipeControl p, Gen8Pipeline pipeline, uint64_t scratch) {
  const PipeControlCheck c = fix_up(p, pipeline, scratch);
  if (c.status != MemStatus::Ok) [[unlikely]] return c.status;
  return emit(w, p);
}

MemStatus IntelGen8PipeControl::emit_pipeline_select(IntelMemCommandWriter& w, Gen8Pipeline from, Gen8Pipeline to, uint64_t scratch) {
  MemStatus s = emit_checked(w, {pc::kRenderTargetFlush | pc::kDepthCacheFlush | pc::kDcFlush | pc::kCsStall, 0, 0}, from, scratch);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  s = emit_checked(w,
                   {pc::kTextureCacheInvalidate | pc::kConstantCacheInvalidate | pc::kStateCacheInvalidate | pc::kInstructionCacheInvalidate, 0, 0},
                   from, scratch);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if (to == Gen8Pipeline::Gpgpu) {
    const uint32_t cc[2] = {hw::kCcStatePointers, 0};   // pointer 0, "pointer valid" clear
    if (!w.emit(ArrayView<const uint32_t>(cc))) [[unlikely]] return MemStatus::NoSpace;
  }
  // PIPELINE_SELECT: bits 1:0 the pipeline (0 3D, 2 GPGPU). Gen8 has no mask bits (they are Gen9's).
  const uint32_t select = hw::kPipelineSelect | (to == Gen8Pipeline::Gpgpu ? 2u : 0u);
  return w.emit(select) ? MemStatus::Ok : MemStatus::NoSpace;
}

MemStatus IntelGen8PipeControl::emit_before_state_base_address(IntelMemCommandWriter& w, Gen8Pipeline pipeline, uint64_t scratch) {
  return emit_end_of_pipe_sync(w, pipeline, kAnyFlush, scratch, 0);
}

MemStatus IntelGen8PipeControl::emit_after_state_base_address(IntelMemCommandWriter& w, Gen8Pipeline pipeline, uint64_t scratch) {
  return emit_checked(w, {pc::kTextureCacheInvalidate | pc::kConstantCacheInvalidate | pc::kStateCacheInvalidate, 0, 0}, pipeline, scratch);
}

MemStatus IntelGen8PipeControl::emit_end_of_pipe_sync(IntelMemCommandWriter& w, Gen8Pipeline pipeline, uint32_t flush_flags, uint64_t scratch,
                                                      uint64_t value) {
  if ((flush_flags & ~kAnyFlush) != 0 || (scratch & 7) != 0) [[unlikely]] return MemStatus::BadArgument;
  return emit_checked(w, {flush_flags | pc::kCsStall | pc::kWriteImmediate, scratch, value}, pipeline, scratch);
}

}  // namespace hardware::intel_gen8
