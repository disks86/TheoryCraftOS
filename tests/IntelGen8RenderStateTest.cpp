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

// Render state helpers of docs/Hardware/Intel/Gen8Broadwell.md 11.2 to 11.4: the PIPE_CONTROL rules (each rule's fix-up and refusal),
// the barrier sequences, the L3 configurations and L3CNTLREG, the change sequence, and the URB split with its edge cases.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8L3Urb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8PipeControl.hpp"

using namespace hardware::intel_gen8;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Buffer {
  explicit Buffer(uint32_t n) : dwords(n, 0xDEADBEEFu), w(ArrayView<uint32_t>(dwords.data(), dwords.size())) {}
  std::vector<uint32_t> dwords;
  IntelMemCommandWriter w;
  std::vector<uint32_t> written() const { return std::vector<uint32_t>(dwords.begin(), dwords.begin() + w.count()); }
};

using P = Gen8Pipeline;

uint32_t fixed(uint32_t flags, P pipe = P::Render3D, uint64_t scratch = 0x100) {
  PipeControl p{flags, 0, 0};
  const PipeControlCheck c = IntelGen8PipeControl::fix_up(p, pipe, scratch);
  return c.status == MemStatus::Ok ? p.flags : 0xFFFFFFFFu;
}

uint32_t rule(uint32_t flags, P pipe = P::Render3D, uint64_t address = 0) {
  return IntelGen8PipeControl::check({flags, address, 0}, pipe).rule;
}

void test_rules() {
  // Rule 1: a lone CS stall gains a scoreboard stall.
  CHECK(fixed(pc::kCsStall) == (pc::kCsStall | pc::kStallAtScoreboard));
  CHECK(fixed(pc::kCsStall | pc::kDcFlush) == (pc::kCsStall | pc::kDcFlush));
  CHECK(rule(pc::kCsStall) == 1);
  // Rule 2: state cache invalidate gains CS stall, and then rule 1.
  CHECK(fixed(pc::kStateCacheInvalidate) == (pc::kStateCacheInvalidate | pc::kCsStall | pc::kStallAtScoreboard));
  CHECK(rule(pc::kStateCacheInvalidate) == 2);
  // Rule 3: VF invalidate gains a write immediate to the scratch address.
  PipeControl vf{pc::kVfCacheInvalidate, 0, 5};
  CHECK(IntelGen8PipeControl::fix_up(vf, P::Render3D, 0x2000).status == MemStatus::Ok);
  CHECK(vf.flags == (pc::kVfCacheInvalidate | pc::kWriteImmediate) && vf.address == 0x2000 && vf.data == 0);
  PipeControl vf_bad{pc::kVfCacheInvalidate, 0, 0};
  CHECK(IntelGen8PipeControl::fix_up(vf_bad, P::Render3D, 0x2004).rule == 3);
  CHECK(rule(pc::kVfCacheInvalidate) == 3);
  // Rule 4.
  CHECK(fixed(pc::kTlbInvalidate) == (pc::kTlbInvalidate | pc::kCsStall | pc::kStallAtScoreboard));
  CHECK(fixed(pc::kMediaStateClear) == (pc::kMediaStateClear | pc::kCsStall | pc::kStallAtScoreboard));
  CHECK(rule(pc::kIndirectStateDisable) == 4);
  // Rule 5: store data index needs a post-sync op; it cannot be fixed.
  CHECK(fixed(pc::kStoreDataIndex) == 0xFFFFFFFFu);
  CHECK(rule(pc::kStoreDataIndex | pc::kWriteImmediate) == 0);
  // Rule 6.
  CHECK(rule(pc::kDepthStall | pc::kStallAtScoreboard) == 6);
  CHECK(rule(pc::kDepthStall | pc::kRenderTargetFlush) == 6);
  CHECK(rule(pc::kDepthStall | pc::kRenderTargetFlush | pc::kDepthCacheFlush) == 0);   // 16.3's PMA-fix closing barrier
  CHECK(rule(pc::kWriteTimestamp | pc::kRenderTargetFlush) == 6);
  CHECK(rule(pc::kWriteDepthCount | pc::kStallAtScoreboard) == 6);
  CHECK(rule(pc::kWriteDepthCount | pc::kDepthStall) == 0);
  // Rule 7: in the GPGPU pipeline flushes and post-sync ops need CS stall; pure invalidates do not.
  CHECK(fixed(pc::kDcFlush, P::Gpgpu) == (pc::kDcFlush | pc::kCsStall));
  CHECK(fixed(pc::kWriteImmediate, P::Gpgpu) == (pc::kWriteImmediate | pc::kCsStall));
  CHECK(fixed(pc::kTextureCacheInvalidate, P::Gpgpu) == pc::kTextureCacheInvalidate);
  CHECK(fixed(pc::kDcFlush, P::Render3D) == pc::kDcFlush);
  CHECK(rule(pc::kNotify, P::Gpgpu) == 7);
  // Reserved and never-use bits.
  CHECK(rule(pc::kGlobalSnapshotReset) == 12);
  CHECK(rule(1u << 26) == 12);
  CHECK(rule(1u << 22) == 12);
  CHECK(rule(1u << 6) == 12);
  // A post-sync address must be 8-byte aligned.
  CHECK(rule(pc::kWriteImmediate, P::Render3D, 0x1004) == 11);
}

