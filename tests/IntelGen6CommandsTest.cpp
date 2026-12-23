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

// The ring sequences of the Sandy Bridge unit (Gen6SandyBridge.md 10.3 to 10.5, 11.9): exact dwords of every recipe, each PIPE_CONTROL
// rule, MI_SET_CONTEXT flag rules, batch placement and register rules, and that every emitter writes nothing when its writer is short
// by any amount or an argument is bad.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Commands.hpp"

using namespace hardware::intel_gen6;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kFill = 0xA5A5A5A5u;

struct Buffer {
  explicit Buffer(uint32_t size = 256) : space(size, kFill), writer(ArrayView<uint32_t>(space.data(), size)) {}
  std::vector<uint32_t> written() const { return std::vector<uint32_t>(space.begin(), space.begin() + static_cast<long>(writer.count())); }
  bool untouched() const {
    for (uint32_t v : space)
      if (v != kFill) return false;
    return writer.count() == 0;
  }
  std::vector<uint32_t> space;
  IntelMemCommandWriter writer;
};

bool same(const std::vector<uint32_t>& got, const std::vector<uint32_t>& want) {
  if (got == want) return true;
  printf("  got %zu dwords, want %zu\n", got.size(), want.size());
  for (size_t i = 0; i < got.size() || i < want.size(); ++i)
    printf("   [%2zu] %08x %08x%s\n", i, i < got.size() ? got[i] : 0, i < want.size() ? want[i] : 0,
           (i < got.size() && i < want.size() && got[i] == want[i]) ? "" : "  <");
  return false;
}

// Runs `emit` against writers of every size below `need`: each must fail with NoSpace and write nothing; then exactly `need`.
template <typename F>
void every_short_writer(uint32_t need, F emit) {
  for (uint32_t size = 0; size < need; ++size) {
    Buffer b(size);
    CHECK(emit(b.writer) == MemStatus::NoSpace);
    CHECK(b.untouched());
  }
  Buffer exact(need);
  CHECK(emit(exact.writer) == MemStatus::Ok && exact.writer.count() == need);
}

const EngineAddresses kAt{0x00010000, 0x00020000};
constexpr uint32_t kSeq = 0x12345678;

// The preamble of 11.9 rule 1 with scratch 0x20000.
const std::vector<uint32_t> kPreamble = {0x7A000002, 0x00100002, 0, 0, 0x7A000002, 0x00004000, 0x00020004, 0};

std::vector<uint32_t> cat(std::vector<uint32_t> a, const std::vector<uint32_t>& b) {
  a.insert(a.end(), b.begin(), b.end());
  return a;
}

