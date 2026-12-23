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

// The render ring of the Gen3 unit (docs/Hardware/Intel/Gen3.md 10.2, 10.3, 16): start with every wait and its timeout, stop, the idle
// test, the request layout dword by dword, the i830/845G TLB workaround, the 865G batch rule, completion and ring-full waiting, against
// a command-streamer model that executes the ring.
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelGen3Ring.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Engine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Registers.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::intel_gen3;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelGen3Ring;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Chip chip_of(uint16_t id) {
  Chip c;
  if (!identify(id, &c)) printf("no chip %04x\n", id);
  return c;
}

constexpr uint64_t kRingGgtt = 0x00100000, kStatusBus = 0x00200000, kTlbScratch = 0x00800000;

struct Rig {
  DmaArena arena;
  FakeDriverTime time;
  RegisterModel mmio{"mmio", 512 * 1024};
  FakeIntelGen3Ring streamer{mmio};
  driver::DmaBuffer ring_memory, status_memory;
  Chip chip;
  IntelGen3Engine engine;
  explicit Rig(uint16_t id, uint32_t ring_bytes = 16 * 1024) : chip(chip_of(id)), engine(chip, mmio, time) {
    mmio.define(reg::kIir).write_one_to_clear();
    if (!ring_memory.allocate(arena, ring_bytes, 4096) || !status_memory.allocate(arena, 4096, 4096)) printf("no memory\n");
    streamer.ring = ring_words().data();
    streamer.ring_bytes = ring_bytes;
    streamer.status = status_memory.view().data();
    streamer.gen3 = chip.gen3();
  }
  ArrayView<uint32_t> ring_words() {
    return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(ring_memory.view().data()), ring_memory.view().size() / 4);
  }
  Status init() { return engine.init(ring_words(), kRingGgtt, status_memory.view(), kStatusBus, chip.tlb_workaround() ? kTlbScratch : 0); }
};

void test_start_sequence() {
  Rig r(0x2772);
  CHECK(r.init() == Status::Ok);
  r.mmio.poke(reg::kRingTail, 0x40);   // the firmware left the ring somewhere
  r.mmio.poke(reg::kRingHead, 0x40);
  CHECK(r.engine.start() == Status::Ok);
  CHECK(r.mmio.wrote_in_order({{reg::kRingHead, 0x40}, {reg::kRingCtl, 0}, {reg::kRingHead, 0}, {reg::kRingTail, 0},
                               {reg::kHwsPga, kStatusBus}, {reg::kHwstam, 0xfffffffd}, {reg::kRingStart, kRingGgtt},
                               {reg::kRingHead, 0}, {reg::kRingTail, 0}, {reg::kRingCtl, (16 * 1024 - 4096) | 1},
                               {reg::kMiMode, 1u << 24}}));
  CHECK(r.mmio.read_count(reg::kHwsPga) == 0);   // physical status page: no read-back
  CHECK(r.mmio.peek(reg::kRingCtl) == 0x3001);
  CHECK(r.engine.idle());
  // G33: GGTT status page, read back.
  Rig g(0x29c2);
  CHECK(g.init() == Status::Ok && g.engine.start() == Status::Ok);
  CHECK(g.mmio.read_count(reg::kHwsPga) == 1);
  // Gen2: no MI_MODE.
  Rig i85x(0x3582);
  CHECK(i85x.init() == Status::Ok && i85x.engine.start() == Status::Ok);
  CHECK(i85x.mmio.writes_to(reg::kMiMode).empty());
}

