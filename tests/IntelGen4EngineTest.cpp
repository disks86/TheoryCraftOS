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

// Ring bring-up of the Gen4Gen5 unit (docs/Hardware/Intel/Gen4Gen5.md 7.3) on the register model: the exact write sequence for the
// 965 render ring (physical status page with bits 35:32 in 7:4, HWSTAM 0xFFFFFFFD) and the G4X video ring (GGTT status page in the ring's
// own register, no HWSTAM), HEAD that sticks only after a few tries, HEAD that never sticks (50 ms), CTL valid that never comes (5 ms,
// with the registers in the diagnosis), the reset-path clear retry (20 ms), stopping an idle, an empty and a hung ring, RING_WAIT release
// (10.6), the hang capture, argument checks, a missing engine, and a dead device.
#include <stdio.h>
#include "FakeIntelGen4Rig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Engine.hpp"

using namespace hardware::intel_gen4;
using drivertest::IntelGen4Rig;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kG965 = 0x29A2, kGm965 = 0x2A02, kG45 = 0x2E22, kIlkM = 0x0046;

EngineStart basic() {
  EngineStart s;
  s.ring_bytes = 32 * 1024;
  s.ring_ggtt = 0x00100000;
  s.status_page = 0x2'3456'7000ull;   // bits 35:32 = 2
  return s;
}

void test_965_render() {
  IntelGen4Rig rig(kG965);
  rig.regs.poke(0x2030, 0x1238);   // a stale TAIL
  IntelGen4Engine e(rig.mmio, rig.row.group, Engine::Render);
  CHECK(e.present() && e.base() == 0x2000);
  CHECK(e.start(basic()) == MemStatus::Ok);
  CHECK(rig.regs.wrote_exactly({
      {0x2034, 0x1238}, {0x203C, 0}, {0x2034, 0}, {0x2030, 0},          // 1
      {0x2080, 0x34567000u | 0x20u},                                     // 2: bits 35:32 in 7:4
      {0x2098, 0xFFFFFFFDu},                                             // 3
      {0x2038, 0x00100000},                                              // 5
      {0x2034, 0},                                                       // 6
      {0x2030, 0},                                                       // 7
      {0x203C, (32u * 1024 - 4096) | 1u},                                // 8
      {0x209C, 0x01000000},                                              // 9
  }));
  CHECK(rig.regs.violations().empty());
  CHECK(e.diagnosis().failed_step == 0);

  // Queued commands: the real tail goes last.
  IntelGen4Rig rig2(kGm965);
  IntelGen4Engine e2(rig2.mmio, rig2.row.group, Engine::Render);
  EngineStart s = basic();
  s.head = 0x100;
  s.tail = 0x180;
  CHECK(e2.start(s) == MemStatus::Ok);
  const auto tails = rig2.regs.writes_to(0x2030);
  CHECK(tails.size() == 3 && tails[1] == 0x100 && tails[2] == 0x180);
  // The 965GM has no video ring.
  IntelGen4Engine v(rig2.mmio, rig2.row.group, Engine::Video);
  CHECK(!v.present());
  CHECK(v.start(basic()) == MemStatus::Unsupported);
  bool released = true;
  CHECK(v.release_ring_wait(&released) == MemStatus::Unsupported && !released);
}

void test_g4x_video() {
  IntelGen4Rig rig(kG45);
  IntelGen4Engine e(rig.mmio, rig.row.group, Engine::Video);
  CHECK(e.present() && e.base() == 0x4000);
  EngineStart s = basic();
  s.status_page = 0x00FFF000;   // GGTT address
  CHECK(e.start(s) == MemStatus::Ok);
  CHECK(rig.regs.wrote_exactly({
      {0x4034, 0}, {0x403C, 0}, {0x4034, 0}, {0x4030, 0},
      {0x4080, 0x00FFF000},
      {0x4038, 0x00100000},
      {0x4034, 0},
      {0x4030, 0},
      {0x403C, (32u * 1024 - 4096) | 1u},
      {0x409C, 0x01000000},
  }));
  CHECK(rig.regs.read_count(0x4080) == 1);   // the status page is read back
  // A G4X status page above 4 GiB cannot be a GGTT address.
  s.status_page = 0x1'0000'0000ull;
  CHECK(e.start(s) == MemStatus::BadArgument);
}

void test_ironlake_wake() {
  IntelGen4Rig rig(kIlkM);
  IntelGen4Engine e(rig.mmio, rig.row.group, Engine::Render);
  EngineStart s = basic();
  s.status_page = 0x7000;
  CHECK(e.start(s) == MemStatus::Ok);
  // Every access other than the wake write is preceded by the wake write.
  bool woken = false, all = true;
  for (const auto& a : rig.regs.accesses()) {
    if (a.write && a.offset == 0x209C && a.value == 0) {
      woken = true;
      continue;
    }
    all &= woken;
    woken = false;
  }
  CHECK(all);
  CHECK(rig.regs.wrote_in_order({{0x2080, 0x7000}, {0x2098, 0xFFFFFFFDu}, {0x2038, 0x00100000}}));
}

