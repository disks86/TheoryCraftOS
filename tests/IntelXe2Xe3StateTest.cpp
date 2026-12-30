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
// The Xe3 and Xe3P state of Xe2Xe3.md 11.3 and 11.4 (IntelXe2Xe3State). Expected dwords are worked out by hand from the bit
// positions the Structures and Commands companions print (dwN[high:low]), not taken from the generated tables, so a wrong table or a
// wrong encoder both show. Every writer is also checked for whole-or-nothing output with every short buffer, and for each refusal.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2CommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2StructureTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Xe3State.hpp"

using namespace hardware::intel_xe2;
using G = RenderGeneration;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// Runs `emit` into a buffer of `n` dwords; returns the written dwords (empty when the writer refused).
template <typename Emit>
std::vector<uint32_t> run(uint32_t n, Emit&& emit, bool* accepted = nullptr) {
  std::vector<uint32_t> buffer(n + 1, 0xDEADBEEFu);
  Xe2CommandWriter w(ArrayView<uint32_t>(buffer.data(), n));
  const bool ok = emit(w);
  if (accepted != nullptr) *accepted = ok;
  CHECK(ok == w.ok());
  CHECK(buffer[n] == 0xDEADBEEFu);   // never past the buffer
  if (!ok) {
    CHECK(w.size() == 0);
    for (uint32_t i = 0; i < n; ++i) CHECK(buffer[i] == 0xDEADBEEFu);   // nothing written
    return {};
  }
  return std::vector<uint32_t>(buffer.begin(), buffer.begin() + w.size());
}

// The packet of `length` dwords is refused (and nothing written) with every shorter buffer.
template <typename Emit>
void check_short(uint32_t length, Emit&& emit) {
  for (uint32_t n = 0; n < length; ++n) {
    bool accepted = true;
    CHECK(run(n, emit, &accepted).empty());
    CHECK(!accepted);
  }
}

template <typename Emit>
bool refused(Emit&& emit) {
  bool accepted = true;
  run(80, emit, &accepted);
  return !accepted;
}

void test_coarse_pixel() {
  CoarsePixel cp;
  cp.size_x = CpsSize::Two;
  cp.size_y = CpsSize::Four;
  cp.combiner0 = CpsCombiner::Override;
  cp.combiner1 = CpsCombiner::Relative;
  auto e = [&](Xe2CommandWriter& w) { return coarse_pixel(w, G::Xe3, cp); };
  const std::vector<uint32_t> out = run(8, e);
  // DW0 0x78890000; DW1: X 1:0, Y 3:2, combiner 1 6:4, combiner 0 9:7, disable pointers 31.
  CHECK(out.size() == 2 && out[0] == 0x78890000u && out[1] == (1u | 2u << 2 | 4u << 4 | 1u << 7 | 1u << 31));
  CHECK(run(8, [&](Xe2CommandWriter& w) { return coarse_pixel(w, G::Xe3P, cp); }) == out);
  check_short(kCoarsePixelDwords, e);
  CHECK(refused([&](Xe2CommandWriter& w) { return coarse_pixel(w, G::Xe2, cp); }));
  CoarsePixel bad = cp;
  bad.size_x = static_cast<CpsSize>(3);
  CHECK(refused([&](Xe2CommandWriter& w) { return coarse_pixel(w, G::Xe3, bad); }));
  bad = cp;
  bad.combiner1 = static_cast<CpsCombiner>(5);
  CHECK(refused([&](Xe2CommandWriter& w) { return coarse_pixel(w, G::Xe3, bad); }));
}

void test_state_pointers() {
  const uint64_t a = 0x0000123456789AC0ull;
  auto blend = [&](Xe2CommandWriter& w) { return state_pointer_2(w, G::Xe3P, StatePointer2::Blend, a); };
  std::vector<uint32_t> out = run(8, blend);
  CHECK(out.size() == 3 && out[0] == 0x78A00001u && out[1] == (0x56789AC0u | 1u) && out[2] == 0x1234u);
  check_short(kStatePointer2Dwords, blend);
  out = run(8, [&](Xe2CommandWriter& w) { return state_pointer_2(w, G::Xe3P, StatePointer2::ColorCalc, a, false); });
  CHECK(out.size() == 3 && out[0] == 0x788E0001u && out[1] == 0x56789AC0u && out[2] == 0x1234u);
  out = run(8, [&](Xe2CommandWriter& w) { return state_pointer_2(w, G::Xe3P, StatePointer2::Scissor, a); });
  CHECK(out.size() == 3 && out[0] == 0x788F0001u && out[1] == 0x56789AC0u);
  out = run(8, [&](Xe2CommandWriter& w) { return state_pointer_2(w, G::Xe3P, StatePointer2::ViewportSfClip, a); });
  CHECK(out.size() == 3 && out[0] == 0x78A10001u && out[1] == 0x56789AC0u);
  // The CC viewport takes 32-byte aligned pointers (bit 5 on), the others 64.
  out = run(8, [&](Xe2CommandWriter& w) { return state_pointer_2(w, G::Xe3P, StatePointer2::ViewportCc, a + 0x20); });
  CHECK(out.size() == 3 && out[0] == 0x788D0001u && out[1] == 0x56789AE0u);
  CHECK(state_pointer_2_alignment(StatePointer2::ViewportCc) == 32 && state_pointer_2_alignment(StatePointer2::Blend) == 64 &&
        state_pointer_2_alignment(StatePointer2::Scissor) == 64 && state_pointer_2_alignment(StatePointer2::Count) == 0);
  CHECK(refused([&](Xe2CommandWriter& w) { return state_pointer_2(w, G::Xe3P, StatePointer2::ViewportCc, a + 0x10); }));
  CHECK(refused([&](Xe2CommandWriter& w) { return state_pointer_2(w, G::Xe3P, StatePointer2::Blend, a + 0x20); }));
  CHECK(refused([&](Xe2CommandWriter& w) { return state_pointer_2(w, G::Xe3P, StatePointer2::Scissor, a, false); }));
  CHECK(refused([&](Xe2CommandWriter& w) { return state_pointer_2(w, G::Xe3, StatePointer2::Blend, a); }));
  CHECK(refused([&](Xe2CommandWriter& w) { return state_pointer_2(w, G::Xe3P, StatePointer2::Count, a); }));
}

