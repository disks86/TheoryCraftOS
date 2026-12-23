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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7PipeControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Layouts.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

namespace {

namespace lp = layout::gen7::pipe_control;
// The bit positions above are those of the Commands companion's PIPE_CONTROL layout.
static_assert(pc::kDepthCacheFlush == lp::kDepthCacheFlushEnable.mask() && pc::kStallAtScoreboard == lp::kStallAtPixelScoreboard.mask());
static_assert(pc::kStateCacheInvalidate == lp::kStateCacheInvalidationEnable.mask() && pc::kDcFlush == lp::kDcFlushEnable.mask());
static_assert(pc::kTlbInvalidate == lp::kTlbInvalidate.mask() && pc::kCsStall == lp::kCommandStreamerStallEnable.mask());
static_assert(pc::kRenderTargetFlush == lp::kRenderTargetCacheFlushEnable.mask() && pc::kDepthStall == lp::kDepthStallEnable.mask());
static_assert(pc::kPostSyncMask == lp::kPostSyncOperation.mask() && pc::kGgtt == lp::kDestinationAddressType.mask());
static_assert(pc::kStoreDataIndex == lp::kStoreDataIndex.mask() && pc::kLriPostSync == lp::kLriPostSyncOperation.mask());
static_assert(pc::kHeader == (lp::kHeader | (pc::kDwords - lp::kBias)));

constexpr uint32_t kFlushStage = pc::kDepthCacheFlush | pc::kDcFlush | pc::kRenderTargetFlush | pc::kFlushEnable | pc::kStateCacheInvalidate |
                                 pc::kConstantCacheInvalidate | pc::kVfCacheInvalidate | pc::kTextureCacheInvalidate |
                                 pc::kInstructionCacheInvalidate | pc::kMediaStateClear | pc::kIndirectStatePointersDisable | pc::kTlbInvalidate;
constexpr uint32_t kPostStage = pc::kNotify | pc::kStoreDataIndex | pc::kLriPostSync;
constexpr uint32_t kAllowed = kFlushStage | kPostStage | pc::kStallAtScoreboard | pc::kDepthStall | pc::kCsStall | pc::kGlobalSnapshotCountReset;
constexpr uint32_t kNeedsCsStall = pc::kStateCacheInvalidate | pc::kMediaStateClear | pc::kIndirectStatePointersDisable | pc::kTlbInvalidate;
constexpr uint32_t kCsCompanions = pc::kRenderTargetFlush | pc::kDepthCacheFlush | pc::kDcFlush | pc::kStallAtScoreboard | pc::kDepthStall;

struct Planned {
  uint32_t flags = 0;
  PostSync post = PostSync::None;
  uint32_t address = 0;
  bool ggtt = true;
  uint32_t data = 0;
};

bool counting_write(PostSync post) { return post == PostSync::WriteDepthCount || post == PostSync::WriteTimestamp; }

bool conflicts(uint32_t flags, PostSync post, bool every_fourth_chip) {
  const bool rt = (flags & pc::kRenderTargetFlush) != 0;
  const bool df = (flags & pc::kDepthCacheFlush) != 0;
  const bool ds = (flags & pc::kDepthStall) != 0;
  const bool sas = (flags & pc::kStallAtScoreboard) != 0;
  if (every_fourth_chip && ds && (rt || df)) return true;   // Ivy Bridge, Bay Trail
  if (sas && (ds || rt)) return true;
  if ((rt || sas) && counting_write(post)) return true;
  return false;
}

// The CS-stall companion rule: add stall at scoreboard when the command has nothing else to stall on.
void add_companion(Planned& p) {
  if ((p.flags & pc::kCsStall) != 0 && (p.flags & kCsCompanions) == 0 && p.post == PostSync::None) p.flags |= pc::kStallAtScoreboard;
}

}  // namespace