void test_pipe_control_rules() {
  PipeControl c;
  CHECK(pipe_control_check(c) == PipeControlRule::None);
  c.flags = pc::kCsStall;
  CHECK(pipe_control_check(c) == PipeControlRule::CsStallAlone);
  CHECK(pipe_control_normalize(pc::kCsStall) == (pc::kCsStall | pc::kStallAtPixelScoreboard));
  CHECK(pipe_control_normalize(pc::kCsStall | pc::kDepthStall) == (pc::kCsStall | pc::kDepthStall));
  CHECK(pipe_control_normalize(pc::kTextureCacheInvalidate) == pc::kTextureCacheInvalidate);
  c.flags = pc::kDepthStall | pc::kRenderTargetCacheFlush;
  CHECK(pipe_control_check(c) == PipeControlRule::DepthStallWithFlush);
  c.flags = pc::kDepthStall | pc::kDepthCacheFlush;
  CHECK(pipe_control_check(c) == PipeControlRule::DepthStallWithFlush);
  c.flags = pc::kTlbInvalidate | pc::kCsStall | pc::kStallAtPixelScoreboard;
  CHECK(pipe_control_check(c) == PipeControlRule::TlbWithoutPostSync);
  c.flags = pc::kTlbInvalidate | pc::kWriteImmediate;
  c.address = 0x1000;
  CHECK(pipe_control_check(c) == PipeControlRule::TlbWithoutPostSync);
  c.flags |= pc::kCsStall;
  CHECK(pipe_control_check(c) == PipeControlRule::None);
  c.flags = pc::kRenderTargetCacheFlush | pc::kTextureCacheInvalidate;
  c.address = 0;
  CHECK(pipe_control_check(c) == PipeControlRule::FlushWithInvalidate);
  c.flags = pc::kWriteDepthCount;
  c.address = 0x1000;
  CHECK(pipe_control_check(c) == PipeControlRule::DepthCountWithoutStall);
  c.flags = pc::kWriteDepthCount | pc::kDepthStall;
  CHECK(pipe_control_check(c) == PipeControlRule::None);
  c.flags = pc::kWriteImmediate;
  c.address = 0x1004;
  CHECK(pipe_control_check(c) == PipeControlRule::AddressNotAllowed);
  c.address = 0x100000000ull;
  CHECK(pipe_control_check(c) == PipeControlRule::AddressNotAllowed);
  c.address = 0x1000;
  c.data = 0x100000000ull;
  CHECK(pipe_control_check(c) == PipeControlRule::WideImmediateIn4Dwords);
  c.form = PipeControlForm::Dword5;
  CHECK(pipe_control_check(c) == PipeControlRule::None);
  c.flags = 0;
  CHECK(pipe_control_check(c) == PipeControlRule::AddressWithoutPostSync);
  c.flags = 1u << 21;   // store data index: not a bit the kernel's PIPE_CONTROL uses on this generation
  c.address = c.data = 0;
  CHECK(pipe_control_check(c) == PipeControlRule::UnknownBits);
  c.flags = 1u << 31;
  CHECK(pipe_control_check(c) == PipeControlRule::UnknownBits);
  for (uint32_t r = 0; r <= static_cast<uint32_t>(PipeControlRule::WideImmediateIn4Dwords); ++r)
    CHECK(pipe_control_rule_name(static_cast<PipeControlRule>(r))[0] != '?');
  CHECK(pipe_control_needs_preamble(pc::kRenderTargetCacheFlush) && pipe_control_needs_preamble(pc::kDepthStall));
  CHECK(!pipe_control_needs_preamble(pc::kDepthCacheFlush | pc::kCsStall));
  // Every single bit of dword 1 alone: either accepted, or refused with a rule; never written when refused.
  for (uint32_t bit = 0; bit < 32; ++bit) {
    PipeControl one;
    one.flags = 1u << bit;
    if (one.flags & pc::kPostSyncMask) one.address = 0x2000;
    Buffer b(8);
    PipeControlRule rule = PipeControlRule::None;
    const MemStatus st = emit_pipe_control(b.writer, one, &rule);
    CHECK((st == MemStatus::Ok) == (rule == PipeControlRule::None));
    if (st != MemStatus::Ok) CHECK(b.untouched());
  }
}

void test_pipe_control_encoding() {
  PipeControl c;
  c.flags = pc::kWriteImmediate | pc::kCsStall | pc::kDepthCacheFlush;
  c.address = 0x00ABC008;
  c.data = 0x55;
  Buffer b;
  CHECK(emit_pipe_control(b.writer, c) == MemStatus::Ok);
  CHECK(same(b.written(), {0x7A000002, 0x00104001, 0x00ABC00C, 0x55}));
  c.form = PipeControlForm::Dword5;
  c.data = 0x1122334455667788ull;
  Buffer b5;
  CHECK(emit_pipe_control(b5.writer, c) == MemStatus::Ok);
  CHECK(same(b5.written(), {0x7A000003, 0x00104001, 0x00ABC00C, 0x55667788, 0x11223344}));
  // No post-sync operation: address dword 0.
  PipeControl stall;
  stall.flags = pc::kCsStall | pc::kStallAtPixelScoreboard;
  Buffer s;
  CHECK(emit_pipe_control(s.writer, stall) == MemStatus::Ok && same(s.written(), {0x7A000002, 0x00100002, 0, 0}));
  // The preamble, and a command that needs it.
  Buffer p;
  CHECK(emit_preamble(p.writer, 0x20000) == MemStatus::Ok && same(p.written(), kPreamble));
  CHECK(emit_preamble(p.writer, 0x20004) == MemStatus::BadArgument);
  PipeControl rt;
  rt.flags = pc::kRenderTargetCacheFlush | pc::kCsStall;
  Buffer q;
  CHECK(emit_pipe_control_with_preamble(q.writer, rt, 0x20000) == MemStatus::Ok);
  CHECK(same(q.written(), cat(kPreamble, {0x7A000002, 0x00101000, 0, 0})));
  Buffer q2;
  PipeControl tex;
  tex.flags = pc::kTextureCacheInvalidate;
  CHECK(emit_pipe_control_with_preamble(q2.writer, tex, 0x20000) == MemStatus::Ok && q2.writer.count() == 4);
  every_short_writer(12, [&](IntelMemCommandWriter& w) { return emit_pipe_control_with_preamble(w, rt, 0x20000); });
  every_short_writer(8, [&](IntelMemCommandWriter& w) { return emit_preamble(w, 0x20000); });
  every_short_writer(5, [&](IntelMemCommandWriter& w) { return emit_pipe_control(w, c); });
}