void test_urb_memory() {
  UrbMemory u;
  u.enable = true;
  u.not_in_stolen = true;
  u.bytes_per_slice = 1024 * 1024;
  u.address = 0x0000001234567000ull;
  u.mocs = 4;
  auto e = [&](Xe2CommandWriter& w) { return urb_memory(w, G::Xe3P, u); };
  std::vector<uint32_t> out = run(8, e);
  // Body dw0: enable 0, stolen disable 2, size per slice 19:16 (units of 256 KiB minus 1); dw1-2 address; dw3 MOCS 6:0.
  CHECK(out.size() == 5 && out[0] == 0x79010003u && out[1] == (1u | 1u << 2 | 3u << 16) && out[2] == 0x34567000u &&
        out[3] == 0x12u && out[4] == 4u);
  check_short(kUrbMemoryDwords, e);
  u.bytes_per_slice = kUrbMemoryMaxBytes;
  out = run(8, e);
  CHECK(out.size() == 5 && ((out[1] >> 16) & 0xF) == 15);
  u.bytes_per_slice = kUrbMemoryUnitBytes;
  out = run(8, e);
  CHECK(out.size() == 5 && ((out[1] >> 16) & 0xF) == 0);
  for (uint64_t bad : {uint64_t{0}, kUrbMemoryUnitBytes + 4096, kUrbMemoryMaxBytes + kUrbMemoryUnitBytes}) {
    UrbMemory b = u;
    b.bytes_per_slice = bad;
    CHECK(refused([&](Xe2CommandWriter& w) { return urb_memory(w, G::Xe3P, b); }));
  }
  UrbMemory b = u;
  b.mocs = 0;
  CHECK(refused([&](Xe2CommandWriter& w) { return urb_memory(w, G::Xe3P, b); }));
  b = u;
  b.mocs = 0x80;
  CHECK(refused([&](Xe2CommandWriter& w) { return urb_memory(w, G::Xe3P, b); }));
  CHECK(refused([&](Xe2CommandWriter& w) { return urb_memory(w, G::Xe3, u); }));
  // Disabled: an all-zero body, and nothing else may be given.
  UrbMemory off;
  out = run(8, [&](Xe2CommandWriter& w) { return urb_memory(w, G::Xe3P, off); });
  CHECK(out.size() == 5 && out[0] == 0x79010003u && out[1] == 0 && out[2] == 0 && out[3] == 0 && out[4] == 0);
  off.address = 0x1000;
  CHECK(refused([&](Xe2CommandWriter& w) { return urb_memory(w, G::Xe3P, off); }));
}

void test_semaphore_wait_64() {
  SemaphoreWait64 s;
  s.compare = SemaphoreCompare::Equal;
  s.global_gtt = true;
  s.data = 0x0000000100000002ull;
  s.address = 0x10000008;
  s.wait_token = 0x0000000500000006ull;
  auto e = [&](Xe2CommandWriter& w) { return mi_semaphore_wait_64(w, G::Xe3P, s); };
  std::vector<uint32_t> out = run(8, e);
  // DW0: compare 14:12, memory type 22; DW1-2 data; DW3-4 address 63:2; DW5-6 token.
  CHECK(out.size() == 7 && out[0] == (0x1D810005u | 4u << 12 | 1u << 22) && out[1] == 2 && out[2] == 1 && out[3] == 0x10000008u &&
        out[4] == 0 && out[5] == 6 && out[6] == 5);
  check_short(kSemaphoreWait64Dwords, e);
  SemaphoreWait64 t = s;
  t.address = 0x10000004;   // a 64-bit compare of memory needs 8 bytes
  CHECK(refused([&](Xe2CommandWriter& w) { return mi_semaphore_wait_64(w, G::Xe3P, t); }));
  t.compare_32bit = true;
  CHECK(refused([&](Xe2CommandWriter& w) { return mi_semaphore_wait_64(w, G::Xe3P, t); }));   // data above 32 bits
  t.data = 7;
  t.inhibit_context_switch = true;
  t.register_poll = true;
  t.indirect_data = true;
  t.partition_offset = true;
  t.compare = SemaphoreCompare::GreaterOrEqual;
  out = run(8, [&](Xe2CommandWriter& w) { return mi_semaphore_wait_64(w, G::Xe3P, t); });
  CHECK(out.size() == 7 &&
        out[0] == (0x1D810005u | 1u << 12 | 1u << 15 | 1u << 16 | 1u << 17 | 1u << 18 | 1u << 19 | 1u << 22) && out[1] == 7 &&
        out[3] == 0x10000004u);
  t.address = 0x10000002;
  CHECK(refused([&](Xe2CommandWriter& w) { return mi_semaphore_wait_64(w, G::Xe3P, t); }));
  t = s;
  t.compare = static_cast<SemaphoreCompare>(6);
  CHECK(refused([&](Xe2CommandWriter& w) { return mi_semaphore_wait_64(w, G::Xe3P, t); }));
  CHECK(refused([&](Xe2CommandWriter& w) { return mi_semaphore_wait_64(w, G::Xe3, s); }));
}