void test_start_timeouts() {
  {  // HEAD never clears: step 1 retried for 20 ms.
    Rig r(0x2772);
    CHECK(r.init() == Status::Ok);
    r.mmio.define(reg::kRingHead).read_only().reset_value(0x100);
    const uint64_t t0 = r.time.now_us();
    CHECK(r.engine.start() == Status::Timeout);
    CHECK(r.time.now_us() - t0 >= IntelGen3Engine::kStopHeadTimeoutUs && r.time.now_us() - t0 < IntelGen3Engine::kStopHeadTimeoutUs + 20);
    CHECK(r.mmio.writes_to(reg::kRingStart).empty());
  }
  {  // HEAD takes 0 in step 1 but refuses the software head in step 5: 50 ms.
    Rig r(0x2772);
    CHECK(r.init() == Status::Ok);
    CHECK(r.engine.start() == Status::Ok);
    r.streamer.execute = false;
    BatchSubmit b;
    b.address = 0x10000;
    b.bytes = 8;
    uint32_t seq = 0;
    for (int i = 0; i < 32 && r.engine.submit(b, &seq) == Status::Ok; ++i) {}
    r.mmio.poke(reg::kRingHead, 1008);   // the GPU got past the first two requests
    CHECK(r.engine.wait_for_space(126, 1000) == Status::Ok && r.engine.ring().head() == 1008);
    r.mmio.define(reg::kRingHead).on_write([&r](uint64_t v) { if (v != 0) r.mmio.poke(reg::kRingHead, 0); });
    const uint64_t t0 = r.time.now_us();
    CHECK(r.engine.start(true) == Status::Timeout);
    CHECK(r.time.now_us() - t0 >= IntelGen3Engine::kHeadTimeoutUs);
    CHECK(r.mmio.writes_to(reg::kRingCtl).back() == 0);   // never enabled
  }
  {  // VALID never sets: 5 ms.
    Rig r(0x2772);
    CHECK(r.init() == Status::Ok);
    r.mmio.define(reg::kRingCtl).read_only(1);
    const uint64_t t0 = r.time.now_us();
    CHECK(r.engine.start() == Status::Timeout);
    CHECK(r.time.now_us() - t0 >= IntelGen3Engine::kValidTimeoutUs);
    CHECK(r.mmio.writes_to(reg::kMiMode).empty());
  }
  {  // Dead device.
    Rig r(0x2772);
    CHECK(r.init() == Status::Ok);
    r.mmio.set_dead(true);
    CHECK(r.engine.start() == Status::Dead);
  }
  {  // HEAD and TAIL differ after step 5.
    Rig r(0x2772);
    CHECK(r.init() == Status::Ok);
    int tail_writes = 0;
    r.mmio.define(reg::kRingTail).on_write([&](uint64_t) { if (++tail_writes == 2) r.mmio.poke(reg::kRingTail, 0x80); });
    CHECK(r.engine.start() == Status::Invalid);
  }
  Rig nr(0x2772);
  CHECK(nr.engine.start() == Status::NotReady);
}

void test_init_arguments() {
  Rig r(0x2772);
  CHECK(r.engine.init(r.ring_words(), kRingGgtt + 8, r.status_memory.view(), kStatusBus) == Status::BadArgument);
  CHECK(r.engine.init(r.ring_words(), kRingGgtt, r.status_memory.view(), kStatusBus + 4) == Status::BadArgument);
  CHECK(r.engine.init(r.ring_words(), kRingGgtt, r.status_memory.view(), uint64_t{1} << 32) == Status::BadArgument);
  CHECK(r.engine.init(r.ring_words(), kRingGgtt, r.status_memory.view().first(100), kStatusBus) == Status::BadArgument);
  CHECK(r.engine.init(r.ring_words().first(100), kRingGgtt, r.status_memory.view(), kStatusBus) == Status::BadArgument);
  Rig i830(0x3577);
  CHECK(i830.engine.init(i830.ring_words(), kRingGgtt, i830.status_memory.view(), kStatusBus, 0) == Status::BadArgument);
  CHECK(i830.engine.init(i830.ring_words(), kRingGgtt, i830.status_memory.view(), kStatusBus, 0xffff0000) == Status::BadArgument);
}

