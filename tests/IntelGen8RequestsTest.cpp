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

// The command streams of docs/Hardware/Intel/Gen8Broadwell.md 10.7 (indirect-context batch), 10.8 (the commands around each request)
// and 16.1 (render context workarounds), checked dword by dword against the document, with a writer that is too small, misaligned
// addresses and an engine the platform lacks.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Requests.hpp"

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

void test_indirect_ctx() {
  Buffer b(64);
  CHECK(IntelGen8IndirectCtx::build(b.w, Gen8Platform::Broadwell, 0x1000) == MemStatus::Ok);
  std::vector<uint32_t> want = {
      0x04000000,                                               // arbitration off
      0x12400002, 0xb118, 0x1000, 0,                            // SRM L3SQCREG4 to the scratch dword (GGTT)
      0x11000001, 0xb118, 0x40600000,                           // flush coherent lines
      0x7a000004, (1u << 20) | (1u << 5), 0, 0, 0, 0,           // CS stall + DC flush
      0x14c00002, 0xb118, 0x1000, 0,                            // LRM back (GGTT)
      0x7a000004, (1u << 27) | (1u << 21) | (1u << 20) | (1u << 14), 0xd0, 0, 0, 0,   // SLM clear
      0x04000001,                                               // arbitration on
  };
  while (want.size() % 16) want.push_back(0);
  CHECK(b.written() == want);
  CHECK(b.w.count() == 32);

  Buffer c(64);
  CHECK(IntelGen8IndirectCtx::build(c.w, Gen8Platform::Cherryview, 0) == MemStatus::Ok);
  std::vector<uint32_t> want_chv = {0x04000000, 0x7a000004, (1u << 27) | (1u << 21) | (1u << 20) | (1u << 14), 0xd0, 0, 0, 0, 0x04000001};
  while (want_chv.size() % 16) want_chv.push_back(0);
  CHECK(c.written() == want_chv);

  Buffer small(20);
  CHECK(IntelGen8IndirectCtx::build(small.w, Gen8Platform::Broadwell, 0x1000) == MemStatus::NoSpace);
  Buffer odd(64);
  CHECK(IntelGen8IndirectCtx::build(odd.w, Gen8Platform::Broadwell, 0x1002) == MemStatus::BadArgument);
  CHECK(odd.w.emit(0u));
  CHECK(IntelGen8IndirectCtx::build(odd.w, Gen8Platform::Cherryview, 0) == MemStatus::BadArgument);   // not on a cache line

  uint32_t v = 0;
  CHECK(IntelGen8IndirectCtx::ctx_register(0x10000, 128, &v) == MemStatus::Ok && v == 0x10002);
  CHECK(IntelGen8IndirectCtx::ctx_register(0x10020, 64, &v) == MemStatus::BadArgument);
  CHECK(IntelGen8IndirectCtx::ctx_register(0x10000, 100, &v) == MemStatus::BadArgument);
  CHECK(IntelGen8IndirectCtx::ctx_register(0x10000, 0, &v) == MemStatus::BadArgument);
  CHECK(IntelGen8IndirectCtx::ctx_register(0x10000, 64 * 64, &v) == MemStatus::BadArgument);
  CHECK(IntelGen8IndirectCtx::offset_register() == 0x5c0);
}

constexpr uint32_t kInvalidate = (1u << 20) | (1u << 18) | (1u << 11) | (1u << 10) | (1u << 4) | (1u << 3) | (1u << 2) | (1u << 14) | (1u << 21);
constexpr uint32_t kFlush = (1u << 20) | (1u << 12) | (1u << 0) | (1u << 5) | (1u << 7);

void test_flushes() {
  Buffer b(32);
  CHECK(IntelGen8Requests::emit_flush(b.w, Gen8Engine::Rcs, true) == MemStatus::Ok);
  CHECK(IntelGen8Requests::emit_flush(b.w, Gen8Engine::Rcs, false) == MemStatus::Ok);
  CHECK(IntelGen8Requests::emit_flush(b.w, Gen8Engine::Vcs0, true) == MemStatus::Ok);
  CHECK(IntelGen8Requests::emit_flush(b.w, Gen8Engine::Bcs, true) == MemStatus::Ok);
  CHECK(IntelGen8Requests::emit_flush(b.w, Gen8Engine::Vecs, false) == MemStatus::Ok);
  const std::vector<uint32_t> want = {
      0x7a000004, kInvalidate, 0xd0, 0, 0, 0,
      0x7a000004, kFlush, 0xd0, 0, 0, 0,
      0x13000002 | (1u << 21) | (1u << 14) | (1u << 18) | (1u << 7), 0xd0, 0, 0,
      0x13000002 | (1u << 21) | (1u << 14) | (1u << 18), 0xd0, 0, 0,
      0x13000002 | (1u << 21) | (1u << 14), 0xd0, 0, 0,
  };
  CHECK(b.written() == want);
  CHECK(IntelGen8Requests::emit_flush(b.w, Gen8Engine::Count, true) == MemStatus::BadArgument);
}