void test_encodings() {
  CHECK(slm_size_encoding(G::Xe2, 0).value() == 0 && slm_size_encoding(G::Xe2, 1).value() == 1 &&
        slm_size_encoding(G::Xe2, 1025).value() == 2 && slm_size_encoding(G::Xe2, 3 * 1024).value() == 3 &&
        slm_size_encoding(G::Xe2, 65 * 1024).value() == 10 && slm_size_encoding(G::Xe2, 384 * 1024).value() == 14);
  CHECK(!slm_size_encoding(G::Xe2, 384 * 1024 + 1).has_value() && !slm_size_encoding(G::Xe3P, 384 * 1024 + 1).has_value());
  CHECK(slm_size_encoding(G::Xe3, 3 * 1024).value() == 3);   // Xe3 keeps the Xe2 encoding (Structures companion)
  CHECK(slm_size_encoding(G::Xe3P, 3 * 1024).value() == 16 && slm_size_encoding(G::Xe3P, 17 * 1024).value() == 8 &&
        slm_size_encoding(G::Xe3P, 300 * 1024).value() == 14 && slm_size_encoding(G::Xe3P, 15 * 1024).value() == 26 &&
        slm_size_encoding(G::Xe3P, 40 * 1024).value() == 9);
  CHECK(slm_size_bytes(G::Xe3P, 16).value() == 3072 && slm_size_bytes(G::Xe3P, 15).value() == 384 * 1024 &&
        !slm_size_bytes(G::Xe2, 8).has_value() && !slm_size_bytes(G::Xe3P, 27).has_value());
  // Every encoding round-trips to the smallest one that holds its size.
  for (G g : {G::Xe2, G::Xe3, G::Xe3P}) {
    for (uint32_t v = 0; v < 32; ++v) {
      const Optional<uint32_t> bytes = slm_size_bytes(g, v);
      if (bytes.has_value()) CHECK(slm_size_encoding(g, bytes.value()).value() == v);
    }
  }
  CHECK(preferred_slm_encoding(0).value() == 0 && preferred_slm_encoding(1).value() == 1 &&
        preferred_slm_encoding(200 * 1024).value() == 8 && preferred_slm_encoding(384 * 1024).value() == 10 &&
        !preferred_slm_encoding(384 * 1024 + 1).has_value());
  CHECK(barrier_encoding(0).value() == 0 && barrier_encoding(3).value() == 3 && barrier_encoding(17).value() == 6 &&
        barrier_encoding(32).value() == 7 && !barrier_encoding(33).has_value());
  CHECK(dispatch_size_encoding(G::Xe2, 8).value() == 0 && dispatch_size_encoding(G::Xe3, 1).value() == 3 &&
        dispatch_size_encoding(G::Xe3P, 4).value() == 2 && dispatch_size_encoding(G::Xe3P, 1).value() == 6 &&
        !dispatch_size_encoding(G::Xe3P, 3).has_value() && !dispatch_size_encoding(G::Xe2, 16).has_value());
}

ComputeWalker2 sample_walker() {
  ComputeWalker2 c;
  c.group_count[0] = 7;
  c.local_max[0] = 15;
  c.descriptor.kernel_start = 0x123456780ull;
  c.descriptor.threads_in_group = 64;
  c.descriptor.slm_bytes = 24 * 1024;
  c.descriptor.dispatch_groups = 4;
  c.descriptor.barriers = 1;
  c.post_sync[0].operation = PostSyncOperation::WriteImmediate;
  c.post_sync[0].address = 0x2000;
  c.post_sync[0].mocs = 4;
  c.post_sync[0].immediate = 0xAABBCCDD11223344ull;
  for (uint32_t i = 0; i < kWalkerInlineDwords; ++i) c.inline_data[i] = 0x100 + i;
  return c;
}