void test_encoding_and_sequences() {
  Buffer b(64);
  CHECK(IntelGen8PipeControl::emit(b.w, {pc::kWriteTimestamp | pc::kGlobalGtt, 0x123456789000ull, 0xAABBCCDD11223344ull}) == MemStatus::Ok);
  CHECK(b.written() == (std::vector<uint32_t>{0x7a000004, pc::kWriteTimestamp | pc::kGlobalGtt, 0x56789000, 0x1234, 0x11223344, 0xAABBCCDD}));
  CHECK(IntelGen8PipeControl::emit(b.w, {pc::kWriteImmediate, 0x1001, 0}) == MemStatus::BadArgument);

  Buffer s(64);
  CHECK(IntelGen8PipeControl::emit_pipeline_select(s.w, P::Render3D, P::Gpgpu, 0x100) == MemStatus::Ok);
  const std::vector<uint32_t> got = s.written();
  CHECK(got.size() == 6 + 6 + 2 + 1);
  CHECK(got[1] == (pc::kRenderTargetFlush | pc::kDepthCacheFlush | pc::kDcFlush | pc::kCsStall));
  CHECK(got[7] == (pc::kTextureCacheInvalidate | pc::kConstantCacheInvalidate | pc::kStateCacheInvalidate | pc::kInstructionCacheInvalidate |
                   pc::kCsStall | pc::kStallAtScoreboard));
  CHECK(got[12] == 0x780e0000 && got[13] == 0);
  CHECK(got[14] == 0x69040002);
  Buffer s3(64);
  CHECK(IntelGen8PipeControl::emit_pipeline_select(s3.w, P::Gpgpu, P::Render3D, 0x100) == MemStatus::Ok);
  CHECK(s3.w.count() == 13 && s3.dwords[12] == 0x69040000);

  Buffer e(64);
  CHECK(IntelGen8PipeControl::emit_before_state_base_address(e.w, P::Render3D, 0x200) == MemStatus::Ok);
  CHECK(e.dwords[1] == (pc::kRenderTargetFlush | pc::kDepthCacheFlush | pc::kDcFlush | pc::kCsStall | pc::kWriteImmediate) && e.dwords[2] == 0x200);
  CHECK(IntelGen8PipeControl::emit_after_state_base_address(e.w, P::Render3D, 0x200) == MemStatus::Ok);
  CHECK(e.dwords[7] == (pc::kTextureCacheInvalidate | pc::kConstantCacheInvalidate | pc::kStateCacheInvalidate | pc::kCsStall |
                        pc::kStallAtScoreboard));
  CHECK(IntelGen8PipeControl::emit_end_of_pipe_sync(e.w, P::Render3D, pc::kTlbInvalidate, 0x200, 0) == MemStatus::BadArgument);
  CHECK(IntelGen8PipeControl::emit_end_of_pipe_sync(e.w, P::Render3D, 0, 0x204, 0) == MemStatus::BadArgument);

  Buffer tiny(5);
  CHECK(IntelGen8PipeControl::emit(tiny.w, {pc::kDcFlush, 0, 0}) == MemStatus::NoSpace);

  CHECK(IntelGen8PipeControl::timestamp_delta(0xFFFFFFFF0ull, 0x10ull) == 0x20);
  CHECK(IntelGen8PipeControl::timestamp_delta(0xF00000000000ull | 5, 9) == 4);   // bits above 35 are ignored
  CHECK(IntelGen8PipeControl::timestamp_ns(1000) == 80000);
}

