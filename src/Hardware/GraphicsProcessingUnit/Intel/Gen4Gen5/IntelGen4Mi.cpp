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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Mi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Pack.hpp"

namespace hardware::intel_gen4 {

namespace {
constexpr uint32_t kMiNoop = 0x00000000;
constexpr uint32_t kMiUserInterrupt = 0x01000000;
constexpr uint32_t kMiStoreDwordIndex = 0x10800001;
constexpr uint32_t kMiSetContext = 0x0C000000;
constexpr uint32_t kMiSuspendFlush = 0x05800000;
constexpr uint32_t kMiBatchBufferStart = 0x18800000;
constexpr uint32_t kBatchGtt = 0x80;          // bits 7:6 = 2: address in the GTT
constexpr uint32_t kBatchNonPrivileged = 0x100;

uint32_t invalidate_flags(GenIndex gen) {
  return kMiFlushInvalidate | (gen == GenIndex::Gen4 ? 0u : kMiFlushInvalidateIndirectState);
}
}  // namespace

MemStatus mi_flush(GenIndex gen, uint32_t flags, IntelMemCommandWriter& w) {
  uint32_t allowed = kMiFlushInvalidate | kMiFlushNoRenderCacheFlush | kMiFlushResetSnapshotCount;
  if (gen != GenIndex::Gen4) allowed |= kMiFlushInvalidateIndirectState;
  if ((flags & ~allowed) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (!w.emit(kMiFlush | flags)) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

MemStatus pipe_control(GenIndex gen, const PipeControl& pc, IntelMemCommandWriter& w) {
  const bool ilk = gen == GenIndex::Ironlake;
  const bool post = pc.post_sync != PostSync::None;
  if (pc.instruction_cache_invalidate && ilk) [[unlikely]] return MemStatus::BadArgument;
  if ((pc.texture_cache_flush || pc.indirect_state_pointers_disable) && gen == GenIndex::Gen4) [[unlikely]] return MemStatus::BadArgument;
  if (pc.stall_at_pixel_scoreboard && (!ilk || post)) [[unlikely]] return MemStatus::BadArgument;
  if (pc.depth_stall && pc.write_cache_flush) [[unlikely]] return MemStatus::BadArgument;
  if ((pc.post_sync == PostSync::WriteDepthCount || pc.post_sync == PostSync::WriteTimestamp) && pc.write_cache_flush) [[unlikely]]
    return MemStatus::BadArgument;
  if (post && (pc.address & 7u) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (!post && (pc.address != 0 || pc.immediate != 0)) [[unlikely]] return MemStatus::BadArgument;
  if (pc.post_sync != PostSync::WriteImmediate && pc.immediate != 0) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(kPipeControlDwords)) [[unlikely]] return MemStatus::NoSpace;

  uint32_t dwords[kPipeControlDwords] = {};
  Packer p(ArrayView<uint32_t>(dwords), gen);
  p.raw(0, cmd::PipeControl::kHeader[gen_slot(gen)]);
  p.set(cmd::PipeControl::kPostSyncOperation, static_cast<uint32_t>(pc.post_sync))
      .flag(cmd::PipeControl::kDepthStallEnable, pc.depth_stall)
      .flag(cmd::PipeControl::kWriteCacheFlush, pc.write_cache_flush)
      .flag(cmd::PipeControl::kInstructionCacheInvalidateEnable, pc.instruction_cache_invalidate)
      .flag(cmd::PipeControl::kTextureCacheFlushEnable, pc.texture_cache_flush)
      .flag(cmd::PipeControl::kIndirectStatePointersDisable, pc.indirect_state_pointers_disable)
      .flag(cmd::PipeControl::kNotifyEnable, pc.notify)
      .flag(cmd::PipeControl::kStallAtPixelScoreboard, pc.stall_at_pixel_scoreboard);
  if (post) {
    p.address(cmd::PipeControl::kAddress, pc.address).set(cmd::PipeControl::kDestinationAddressType, 1);   // 1: global GTT
  }
  p.set(cmd::PipeControl::kImmediateData, pc.immediate);
  if (!p.ok()) [[unlikely]] return MemStatus::BadArgument;
  if (!w.emit(ArrayView<const uint32_t>(dwords))) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

uint32_t context_switch_dwords(GenIndex gen, const ContextSwitch& sw) {
  const uint32_t brackets = gen == GenIndex::Ironlake ? 2u : 0u;
  return brackets + 4u + (sw.forced_restore ? 3u : 0u);
}

MemStatus emit_context_switch(GenIndex gen, const ContextSwitch& sw, IntelMemCommandWriter& w) {
  if ((sw.image & 0xFFFu) != 0 || sw.image == 0) [[unlikely]] return MemStatus::BadArgument;
  if (sw.forced_restore && ((sw.default_image & 0xFFFu) != 0 || sw.default_image == 0)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(context_switch_dwords(gen, sw))) [[unlikely]] return MemStatus::NoSpace;
  const bool ilk = gen == GenIndex::Ironlake;
  const uint32_t flags = kSetContextGtt | kSetContextSaveExtended | (sw.image_valid ? kSetContextRestoreExtended : kSetContextRestoreInhibit);
  bool ok = true;
  if (ilk) ok &= w.emit(kMiSuspendFlush | 1u);
  ok &= w.emit(kMiNoop);
  if (sw.forced_restore) {
    ok &= w.emit(kMiSetContext);
    ok &= w.emit(sw.default_image | kSetContextGtt | kSetContextRestoreInhibit);
    ok &= w.emit(kMiNoop);
  }
  ok &= w.emit(kMiSetContext);
  ok &= w.emit(sw.image | flags);
  ok &= w.emit(kMiNoop);
  if (ilk) ok &= w.emit(kMiSuspendFlush);
  return ok ? MemStatus::Ok : MemStatus::NoSpace;
}

uint32_t dummy_store_count(GenIndex gen) { return gen == GenIndex::Ironlake ? 8u : 16u; }

uint32_t breadcrumb_dwords(GenIndex gen) { return 1u + 3u * (dummy_store_count(gen) + kRealStoreCount) + 1u; }

MemStatus emit_breadcrumb(GenIndex gen, uint32_t sequence, IntelMemCommandWriter& w) {
  if (!w.room(breadcrumb_dwords(gen))) [[unlikely]] return MemStatus::NoSpace;
  bool ok = w.emit(kMiFlush);
  for (uint32_t i = 0; i < dummy_store_count(gen); ++i) {
    ok &= w.emit(kMiStoreDwordIndex);
    ok &= w.emit(kStatusScratchOffset);
    ok &= w.emit(sequence);
  }
  for (uint32_t i = 0; i < kRealStoreCount; ++i) {
    ok &= w.emit(kMiStoreDwordIndex);
    ok &= w.emit(kStatusSequenceOffset);
    ok &= w.emit(sequence);
  }
  ok &= w.emit(kMiUserInterrupt);
  return ok ? MemStatus::Ok : MemStatus::NoSpace;
}

MemStatus emit_invalidating_flush(GenIndex gen, uint32_t scratch, IntelMemCommandWriter& w) {
  if (scratch == 0 || (scratch & 0xFFFu) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(kInvalidatingFlushDwords)) [[unlikely]] return MemStatus::NoSpace;
  PipeControl write;
  write.post_sync = PostSync::WriteImmediate;
  write.address = scratch;
  MemStatus st = mi_flush(gen, invalidate_flags(gen), w);
  if (st == MemStatus::Ok) st = pipe_control(gen, write, w);
  for (uint32_t i = 0; i < kInvalidateDelayFlushes && st == MemStatus::Ok; ++i) st = mi_flush(gen, 0, w);
  if (st == MemStatus::Ok) st = pipe_control(gen, write, w);
  if (st == MemStatus::Ok) st = mi_flush(gen, invalidate_flags(gen), w);
  return st;
}

uint32_t request_dwords(GenIndex gen, const Request& request) {
  uint32_t n = request.engine == Engine::Render ? kInvalidatingFlushDwords : 2u;
  if (request.engine == Engine::Render && request.switch_context) n += context_switch_dwords(gen, request.context);
  n += 2u + breadcrumb_dwords(gen);
  return (n + 1u) & ~1u;
}

MemStatus emit_request(GenIndex gen, const Request& request, IntelMemCommandWriter& w) {
  const bool render = request.engine == Engine::Render;
  if (render && (request.scratch == 0 || (request.scratch & 0xFFFu) != 0)) [[unlikely]] return MemStatus::BadArgument;
  if (!render && (request.switch_context || gen == GenIndex::Gen4)) [[unlikely]] return MemStatus::BadArgument;
  if ((request.batch & 7u) != 0 || request.batch == 0) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(request_dwords(gen, request))) [[unlikely]] return MemStatus::NoSpace;
  const uint64_t start = w.count();

  MemStatus st = MemStatus::Ok;
  if (render) {
    st = emit_invalidating_flush(gen, request.scratch, w);
  } else {
    st = mi_flush(gen, 0, w);
    if (st == MemStatus::Ok && !w.emit(kMiNoop)) [[unlikely]] st = MemStatus::NoSpace;
  }
  if (st == MemStatus::Ok && render && request.switch_context) st = emit_context_switch(gen, request.context, w);
  if (st == MemStatus::Ok) {
    const uint32_t header = kMiBatchBufferStart | kBatchGtt | (request.mode == intel_mem::BatchMode::User ? kBatchNonPrivileged : 0u);
    if (!w.emit(header) || !w.emit(request.batch)) [[unlikely]] st = MemStatus::NoSpace;
  }
  if (st == MemStatus::Ok) st = emit_breadcrumb(gen, request.sequence, w);
  if (st == MemStatus::Ok && ((w.count() - start) & 1u) != 0 && !w.emit(kMiNoop)) [[unlikely]] st = MemStatus::NoSpace;
  return st;
}

}  // namespace hardware::intel_gen4
