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

// The PIPE_CONTROL rule function (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 11): every rule of the table, the TLB pre-stall
// of section 10, the splits, the rejections, and a checker that runs every combination of request bits through the rules.
#include <stdio.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7PipeControl.hpp"

using namespace hardware::intel_gen7;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kScratch = 0x00100080;

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device\n");
  return v;
}

// Whether one command obeys every rule of section 11 (the every-fourth rule is checked over a stream separately).
bool obeys_rules(const PipeControlCommand& c, bool ivb_or_byt) {
  const uint32_t f = c.dw[1];
  const uint32_t post = (f & pc::kPostSyncMask) >> pc::kPostSyncShift;
  const bool cs = f & pc::kCsStall, rt = f & pc::kRenderTargetFlush, df = f & pc::kDepthCacheFlush, ds = f & pc::kDepthStall;
  const bool sas = f & pc::kStallAtScoreboard, dc = f & pc::kDcFlush;
  if (c.dw[0] != pc::kHeader) return false;
  if ((f & pc::kStateCacheInvalidate) && !cs) return false;
  if ((f & pc::kTlbInvalidate) && (!cs || post == 0)) return false;
  if ((f & (pc::kMediaStateClear | pc::kIndirectStatePointersDisable)) && !cs) return false;
  if (ivb_or_byt && ds && (rt || df)) return false;
  if (sas && (ds || rt)) return false;
  if ((rt || sas) && (post == 2 || post == 3)) return false;
  if (cs && !(rt || df || dc || sas || ds || post != 0)) return false;
  if ((f & pc::kStoreDataIndex) && post == 0) return false;
  if (f & pc::kGlobalSnapshotCountReset) return false;
  if (post == 0 && (c.dw[2] != 0 || (f & pc::kGgtt))) return false;
  return true;
}

void test_simple() {
  IntelGen7PipeControl p(variant(0x0412), kScratch);
  PipeControlCommand out[IntelGen7PipeControl::kMaxCommands];
  uint32_t n = 0;
  // A plain render-target flush: one command, unchanged.
  CHECK(p.plan({pc::kRenderTargetFlush}, out, &n) == MemStatus::Ok && n == 1);
  CHECK(out[0].dw[0] == 0x7a000002 && out[0].dw[1] == pc::kRenderTargetFlush && out[0].dw[2] == 0 && out[0].dw[3] == 0);
  // State cache invalidate gets CS stall, and then (nothing else to stall on) stall at scoreboard.
  CHECK(p.plan({pc::kStateCacheInvalidate}, out, &n) == MemStatus::Ok && n == 1);
  CHECK(out[0].dw[1] == (pc::kStateCacheInvalidate | pc::kCsStall | pc::kStallAtScoreboard));
  // A CS stall with a DC flush needs nothing more.
  CHECK(p.plan({pc::kCsStall | pc::kDcFlush}, out, &n) == MemStatus::Ok && n == 1 && out[0].dw[1] == (pc::kCsStall | pc::kDcFlush));
  // Write immediate: address, data and the GGTT bit.
  PipeControlRequest w{pc::kCsStall, PostSync::WriteImmediate, 0x1000, true, 0xabcd};
  CHECK(p.plan(w, out, &n) == MemStatus::Ok && n == 1);
  CHECK(out[0].dw[1] == (pc::kCsStall | pc::kWriteImmediate | pc::kGgtt) && out[0].dw[2] == 0x1000 && out[0].dw[3] == 0xabcd);
  w.ggtt = false;
  CHECK(p.plan(w, out, &n) == MemStatus::Ok && out[0].dw[1] == (pc::kCsStall | pc::kWriteImmediate));
}