void test_flush_dw() {
  Buffer b;
  CHECK(emit_flush_dw_index(b.writer, mi::kFlushDwInvalidateTlb, 0x100, 7) == MemStatus::Ok);
  CHECK(same(b.written(), {0x13244001, 0x104, 7}));
  Buffer bad;
  CHECK(emit_flush_dw_index(bad.writer, 1u << 8, 0x100, 7) == MemStatus::BadArgument && bad.untouched());
  CHECK(emit_flush_dw_index(bad.writer, 0, 0x104, 7) == MemStatus::BadArgument && bad.untouched());
  CHECK(emit_flush_dw_index(bad.writer, 0, 0x1000, 7) == MemStatus::BadArgument && bad.untouched());
  every_short_writer(3, [](IntelMemCommandWriter& w) { return emit_flush_dw_index(w, 0, 0x200, 0); });
}

void test_recipes() {
  {  // Render flush: preamble, RT and depth flush with CS stall.
    Buffer b;
    CHECK(emit_flush(Engine::Render, kAt, b.writer) == MemStatus::Ok);
    CHECK(same(b.written(), cat(kPreamble, {0x7A000002, 0x00101001, 0, 0})));
    CHECK(b.writer.count() == flush_dwords(Engine::Render));
  }
  {  // Render invalidate: preamble, then TLB, instruction, texture, VF, constant and state invalidates writing to scratch with CS stall.
    Buffer b;
    CHECK(emit_invalidate(Engine::Render, kAt, b.writer) == MemStatus::Ok);
    CHECK(same(b.written(), cat(kPreamble, {0x7A000002, 0x00144C1C, 0x00020004, 0})));
    CHECK(b.writer.count() == invalidate_dwords(Engine::Render));
  }
  {  // Video: flush writes to index 0x200; invalidate adds TLB and BSD.
    Buffer f, i;
    CHECK(emit_flush(Engine::Video, kAt, f.writer) == MemStatus::Ok && same(f.written(), {0x13204001, 0x204, 0, 0}));
    CHECK(emit_invalidate(Engine::Video, kAt, i.writer) == MemStatus::Ok && same(i.written(), {0x13244081, 0x204, 0, 0}));
  }
  {  // Blitter: invalidate adds TLB only.
    Buffer f, i;
    CHECK(emit_flush(Engine::Blitter, kAt, f.writer) == MemStatus::Ok && same(f.written(), {0x13204001, 0x204, 0, 0}));
    CHECK(emit_invalidate(Engine::Blitter, kAt, i.writer) == MemStatus::Ok && same(i.written(), {0x13244001, 0x204, 0, 0}));
  }
  {  // Tails.
    Buffer r;
    CHECK(emit_tail(Engine::Render, kAt, kSeq, r.writer) == MemStatus::Ok);
    CHECK(same(r.written(), cat(kPreamble, {0x7A000002, 0x00105021, 0x00010104, kSeq, 0x01000000, 0})));
    CHECK(r.writer.count() == tail_dwords(Engine::Render));
    Buffer v;
    CHECK(emit_tail(Engine::Video, kAt, kSeq, v.writer) == MemStatus::Ok);
    CHECK(same(v.written(), {0x13204001, 0x104, kSeq, 0x00400000u | (kSeq & 0x3FFFFF), 0x01000000, 0}));
    CHECK(v.writer.count() == tail_dwords(Engine::Video) && (v.writer.count() & 1) == 0);
  }
  // Bad addresses: a status page not page aligned, a render scratch not 8-byte aligned, either above 4 GiB.
  for (Engine e : {Engine::Render, Engine::Video, Engine::Blitter}) {
    const EngineAddresses bad_page{0x10100, 0x20000};
    const EngineAddresses high{0x100000000ull, 0x20000};
    Buffer b;
    CHECK(emit_flush(e, bad_page, b.writer) == MemStatus::BadArgument && b.untouched());
    CHECK(emit_invalidate(e, high, b.writer) == MemStatus::BadArgument && b.untouched());
    CHECK(emit_tail(e, bad_page, 1, b.writer) == MemStatus::BadArgument && b.untouched());
    every_short_writer(flush_dwords(e), [&](IntelMemCommandWriter& w) { return emit_flush(e, kAt, w); });
    every_short_writer(invalidate_dwords(e), [&](IntelMemCommandWriter& w) { return emit_invalidate(e, kAt, w); });
    every_short_writer(tail_dwords(e), [&](IntelMemCommandWriter& w) { return emit_tail(e, kAt, 9, w); });
  }
  const EngineAddresses odd_scratch{0x10000, 0x20004};
  Buffer b;
  CHECK(emit_flush(Engine::Render, odd_scratch, b.writer) == MemStatus::BadArgument && b.untouched());
  CHECK(emit_flush(Engine::Video, odd_scratch, b.writer) == MemStatus::Ok);   // the scratch is the render engine's only
  CHECK(engine_base(Engine::Video) == 0x12000 && engine_name(Engine::Blitter)[0] == 'b');
}

