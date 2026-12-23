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

// Stopping a ring and the GDRST reset (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md sections 10 and 15) against a register model:
// the exact stop sequence, the 1 ms busy poll and the caller's wait, a ring whose HEAD does not return to 0 and the retry with 20 ms,
// the full and per-engine GDRST bits with the second, no-op reset and the 50 us settle, the 2 ms time-outs of each round, dead and
// unreachable devices, the order of the recovery steps and its stop at each failing step, and resets from several threads.
#include <stdio.h>
#include <map>
#include <string>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelGen7Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Reset.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_gen7;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kGdrst = 0x941c;
constexpr uint32_t kOnes = 0xffffffffu;

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

// An engine whose MI_MODE shows MODE_IDLE once STOP_RING is set (unless `never_idle`), and a GDRST whose bits read back as 0 after
// `gdrst_reads` reads (every read when `gdrst_stuck`).
struct Rig {
  explicit Rig(uint16_t device) : v(variant(device)), m("bar0", 0x200000), mmio(m), reset(mmio, time, v) {
    for (uint32_t base : {0x2000u, 0x12000u, 0x22000u, 0x1a000u}) {
      m.define(base + 0x9c).on_write([this, base](uint64_t value) {
        const uint32_t mask = static_cast<uint32_t>(value >> 16), bits = static_cast<uint32_t>(value) & mask;
        uint32_t now = (mi_mode[base] & ~mask) | bits;
        mi_mode[base] = now;
        if ((now & kMiModeStopRing) && !never_idle) now |= kMiModeIdle;
        m.poke(base + 0x9c, now);
      });
      m.poke(base + 0x30, 0x1230);   // RING_TAIL
    }
    m.define(kGdrst).on_write([this](uint64_t value) { gdrst_left = gdrst_reads, gdrst_bits = static_cast<uint32_t>(value); })
        .on_read([this](uint64_t) -> uint64_t {
          if (gdrst_stuck_round == static_cast<int>(writes_seen())) return gdrst_bits;
          if (gdrst_left > 0) {
            --gdrst_left;
            return gdrst_bits;
          }
          return 0;
        });
  }
  uint32_t writes_seen() const { return static_cast<uint32_t>(m.writes_to(kGdrst).size()); }

  Gen7Variant v;
  RegisterModel m;
  FakeDriverTime time;
  IntelGen7RawMmio mmio;
  IntelGen7Reset reset;
  std::map<uint32_t, uint32_t> mi_mode;
  bool never_idle = false;
  uint32_t gdrst_reads = 2, gdrst_left = 0, gdrst_bits = 0;
  int gdrst_stuck_round = -1;   // the GDRST write (1 or 2) after which the bits never clear
};

std::vector<RegisterModel::Write> stop_writes(uint32_t base) {
  return {{base + 0x9c, 0x01000100}, {base + 0x34, 0x1230}, {base + 0x3c, 0}, {base + 0x34, 0}, {base + 0x30, 0}};
}