void test_l3() {
  Gen8L3Config c;
  uint32_t v = 0;
  CHECK(IntelGen8L3Urb::config(1, Gen8Platform::Broadwell, &c) && c.urb == 48 && c.all == 48);
  CHECK(IntelGen8L3Urb::cntlreg(c, &v) && v == ((48u << 1) | (48u << 25)));
  CHECK(IntelGen8L3Urb::config(2, Gen8Platform::Broadwell, &c) && IntelGen8L3Urb::cntlreg(c, &v));
  CHECK(v == ((48u << 1) | (32u << 11) | (16u << 18)));
  CHECK(IntelGen8L3Urb::config(6, Gen8Platform::Broadwell, &c) && c.slm == 24);
  CHECK(IntelGen8L3Urb::cntlreg(c, &v) && (v & 1) == 1 && ((v >> 1) & 0x7F) == 16);
  CHECK(IntelGen8L3Urb::config(8, Gen8Platform::Cherryview, &c) && c.slm == 32 && c.dc == 32 && c.ro == 16);
  CHECK(!IntelGen8L3Urb::config(0, Gen8Platform::Broadwell, &c));
  CHECK(!IntelGen8L3Urb::config(9, Gen8Platform::Broadwell, &c));
  CHECK(!IntelGen8L3Urb::cntlreg({0, 48, 32, 16, 0}, &v));   // ALL with DC
  CHECK(!IntelGen8L3Urb::cntlreg({0, 128, 0, 0, 0}, &v));

  CHECK(IntelGen8L3Urb::way_bytes(*gen8_find_device(0x1606)) == 4096);
  CHECK(IntelGen8L3Urb::way_bytes(*gen8_find_device(0x1616)) == 8192);
  CHECK(IntelGen8L3Urb::way_bytes(*gen8_find_device(0x1626)) == 16384);
  CHECK(IntelGen8L3Urb::way_bytes(*gen8_find_device(0x22b0)) == 4096);
  CHECK(IntelGen8L3Urb::config(1, Gen8Platform::Broadwell, &c));
  CHECK(IntelGen8L3Urb::urb_bytes(*gen8_find_device(0x1606), c) == 192u << 10);
  CHECK(IntelGen8L3Urb::urb_bytes(*gen8_find_device(0x1616), c) == 384u << 10);

  Buffer b(32);
  CHECK(IntelGen8L3Urb::emit_change(b.w, 0x60000060) == MemStatus::Ok);
  const std::vector<uint32_t> got = b.written();
  CHECK(got.size() == 21);
  CHECK(got[1] == (pc::kDcFlush | pc::kCsStall) && got[13] == (pc::kDcFlush | pc::kCsStall));
  CHECK(got[7] == (pc::kTextureCacheInvalidate | pc::kConstantCacheInvalidate | pc::kInstructionCacheInvalidate | pc::kStateCacheInvalidate |
                   pc::kCsStall | pc::kStallAtScoreboard));
  CHECK(got[18] == 0x11000001 && got[19] == 0x7034 && got[20] == 0x60000060);
  Buffer small(20);
  CHECK(IntelGen8L3Urb::emit_change(small.w, 0) == MemStatus::NoSpace && small.w.count() == 0);
}