MemStatus IntelGen7PipeControl::plan(const PipeControlRequest& r, PipeControlCommand* out, uint32_t* count) const {
  if ((r.flags & ~kAllowed) != 0) [[unlikely]] return MemStatus::BadArgument;
  if ((r.flags & pc::kGlobalSnapshotCountReset) != 0) [[unlikely]] return MemStatus::BadArgument;
  if ((r.flags & pc::kLriPostSync) != 0 && !lri_post_sync_) [[unlikely]] return MemStatus::BadArgument;
  if ((r.flags & pc::kStoreDataIndex) != 0 && r.post == PostSync::None) [[unlikely]] return MemStatus::BadArgument;
  if (static_cast<uint32_t>(r.post) > 3) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t alignment = counting_write(r.post) ? 8u : 4u;
  if (r.post != PostSync::None && (r.address & (alignment - 1)) != 0) [[unlikely]] return MemStatus::BadArgument;

  // Stages in order; each merges into the command being built unless that makes a forbidden pair.
  Planned cmds[kMaxCommands];
  uint32_t n = 0;
  const uint32_t stages[3] = {r.flags & kFlushStage, r.flags & pc::kStallAtScoreboard, r.flags & pc::kDepthStall};
  for (uint32_t stage : stages) {
    if (stage == 0) continue;
    if (n == 0 || conflicts(cmds[n - 1].flags | stage, PostSync::None, every_fourth_)) cmds[n++].flags = stage;
    else cmds[n - 1].flags |= stage;
  }
  const uint32_t post_flags = r.flags & kPostStage;
  if (r.post != PostSync::None || post_flags != 0) {
    if (n == 0 || conflicts(cmds[n - 1].flags | post_flags, r.post, every_fourth_)) ++n;
    Planned& last = cmds[n - 1];
    last.flags |= post_flags;
    last.post = r.post;
    last.address = r.address;
    last.ggtt = r.ggtt;
    last.data = r.post == PostSync::WriteImmediate ? r.data : 0;
  }
  if ((r.flags & pc::kCsStall) != 0) {
    if (n == 0) n = 1;
    cmds[n - 1].flags |= pc::kCsStall;
  }
  if (n == 0) [[unlikely]] return MemStatus::BadArgument;   // an empty request: a PIPE_CONTROL that does nothing is a caller bug

  bool tlb = false;
  for (uint32_t i = 0; i < n; ++i) {
    Planned& p = cmds[i];
    if ((p.flags & kNeedsCsStall) != 0) p.flags |= pc::kCsStall;
    if ((p.flags & pc::kTlbInvalidate) != 0) {
      tlb = true;
      if (p.post == PostSync::None) {
        p.post = PostSync::WriteImmediate;
        p.address = scratch_;
        p.ggtt = true;
        p.data = 0;
      }
    }
    add_companion(p);
  }

  // The TLB pre-stall goes first.
  uint32_t total = n + (tlb ? 1u : 0u);
  Planned ordered[kMaxCommands];
  uint32_t k = 0;
  if (tlb) ordered[k++].flags = pc::kCsStall | pc::kStallAtScoreboard;
  for (uint32_t i = 0; i < n; ++i) ordered[k++] = cmds[i];

  uint32_t since = since_cs_stall_;
  for (uint32_t i = 0; i < total; ++i) {
    Planned& p = ordered[i];
    if (every_fourth_ && (p.flags & pc::kCsStall) == 0 && since == 3) {
      p.flags |= pc::kCsStall;
      add_companion(p);
    }
    since = (p.flags & pc::kCsStall) != 0 ? 0 : since + 1;
    PipeControlCommand& c = out[i];
    c.dw[0] = pc::kHeader;
    c.dw[1] = p.flags | (static_cast<uint32_t>(p.post) << pc::kPostSyncShift) | (p.post != PostSync::None && p.ggtt ? pc::kGgtt : 0u);
    c.dw[2] = p.post != PostSync::None ? p.address : 0u;
    c.dw[3] = p.data;
  }
  *count = total;
  return MemStatus::Ok;
}

MemStatus IntelGen7PipeControl::emit(intel_mem::IntelMemCommandWriter& writer, const PipeControlRequest& request) {
  PipeControlCommand commands[kMaxCommands];
  uint32_t count = 0;
  const MemStatus status = plan(request, commands, &count);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  if (!writer.room(uint64_t{count} * pc::kDwords)) [[unlikely]] return MemStatus::NoSpace;
  for (uint32_t i = 0; i < count; ++i) {
    for (uint32_t d : commands[i].dw)
      if (!writer.emit(d)) [[unlikely]] return MemStatus::NoSpace;   // cannot happen after room()
    observe(commands[i].dw[1]);
  }
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen7