void test_request_layout() {
  Rig r(0x2772);
  CHECK(r.init() == Status::Ok && r.engine.start() == Status::Ok);
  r.streamer.execute = false;
  BatchSubmit b;
  b.address = 0x00400000;
  b.bytes = 64;
  uint32_t seq = 0;
  CHECK(r.engine.request_dwords(b) == 126);
  CHECK(r.engine.submit(b, &seq) == Status::Ok && seq == 1);
  const ArrayView<uint32_t> ring = r.ring_words();
  uint32_t at = 0;
  CHECK(ring[at++] == 0x02000001);
  for (int i = 0; i < 12; ++i) {
    CHECK(ring[at] == 0x10800001 && ring[at + 1] == 0x200 && ring[at + 2] == 0 && ring[at + 3] == 0x02000004);
    at += 4;
  }
  CHECK(ring[at++] == 0x02000001);
  CHECK(ring[at++] == 0x18800080);
  CHECK(ring[at++] == 0x00400001);   // a user batch: non-secure
  CHECK(ring[at++] == 0x02000000);
  for (int i = 0; i < 16; ++i, at += 3) CHECK(ring[at] == 0x10800001 && ring[at + 1] == 0x200 && ring[at + 2] == 1);
  for (int i = 0; i < 8; ++i, at += 3) CHECK(ring[at] == 0x10800001 && ring[at + 1] == 0x100 && ring[at + 2] == 1);
  CHECK(ring[at++] == 0x01000000);
  CHECK(at == 126);
  CHECK(r.mmio.peek(reg::kRingTail) == 126 * 4);
  // A kernel batch without invalidation.
  b.privilege = BatchPrivilege::Kernel;
  b.invalidate = false;
  CHECK(r.engine.submit(b, &seq) == Status::Ok && seq == 2);
  CHECK(ring[126] == 0x02000000 && ring[126 + 50] == 0x18800080 && ring[126 + 51] == 0x00400000);
}

void test_request_runs_and_completes() {
  Rig r(0x2582);
  CHECK(r.init() == Status::Ok && r.engine.start() == Status::Ok);
  BatchSubmit b;
  b.address = 0x00400000;
  b.bytes = 4096;
  uint32_t seq = 0;
  CHECK(!r.engine.passed(1));
  CHECK(r.engine.submit(b, &seq) == Status::Ok);
  CHECK(r.engine.completed() == 1 && r.engine.passed(1) && !r.engine.passed(2));
  CHECK(r.streamer.stores_to_scratch == 12 + 16 && r.streamer.stores_to_seqno == 8 && r.streamer.user_interrupts == 1);
  CHECK(r.streamer.batches.size() == 1 && r.streamer.batches[0].address == 0x00400001);
  CHECK(r.mmio.peek(reg::kEir) == 0);
  CHECK(r.engine.idle());
  // Many requests: the ring wraps (16 KiB / 504 bytes), every one completes, sequence numbers keep counting.
  for (int i = 0; i < 100; ++i) {
    CHECK(r.engine.wait_for_space(r.engine.request_dwords(b), 1000) == Status::Ok);
    CHECK(r.engine.submit(b, &seq) == Status::Ok);
  }
  CHECK(seq == 101 && r.engine.completed() == 101 && r.mmio.peek(reg::kEir) == 0);
  CHECK(r.streamer.batches.size() == 101);
}

void test_sequence_wrap() {
  Rig r(0x2772);
  // The status page says 0xfffffffe was the last completed number.
  const uint32_t before = 0xfffffffeu;
  memcpy(r.status_memory.view().data() + 0x100, &before, 4);
  CHECK(r.init() == Status::Ok && r.engine.start() == Status::Ok);
  CHECK(r.engine.last_submitted() == 0xfffffffeu);
  BatchSubmit b;
  b.address = 0x1000;
  b.bytes = 8;
  uint32_t seq = 0;
  CHECK(r.engine.submit(b, &seq) == Status::Ok && seq == 0xffffffffu);
  CHECK(r.engine.submit(b, &seq) == Status::Ok && seq == 0);
  CHECK(r.engine.submit(b, &seq) == Status::Ok && seq == 1);
  CHECK(r.engine.passed(0xffffffffu) && r.engine.passed(0) && r.engine.passed(1) && !r.engine.passed(2));
}