void test_compute_walker_2() {
  ComputeWalker2 c = sample_walker();
  c.postsync_allocated = true;
  auto e = [&](Xe2CommandWriter& w) { return compute_walker_2(w, G::Xe3P, c); };
  std::vector<uint32_t> out = run(80, e);
  CHECK(out.size() == 64 && out[0] == (0x7220003Eu | 1u << 14));
  // The body starts at DW1. Body dw2: dynamic stack ID 5 (default 1), over dispatch control 10:9 (default Normal = 2).
  CHECK(out[3] == (1u << 5 | 2u << 9));
  // Body dw3: message SIMD 18:17 and SIMD size 31:30 at SIMT32 (2); dw4 the execution mask; dw5 local X maximum 9:0.
  CHECK(out[4] == (2u << 17 | 2u << 30) && out[5] == 0xFFFFFFFFu && out[6] == 15);
  CHECK(out[7] == 7 && out[8] == 1 && out[9] == 1);
  // The interface descriptor at body dw18: kernel start 63:6, registers per thread dw2 30:26 (3), dw5 threads 7:0, SLM 21:16
  // (24 KiB = 8 in SLM_ALLOCATION_SIZE_2), dispatch size 27:25 (4 groups = 2), barriers 31:28 (1 = B1).
  CHECK(out[19] == 0x23456780u && out[20] == 1 && out[21] == 3u << 26);
  CHECK(out[24] == (64u | 8u << 16 | 2u << 25 | 1u << 28));
  // Post sync 0 at body dw26: operation 17:16 (1), MOCS 10:4, address, immediate.
  CHECK(out[27] == (1u << 16 | 4u << 4) && out[28] == 0x2000 && out[29] == 0 && out[30] == 0x11223344u && out[31] == 0xAABBCCDDu);
  for (uint32_t i = 0; i < kWalkerInlineDwords; ++i) CHECK(out[32 + i] == 0x100 + i);
  for (uint32_t i = 48; i < 64; ++i) CHECK(out[i] == 0);   // post syncs 1 to 3 unused, body dw62 reserved
  check_short(kComputeWalker2Dwords, e);
  // Post sync 3 sits at body dw57 (DW58).
  c.post_sync[3].operation = PostSyncOperation::WriteTimestamp;
  c.post_sync[3].address = 0x8000;
  c.post_sync[3].mocs = 2;
  c.post_sync[3].l2_flush = true;
  out = run(80, e);
  CHECK(out.size() == 64 && out[58] == (3u << 16 | 2u << 4 | 1u << 13) && out[59] == 0x8000);
  // Refusals, each on its own.
  struct Bad {
    void (*apply)(ComputeWalker2&);
  };
  const Bad bad[] = {
      {[](ComputeWalker2& x) { x.message_simd = 0; }},
      {[](ComputeWalker2& x) { x.simd_size = 3; }},
      {[](ComputeWalker2& x) { x.emit_local = 2; }},
      {[](ComputeWalker2& x) { x.walk_order = 6; }},
      {[](ComputeWalker2& x) { x.dispatch_walk_order = 3; }},
      {[](ComputeWalker2& x) { x.local_max[2] = 1024; }},
      {[](ComputeWalker2& x) { x.stack_id_control = 4; }},
      {[](ComputeWalker2& x) { x.debug_object_id = 1u << 24; }},
      {[](ComputeWalker2& x) { x.walker_id = 32; }},
      {[](ComputeWalker2& x) { x.dispatch_all_mod = 3; }},
      {[](ComputeWalker2& x) { x.descriptor.register_blocks = 6; }},
      {[](ComputeWalker2& x) { x.descriptor.register_blocks = 8; }},
      {[](ComputeWalker2& x) { x.descriptor.threads_in_group = 0; }},
      {[](ComputeWalker2& x) { x.descriptor.threads_in_group = 256; }},
      {[](ComputeWalker2& x) { x.descriptor.slm_bytes = 400 * 1024; }},
      {[](ComputeWalker2& x) { x.descriptor.dispatch_groups = 3; }},
      {[](ComputeWalker2& x) { x.descriptor.barriers = 40; }},
      {[](ComputeWalker2& x) { x.descriptor.preferred_slm_bytes = 512 * 1024; }},
      {[](ComputeWalker2& x) { x.descriptor.kernel_start = 0x123456790ull; }},
      {[](ComputeWalker2& x) { x.descriptor.ps_async_limit = 8; }},
      {[](ComputeWalker2& x) { x.descriptor.rounding = static_cast<RoundingMode>(4); }},
      {[](ComputeWalker2& x) { x.post_sync[0].mocs = 0; }},
      {[](ComputeWalker2& x) { x.post_sync[0].address = 0x2004; }},
      {[](ComputeWalker2& x) { x.post_sync[0].immediate_dword = true; }},   // immediate above 32 bits
      {[](ComputeWalker2& x) { x.post_sync[0].atomic_opcode = 7; }},        // an opcode without the atomic operation
      {[](ComputeWalker2& x) { x.post_sync[1].address = 0x40; }},           // an address with no operation
      {[](ComputeWalker2& x) {
        x.post_sync[1].operation = PostSyncOperation::Atomic;
        x.post_sync[1].mocs = 2;
        x.post_sync[1].address = 0x40;
        x.post_sync[1].atomic_opcode = 9;   // not an ATOMIC OPCODE value
      }},
      {[](ComputeWalker2& x) {
        x.post_sync[1].operation = PostSyncOperation::Atomic;
        x.post_sync[1].mocs = 2;
        x.post_sync[1].address = 0x44;
        x.post_sync[1].atomic_qword = true;   // a qword atomic needs 8 bytes
        x.post_sync[1].atomic_opcode = 7;
      }},
      {[](ComputeWalker2& x) { x.post_sync[2].operation = static_cast<PostSyncOperation>(4); }},
  };
  for (const Bad& b : bad) {
    ComputeWalker2 x = sample_walker();
    b.apply(x);
    CHECK(refused([&](Xe2CommandWriter& w) { return compute_walker_2(w, G::Xe3P, x); }));
  }
  // A dword write and a dword atomic at 4-byte alignment are accepted.
  ComputeWalker2 x = sample_walker();
  x.post_sync[0].immediate_dword = true;
  x.post_sync[0].immediate = 0x55;
  x.post_sync[0].address = 0x2004;
  x.post_sync[1].operation = PostSyncOperation::Atomic;
  x.post_sync[1].mocs = 2;
  x.post_sync[1].address = 0x44;
  x.post_sync[1].atomic_opcode = 7;
  x.post_sync[1].immediate = 1;
  out = run(80, [&](Xe2CommandWriter& w) { return compute_walker_2(w, G::Xe3P, x); });
  CHECK(out.size() == 64 && out[27] == (1u << 16 | 4u << 4 | 1u << 21) && out[28] == 0x2004 && out[30] == 0x55);
  CHECK(out[48] == (2u << 16 | 2u << 4 | 7u << 24) && out[49] == 0x44 && out[51] == 1);
  CHECK(refused([&](Xe2CommandWriter& w) { return compute_walker_2(w, G::Xe3, sample_walker()); }));
}

void test_execute_indirect() {
  ExecuteIndirectDispatch2 d;
  d.body = sample_walker();
  d.mocs = 3;
  d.max_count = 9;
  d.count_from_buffer = true;
  d.count_buffer = 0x100003000ull;
  d.argument_buffer = 0x4000;
  auto e = [&](Xe2CommandWriter& w) { return execute_indirect_dispatch_2(w, G::Xe3P, d); };
  std::vector<uint32_t> out = run(80, e);
  // DW0 MOCS 15:12; DW1 max count; DW2-3 count buffer (enable bit 0, address 63:2); DW4-5 argument buffer; the body from DW6.
  CHECK(out.size() == 69 && out[0] == (0x7C020043u | 3u << 12) && out[1] == 9 && out[2] == (0x3000u | 1u) && out[3] == 1 &&
        out[4] == 0x4000 && out[5] == 0);
  CHECK(out[6 + 2] == (1u << 5 | 2u << 9) && out[6 + 18] == 0x23456780u && out[6 + 26] == (1u << 16 | 4u << 4));
  check_short(kExecuteIndirectDispatch2Dwords, e);
  ExecuteIndirectDispatch2 b = d;
  b.body.predicate = true;   // the walker's own DW0 flags do not exist here
  CHECK(refused([&](Xe2CommandWriter& w) { return execute_indirect_dispatch_2(w, G::Xe3P, b); }));
  b = d;
  b.count_from_buffer = false;
  CHECK(refused([&](Xe2CommandWriter& w) { return execute_indirect_dispatch_2(w, G::Xe3P, b); }));
  b.count_buffer = 0;
  CHECK(!run(80, [&](Xe2CommandWriter& w) { return execute_indirect_dispatch_2(w, G::Xe3P, b); }).empty());
  b = d;
  b.argument_buffer = 0x4002;
  CHECK(refused([&](Xe2CommandWriter& w) { return execute_indirect_dispatch_2(w, G::Xe3P, b); }));
  b = d;
  b.mocs = 16;
  CHECK(refused([&](Xe2CommandWriter& w) { return execute_indirect_dispatch_2(w, G::Xe3P, b); }));
  CHECK(refused([&](Xe2CommandWriter& w) { return execute_indirect_dispatch_2(w, G::Xe2, d); }));
}