void test_tlb_invalidate() {
  IntelGen7PipeControl p(variant(0x0166), kScratch);
  PipeControlCommand out[IntelGen7PipeControl::kMaxCommands];
  uint32_t n = 0;
  CHECK(p.plan({pc::kTlbInvalidate | pc::kTextureCacheInvalidate}, out, &n) == MemStatus::Ok && n == 2);
  // The pre-stall, then the invalidate with CS stall and a write immediate to the scratch dword.
  CHECK(out[0].dw[1] == (pc::kCsStall | pc::kStallAtScoreboard) && out[0].dw[2] == 0);
  CHECK(out[1].dw[1] == (pc::kTlbInvalidate | pc::kTextureCacheInvalidate | pc::kCsStall | pc::kWriteImmediate | pc::kGgtt));
  CHECK(out[1].dw[2] == kScratch);
  // With the caller's own post-sync write, that one is used.
  PipeControlRequest r{pc::kTlbInvalidate, PostSync::WriteImmediate, 0x2000, true, 7};
  CHECK(p.plan(r, out, &n) == MemStatus::Ok && n == 2 && out[1].dw[2] == 0x2000 && out[1].dw[3] == 7);
}

void test_splits() {
  PipeControlCommand out[IntelGen7PipeControl::kMaxCommands];
  uint32_t n = 0;
  IntelGen7PipeControl ivb(variant(0x0166), kScratch);
  IntelGen7PipeControl hsw(variant(0x0412), kScratch);
  // Depth stall with a depth cache flush: two commands on Ivy Bridge, one on Haswell.
  CHECK(ivb.plan({pc::kDepthStall | pc::kDepthCacheFlush}, out, &n) == MemStatus::Ok && n == 2);
  CHECK(out[0].dw[1] == pc::kDepthCacheFlush && out[1].dw[1] == pc::kDepthStall);
  CHECK(hsw.plan({pc::kDepthStall | pc::kDepthCacheFlush}, out, &n) == MemStatus::Ok && n == 1);
  // Stall at scoreboard with a render target flush: split everywhere.
  CHECK(hsw.plan({pc::kStallAtScoreboard | pc::kRenderTargetFlush}, out, &n) == MemStatus::Ok && n == 2);
  CHECK(out[0].dw[1] == pc::kRenderTargetFlush && out[1].dw[1] == pc::kStallAtScoreboard);
  // A timestamp after a render target flush: the write comes last, in its own command.
  PipeControlRequest ts{pc::kRenderTargetFlush | pc::kCsStall, PostSync::WriteTimestamp, 0x3008, true, 0};
  CHECK(hsw.plan(ts, out, &n) == MemStatus::Ok && n == 2);
  CHECK(out[0].dw[1] == pc::kRenderTargetFlush);
  CHECK(out[1].dw[1] == (pc::kCsStall | pc::kWriteTimestamp | pc::kGgtt) && out[1].dw[2] == 0x3008);
  // Everything at once on Ivy Bridge: flushes, scoreboard stall, depth stall, depth count.
  PipeControlRequest all{pc::kRenderTargetFlush | pc::kDepthCacheFlush | pc::kStallAtScoreboard | pc::kDepthStall | pc::kNotify,
                         PostSync::WriteDepthCount, 0x4000, true, 0};
  CHECK(ivb.plan(all, out, &n) == MemStatus::Ok && n == 3);
  CHECK(out[0].dw[1] == (pc::kRenderTargetFlush | pc::kDepthCacheFlush));
  CHECK(out[1].dw[1] == pc::kStallAtScoreboard);
  CHECK(out[2].dw[1] == (pc::kDepthStall | pc::kNotify | pc::kWriteDepthCount | pc::kGgtt) && out[2].dw[2] == 0x4000);
}