void test_ring_full() {
  Rig r(0x2772, 4096);
  CHECK(r.init() == Status::Ok && r.engine.start() == Status::Ok);
  r.streamer.execute = false;   // hung: HEAD stays
  BatchSubmit b;
  b.address = 0x1000;
  b.bytes = 8;
  uint32_t seq = 0;
  int submitted = 0;
  while (r.engine.submit(b, &seq) == Status::Ok) ++submitted;
  CHECK(submitted == 8);   // 8 * 504 = 4032 = 4096 - 64
  CHECK(r.engine.submit(b, &seq) == Status::NoSpace && seq == 0);
  const uint64_t t0 = r.time.now_us();
  CHECK(r.engine.wait_for_space(126, 2000) == Status::Timeout);
  CHECK(r.time.now_us() - t0 >= 2000);
  // The GPU moves on: HEAD to the end of request 3; space appears.
  r.time.at(500, [&] { r.mmio.poke(reg::kRingHead, 3 * 504); });
  CHECK(r.engine.wait_for_space(126, 2000) == Status::Ok);
  CHECK(r.engine.submit(b, &seq) == Status::Ok);
  // Bad sizes; dead device.
  CHECK(r.engine.wait_for_space(0, 10) == Status::BadArgument);
  CHECK(r.engine.wait_for_space(1024, 10) == Status::BadArgument);
  r.mmio.set_dead(true);
  CHECK(r.engine.wait_for_space(126 * 8, 10) == Status::Dead);
}

void test_batch_rules() {
  Rig r(0x2572);   // 865G: one page per batch
  CHECK(r.init() == Status::Ok && r.engine.start() == Status::Ok);
  BatchSubmit b;
  uint32_t seq = 0;
  b.address = 0x10f00;
  b.bytes = 0x100;
  CHECK(r.engine.submit(b, &seq) == Status::Ok);
  b.bytes = 0x108;
  CHECK(r.engine.submit(b, &seq) == Status::BadArgument);
  b.address = 0x10002;
  b.bytes = 8;
  CHECK(r.engine.submit(b, &seq) == Status::BadArgument);
  b.address = uint64_t{1} << 32;
  CHECK(r.engine.submit(b, &seq) == Status::BadArgument);
  b.address = 0x10000;
  b.bytes = 12;
  CHECK(r.engine.submit(b, &seq) == Status::BadArgument);
  b.bytes = 0;
  CHECK(r.engine.submit(b, &seq) == Status::BadArgument);
}