void test_push_constants() {
  auto vs = [](G g, uint32_t size, uint32_t offset) {
    return [=](Xe2CommandWriter& w) { return push_constant_alloc(w, g, PushConstantStage::Vs, size, offset); };
  };
  std::vector<uint32_t> out = run(4, vs(G::Xe2, 32, 16));
  CHECK(out.size() == 2 && out[0] == 0x79120000u && out[1] == (32u | 16u << 16));
  check_short(kPushConstantAllocDwords, vs(G::Xe2, 32, 16));
  // Xe2 and Xe3: size 5:0, offset 20:16. Xe3P: size 6:0, offset 21:16.
  CHECK(refused(vs(G::Xe2, 64, 0)) && refused(vs(G::Xe3, 0, 32)));
  out = run(4, vs(G::Xe3P, 64, 32));
  CHECK(out.size() == 2 && out[0] == 0x79120000u && out[1] == (64u | 32u << 16));
  CHECK(refused(vs(G::Xe3P, 128, 0)) && refused(vs(G::Xe3P, 0, 64)));
  const uint32_t headers[] = {0x79120000u, 0x79130000u, 0x79140000u, 0x79150000u, 0x79160000u};
  for (uint32_t s = 0; s < 5; ++s) {
    for (G g : {G::Xe2, G::Xe3P}) {
      if (s == 4 && g == G::Xe2) continue;
      out = run(4, [&](Xe2CommandWriter& w) { return push_constant_alloc(w, g, static_cast<PushConstantStage>(s), 1, 2); });
      CHECK(out.size() == 2 && out[0] == headers[s] && out[1] == (1u | 2u << 16));
    }
  }
  CHECK(refused([](Xe2CommandWriter& w) { return push_constant_alloc(w, G::Xe2, PushConstantStage::Count, 1, 1); }));
  CHECK(refused([](Xe2CommandWriter& w) { return push_constant_alloc(w, G::Xe3, PushConstantStage::Ps, 1, 1); }));
}

SamplerState linear_sampler() {
  SamplerState s;
  s.min_filter = 1;
  s.mag_filter = 1;
  s.mip_filter = 3;
  s.lod_bias = -256;   // -1.0 in s4.8
  s.max_lod = 14 << 8;
  s.shadow_function = 2;
  s.border_color_offset = 0x40;
  s.address_mode[0] = 2;
  s.address_mode[1] = 1;
  s.max_anisotropy = 7;
  s.trilinear_quality = 1;
  return s;
}

void test_sampler() {
  uint32_t out[8];
  const SamplerState s = linear_sampler();
  for (G g : {G::Xe2, G::Xe3, G::Xe3P}) {
    memset(out, 0xEE, sizeof(out));
    CHECK(sampler_state(ArrayView<uint32_t>(out, 8), g, s));
    // dw0: LOD bias 13:1, min 16:14, mag 19:17, mip 21:20; dw1: shadow 3:1, max LOD 19:8; dw2 border pointer 31:6;
    // dw3: TCZ 2:0, TCY 5:3, TCX 8:6, trilinear quality 12:11, anisotropy 21:19.
    CHECK(out[0] == (0x1F00u << 1 | 1u << 14 | 1u << 17 | 3u << 20));
    CHECK(out[1] == (2u << 1 | (14u << 8) << 8) && out[2] == 0x40 && out[3] == (2u << 6 | 1u << 3 | 1u << 11 | 7u << 19));
    CHECK(out[4] == 0xEEEEEEEEu);   // four dwords only
  }
  SamplerState t = s;
  t.min_filter = 3;   // anisotropic fast: Xe3 on
  CHECK(!sampler_state(ArrayView<uint32_t>(out, 8), G::Xe2, t));
  CHECK(sampler_state(ArrayView<uint32_t>(out, 8), G::Xe3, t) && ((out[0] >> 14) & 7) == 3);
  t = s;
  t.sample_d_performance = 2;
  CHECK(!sampler_state(ArrayView<uint32_t>(out, 8), G::Xe3, t));
  CHECK(sampler_state(ArrayView<uint32_t>(out, 8), G::Xe3P, t) && ((out[3] >> 27) & 3) == 2);
  t = s;
  t.lod_bias = -4096;
  CHECK(sampler_state(ArrayView<uint32_t>(out, 8), G::Xe2, t) && ((out[0] >> 1) & 0x1FFF) == 0x1000);
  t.lod_bias = 4096;
  CHECK(!sampler_state(ArrayView<uint32_t>(out, 8), G::Xe2, t));
  t = s;
  t.ewa_lod = true;
  t.coarse_lod_quality = 31;
  t.dx9_border_color = true;
  t.null_texel_weight = true;
  t.border_texel_weight = true;
  t.disable = true;
  CHECK(sampler_state(ArrayView<uint32_t>(out, 8), G::Xe2, t) && (out[0] & 1) == 1 && ((out[0] >> 22) & 31) == 31 &&
        ((out[0] >> 29) & 1) == 1 && (out[0] >> 31) == 1 && (out[2] & 0xC) == 0xC);
  // Values outside each field's list or width.
  const struct {
    void (*apply)(SamplerState&);
  } bad[] = {
      {[](SamplerState& x) { x.min_filter = 4; }},        {[](SamplerState& x) { x.mag_filter = 5; }},
      {[](SamplerState& x) { x.mip_filter = 2; }},        {[](SamplerState& x) { x.lod_preclamp = 1; }},
      {[](SamplerState& x) { x.border_color_offset = 0x41; }}, {[](SamplerState& x) { x.max_lod = 4096; }},
      {[](SamplerState& x) { x.address_mode[2] = 8; }},   {[](SamplerState& x) { x.chroma_key_index = 4; }},
      {[](SamplerState& x) { x.low_quality_cube_corner = true; }}, {[](SamplerState& x) { x.border_or_key[3] = 1; }},
      {[](SamplerState& x) { x.reduction = 4; }},         {[](SamplerState& x) { x.coarse_lod_quality = 32; }},
  };
  for (const auto& b : bad) {
    SamplerState x = s;
    b.apply(x);
    memset(out, 0xEE, sizeof(out));
    CHECK(!sampler_state(ArrayView<uint32_t>(out, 8), G::Xe3P, x) && out[0] == 0xEEEEEEEEu);
  }
  CHECK(!sampler_state(ArrayView<uint32_t>(out, 3), G::Xe2, s));

  // SAMPLER_STATE_EXTENDED (Xe3P): no border pointer; border colour (or chroma key) in dw4 to dw7, YCrCb border 29, cube corner 26.
  SamplerState x = s;
  x.border_color_offset = 0;
  x.ycrcb_border_passthrough = true;
  x.low_quality_cube_corner = true;
  x.border_or_key[0] = 0x3F800000u;
  x.border_or_key[3] = 0x3F000000u;
  x.sample_d_performance = 3;
  memset(out, 0xEE, sizeof(out));
  CHECK(sampler_state_extended(ArrayView<uint32_t>(out, 8), G::Xe3P, x));
  CHECK(out[0] == (0x1F00u << 1 | 1u << 14 | 1u << 17 | 3u << 20 | 1u << 26 | 1u << 29) && out[2] == 0 &&
        out[3] == (2u << 6 | 1u << 3 | 1u << 11 | 7u << 19 | 3u << 27) && out[4] == 0x3F800000u && out[5] == 0 && out[6] == 0 &&
        out[7] == 0x3F000000u);
  CHECK(!sampler_state_extended(ArrayView<uint32_t>(out, 8), G::Xe3, x));
  CHECK(!sampler_state_extended(ArrayView<uint32_t>(out, 7), G::Xe3P, x));
  SamplerState y = x;
  y.border_color_offset = 0x40;
  CHECK(!sampler_state_extended(ArrayView<uint32_t>(out, 8), G::Xe3P, y));
  y = x;
  y.dx9_border_color = true;
  CHECK(!sampler_state_extended(ArrayView<uint32_t>(out, 8), G::Xe3P, y));
  y = x;
  y.coarse_lod_quality = 1;
  CHECK(!sampler_state_extended(ArrayView<uint32_t>(out, 8), G::Xe3P, y));
}

