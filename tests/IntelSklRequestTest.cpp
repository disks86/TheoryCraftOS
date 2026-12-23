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

// The ring framing of a request on Gen9 (docs/Hardware/Intel/Gen9Skylake.md 10.5): the exact dwords for the render engine (with and
// without the Kaby Lake pre-C0 flushes), the video decode, video enhancement and blitter engines, the marker, prologue and busy-wait
// options, WaIdleLiteRestore, and every refusal. The expected dwords are encoded by hand from Gen9Skylake.Commands.md; every stream
// is also split by the command walker on its engine.
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPacket.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklRequest.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

using namespace hardware::intel_skl;
using hardware::intel_mem::IntelMemCommands;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

namespace {

IntelSklIdentity identity(uint16_t device, uint8_t revision) {
  IntelSklIdentity id;
  CHECK(identify(device, revision, &id));
  return id;
}

constexpr uint64_t kBatch = 0x0000123456789000ull;
constexpr uint64_t kSequenceSlot = 0x2000;

bool same(const uint32_t* got, uint32_t got_count, const uint32_t* want, uint32_t want_count) {
  if (got_count != want_count) {
    printf("  length %u, expected %u\n", got_count, want_count);
    return false;
  }
  for (uint32_t i = 0; i < want_count; ++i) {
    if (got[i] != want[i]) {
      printf("  dword %u is 0x%08x, expected 0x%08x\n", i, got[i], want[i]);
      return false;
    }
  }
  return true;
}

uint8_t engine_class_bit(Engine engine) {
  switch (engine) {
    case Engine::Rcs0: return packet::kRender;
    case Engine::Bcs0: return packet::kBlitter;
    default: return packet::kVideo;
  }
}

// Every request is a sequence of whole commands of its engine.
void check_walk(const uint32_t* ring, uint32_t count, Engine engine) {
  IntelSklCommandWalker walker(ArrayView<const uint32_t>(ring, count), engine_class_bit(engine));
  WalkedCommand c;
  uint32_t end = 0;
  while (walker.next(&c)) end = c.offset + c.dwords;
  CHECK(walker.error() == WalkError::None && end == count);
}

void test_render() {
  const IntelSklIdentity skl = identity(0x1912, 0x9);
  const IntelMemCommands commands(skl.mem_device());
  uint32_t ring[64] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(ring)};
  RequestConfig config;
  config.engine = Engine::Rcs0;
  config.batch = kBatch;
  config.sequence_ggtt = kSequenceSlot;
  config.sequence = 7;
  RequestOffsets off;
  CHECK(emit_request(commands, skl, config, w, &off) == MemStatus::Ok);
  const uint32_t want[] = {
      0x7A000004u, 0u, 0u, 0u, 0u, 0u,                          // null PIPE_CONTROL
      0x7A000004u, 0x01344C1Cu, 0xD0u, 0u, 0u, 0u,              // invalidate: CS stall, TLB, I$, tex, VF, const, state, qword, index, GGTT
      0x04000001u,                                              // MI_ARB_ON_OFF on
      0x18800101u, 0x56789000u, 0x00001234u,                    // MI_BATCH_BUFFER_START, PPGTT, non-secure
      0x04000000u, 0u,                                          // MI_ARB_ON_OFF off, MI_NOOP
      0x7A000004u, 0x00141021u, 0u, 0u, 0u, 0u,                 // CS stall, TLB, RT, depth, DC flush
      0x7A000004u, 0x01104080u, 0x2000u, 0u, 7u, 0u,            // flush enable, CS stall, qword write (GGTT) of the sequence
      0x01000000u, 0x04000001u,                                 // MI_USER_INTERRUPT, MI_ARB_ON_OFF on: the tail
      0x02800000u, 0u,                                          // WaIdleLiteRestore
  };
  CHECK(same(ring, static_cast<uint32_t>(w.count()), want, sizeof(want) / 4));
  CHECK(off.batch_start == 13 && off.tail == 32 && off.end == 34);
  CHECK(request_dwords(skl, config) == 34);
  check_walk(ring, static_cast<uint32_t>(w.count()), Engine::Rcs0);
}