void test_render_request() {
  Buffer b(64);
  Gen8RequestParams p;
  p.engine = Gen8Engine::Rcs;
  p.seqno = 7;
  p.seqno_ggtt = 0x20100;
  p.batch_address = 0x0000123400001000ull;
  p.engine_hwsp_ggtt = 0x30000;
  Gen8RequestLayout l;
  CHECK(IntelGen8Requests::emit_request(b.w, p, &l) == MemStatus::Ok);
  const std::vector<uint32_t> want = {
      0x7a000004, kInvalidate, 0xd0, 0, 0, 0,
      0x10400002, 0x20100, 0, 6, 0, 0x02800000,
      0x04000000, 0x18800101, 0x00001000, 0x00001234,
      0x7a000004, (1u << 20) | (1u << 18) | (1u << 12) | (1u << 0) | (1u << 5), 0, 0, 0, 0,
      0x7a000004, (1u << 14) | (1u << 24) | (1u << 7) | (1u << 20), 0x20100, 0, 7, 0,
      0x01000000, 0x04000001,
      0x02800000, 0x0e40c002, 0, 0x300c8, 0, 0,
      0x02800000, 0,
  };
  CHECK(b.written() == want);
  CHECK(l.head == 0 && l.batch == 13 && l.tail == 36 && l.end == 38);
  CHECK(IntelGen8Requests::request_dwords(p) == 38);
  CHECK(l.tail % 2 == 0);
}

void test_video_request() {
  Buffer b(64);
  Gen8RequestParams p;
  p.engine = Gen8Engine::Vcs1;
  p.seqno = 1;
  p.seqno_ggtt = 0x40008;
  p.batch_address = 0x8000;
  p.batch_ppgtt = false;
  p.initial_breadcrumb = false;
  p.busy_wait = false;
  Gen8RequestLayout l;
  CHECK(IntelGen8Requests::emit_request(b.w, p, &l) == MemStatus::Ok);
  const std::vector<uint32_t> want = {
      0x13000002 | (1u << 21) | (1u << 14) | (1u << 18) | (1u << 7), 0xd0, 0, 0,
      0x04000000, 0x18800001, 0x8000, 0,
      0x13000002 | (1u << 14), 0x40008 | 4, 0, 1,
      0x01000000, 0x04000001,
      0x02800000, 0,
  };
  CHECK(b.written() == want);
  CHECK(l.tail == 14 && IntelGen8Requests::request_dwords(p) == 16);
}

void test_cherryview_request() {
  Buffer b(128);
  Gen8RequestParams p;
  p.platform = Gen8Platform::Cherryview;
  p.engine = Gen8Engine::Bcs;
  p.seqno = 2;
  p.seqno_ggtt = 0x1000;
  p.batch_address = 0x10000;
  p.engine_hwsp_ggtt = 0x2000;
  p.pdp[0] = 0x1000000;
  p.pdp[1] = 0x1001000;
  p.pdp[2] = 0x1002000;
  p.pdp[3] = 0x101003000ull;
  Gen8RequestLayout l;
  CHECK(IntelGen8Requests::emit_request(b.w, p, &l) == MemStatus::Ok);
  const std::vector<uint32_t> got = b.written();
  CHECK(got.size() == IntelGen8Requests::request_dwords(p));
  // Step 1: arb off, NOOP, flush, invalidate, LRI of eight registers from PDP3 UDW down to PDP0 LDW, arb on.
  CHECK(got[0] == 0x04000000 && got[1] == 0);
  CHECK(got[2] == (0x13000002 | (1u << 21) | (1u << 14)));
  CHECK(got[6] == (0x13000002 | (1u << 21) | (1u << 14) | (1u << 18)));
  CHECK(got[10] == 0x1100100f);
  CHECK(got[11] == 0x22000 + 0x28c && got[12] == 1);
  CHECK(got[13] == 0x22000 + 0x288 && got[14] == 0x01003000);
  CHECK(got[25] == 0x22000 + 0x270 && got[26] == 0x1000000);
  CHECK(got[27] == 0x04000001);
  CHECK(got[28] == (0x13000002 | (1u << 21) | (1u << 14) | (1u << 18)));   // step 2
  CHECK(l.tail % 2 == 0 && got[l.tail] == 0x02800000);

  Gen8RequestParams vcs1 = p;
  vcs1.engine = Gen8Engine::Vcs1;
  Buffer c(128);
  CHECK(IntelGen8Requests::emit_request(c.w, vcs1, &l) == MemStatus::BadArgument);   // Cherryview has one video engine
  Gen8RequestParams bad_pdp = p;
  bad_pdp.pdp[1] = 0x1001004;
  CHECK(IntelGen8Requests::emit_request(c.w, bad_pdp, &l) == MemStatus::BadArgument);
  CHECK(c.w.count() == 0);
}