void test_blend() {
  uint32_t out[3];
  BlendStateEntry e;
  memset(out, 0xEE, sizeof(out));
  CHECK(blend_state_entry(ArrayView<uint32_t>(out, 3), G::Xe2, e));
  // Defaults ONE / ZERO: source 30:26 and source alpha 17:13 = 1, destination 25:21 and destination alpha 12:8 = 17.
  CHECK(out[0] == (1u << 26 | 17u << 21 | 1u << 13 | 17u << 8) && out[1] == 0 && out[2] == 0xEEEEEEEEu);
  e.blend = true;
  e.color_function = 4;
  e.alpha_function = 1;
  e.write_disable_alpha = true;
  e.write_disable_blue = true;
  e.clamp_range = 2;
  e.pre_blend_clamp = true;
  e.logic_op = true;
  e.logic_op_function = 15;
  CHECK(blend_state_entry(ArrayView<uint32_t>(out, 3), G::Xe3, e));
  CHECK(out[0] == (1u << 31 | 1u << 26 | 17u << 21 | 4u << 18 | 1u << 13 | 17u << 8 | 1u << 5 | 1u << 3 | 1u));
  CHECK(out[1] == (1u << 31 | 15u << 27 | 2u << 2 | 1u << 1));
  e.simple_float_blend = true;
  CHECK(!blend_state_entry(ArrayView<uint32_t>(out, 3), G::Xe2, e));
  CHECK(blend_state_entry(ArrayView<uint32_t>(out, 3), G::Xe3P, e) && (out[1] & (1u << 5)) != 0);
  const struct {
    void (*apply)(BlendStateEntry&);
  } bad[] = {
      {[](BlendStateEntry& x) { x.source_factor = 11; }},   {[](BlendStateEntry& x) { x.destination_factor = 0; }},
      {[](BlendStateEntry& x) { x.source_alpha_factor = 22; }}, {[](BlendStateEntry& x) { x.destination_alpha_factor = 27; }},
      {[](BlendStateEntry& x) { x.color_function = 5; }},   {[](BlendStateEntry& x) { x.alpha_function = 7; }},
      {[](BlendStateEntry& x) { x.clamp_range = 3; }},      {[](BlendStateEntry& x) { x.logic_op_function = 16; }},
  };
  for (const auto& b : bad) {
    BlendStateEntry x;
    b.apply(x);
    memset(out, 0xEE, sizeof(out));
    CHECK(!blend_state_entry(ArrayView<uint32_t>(out, 3), G::Xe3, x) && out[0] == 0xEEEEEEEEu);
  }
  CHECK(!blend_state_entry(ArrayView<uint32_t>(out, 1), G::Xe3, BlendStateEntry{}));
  // Xe3's entry keeps every Xe2 field where it was.
  namespace b2 = hardware::intel_xe2::cmd::st::xe2::st_blend_state_entry;
  namespace b3 = hardware::intel_xe2::cmd::st::xe3::st_blend_state_entry;
  auto same = [](hardware::intel_xe2::cmd::CmdField a, hardware::intel_xe2::cmd::CmdField b) {
    return a.dw == b.dw && a.shift == b.shift && a.bits == b.bits;
  };
  CHECK(same(b2::kLogicOpFunction, b3::kLogicOpFunction) && same(b2::kSourceBlendFactor, b3::kSourceBlendFactor) &&
        same(b2::kColorClampRange, b3::kColorClampRange) && same(b2::kPreBlendSourceOnlyClampEnable, b3::kPreBlendSourceOnlyClampEnable));
}