void test_head_retry() {
  IntelGen4Rig rig(kG45);
  // HEAD keeps a stale 0x40 for three reads after being written with the start offset (step 6): the driver writes again.
  IntelGen4Engine e(rig.mmio, rig.row.group, Engine::Render);
  EngineStart s = basic();
  s.status_page = 0x8000;
  // Reads: step 1 (1 read after the clear: 0 needed), step 4 posting read, then step 6 reads 0x40 twice before it sticks.
  rig.regs.define(0x2034).script({0, 0, 0, 0x40, 0x40});
  CHECK(e.start(s) == MemStatus::Ok);
  CHECK(rig.regs.writes_to(0x2034).size() == 2 + 3);   // two in step 1, three tries in step 6

  // HEAD that never sticks: 50 ms, then Timeout with the step and registers in the diagnosis.
  IntelGen4Rig bad(kG45);
  IntelGen4Engine b(bad.mmio, bad.row.group, Engine::Render);
  bad.regs.define(0x2034).on_read([](uint64_t) { return uint64_t{0x40}; });
  s.reset_path = false;
  CHECK(b.start(s) == MemStatus::Timeout);
  CHECK(b.diagnosis().failed_step == 1);   // the clear already fails: HEAD reads 0x40 there too
  bad.regs.define(0x2034).on_read(nullptr);
  bad.regs.define(0x2034).script({0, 0});
  for (int i = 0; i < 20000; ++i) bad.regs.define(0x2034).script({0x40});
  const uint64_t t0 = bad.time.now_us();
  CHECK(b.start(s) == MemStatus::Timeout);
  CHECK(b.diagnosis().failed_step == 6);
  CHECK(bad.time.now_us() - t0 >= IntelGen4Engine::kHeadRetryUs);
}

void test_valid_timeout() {
  IntelGen4Rig rig(kG45);
  IntelGen4Engine e(rig.mmio, rig.row.group, Engine::Render);
  rig.regs.define(0x203C).read_only(1);   // the valid bit never comes
  EngineStart s = basic();
  s.status_page = 0x8000;
  const uint64_t t0 = rig.time.now_us();
  CHECK(e.start(s) == MemStatus::Timeout);
  CHECK(e.diagnosis().failed_step == 8);
  CHECK(e.diagnosis().ctl == (32u * 1024 - 4096));
  CHECK(e.diagnosis().start == 0x00100000);
  CHECK(rig.time.now_us() - t0 >= IntelGen4Engine::kValidTimeoutUs);
  CHECK(rig.regs.writes_to(0x209C).empty());   // the ring is not let run
}

void test_reset_path_clear() {
  // G45 after a reset: HEAD does not clear at once. Without the reset path it fails at once; with it the clear is retried.
  IntelGen4Rig rig(kG45);
  IntelGen4Engine e(rig.mmio, rig.row.group, Engine::Render);
  EngineStart s = basic();
  s.status_page = 0x8000;
  s.reset_path = true;
  rig.regs.define(0x2034).script({0x80, 0x80, 0x80});   // first clears read 0x80 (HEAD read after the write of 0)
  CHECK(e.start(s) == MemStatus::Ok);
  CHECK(rig.regs.writes_to(0x2034).size() > 4);

  IntelGen4Rig stuck(kG45);
  IntelGen4Engine f(stuck.mmio, stuck.row.group, Engine::Render);
  stuck.regs.define(0x2034).on_read([](uint64_t) { return uint64_t{0x80}; });
  const uint64_t t0 = stuck.time.now_us();
  CHECK(f.clear(true) == MemStatus::Timeout);
  CHECK(stuck.time.now_us() - t0 >= IntelGen4Engine::kClearRetryUs);
  CHECK(f.diagnosis().failed_step == 1);
}