void test_request_failures() {
  Gen8RequestParams p;
  p.seqno_ggtt = 0x1000;
  p.engine_hwsp_ggtt = 0x2000;
  Gen8RequestLayout l;
  {
    Buffer b(37);
    CHECK(IntelGen8Requests::emit_request(b.w, p, &l) == MemStatus::NoSpace);
    CHECK(b.w.count() == 0);
  }
  {
    Buffer b(64);
    Gen8RequestParams q = p;
    q.seqno_ggtt = 0x1004;
    CHECK(IntelGen8Requests::emit_request(b.w, q, &l) == MemStatus::BadArgument);
    q = p;
    q.engine = Gen8Engine::Bcs;
    q.seqno_ggtt = 0x1020;   // bit 5 set: MI_FLUSH_DW cannot take it
    CHECK(IntelGen8Requests::emit_request(b.w, q, &l) == MemStatus::BadArgument);
    q = p;
    q.batch_address = 0x1002;
    CHECK(IntelGen8Requests::emit_request(b.w, q, &l) == MemStatus::BadArgument);
    q = p;
    q.batch_ppgtt = false;
    q.batch_address = 1ull << 32;
    CHECK(IntelGen8Requests::emit_request(b.w, q, &l) == MemStatus::BadArgument);
    q = p;
    q.batch_address = 1ull << 48;
    CHECK(IntelGen8Requests::emit_request(b.w, q, &l) == MemStatus::BadArgument);
    q = p;
    q.engine_hwsp_ggtt = 0x2040;
    CHECK(IntelGen8Requests::emit_request(b.w, q, &l) == MemStatus::BadArgument);
    CHECK(b.w.emit(0u));
    CHECK(IntelGen8Requests::emit_request(b.w, p, &l) == MemStatus::BadArgument);   // ring position not 8-byte aligned
  }
  uint64_t pdp[4] = {};
  Buffer b(8);
  CHECK(IntelGen8Requests::emit_pdp_reload(b.w, Gen8Engine::Rcs, pdp) == MemStatus::NoSpace);
}

void test_context_workarounds() {
  const Gen8DeviceInfo& gt2 = *gen8_find_device(0x1616);
  const Gen8DeviceInfo& gt3 = *gen8_find_device(0x162b);
  const Gen8DeviceInfo& chv = *gen8_find_device(0x22b0);
  Gen8RegisterValue r[kMaxContextWorkarounds];
  uint32_t n = IntelGen8ContextWorkarounds::list(gt2, r);
  CHECK(n == 9);
  CHECK(r[0].offset == 0x20c0 && r[0].value == 0x00800080);
  CHECK(r[1].offset == 0x209c && r[1].value == 0x40004000);
  CHECK(r[2].offset == 0xe4f0 && r[2].value == 0x01200120);
  CHECK(r[3].offset == 0x7300 && r[3].value == 0x08300830);
  CHECK(r[4].offset == 0x7000 && r[4].value == 0x00040000);
  CHECK(r[5].offset == 0x7004 && r[5].value == 0x00400040);
  CHECK(r[6].offset == 0x7008 && r[6].value == 0x02800200);
  CHECK(r[7].offset == 0xe4f4 && r[7].value == 0x00010001);
  CHECK(r[8].offset == 0xe184 && r[8].value == 0x00020002);
  n = IntelGen8ContextWorkarounds::list(gt3, r);
  CHECK(n == 9 && r[3].value == 0x48304830);
  n = IntelGen8ContextWorkarounds::list(chv, r);
  CHECK(n == 8 && r[3].value == 0x08100810 && r[7].offset == 0x7018 && r[7].value == 0x80008000);

  Buffer b(64);
  CHECK(IntelGen8ContextWorkarounds::emit(b.w, chv) == MemStatus::Ok);
  const std::vector<uint32_t> got = b.written();
  CHECK(got.size() == 6 + 17 + 1 + 6);
  CHECK(got[0] == 0x7a000004 && got[1] == (kInvalidate | kFlush) && got[2] == 0xd0);
  CHECK(got[6] == 0x1100000f && got[7] == 0x20c0 && got[22] == 0x80008000);
  CHECK(got[23] == 0 && got[24] == 0x7a000004);
  Buffer small(20);
  CHECK(IntelGen8ContextWorkarounds::emit(small.w, gt2) == MemStatus::NoSpace);
  CHECK(small.w.count() == 0);

  CHECK(IntelGen8ContextWorkarounds::verify(gt2, 0x7300, 0x0830));
  CHECK(!IntelGen8ContextWorkarounds::verify(gt2, 0x7300, 0x0820));
  CHECK(IntelGen8ContextWorkarounds::verify(gt2, 0x7000, 0x0001));
  CHECK(!IntelGen8ContextWorkarounds::verify(gt2, 0x7000, 0x0004));
  CHECK(IntelGen8ContextWorkarounds::verify(gt2, 0x7008, 0x0200));
  CHECK(!IntelGen8ContextWorkarounds::verify(gt2, 0x7008, 0x0280));
  CHECK(!IntelGen8ContextWorkarounds::verify(gt2, 0x7018, 0x8000));   // not on Broadwell
}

}  // namespace

int main() {
  test_indirect_ctx();
  test_flushes();
  test_render_request();
  test_video_request();
  test_cherryview_request();
  test_request_failures();
  test_context_workarounds();
  if (g_failed) {
    printf("IntelGen8RequestsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8RequestsTest: all passed\n");
  return 0;
}