void test_stop() {
  {
    Rig r(0x0162);
    StopOutcome o;
    CHECK(r.reset.stop_ring(Engine::Render, 0, &o) == MemStatus::Ok);
    CHECK(o.idle && o.stopped && o.head == 0);
    CHECK(r.m.wrote_exactly(stop_writes(0x2000)));
    // The order of reads: MI_MODE (idle) before the TAIL read, HEAD read last.
    const auto acc = r.m.accesses();
    CHECK(!acc[1].write && acc[1].offset == 0x209c && !acc[2].write && acc[2].offset == 0x2030);
    CHECK(!acc.back().write && acc.back().offset == 0x2034);
    CHECK(r.time.total_delay_us() == 0);
  }
  // Never idle: 1 ms of busy polling, then the caller's wait; the ring is still emptied.
  {
    Rig r(0x0162);
    r.never_idle = true;
    StopOutcome o;
    CHECK(r.reset.stop_ring(Engine::Blitter, 0, &o) == MemStatus::Ok && !o.idle && o.stopped);
    CHECK(r.time.total_delay_us() >= 1000 && r.time.total_delay_us() < 1100);
    CHECK(r.m.wrote_exactly(stop_writes(0x22000)));
    Rig s(0x0162);
    s.never_idle = true;
    CHECK(s.reset.stop_ring(Engine::Video, 20'000, &o) == MemStatus::Ok && !o.idle);
    CHECK(s.time.total_delay_us() >= 21'000 && s.time.total_delay_us() < 21'200);
  }
  // HEAD does not return to 0: still executing.
  {
    Rig r(0x0162);
    r.m.define(0x2034).on_read([](uint64_t) -> uint64_t { return 0x200040; });
    StopOutcome o;
    CHECK(r.reset.stop_ring(Engine::Render, 0, &o) == MemStatus::Ok && o.idle && !o.stopped && o.head == 0x200040);
    // Only the wrap count set: stopped.
    Rig s(0x0162);
    s.m.define(0x2034).on_read([](uint64_t) -> uint64_t { return 0x00200000; });
    CHECK(s.reset.stop_ring(Engine::Render, 0, &o) == MemStatus::Ok && o.stopped);
  }
  // Engines the chip lacks, dead and unreachable devices.
  {
    Rig r(0x0162);
    StopOutcome o;
    CHECK(r.reset.stop_ring(Engine::VideoEnhance, 0, &o) == MemStatus::BadArgument && r.m.accesses().empty());
    CHECK(r.reset.stop_ring(static_cast<Engine>(9), 0, &o) == MemStatus::BadArgument);
    Rig h(0x0412);
    CHECK(h.reset.stop_ring(Engine::VideoEnhance, 0, &o) == MemStatus::Ok && h.m.wrote_exactly(stop_writes(0x1a000)));
    Rig d(0x0162);
    d.m.set_dead(true);
    CHECK(d.reset.stop_ring(Engine::Render, 0, &o) == MemStatus::Dead);
    for (uint32_t budget = 0; budget < 8; ++budget) {
      Rig f(0x0162);
      drivertest::FailingGen7Mmio failing(f.m, budget);
      IntelGen7Reset reset(failing, f.time, f.v);
      CHECK(reset.stop_ring(Engine::Render, 0, &o) == MemStatus::NoWake);
    }
  }
}

void test_reset_full() {
  {
    Rig r(0x0162);
    CHECK(r.reset.reset_full() == MemStatus::Ok);
    std::vector<RegisterModel::Write> want;
    for (uint32_t base : {0x2000u, 0x12000u, 0x22000u}) {
      const auto w = stop_writes(base);
      want.insert(want.end(), w.begin(), w.end());
    }
    want.push_back({kGdrst, 1});
    want.push_back({kGdrst, 1});
    CHECK(r.m.wrote_exactly(want));
    const Gen7ResetReport rep = r.reset.report();
    CHECK(rep.gdrst == 1 && rep.rounds == 2 && rep.not_idle == 0 && rep.not_stopped == 0 && rep.retried == 0);
    CHECK(r.m.read_count(kGdrst) == 6);   // (two reads still set, then clear, per round)
    CHECK(r.time.total_delay_us() >= 50);
  }
  // Haswell: the VEBOX is stopped too.
  {
    Rig r(0x0412);
    CHECK(r.reset.reset_full() == MemStatus::Ok && r.reset.engines() == 0xf && !r.m.writes_to(0x1a09c).empty());
  }
  // A ring that does not stop at once is stopped again with 20 ms of waiting; one that never idles is reported and the reset goes on.
  {
    Rig r(0x0162);
    r.m.define(0x12034).script({0x40});
    CHECK(r.reset.reset_full() == MemStatus::Ok);
    Gen7ResetReport rep = r.reset.report();
    CHECK(rep.retried == engine_bit(Engine::Video) && rep.not_stopped == 0 && rep.not_idle == 0);
    CHECK(r.m.writes_to(0x1209c).size() == 2);
    Rig s(0x0162);
    s.never_idle = true;
    CHECK(s.reset.reset_full() == MemStatus::Ok);
    rep = s.reset.report();
    CHECK(rep.retried == 7 && rep.not_idle == 7 && rep.not_stopped == 0 && rep.rounds == 2);
    CHECK(s.time.total_delay_us() >= 3 * (1000 + 1000 + 20'000));
  }
  // GDRST never clears in the first round, or in the second.
  {
    Rig r(0x0162);
    r.gdrst_stuck_round = 1;
    CHECK(r.reset.reset_full() == MemStatus::Timeout && r.reset.report().rounds == 1 && r.writes_seen() == 1);
    Rig s(0x0162);
    s.gdrst_stuck_round = 2;
    CHECK(s.reset.reset_full() == MemStatus::Timeout && s.reset.report().rounds == 2);
  }
  // GDRST reads all-ones.
  {
    Rig r(0x0162);
    r.m.define(kGdrst).on_read([](uint64_t) -> uint64_t { return 0xffffffffu; });
    CHECK(r.reset.reset_full() == MemStatus::Dead);
  }
}

void test_reset_engines() {
  Rig r(0x0412);
  CHECK(r.reset.reset_engines(engine_bit(Engine::Render) | engine_bit(Engine::Blitter)) == MemStatus::Ok);
  std::vector<RegisterModel::Write> want = stop_writes(0x2000);
  const auto b = stop_writes(0x22000);
  want.insert(want.end(), b.begin(), b.end());
  want.push_back({kGdrst, 0xa});
  want.push_back({kGdrst, 0xa});
  CHECK(r.m.wrote_exactly(want));
  r.m.clear_log();
  CHECK(r.reset.reset_engines(engine_bit(Engine::VideoEnhance)) == MemStatus::Ok);
  CHECK(r.m.writes_to(kGdrst) == std::vector<uint64_t>({0x10, 0x10}));
  r.m.clear_log();
  CHECK(r.reset.reset_engines(engine_bit(Engine::Video)) == MemStatus::Ok && r.m.writes_to(kGdrst) == std::vector<uint64_t>({0x4, 0x4}));
  CHECK(IntelGen7Reset::gdrst_bit(Engine::Render) == 2 && IntelGen7Reset::gdrst_bit(Engine::Blitter) == 8);
  CHECK(r.reset.reset_engines(0) == MemStatus::BadArgument);
  Rig ivb(0x0162);
  CHECK(ivb.reset.reset_engines(engine_bit(Engine::VideoEnhance)) == MemStatus::BadArgument && ivb.m.accesses().empty());
  CHECK(ivb.reset.reset_engines(0x10) == MemStatus::BadArgument);
}

// Records the recovery calls; `fail_at` names the call that fails.
class Hooks final : public IIntelGen7ResetHooks {
 public:
  MemStatus reinit_gt() override { return call("reinit"); }
  MemStatus bring_up_engine(Engine engine, uint32_t head) override {
    return call("engine" + std::to_string(static_cast<int>(engine)) + "@" + std::to_string(head));
  }
  MemStatus restore_fences() override { return call("fences"); }
  MemStatus restore_l3_remap() override { return call("l3"); }
  MemStatus restore_interrupts() override { return call("irq"); }
  MemStatus power_up() override { return call("power"); }
  void force_context_reload() override { (void)call("reload"); }
  std::vector<std::string> log;
  std::string fail_at;

 private:
  MemStatus call(const std::string& name) {
    log.push_back(name);
    return name == fail_at ? MemStatus::NoWake : MemStatus::Ok;
  }
};

void test_recover() {
  const uint32_t heads[kEngineCount] = {0x100, 0x200, 0x300, 0x400};
  {
    Rig r(0x0412);
    Hooks h;
    CHECK(r.reset.recover_full(h, heads) == MemStatus::Ok);
    const std::vector<std::string> want{"reinit", "engine0@256", "engine1@512", "engine2@768", "engine3@1024", "fences", "l3",
                                        "irq",    "power",       "reload"};
    CHECK(h.log == want);
    // Each failing step stops the recovery there.
    for (size_t i = 0; i + 1 < want.size(); ++i) {
      Hooks f;
      f.fail_at = want[i];
      CHECK(r.reset.recover_full(f, heads) == MemStatus::NoWake);
      CHECK(f.log.size() == i + 1);
    }
  }
  {
    Rig r(0x0162);
    Hooks h;
    CHECK(r.reset.recover_full(h, heads) == MemStatus::Ok && h.log.size() == 9);   // (no VEBOX)
    Hooks e;
    CHECK(r.reset.recover_engines(e, engine_bit(Engine::Render) | engine_bit(Engine::Video), heads) == MemStatus::Ok);
    CHECK(e.log == std::vector<std::string>({"engine0@256", "engine1@512", "irq", "reload"}));
    Hooks b;
    CHECK(r.reset.recover_engines(b, engine_bit(Engine::Blitter), heads) == MemStatus::Ok);
    CHECK(b.log == std::vector<std::string>({"engine2@768", "irq"}));
    Hooks f;
    f.fail_at = "engine2@768";
    CHECK(r.reset.recover_engines(f, engine_bit(Engine::Blitter), heads) == MemStatus::NoWake && f.log.size() == 1);
    Hooks n;
    CHECK(r.reset.recover_engines(n, engine_bit(Engine::VideoEnhance), heads) == MemStatus::BadArgument && n.log.empty());
  }
}

// Resets from several threads are serialized: each sees its own two GDRST writes in a row.
void test_threads() {
  Rig r(0x0412);
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 10; ++i) {
        const MemStatus s = (t & 1) ? r.reset.reset_full() : r.reset.reset_engines(engine_bit(Engine::Blitter));
        if (s != MemStatus::Ok) printf("thread %d: %d\n", t, static_cast<int>(s));
      }
    });
  }
  for (auto& t : threads) t.join();
  const auto w = r.m.writes_to(kGdrst);
  CHECK(w.size() == 80);
  for (size_t i = 0; i + 1 < w.size(); i += 2) CHECK(w[i] == w[i + 1] && (w[i] == 1 || w[i] == 8));
}

}  // namespace

int main() {
  test_stop();
  test_reset_full();
  test_reset_engines();
  test_recover();
  test_threads();
  if (g_failed != 0) {
    printf("IntelGen7ResetTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7ResetTest: all passed\n");
  return 0;
}