void test_render_kaby_lake_b0() {
  const IntelSklIdentity kbl = identity(0x5912, 0x1);   // B0
  const IntelSklIdentity kbl_c0 = identity(0x5912, 0x2);
  CHECK(needs_kbl_flush_extras(kbl) && !needs_kbl_flush_extras(kbl_c0) && !needs_kbl_flush_extras(identity(0x1912, 0x6)));
  const IntelMemCommands commands(kbl.mem_device());
  uint32_t ring[64] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(ring)};
  RequestConfig config;
  config.batch = kBatch;
  config.sequence_ggtt = kSequenceSlot;
  config.sequence = 1;
  RequestOffsets off;
  CHECK(emit_request(commands, kbl, config, w, &off) == MemStatus::Ok);
  const uint32_t want_head[] = {
      0x7A000004u, 0x00000020u, 0u, 0u, 0u, 0u,    // DC flush only
      0x7A000004u, 0u, 0u, 0u, 0u, 0u,             // null
      0x7A000004u, 0x01344C1Cu, 0xD0u, 0u, 0u, 0u, // invalidate
      0x7A000004u, 0x00100000u, 0u, 0u, 0u, 0u,    // CS stall only
      0x04000001u,
  };
  CHECK(same(ring, 25, want_head, 25));
  CHECK(off.batch_start == 25 && off.tail == 44 && off.end == 46 && request_dwords(kbl, config) == 46);
  check_walk(ring, static_cast<uint32_t>(w.count()), Engine::Rcs0);
}

void test_other_engines() {
  const IntelSklIdentity skl = identity(0x1912, 0x9);   // GT2: one VCS, one VECS
  const IntelMemCommands commands(skl.mem_device());
  struct Case {
    Engine engine;
    uint32_t flush_header;
  };
  const Case cases[] = {
      {Engine::Vcs0, 0x13244082u},   // MI_FLUSH_DW: store index, TLB invalidate, dword post-sync, video pipeline cache (bit 7)
      {Engine::Vcs1, 0x13244082u},
      {Engine::Vecs0, 0x13244002u},  // no bit 7 on the enhancement engine
      {Engine::Bcs0, 0x13244002u},
  };
  for (const Case& c : cases) {
    uint32_t ring[32] = {};
    IntelMemCommandWriter w{ArrayView<uint32_t>(ring)};
    RequestConfig config;
    config.engine = c.engine;
    config.batch = kBatch;
    config.sequence_ggtt = 0x2004;   // dword aligned is enough on these engines
    config.sequence = 0x55;
    RequestOffsets off;
    CHECK(emit_request(commands, skl, config, w, &off) == MemStatus::Ok);
    const uint32_t want[] = {
        c.flush_header, 0xD0u, 0u, 0u,
        0x04000001u, 0x18800101u, 0x56789000u, 0x00001234u, 0x04000000u, 0u,
        0x10400002u, 0x2004u, 0u, 0x55u,   // MI_STORE_DWORD_IMM, global GTT
        0x01000000u, 0x04000001u,
        0x02800000u, 0u,
    };
    CHECK(same(ring, static_cast<uint32_t>(w.count()), want, sizeof(want) / 4));
    CHECK(off.batch_start == 5 && off.tail == 16 && off.end == 18);
    check_walk(ring, static_cast<uint32_t>(w.count()), c.engine);
  }
}