void test_batch_start_and_request() {
  Buffer b;
  CHECK(emit_batch_start(b.writer, 0x00400000, true) == MemStatus::Ok);
  CHECK(emit_batch_start(b.writer, 0x00400000, false) == MemStatus::Ok);
  CHECK(same(b.written(), {0x18800000, 0x00400000, 0x18800100, 0x00400000}));
  Buffer bad;
  CHECK(emit_batch_start(bad.writer, 0x00400002, true) == MemStatus::BadArgument && bad.untouched());
  CHECK(emit_batch_start(bad.writer, 0x100000000ull, true) == MemStatus::BadArgument && bad.untouched());
  every_short_writer(2, [](IntelMemCommandWriter& w) { return emit_batch_start(w, 0x1000, false); });

  for (Engine e : {Engine::Render, Engine::Video, Engine::Blitter}) {
    for (bool sw : {false, true}) {
      Request r;
      r.engine = e;
      r.at = kAt;
      r.batch = 0x00800000;
      r.sequence = 42;
      r.switch_directory = sw;
      r.directory_base = 0x7FF00000u & 0xFFFF0000u;
      Buffer full(512);
      CHECK(emit_request(r, full.writer) == MemStatus::Ok);
      CHECK(full.writer.count() == request_dwords(r));
      // Assemble the expected sequence from the parts.
      Buffer parts(512);
      if (sw) CHECK(emit_address_space_switch(e, kAt, r.directory_base, parts.writer) == MemStatus::Ok);
      CHECK(emit_invalidate(e, kAt, parts.writer) == MemStatus::Ok);
      CHECK(emit_batch_start(parts.writer, r.batch, false) == MemStatus::Ok);
      CHECK(emit_tail(e, kAt, 42, parts.writer) == MemStatus::Ok);
      CHECK(same(full.written(), parts.written()));
      every_short_writer(request_dwords(r), [&](IntelMemCommandWriter& w) { return emit_request(r, w); });
      Request bad_batch = r;
      bad_batch.batch = 0x00800001;
      Buffer nb;
      CHECK(emit_request(bad_batch, nb.writer) == MemStatus::BadArgument && nb.untouched());
    }
  }
}