void test_rejections() {
  IntelGen7PipeControl ivb(variant(0x0166), kScratch);
  IntelGen7PipeControl hsw(variant(0x0412), kScratch);
  PipeControlCommand out[IntelGen7PipeControl::kMaxCommands];
  uint32_t n = 77;
  CHECK(ivb.plan({pc::kGlobalSnapshotCountReset | pc::kCsStall}, out, &n) == MemStatus::BadArgument && n == 77);
  CHECK(ivb.plan({pc::kStoreDataIndex}, out, &n) == MemStatus::BadArgument);
  CHECK(ivb.plan({pc::kLriPostSync, PostSync::WriteImmediate, 0x100}, out, &n) == MemStatus::BadArgument);
  CHECK(hsw.plan({pc::kLriPostSync, PostSync::WriteImmediate, 0x100}, out, &n) == MemStatus::Ok);
  CHECK(ivb.plan({pc::kWriteImmediate}, out, &n) == MemStatus::BadArgument);       // post-sync given as flags
  CHECK(ivb.plan({pc::kGgtt | pc::kCsStall}, out, &n) == MemStatus::BadArgument);
  CHECK(ivb.plan({1u << 6}, out, &n) == MemStatus::BadArgument);
  CHECK(ivb.plan({1u << 17}, out, &n) == MemStatus::BadArgument);
  CHECK(ivb.plan({0, PostSync::WriteImmediate, 0x102}, out, &n) == MemStatus::BadArgument);   // misaligned
  CHECK(ivb.plan({0, PostSync::WriteTimestamp, 0x104}, out, &n) == MemStatus::BadArgument);   // timestamps are qwords
  CHECK(ivb.plan({0, PostSync::WriteTimestamp, 0x108}, out, &n) == MemStatus::Ok);
  CHECK(ivb.plan({}, out, &n) == MemStatus::BadArgument);
  PipeControlRequest bad{0, static_cast<PostSync>(4), 0};
  CHECK(ivb.plan(bad, out, &n) == MemStatus::BadArgument);
}

void test_every_fourth() {
  uint32_t space[64] = {};
  hardware::intel_mem::IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  IntelGen7PipeControl ivb(variant(0x0f31), kScratch);
  for (uint32_t i = 0; i < 3; ++i) CHECK(ivb.emit(w, {pc::kRenderTargetFlush}) == MemStatus::Ok);
  CHECK(ivb.since_cs_stall() == 3);
  CHECK(ivb.emit(w, {pc::kRenderTargetFlush}) == MemStatus::Ok);
  CHECK(ivb.since_cs_stall() == 0);
  CHECK(space[1] == pc::kRenderTargetFlush && space[13] == (pc::kRenderTargetFlush | pc::kCsStall));
  // A fixed command with CS stall written elsewhere restarts the count.
  CHECK(ivb.emit(w, {pc::kDcFlush}) == MemStatus::Ok && ivb.since_cs_stall() == 1);
  ivb.observe(pc::kCsStall | pc::kDcFlush);
  CHECK(ivb.since_cs_stall() == 0);
  // Haswell has no such rule.
  IntelGen7PipeControl hsw(variant(0x0412), kScratch);
  for (uint32_t i = 0; i < 6; ++i) CHECK(hsw.emit(w, {pc::kDepthCacheFlush}) == MemStatus::Ok);
  CHECK(hsw.since_cs_stall() == 6);
  // The fourth, a depth-count write with a stall at scoreboard split: the CS stall lands on the one that is fourth.
  IntelGen7PipeControl b(variant(0x0166), kScratch);
  for (uint32_t i = 0; i < 2; ++i) CHECK(b.emit(w, {pc::kDcFlush}) == MemStatus::Ok);
  PipeControlCommand out[IntelGen7PipeControl::kMaxCommands];
  uint32_t n = 0;
  CHECK(b.plan({pc::kStallAtScoreboard, PostSync::WriteDepthCount, 0x40}, out, &n) == MemStatus::Ok && n == 2);
  CHECK(out[0].dw[1] == pc::kStallAtScoreboard && out[1].dw[1] == (pc::kCsStall | pc::kWriteDepthCount | pc::kGgtt));
}