void test_stop() {
  {
    IntelGen4Rig rig(kG45);
    IntelGen4Engine e(rig.mmio, rig.row.group, Engine::Render);
    bool timed_out = true;
    CHECK(e.stop(false, &timed_out) == MemStatus::Ok);
    CHECK(!timed_out);
    CHECK(rig.regs.writes_to(0x209C)[0] == 0x01000100);
    CHECK(rig.regs.peek(0x203C) == 0 && rig.regs.peek(0x2030) == 0);
  }
  {
    // A hung ring: the idle bit never comes; HEAD != TAIL. The clear is still done, the timeout reported.
    IntelGen4Rig rig(kG45);
    rig.hang_ring();
    rig.regs.poke(0x2034, 0x200);
    rig.regs.poke(0x2030, 0x400);
    IntelGen4Engine e(rig.mmio, rig.row.group, Engine::Render);
    bool timed_out = false;
    const uint64_t t0 = rig.time.now_us();
    CHECK(e.stop(false, &timed_out) == MemStatus::Ok);
    CHECK(timed_out);
    CHECK(rig.time.now_us() - t0 >= IntelGen4Engine::kIdleBusyUs + IntelGen4Engine::kIdleSleepUs);
  }
  {
    // An empty ring whose idle bit stays clear is not a timeout.
    IntelGen4Rig rig(kG45);
    rig.hang_ring();
    IntelGen4Engine e(rig.mmio, rig.row.group, Engine::Render);
    bool timed_out = true;
    CHECK(e.stop(false, &timed_out) == MemStatus::Ok);
    CHECK(!timed_out);
  }
  {
    IntelGen4Rig rig(kG45);
    rig.regs.set_dead(true);
    IntelGen4Engine e(rig.mmio, rig.row.group, Engine::Render);
    CHECK(e.stop(false) == MemStatus::Dead);
    CHECK(e.start(basic()) != MemStatus::Ok);
  }
}

void test_wait_and_capture() {
  IntelGen4Rig rig(kG45);
  IntelGen4Engine e(rig.mmio, rig.row.group, Engine::Render);
  bool released = true;
  rig.regs.poke(0x203C, 0x7001);
  CHECK(e.release_ring_wait(&released) == MemStatus::Ok && !released);
  CHECK(rig.regs.writes_to(0x203C).empty());
  rig.regs.poke(0x203C, 0x7001 | (1u << 11));
  CHECK(e.ring_wait());
  CHECK(e.release_ring_wait(&released) == MemStatus::Ok && released);
  CHECK(rig.regs.writes_to(0x203C).size() == 1 && rig.regs.writes_to(0x203C)[0] == (0x7001u | (1u << 11)));

  rig.regs.poke(0x2064, 0x11);
  rig.regs.poke(0x2068, 0x22);
  rig.regs.poke(0x2074, 0x1000);
  rig.regs.poke(0x2140, 0x5000);
  rig.regs.poke(0x20B0, 0x10);
  const HangCapture c = e.capture();
  CHECK(c.ipeir == 0x11 && c.ipehr == 0x22 && c.acthd == 0x1000 && c.bbaddr == 0x5000 && c.eir == 0x10);
  CHECK(c.ctl == (0x7001u | (1u << 11)));
  CHECK(rig.regs.write_count() == 1);   // the capture writes nothing

  rig.regs.set_dead(true);
  CHECK(e.release_ring_wait(&released) == MemStatus::Dead);
}

void test_arguments() {
  IntelGen4Rig rig(kG45);
  IntelGen4Engine e(rig.mmio, rig.row.group, Engine::Render);
  EngineStart s = basic();
  s.status_page = 0x8000;
  EngineStart t = s;
  t.ring_bytes = 12 * 1024;   // not a power-of-two page count
  CHECK(e.start(t) == MemStatus::BadArgument);
  t = s;
  t.ring_bytes = 4u << 20;
  CHECK(e.start(t) == MemStatus::BadArgument);
  t = s;
  t.ring_ggtt = 0x100800;
  CHECK(e.start(t) == MemStatus::BadArgument);
  t = s;
  t.head = 4;
  CHECK(e.start(t) == MemStatus::BadArgument);
  t = s;
  t.tail = s.ring_bytes;
  CHECK(e.start(t) == MemStatus::BadArgument);
  t = s;
  t.status_page = 0x8800;
  CHECK(e.start(t) == MemStatus::BadArgument);
  t = s;
  t.status_page = 0;
  CHECK(e.start(t) == MemStatus::BadArgument);
  CHECK(rig.regs.write_count() == 0);   // nothing written for a bad argument

  IntelGen4Rig r965(kG965);
  IntelGen4Engine g(r965.mmio, r965.row.group, Engine::Render);
  t = basic();
  t.status_page = uint64_t{1} << 36;   // beyond 36 bits
  CHECK(g.start(t) == MemStatus::BadArgument);
  CHECK(e.write_tail(4) == MemStatus::BadArgument);
  CHECK(e.write_tail(0x200000) == MemStatus::BadArgument);
  CHECK(e.write_tail(0x1FFFF8) == MemStatus::Ok);
}

}  // namespace

int main() {
  test_965_render();
  test_g4x_video();
  test_ironlake_wake();
  test_head_retry();
  test_valid_timeout();
  test_reset_path_clear();
  test_stop();
  test_wait_and_capture();
  test_arguments();
  if (g_failed) {
    printf("IntelGen4EngineTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen4EngineTest: all passed\n");
  return 0;
}