void test_address_space_switch() {
  uint32_t base = 0;
  CHECK(directory_base_value(0, &base) && base == 0);
  CHECK(directory_base_value(512 * 1024 - 512, &base) && base == ((512u * 1024 - 512) * 4u) << 10);
  CHECK(!directory_base_value(8, &base));                    // not 64-byte aligned
  CHECK(!directory_base_value(512 * 1024 - 496, &base));     // the 512 entries run past the table
  CHECK(directory_base_value(16, &base) && base == 0x10000);

  {  // Video: flush, the loads and store, padding, flush, invalidate.
    Buffer b;
    CHECK(emit_address_space_switch(Engine::Video, kAt, 0x00FF0000, b.writer) == MemStatus::Ok);
    const std::vector<uint32_t> flush = {0x13204001, 0x204, 0, 0};
    const std::vector<uint32_t> body = {
        0, 0x11000001, 0x12220, 0xFFFFFFFF,
        0, 0x11000001, 0x12228, 0x00FF0000,
        0x12400001, 0x12228, 0x00010200,
        0, 0x11000001, 0x120C0, 0x02000200,
        0,   // pad to a qword
    };
    CHECK(same(b.written(), cat(cat(cat(flush, body), flush), {0x13244081, 0x204, 0, 0})));
    CHECK(b.writer.count() == address_space_switch_dwords(Engine::Video));
  }
  {  // Render: the store goes to the scratch.
    Buffer b;
    CHECK(emit_address_space_switch(Engine::Render, kAt, 0x00FF0000, b.writer) == MemStatus::Ok);
    const auto w = b.written();
    CHECK(w.size() == address_space_switch_dwords(Engine::Render));
    CHECK(w[12] == 0 && w[13] == 0x11000001 && w[14] == 0x2220 && w[15] == 0xFFFFFFFF);
    CHECK(w[20] == 0x12400001 && w[21] == 0x2228 && w[22] == 0x20000);
    CHECK(w[25] == 0x20C0 && w[26] == 0x02000200 && w[27] == 0);
    CHECK((w.size() & 1) == 0);
  }
  for (Engine e : {Engine::Render, Engine::Video, Engine::Blitter}) {
    every_short_writer(address_space_switch_dwords(e), [&](IntelMemCommandWriter& w) {
      return emit_address_space_switch(e, kAt, 0x10000, w);
    });
    Buffer bad;
    CHECK(emit_address_space_switch(e, kAt, 0x10400, bad.writer) == MemStatus::BadArgument && bad.untouched());
  }
}

void test_set_context() {
  uint32_t flags = 0;
  ContextSwitch first;
  first.image = 0x00300000;
  CHECK(context_switch_flags(first, &flags) == MemStatus::Ok && flags == 0x109);   // bits 8, 3, 0
  ContextSwitch again = first;
  again.saved_before = true;
  CHECK(context_switch_flags(again, &flags) == MemStatus::Ok && flags == 0x10C);   // bits 8, 3, 2
  again.force_restore = true;
  CHECK(context_switch_flags(again, &flags) == MemStatus::Ok && flags == 0x10E);
  ContextSwitch bad = first;
  bad.force_restore = true;   // with restore inhibit
  CHECK(context_switch_flags(bad, &flags) == MemStatus::BadArgument);
  Buffer b;
  CHECK(emit_context_switch(bad, b.writer) == MemStatus::BadArgument && b.untouched());
  ContextSwitch unaligned = first;
  unaligned.image = 0x00300800;
  CHECK(emit_context_switch(unaligned, b.writer) == MemStatus::BadArgument && b.untouched());

  Buffer s;
  CHECK(emit_context_switch(first, s.writer) == MemStatus::Ok && same(s.written(), {0, 0x0C000000, 0x00300109, 0}));
  ContextSwitch tlb = again;
  tlb.mappings_changed = true;
  tlb.scratch = 0x20000;
  Buffer t;
  CHECK(emit_context_switch(tlb, t.writer) == MemStatus::Ok);
  CHECK(same(t.written(), cat(cat(kPreamble, {0x7A000002, 0x00144000, 0x00020004, 0}), {0, 0x0C000000, 0x0030010E, 0})));
  every_short_writer(context_switch_dwords(tlb), [&](IntelMemCommandWriter& w) { return emit_context_switch(tlb, w); });
  every_short_writer(context_switch_dwords(first), [&](IntelMemCommandWriter& w) { return emit_context_switch(first, w); });
  ContextSwitch no_scratch = tlb;
  no_scratch.scratch = 0x20001;
  Buffer n;
  CHECK(emit_context_switch(no_scratch, n.writer) == MemStatus::BadArgument && n.untouched());
}