void test_i830_tlb_workaround() {
  Rig r(0x3577);
  CHECK(r.init() == Status::Ok && r.engine.start() == Status::Ok);
  BatchSubmit b;
  b.address = 0x00400000;
  b.bytes = 3 * 4096 + 8;
  uint32_t seq = 0;
  // Pinned: the eviction blit only, before the batch start.
  CHECK(r.engine.request_dwords(b) == 132);
  CHECK(r.engine.submit(b, &seq) == Status::Ok);
  const ArrayView<uint32_t> ring = r.ring_words();
  CHECK(ring[50] == 0x50300003 && ring[51] == 0x03f01000 && ring[52] == ((2u << 16) | 4u) && ring[53] == kTlbScratch && ring[54] == 0xdeadbeef);
  CHECK(ring[55] == 0 && ring[56] == 0x18800080 && ring[57] == 0x00400001);
  CHECK(r.streamer.blits.size() == 1 && r.streamer.batches.back().address == 0x00400001);
  // Not pinned: copied into the scratch area and executed from there.
  b.pinned = false;
  CHECK(r.engine.request_dwords(b) == 140);
  CHECK(r.engine.submit(b, &seq) == Status::Ok);
  CHECK(r.streamer.blits.size() == 3);
  const auto& copy = r.streamer.blits[2];
  CHECK(copy.header == 0x50f00004 && copy.dwords.size() == 5);
  CHECK(copy.dwords[0] == 0x03cc1000 && copy.dwords[1] == ((4u << 16) | 4096u) && copy.dwords[2] == kTlbScratch && copy.dwords[3] == 4096 &&
        copy.dwords[4] == 0x00400000);
  CHECK(r.streamer.batches.back().address == (kTlbScratch | 1));
  CHECK(r.engine.completed() == 2 && r.mmio.peek(reg::kEir) == 0);
  // Larger than the scratch area.
  b.bytes = 256 * 1024 + 8;
  CHECK(r.engine.submit(b, &seq) == Status::BadArgument);
  // The ring is used only up to 128 bytes before its end: no request ever ends in the last two lines.
  b.bytes = 8;
  b.pinned = true;
  for (int i = 0; i < 200; ++i) {
    CHECK(r.engine.wait_for_space(r.engine.request_dwords(b), 100) == Status::Ok);
    CHECK(r.engine.submit(b, &seq) == Status::Ok);
    CHECK(r.engine.ring().tail() <= 16 * 1024 - 128);
  }
  CHECK(r.engine.completed() == seq);
}

void test_stop() {
  Rig r(0x2772);
  CHECK(r.init() == Status::Ok && r.engine.start() == Status::Ok);
  CHECK(r.engine.stop() == Status::Ok);
  CHECK(r.mmio.writes_to(reg::kMiMode).back() == ((1u << 24) | (1u << 8)));
  // The idle bit never comes but HEAD == TAIL: stopped.
  Rig s(0x2772);
  CHECK(s.init() == Status::Ok && s.engine.start() == Status::Ok);
  s.mmio.define(reg::kMiMode).on_write([](uint64_t) {}).read_only();
  s.mmio.poke(reg::kMiMode, 0);   // the idle bit never comes
  const uint64_t t0 = s.time.now_us();
  CHECK(s.engine.stop() == Status::Ok);
  CHECK(s.time.now_us() - t0 >= IntelGen3Engine::kIdleBusyUs + IntelGen3Engine::kStopTimeoutUs);
  // Neither: Timeout.
  s.mmio.poke(reg::kRingTail, 0x100);
  CHECK(s.engine.stop() == Status::Timeout);
  CHECK(!s.engine.idle());
  // Gen2: nothing to stop.
  Rig g2(0x2572);
  CHECK(g2.engine.stop() == Status::Ok && g2.mmio.write_count() == 0);
  s.mmio.set_dead(true);
  CHECK(s.engine.stop() == Status::Dead && !s.engine.idle());
}

void test_restart_keeps_requests() {
  Rig r(0x2772);
  CHECK(r.init() == Status::Ok && r.engine.start() == Status::Ok);
  r.streamer.execute = false;
  BatchSubmit b;
  b.address = 0x1000;
  b.bytes = 8;
  uint32_t seq = 0;
  CHECK(r.engine.submit(b, &seq) == Status::Ok && r.engine.submit(b, &seq) == Status::Ok);
  // After a reset the queued requests are given to the hardware again; the streamer now runs.
  r.streamer.execute = true;
  r.mmio.poke(reg::kRingHead, 0);
  CHECK(r.engine.start(true) == Status::Ok);
  CHECK(r.engine.completed() == 2 && r.mmio.peek(reg::kRingTail) == 2 * 504);
}

}  // namespace

int main() {
  test_start_sequence();
  test_start_timeouts();
  test_init_arguments();
  test_request_layout();
  test_request_runs_and_completes();
  test_sequence_wrap();
  test_ring_full();
  test_batch_rules();
  test_i830_tlb_workaround();
  test_stop();
  test_restart_keeps_requests();
  if (g_failed) {
    printf("IntelGen3EngineTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("IntelGen3EngineTest: all checks passed\n");
  return 0;
}