void test_rt_globals() {
  RtDispatchGlobals g;
  g.memory_base = 0x0000000200001000ull;
  g.call_stack_kernel = 0x1000;
  g.call_stack_local_arguments = 2;
  g.call_stack_simd8 = true;
  g.async_stack_size = 0x40;
  g.dss_rt_stacks = 2048;
  g.max_bvh_levels = 2;
  g.depth_test_less_equal = true;
  g.hit_groups = {0x0000123456789000ull, 64};
  g.miss_groups = {0x5000, 32};
  g.callable_groups = {0x6000, 16};
  g.sw_stack_size = 0x80;
  g.launch[0] = 1920;
  g.launch[1] = 1080;
  g.launch[2] = 1;
  g.resume_shader_table = 0x0000000300000040ull;
  uint32_t out[22];
  memset(out, 0xEE, sizeof(out));
  CHECK(rt_dispatch_globals_dwords(G::Xe2) == 20 && rt_dispatch_globals_dwords(G::Xe3) == 21 && rt_dispatch_globals_dwords(G::Xe3P) == 21);
  CHECK(rt_dispatch_globals(ArrayView<uint32_t>(out, 22), G::Xe2, g));
  // Xe2: call-stack handler a BINDLESS_SHADER_RECORD (local arguments 2:0, SIMD8 4, kernel 31:6); RT_SHADER_TABLE base 47:0 and
  // stride dw1 31:16.
  CHECK(out[0] == 0x1000 && out[1] == 2 && out[2] == (0x1000u | 1u << 4 | 2u) && out[3] == 0 && out[4] == 0x40 && out[5] == 2048 &&
        out[6] == 2 && out[7] == 1);
  CHECK(out[8] == 0x56789000u && out[9] == (0x1234u | 64u << 16) && out[10] == 0x5000 && out[11] == (32u << 16));
  CHECK(out[12] == 0x80 && out[13] == 1920 && out[14] == 1080 && out[15] == 1 && out[16] == 0x6000 && out[17] == (16u << 16) &&
        out[18] == 0x40 && out[19] == 3 && out[20] == 0xEEEEEEEEu);
  RtDispatchGlobals b = g;
  b.call_stack_registers = 1;   // no field before Xe3
  CHECK(!rt_dispatch_globals(ArrayView<uint32_t>(out, 22), G::Xe2, b));
  b = g;
  b.hit_groups.base = 1ull << 48;
  CHECK(!rt_dispatch_globals(ArrayView<uint32_t>(out, 22), G::Xe2, b));
  b = g;
  b.miss_groups.stride = 65536;
  CHECK(!rt_dispatch_globals(ArrayView<uint32_t>(out, 22), G::Xe2, b));
  b = g;
  b.call_stack_kernel = 0x1010;
  CHECK(!rt_dispatch_globals(ArrayView<uint32_t>(out, 22), G::Xe2, b));
  CHECK(!rt_dispatch_globals(ArrayView<uint32_t>(out, 19), G::Xe2, g));

  // Xe3: 64-bit tables, strides in dw6 (hit 15:3, miss 28:16) and dw18 (callable 12:0), the resume table at dw19, the call-stack
  // handler's register count dw1 30:27, SIMD16 only.
  RtDispatchGlobals x = g;
  x.call_stack_simd8 = false;
  x.call_stack_registers = 5;
  x.hit_groups.base = 0x0001000000000000ull;
  memset(out, 0xEE, sizeof(out));
  CHECK(rt_dispatch_globals(ArrayView<uint32_t>(out, 22), G::Xe3, x));
  CHECK(out[2] == (0x1000u | 2u) && out[3] == 5u << 27 && out[6] == (2u | 64u << 3 | 32u << 16) && out[7] == 1);
  CHECK(out[8] == 0 && out[9] == 0x10000 && out[10] == 0x5000 && out[16] == 0x6000 && out[17] == 0 && out[18] == 16 &&
        out[19] == 0x40 && out[20] == 3 && out[21] == 0xEEEEEEEEu);
  RtDispatchGlobals y = x;
  y.call_stack_simd8 = true;
  CHECK(!rt_dispatch_globals(ArrayView<uint32_t>(out, 22), G::Xe3, y));
  y = x;
  y.callable_groups.stride = 8192;
  CHECK(!rt_dispatch_globals(ArrayView<uint32_t>(out, 22), G::Xe3P, y));
  y = x;
  y.call_stack_registers = 16;
  CHECK(!rt_dispatch_globals(ArrayView<uint32_t>(out, 22), G::Xe3P, y));
  CHECK(!rt_dispatch_globals(ArrayView<uint32_t>(out, 20), G::Xe3, x));
}

void test_shader_dispatch() {
  CHECK(mesh_task_simd8_available(G::Xe2) && !mesh_task_simd8_available(G::Xe3) && !mesh_task_simd8_available(G::Xe3P));
  CHECK(!vs_simd32_available(G::Xe2) && !vs_simd32_available(G::Xe3) && vs_simd32_available(G::Xe3P));
  std::vector<uint32_t> vs(hardware::intel_xe2::cmd::xe3p::pkt_3dstate_vs::kLength, 0xF0F0F0F0u);
  CHECK(set_vs_simd32(ArrayView<uint32_t>(vs.data(), vs.size()), G::Xe3P, true) && vs[7] == (0xF0F0F0F0u | 4u) && vs[6] == 0xF0F0F0F0u);
  CHECK(set_vs_simd32(ArrayView<uint32_t>(vs.data(), vs.size()), G::Xe3P, false) && vs[7] == 0xF0F0F0F0u);
  CHECK(!set_vs_simd32(ArrayView<uint32_t>(vs.data(), vs.size()), G::Xe3, true));
  CHECK(!set_vs_simd32(ArrayView<uint32_t>(vs.data(), 8), G::Xe3P, true));
}