void test_options() {
  const IntelSklIdentity skl = identity(0x1912, 0x9);
  const IntelMemCommands commands(skl.mem_device());
  uint32_t ring[96] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(ring)};
  // An odd-length prologue (a three-dword MI_LOAD_REGISTER_IMM) is padded.
  const uint32_t prologue[] = {0x11000001u, 0x7014u, 0x10000000u};
  RequestConfig config;
  config.batch = kBatch;
  config.sequence_ggtt = kSequenceSlot;
  config.sequence = 0;   // the marker stores sequence - 1 (wrapping)
  config.initial_marker = true;
  config.timeline_ggtt = 0x3000;
  config.prologue = ArrayView<const uint32_t>(prologue);
  config.busywait = true;
  config.preempt_ggtt = 0x40C8;
  RequestOffsets off;
  CHECK(emit_request(commands, skl, config, w, &off) == MemStatus::Ok);
  const uint32_t want_head[] = {
      0x10400002u, 0x3000u, 0u, 0xFFFFFFFFu, 0u, 0x02800000u,   // marker: MI_STORE_DWORD_IMM, MI_NOOP, MI_ARB_CHECK
      0x11000001u, 0x7014u, 0x10000000u, 0u,                    // prologue and its pad
      0x7A000004u, 0u, 0u, 0u, 0u, 0u,
  };
  CHECK(same(ring, 16, want_head, 16));
  const uint32_t want_tail[] = {
      0x01000000u, 0x04000001u,
      0x02800000u, 0x0E40C002u, 0u, 0x40C8u, 0u, 0u,   // busy-wait: MI_ARB_CHECK, MI_SEMAPHORE_WAIT (poll, equal, GGTT) for 0, MI_NOOP
      0x02800000u, 0u,
  };
  CHECK(off.tail == off.end - 2 && (off.tail & 1) == 0);
  CHECK(same(ring + off.end - 10, 10, want_tail, 10));
  CHECK(request_dwords(skl, config) == off.end && off.end == 6 + 4 + 12 + 6 + 12 + 2 + 6 + 2);
  check_walk(ring, static_cast<uint32_t>(w.count()), Engine::Rcs0);
}

void test_refusals() {
  const IntelSklIdentity skl = identity(0x1912, 0x9);
  const IntelMemCommands commands(skl.mem_device());
  uint32_t ring[64] = {};
  RequestOffsets off;
  RequestConfig good;
  good.batch = kBatch;
  good.sequence_ggtt = kSequenceSlot;
  auto refused = [&](const RequestConfig& c) {
    IntelMemCommandWriter w{ArrayView<uint32_t>(ring)};
    const bool ok = emit_request(commands, skl, c, w, &off) == MemStatus::BadArgument && w.count() == 0 && request_dwords(skl, c) == 0;
    return ok;
  };
  RequestConfig c = good;
  c.batch = kBatch | 2;
  CHECK(refused(c));
  c = good;
  c.batch = 1ull << 48;
  CHECK(refused(c));
  c = good;
  c.sequence_ggtt = kSequenceSlot + 4;   // render breadcrumb is a qword write
  CHECK(refused(c));
  c = good;
  c.sequence_ggtt = 0;
  CHECK(refused(c));
  c = good;
  c.initial_marker = true;
  CHECK(refused(c));
  c = good;
  c.busywait = true;
  c.preempt_ggtt = 0x41;
  CHECK(refused(c));
  const uint32_t prologue[] = {0u};
  c = good;
  c.engine = Engine::Vcs0;
  c.prologue = ArrayView<const uint32_t>(prologue);
  CHECK(refused(c));
  // Another generation's encoder, no offsets.
  IntelMemCommandWriter w{ArrayView<uint32_t>(ring)};
  const IntelMemCommands gen8(uint16_t{800});
  CHECK(emit_request(gen8, skl, good, w, &off) == MemStatus::BadArgument);
  CHECK(emit_request(commands, skl, good, w, nullptr) == MemStatus::BadArgument);
  // Every writer too small: NoSpace, nothing written past the space.
  for (uint32_t size = 0; size < 34; ++size) {
    for (uint32_t& d : ring) d = 0xA5A5A5A5u;
    IntelMemCommandWriter small{ArrayView<uint32_t>(ring, size)};
    CHECK(emit_request(commands, skl, good, small, &off) == MemStatus::NoSpace && !small.ok());
    for (uint32_t i = size; i < 64; ++i) CHECK(ring[i] == 0xA5A5A5A5u);
  }
}

void test_lite_restore() {
  bool force = true;
  CHECK(lite_restore_tail(0x100, 0x180, 0x188, &force) == 0x180 && !force);   // a new tail
  CHECK(lite_restore_tail(0x180, 0x180, 0x188, &force) == 0x188 && !force);   // same tail: two dwords further
  CHECK(lite_restore_tail(0x188, 0x188, 0x188, &force) == 0x188 && force);    // cannot advance: full restore
  CHECK(lite_restore_tail(0x180, 0x180, 0x188, nullptr) == 0x188);
}

}  // namespace

int main() {
  test_render();
  test_render_kaby_lake_b0();
  test_other_engines();
  test_options();
  test_refusals();
  test_lite_restore();
  if (g_failed) {
    printf("IntelSklRequestTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("IntelSklRequestTest: all passed\n");
  return 0;
}