void test_urb() {
  const Gen8Limits gt2 = gen8_limits(*gen8_find_device(0x1616));
  Gen8UrbAllocation a;
  // VS only, 2 units per entry, 384 KiB: 48 chunks, 44 after push constants.
  Gen8UrbStageRequest vs_only[4] = {{true, 2}, {}, {}, {}};
  CHECK(allocate_urb(gt2, 384u << 10, vs_only, &a) == MemStatus::Ok);
  CHECK(a.stage[0].start == 4 && a.stage[0].entries == 2560 && a.stage[0].entries % 8 == 0);
  CHECK(a.stage[1].entries == 0 && a.stage[1].start == 4 && a.stage[3].entries == 0);
  CHECK(a.dw1(Gen8Stage::Vs) == ((4u << 25) | (1u << 16) | 2560u));
  // All four stages: placed in order, inside the URB, minimums met, VS at least 192 with tessellation.
  Gen8UrbStageRequest all[4] = {{true, 4}, {true, 2}, {true, 4}, {true, 16}};
  CHECK(allocate_urb(gt2, 384u << 10, all, &a) == MemStatus::Ok);
  uint32_t end = 4;
  for (uint32_t i = 0; i < 4; ++i) {
    CHECK(a.stage[i].start == end);
    const uint32_t chunks = (a.stage[i].entries * a.stage[i].entry_size * 64 + 8191) / 8192;
    end += chunks;
    CHECK(a.stage[i].entries >= gt2.min_urb_entries[i] && a.stage[i].entries <= gt2.max_urb_entries[i]);
  }
  CHECK(end <= 48);
  CHECK(a.stage[0].entries >= 192 && a.stage[0].entries % 8 == 0);
  CHECK(a.stage[3].entries >= 8);   // size 16: no multiple-of-8 rule
  // Too small for the minimums.
  Gen8UrbStageRequest huge[4] = {{true, 512}, {}, {}, {true, 512}};
  CHECK(allocate_urb(gt2, 64u << 10, huge, &a) == MemStatus::NoSpace);
  // Bad requests.
  Gen8UrbStageRequest no_vs[4] = {{}, {}, {}, {true, 2}};
  CHECK(allocate_urb(gt2, 384u << 10, no_vs, &a) == MemStatus::BadArgument);
  Gen8UrbStageRequest hs_only[4] = {{true, 2}, {true, 2}, {}, {}};
  CHECK(allocate_urb(gt2, 384u << 10, hs_only, &a) == MemStatus::BadArgument);
  Gen8UrbStageRequest zero[4] = {{true, 0}, {}, {}, {}};
  CHECK(allocate_urb(gt2, 384u << 10, zero, &a) == MemStatus::BadArgument);
  Gen8UrbStageRequest big[4] = {{true, 513}, {}, {}, {}};
  CHECK(allocate_urb(gt2, 384u << 10, big, &a) == MemStatus::BadArgument);
  CHECK(allocate_urb(gt2, 32u << 10, vs_only, &a) == MemStatus::BadArgument);   // no room past the push constants
  CHECK(allocate_urb(gt2, 2u << 20, vs_only, &a) == MemStatus::BadArgument);     // past the start field
  // Cherryview with tessellation: 192 VS entries, HS minimum 1 rounded to 8.
  const Gen8Limits chv = gen8_limits(*gen8_find_device(0x22b0));
  Gen8UrbStageRequest tess[4] = {{true, 2}, {true, 1}, {true, 2}, {}};
  CHECK(allocate_urb(chv, 192u << 10, tess, &a) == MemStatus::Ok);
  CHECK(a.stage[0].entries >= 192 && a.stage[1].entries >= 8 && a.stage[1].entries <= 80 && a.stage[2].entries >= 34);

  const Gen8PushConstantSplit p = push_constant_split();
  CHECK(p.offset_kib[4] == 24 && p.size_kib[4] == 8 && p.offset_kib[3] == 18);
  uint32_t total = 0;
  for (uint32_t s : p.size_kib) total += s;
  CHECK(total == 32);
  CHECK(push_constant_alloc_dw1(24, 8) == ((24u << 16) | 8u));
}

}  // namespace

int main() {
  test_rules();
  test_encoding_and_sequences();
  test_l3();
  test_urb();
  if (g_failed) {
    printf("IntelGen8RenderStateTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8RenderStateTest: all passed\n");
  return 0;
}