void test_no_space() {
  uint32_t space[6] = {};
  hardware::intel_mem::IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  IntelGen7PipeControl p(variant(0x0166), kScratch);
  CHECK(p.emit(w, {pc::kTlbInvalidate}) == MemStatus::NoSpace);   // 8 dwords
  CHECK(w.count() == 0 && p.since_cs_stall() == 0);
  CHECK(p.emit(w, {pc::kDcFlush}) == MemStatus::Ok && w.count() == 4 && p.since_cs_stall() == 1);
  CHECK(p.emit(w, {pc::kDcFlush}) == MemStatus::NoSpace && w.count() == 4 && p.since_cs_stall() == 1);
}

// Every combination of the stage bits and post-sync operations, on each chip and at each count: every command obeys the rules, every
// requested bit appears in some command, and over a stream no four commands in a row lack CS stall on Ivy Bridge and Bay Trail.
void test_exhaustive() {
  const uint32_t bits[] = {pc::kDepthCacheFlush, pc::kStallAtScoreboard, pc::kStateCacheInvalidate, pc::kDcFlush, pc::kRenderTargetFlush,
                           pc::kDepthStall,      pc::kTlbInvalidate,     pc::kCsStall,              pc::kNotify,  pc::kMediaStateClear,
                           pc::kStoreDataIndex};
  constexpr uint32_t kBits = sizeof(bits) / sizeof(bits[0]);
  uint32_t checked = 0;
  for (uint16_t device : {0x0166, 0x0f31, 0x0412}) {
    const Gen7Variant v = variant(device);
    const bool ivb_or_byt = !v.hsw();
    for (uint32_t start = 0; start < 4; ++start) {
      for (uint32_t combo = 0; combo < (1u << kBits); ++combo) {
        for (uint32_t post = 0; post < 4; ++post) {
          PipeControlRequest r;
          for (uint32_t i = 0; i < kBits; ++i)
            if (combo & (1u << i)) r.flags |= bits[i];
          r.post = static_cast<PostSync>(post);
          r.address = post != 0 ? 0x1000 : 0;
          r.data = post == 1 ? 5 : 0;
          IntelGen7PipeControl p(v, kScratch);
          for (uint32_t s = 0; s < start; ++s) p.observe(0);
          PipeControlCommand out[IntelGen7PipeControl::kMaxCommands];
          uint32_t n = 0;
          const MemStatus st = p.plan(r, out, &n);
          const bool expect_reject = r.flags == 0 && post == 0 ? true : ((r.flags & pc::kStoreDataIndex) && post == 0);
          if (expect_reject) {
            CHECK(st == MemStatus::BadArgument);
            continue;
          }
          CHECK(st == MemStatus::Ok);
          if (st != MemStatus::Ok) continue;
          uint32_t seen = 0;
          uint32_t since = start;
          bool post_seen = post == 0;
          for (uint32_t i = 0; i < n; ++i) {
            if (!obeys_rules(out[i], ivb_or_byt)) {
              printf("device 0x%04x flags 0x%08x post %u: command %u dw1 0x%08x breaks a rule\n", device, r.flags, post, i, out[i].dw[1]);
              ++g_failed;
            }
            seen |= out[i].dw[1];
            if ((out[i].dw[1] & pc::kCsStall) != 0) since = 0;
            else ++since;
            if (ivb_or_byt) CHECK(since <= 3);
            if (((out[i].dw[1] & pc::kPostSyncMask) >> pc::kPostSyncShift) == post && out[i].dw[2] == 0x1000) post_seen = true;
          }
          CHECK((seen & r.flags) == r.flags);
          CHECK(post_seen);
          // The caller's post-sync write is in the last command.
          if (post != 0) CHECK(((out[n - 1].dw[1] & pc::kPostSyncMask) >> pc::kPostSyncShift) == post && out[n - 1].dw[2] == 0x1000);
          ++checked;
        }
      }
    }
  }
  CHECK(checked > 3 * 4 * 2048 * 3);
}

}  // namespace

int main() {
  test_simple();
  test_tlb_invalidate();
  test_splits();
  test_rejections();
  test_every_fourth();
  test_no_space();
  test_exhaustive();
  if (g_failed) {
    printf("IntelGen7PipeControlTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7PipeControlTest: all passed\n");
  return 0;
}