void test_batch_rules() {
  constexpr uint64_t kSpace = 2ull << 30;
  CHECK(batch_placement_ok(0x1000, 8, kSpace));
  CHECK(batch_placement_ok(0x1004, 16, kSpace));
  CHECK(!batch_placement_ok(0x1002, 8, kSpace));      // not dword aligned
  CHECK(!batch_placement_ok(0x1000, 12, kSpace));     // not whole qwords
  CHECK(!batch_placement_ok(0x1000, 0, kSpace));
  CHECK(!batch_placement_ok(kSpace - 4096, 8, kSpace));   // the prefetched page after it is past the space
  CHECK(batch_placement_ok(kSpace - 8192, 8, kSpace));
  CHECK(!batch_placement_ok(kSpace, 8, kSpace));
  CHECK(!batch_placement_ok(8, ~uint64_t{7}, kSpace));    // a length that would wrap
  CHECK(batch_mapping_end(0x1000, 8) == 0x3000);
  CHECK(batch_mapping_end(0x1FF8, 8) == 0x3000);
  CHECK(batch_mapping_end(0x1FFC, 8) == 0x4000);

  CHECK(load_register_access(0x2000) == RegisterAccess::Allowed);
  CHECK(load_register_access(0x8800) == RegisterAccess::Forbidden && load_register_access(0x88FC) == RegisterAccess::Forbidden);
  CHECK(load_register_access(0x8900) == RegisterAccess::Allowed && load_register_access(0x87FC) == RegisterAccess::Allowed);
  CHECK(load_register_access(0x44000) == RegisterAccess::DisplayOneAtATime);
  CHECK(load_register_access(0xC0000) == RegisterAccess::Forbidden && load_register_access(0x2002) == RegisterAccess::Forbidden);
  CHECK(store_register_access(0x2358, false) == RegisterAccess::Allowed);
  CHECK(store_register_access(0x8840, false) == RegisterAccess::Forbidden);
  CHECK(store_register_access(0x40000, false) == RegisterAccess::Forbidden);
  CHECK(store_register_access(0x44000, true) == RegisterAccess::DisplayOneAtATime);
  CHECK(store_register_access(0xC0000, true) == RegisterAccess::Forbidden);

  Buffer even;
  CHECK(emit_batch_end(even.writer) == MemStatus::Ok && same(even.written(), {0x05000000, 0}));
  Buffer odd;
  CHECK(odd.writer.emit(0x11111111u));
  CHECK(emit_batch_end(odd.writer) == MemStatus::Ok && same(odd.written(), {0x11111111, 0x05000000}));
  every_short_writer(2, [](IntelMemCommandWriter& w) { return emit_batch_end(w); });
}

}  // namespace

int main() {
  test_pipe_control_rules();
  test_pipe_control_encoding();
  test_flush_dw();
  test_recipes();
  test_batch_start_and_request();
  test_address_space_switch();
  test_set_context();
  test_batch_rules();
  if (g_failed) {
    printf("IntelGen6CommandsTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelGen6CommandsTest: all passed\n");
  return 0;
}