void test_mode_3d_and_tbimr() {
  const Mode3dChange changes[] = {{Mode3dField::Dx10OglYcrcbBorder, 1}, {Mode3dField::CrossSliceHashing, 3},
                                  {Mode3dField::AmfsMocs, 6}, {Mode3dField::RccRhwoDisable, 1}};
  auto e = [&](Xe2CommandWriter& w) { return mode_3d(w, G::Xe3, ArrayView<const Mode3dChange>(changes, 4)); };
  std::vector<uint32_t> out = run(8, e);
  // DW1: hashing 1:0 (mask 17:16), YCrCb border 10 (mask 26); DW2: AMFS MOCS 6:0 (mask 22:16); DW3: RCC RHWO 15 (mask 31).
  CHECK(out.size() == 5 && out[0] == 0x791E0003u && out[1] == (3u | 3u << 16 | 1u << 10 | 1u << 26) &&
        out[2] == (6u | 0x7Fu << 16) && out[3] == (1u << 15 | 1u << 31) && out[4] == 0);
  check_short(kMode3dDwords, e);
  const Mode3dChange ksp1[] = {{Mode3dField::Ksp1RegisterCount, 1}};
  out = run(8, [&](Xe2CommandWriter& w) { return mode_3d(w, G::Xe3P, ArrayView<const Mode3dChange>(ksp1, 1)); });
  CHECK(out.size() == 5 && out[2] == 1u << 13 && out[1] == 0);
  CHECK(refused([&](Xe2CommandWriter& w) { return mode_3d(w, G::Xe3, ArrayView<const Mode3dChange>(ksp1, 1)); }));
  const Mode3dChange twice[] = {{Mode3dField::AmfsMocs, 2}, {Mode3dField::AmfsMocs, 4}};
  CHECK(refused([&](Xe2CommandWriter& w) { return mode_3d(w, G::Xe2, ArrayView<const Mode3dChange>(twice, 2)); }));
  const Mode3dChange hashing2[] = {{Mode3dField::CrossSliceHashing, 2}};
  CHECK(refused([&](Xe2CommandWriter& w) { return mode_3d(w, G::Xe2, ArrayView<const Mode3dChange>(hashing2, 1)); }));
  const Mode3dChange wide[] = {{Mode3dField::AmfsMocs, 0x80}};
  CHECK(refused([&](Xe2CommandWriter& w) { return mode_3d(w, G::Xe2, ArrayView<const Mode3dChange>(wide, 1)); }));
  const Mode3dChange unknown[] = {{Mode3dField::Count, 0}};
  CHECK(refused([&](Xe2CommandWriter& w) { return mode_3d(w, G::Xe2, ArrayView<const Mode3dChange>(unknown, 1)); }));
  out = run(8, [&](Xe2CommandWriter& w) { return mode_3d(w, G::Xe2, ArrayView<const Mode3dChange>()); });
  CHECK(out.size() == 5 && out[1] == 0 && out[2] == 0 && out[3] == 0);
  // Xe3P's packet keeps the Xe2 fields in place.
  namespace m2 = hardware::intel_xe2::cmd::xe2::pkt_3dstate_3d_mode;
  namespace m3p = hardware::intel_xe2::cmd::xe3p::pkt_3dstate_3d_mode;
  auto same = [](hardware::intel_xe2::cmd::CmdField a, hardware::intel_xe2::cmd::CmdField b) {
    return a.dw == b.dw && a.shift == b.shift && a.bits == b.bits;
  };
  CHECK(same(m2::kAmfsMocsMask, m3p::kAmfsMocsMask) && same(m2::kRccRhwoOptimizationDisableMask, m3p::kRccRhwoOptimizationDisableMask) &&
        same(m2::kEnableOooReadsInRcpb, m3p::kEnableOooReadsInRcpb) && same(m2::kCrossSliceHashingModeMask, m3p::kCrossSliceHashingModeMask));

  TbimrTilePass t;
  t.tile_height = 64;
  t.tile_width = 128;
  t.vertical_tiles = 3;
  t.horizontal_tiles = 5;
  t.walk_pattern = true;
  t.batch_size = 2;
  auto tb = [&](Xe2CommandWriter& w) { return tbimr_tile_pass(w, G::Xe2, t); };
  out = run(8, tb);
  CHECK(out.size() == 4 && out[0] == 0x786E0002u && out[1] == (64u | 128u << 16) && out[2] == (3u | 5u << 16) &&
        out[3] == (1u | 2u << 3));
  check_short(kTbimrTilePassDwords, tb);
  t.poly_trigger_width = 9;
  t.poly_trigger_height = 15;
  CHECK(refused(tb));
  out = run(8, [&](Xe2CommandWriter& w) { return tbimr_tile_pass(w, G::Xe3P, t); });
  CHECK(out.size() == 4 && out[3] == (1u | 2u << 3 | 9u << 6 | 15u << 10));
  t.poly_trigger_height = 16;
  CHECK(refused([&](Xe2CommandWriter& w) { return tbimr_tile_pass(w, G::Xe3P, t); }));
  t = TbimrTilePass{};
  t.tile_width = 1u << 14;
  CHECK(refused([&](Xe2CommandWriter& w) { return tbimr_tile_pass(w, G::Xe3, t); }));
}

// The generated structure tables against a few rows of the companion read by hand.
void test_tables() {
  namespace s3p = hardware::intel_xe2::cmd::st::xe3p;
  namespace r3 = hardware::intel_xe2::cmd::st::xe3_rt;
  CHECK(s3p::st_compute_walker_body_2::kLength == 63 && s3p::st_interface_descriptor_data_2::kLength == 8 &&
        s3p::st_postsync_data_2::kLength == 5 && s3p::st_sampler_state_extended::kLength == 8);
  CHECK(s3p::st_compute_walker_body_2::kDynamicStackIdControlDefault == 1 &&
        s3p::st_compute_walker_body_2::kOverDispatchControlDefault == 2);
  CHECK(s3p::enum_slm_allocation_size_2::kEncodes320k == 14 && s3p::enum_barrier_size::kB24 == 6);
  CHECK(r3::st_rt_dispatch_globals::kLength == 21 && r3::st_rt_dispatch_globals::kResumeShaderTable.dw == 19);
  CHECK(hardware::intel_xe2::cmd::st::xe2::enum_atomic_opcode::kCmpWr16b == 0x4E);
}

}  // namespace

int main() {
  test_coarse_pixel();
  test_state_pointers();
  test_urb_memory();
  test_semaphore_wait_64();
  test_encodings();
  test_compute_walker_2();
  test_execute_indirect();
  test_push_constants();
  test_sampler();
  test_blend();
  test_rt_globals();
  test_mode_3d_and_tbimr();
  test_shader_dispatch();
  test_tables();
  if (g_failed != 0) {
    printf("IntelXe2Xe3StateTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2Xe3StateTest: all checks passed\n");
  return 0;
}
