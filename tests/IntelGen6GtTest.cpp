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

// The composed Sandy Bridge GT (Gen6SandyBridge.md sections 7, 9.1, 9.2, 10.5, 14.3, 15.1 to 15.7) against the GT, engine, interrupt-bank
// and mailbox models with a GGTT window: the bring-up order (reset, 7.3, the rings, interrupts, RPS, the ring table, RC6 last), the
// rings and status pages in the GGTT, the blitter left off before revision 8, binding in both address spaces, the failure paths (bad
// options, an engine that does not start, a dead GT), reset recovery and a wedged GPU, stop, suspend and resume, and threads binding.
#include <stdio.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelGen6Engines.hpp"
#include "FakeIntelGen6Gt.hpp"
#include "FakeIntelGen6Irq.hpp"
#include "FakeIntelGen6Pcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Gt.hpp"

using namespace hardware::intel_gen6;
using namespace hardware::intel_mem;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelGen6Engines;
using drivertest::FakeIntelGen6Gt;
using drivertest::FakeIntelGen6Irq;
using drivertest::FakeIntelGen6Pcode;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t KiB = 1024, MiB = 1024 * KiB;
constexpr uint32_t kGdrst = 0x941C, kGtier = 0x4401C, kGtimr = 0x44014, kSwReq = 0xA008, kRcControl = 0xA090, kGfxMode = 0x2520;
constexpr uint32_t kCxtSize = 0x21A0, kCap = 0x145998, kEir = 0x20B0, kPgtblEr = 0x2024;
constexpr uint32_t kCtl[3] = {0x0203C, 0x1203C, 0x2203C}, kStart[3] = {0x02038, 0x12038, 0x22038}, kDir[3] = {0x02228, 0x12228, 0x22228};

// The GGTT entry table behind BAR 0 + 2 MiB: 4-byte entries.
class FakeGtt final : public hardware::driver::IRegisterSpace {
 public:
  explicit FakeGtt(uint64_t entries) : entries_(entries, 0) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    std::lock_guard<std::mutex> g(m_);
    if (bytes != 4 || offset % 4 != 0 || offset / 4 >= entries_.size()) return ~uint64_t{0};
    return entries_[offset / 4];
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    std::lock_guard<std::mutex> g(m_);
    if (bytes != 4 || offset % 4 != 0 || offset / 4 >= entries_.size()) {
      ++bad_;
      return;
    }
    entries_[offset / 4] = static_cast<uint32_t>(value);
  }
  uint64_t length() const override { return entries_.size() * 4; }
  uint32_t entry(uint64_t address) {
    std::lock_guard<std::mutex> g(m_);
    return entries_.at(address / 4096);
  }
  void wipe() {
    std::lock_guard<std::mutex> g(m_);
    for (uint32_t& e : entries_) e = 0;
  }
  uint32_t bad() {
    std::lock_guard<std::mutex> g(m_);
    return bad_;
  }

 private:
  std::mutex m_;
  std::vector<uint32_t> entries_;
  uint32_t bad_ = 0;
};

// One GT: 2 MiB of GGTT (512 Ki entries, 2 GiB), 64 MiB of stolen memory at 2 GiB, RP 22/11/6, a 0x2A-line context.
struct Rig {
  explicit Rig(uint8_t revision = 9, GtOptions opts = options())
      : engines(gt), irq(gt), mailbox(gt.regs), gtt(512 * 1024), cfg("cfg", 256) {
    identity = identify(0x8086, 0x0116, 0x03, 0x00, revision).value();
    gt.regs.define(kGdrst).self_clearing(0xFFFFFFFF, 2);
    cfg.define(0x50).width(2).reset_value((2u << 8) | (2u << 3));   // 2 MiB GTT, 64 MiB stolen
    cfg.define(0x5c).reset_value(0x80000000);
    gt.regs.poke(0x1082c0, static_cast<uint32_t>((0x80000000ull + 64 * MiB - 256 * KiB) | (1u << 5) | 1u));
    gt.regs.poke(kCap, 22u | (11u << 8) | (6u << 16));
    gt.regs.poke(kCxtSize, (2u << 18) | (8u << 6) | 0x20u);
    platform.registers = &gt.regs;
    platform.gtt = &gtt;
    platform.config = &cfg;
    platform.time = &time;
    platform.allocator = &arena;
    platform.aperture_bytes = 256 * MiB;
    unit = IntelGen6Gt::create(identity, platform, opts);
  }
  static GtOptions options() {
    GtOptions o;
    o.cpu_max_mhz = 3400;
    return o;
  }
  uint32_t peek(uint32_t offset) { return static_cast<uint32_t>(gt.regs.peek(offset)); }
  // Index of the first / last write to `offset` in the log (-1: none).
  long first(uint32_t offset) {
    const auto w = gt.regs.writes();
    for (size_t i = 0; i < w.size(); ++i)
      if (w[i].offset == offset) return static_cast<long>(i);
    return -1;
  }
  long last(uint32_t offset) {
    const auto w = gt.regs.writes();
    for (size_t i = w.size(); i > 0; --i)
      if (w[i - 1].offset == offset) return static_cast<long>(i - 1);
    return -1;
  }
  bool valid(uint32_t engine) {
    bool v = false;
    engines.with(engine, [&](FakeIntelGen6Engines::Engine& e) { v = (e.ctl & 1u) != 0; });
    return v;
  }

  FakeIntelGen6Gt gt;
  FakeIntelGen6Engines engines;
  FakeIntelGen6Irq irq;
  FakeIntelGen6Pcode mailbox;
  FakeGtt gtt;
  RegisterModel cfg;
  FakeDriverTime time;
  DmaArena arena{64 * MiB};
  Identity identity;
  GtPlatform platform;
  UniquePointer<IntelGen6Gt> unit;
};

void test_context_image_bytes() {
  CHECK(context_image_bytes(0, false) == 4096);
  CHECK(context_image_bytes(0, true) == 11 * 4096);
  // 2 + 8 + 0x20 = 42 lines = 2688 bytes: one page; with the per-process GTT 11 pages.
  CHECK(context_image_bytes((2u << 18) | (8u << 6) | 0x20u, false) == 4096);
  CHECK(context_image_bytes((0x3Fu << 18) | (0x3Fu << 6) | 0x3Fu, false) == 3 * 4096);   // 189 lines = 12096 bytes
  CHECK(context_image_bytes((0x3Fu << 18) | (0x3Fu << 6) | 0x3Fu, true) == 11 * 4096);
}

void test_create() {
  Rig r;
  CHECK(r.unit);
  GtPlatform missing = r.platform;
  missing.config = nullptr;
  CHECK(!IntelGen6Gt::create(r.identity, missing, Rig::options()));
  missing = r.platform;
  missing.time = nullptr;
  CHECK(!IntelGen6Gt::create(r.identity, missing, Rig::options()));
}

void test_bring_up() {
  Rig r;
  IntelGen6Gt& g = *r.unit;
  CHECK(g.initialize() == MemStatus::Ok);
  CHECK(g.running());
  CHECK(g.failed_step() == GtStep::None);
  CHECK(g.stolen().stolen_bytes != 0);
  // The order of 7.1 / 7.3: GT reset, then 7.3 (GFX_MODE), then the rings (RCS, VCS, BCS), then interrupts, RPS, RC6 last.
  const long reset = r.first(kGdrst), gfx = r.last(kGfxMode), rcs = r.last(kCtl[0]), vcs = r.last(kCtl[1]), bcs = r.last(kCtl[2]);
  const long gtier = r.last(kGtier), swreq = r.first(kSwReq), rc6 = r.last(kRcControl);
  CHECK(reset >= 0 && gfx > reset && rcs > gfx && vcs > rcs && bcs > vcs);
  CHECK(gtier > bcs && swreq > gtier && rc6 > swreq);
  CHECK(r.peek(kGtier) == (gt_irq::kRenderUser | gt_irq::kVideoUser | gt_irq::kBlitterUser));
  CHECK(r.peek(kGtimr) == 0xFFFFFFFFu);   // 14.3: every bit masked until a waiter opens one
  CHECK(r.peek(kRcControl) != 0);
  CHECK(r.irq.ier(FakeIntelGen6Irq::kPm) != 0);
  // Every engine started from its ring in the GGTT, which maps the ring's pages; the status page is bound too.
  for (uint32_t i = 0; i < 3; ++i) {
    const Engine e = static_cast<Engine>(i);
    const EngineMemory& m = g.engine_memory(e);
    CHECK(m.started);
    CHECK(r.valid(i));
    CHECK(r.peek(kStart[i]) == static_cast<uint32_t>(m.ring_ggtt));
    CHECK(m.ring_ggtt < 256 * MiB);   // in the aperture
    CHECK((r.gtt.entry(m.ring_ggtt) & 0xFFFFF000u) == static_cast<uint32_t>(hardware::driver::dma_bus_address(m.ring.data())));
    CHECK((r.gtt.entry(m.ring_ggtt) & 1u) == 1u);
    CHECK((r.gtt.entry(m.status_ggtt) & 0xFFFFF000u) == static_cast<uint32_t>(hardware::driver::dma_bus_address(m.status.data())));
    CHECK(m.ring.size() == 16 * KiB);
    CHECK(r.peek(kDir[i]) == g.directory_base());
  }
  CHECK(g.directory_base() != 0);
  CHECK(g.pipe_control_scratch() != 0);
  CHECK((r.gtt.entry(g.pipe_control_scratch()) & 1u) == 1u);
  CHECK(g.context_image_ggtt() != 0 && g.context_image_size() == 11 * 4096);
  CHECK(!g.default_context_ready());
  // 15.3: the ring table went to the mailbox, one entry per GPU ratio from 22 down to 6.
  CHECK(r.mailbox.snapshot().entries.size() == 17);
  // The wells are given back.
  CHECK(g.uncore().forcewake().users(Domain::Render) == 0);
  CHECK(r.gtt.bad() == 0);
  // Every engine reloads its directory once; the context is reported lost once.
  for (uint32_t i = 0; i < 3; ++i) CHECK(g.consume_directory_reload(static_cast<Engine>(i)));
  for (uint32_t i = 0; i < 3; ++i) CHECK(!g.consume_directory_reload(static_cast<Engine>(i)));
  CHECK(g.consume_context_lost());
  CHECK(!g.consume_context_lost());
  CHECK(g.initialize() == MemStatus::Busy);
}

void test_no_reset_option() {
  GtOptions o = Rig::options();
  o.reset_at_start = false;
  o.per_process_gtt = false;
  Rig r(9, o);
  CHECK(r.unit->initialize() == MemStatus::Ok);
  CHECK(r.first(kGdrst) == -1);
  CHECK(r.unit->directory_base() == 0);
  CHECK(r.unit->context_image_size() == 4096);
}

void test_old_blitter() {
  Rig r(6);
  CHECK(r.unit->initialize() == MemStatus::Ok);
  CHECK(!r.unit->engine_in_use(Engine::Blitter));
  CHECK(!r.unit->engine_memory(Engine::Blitter).started);
  CHECK(r.first(kCtl[2]) == -1 || !r.valid(2));
  CHECK(r.peek(kGtier) == (gt_irq::kRenderUser | gt_irq::kVideoUser));
  CHECK(r.unit->consume_directory_reload(Engine::Render));
  CHECK(!r.unit->consume_directory_reload(Engine::Blitter));
}

void test_bad_options() {
  GtOptions o = Rig::options();
  o.cpu_max_mhz = 0;
  Rig a(9, o);
  CHECK(a.unit->initialize() == MemStatus::BadArgument);
  o = Rig::options();
  o.ring_bytes = 6000;
  Rig b(9, o);
  CHECK(b.unit->initialize() == MemStatus::BadArgument);
  o.ring_bytes = 4 * MiB;
  Rig c(9, o);
  CHECK(c.unit->initialize() == MemStatus::BadArgument);
  Rig d;
  CHECK(d.unit->stop() == MemStatus::NotReady);
  CHECK(d.unit->suspend() == MemStatus::NotReady);
  CHECK(d.unit->resume() == MemStatus::NotReady);
  ResetReport report;
  CHECK(d.unit->recover(&report) == MemStatus::NotReady);
  uint64_t at = 1;
  CHECK(d.unit->bind_contiguous(0x100000, 4096, CacheLevel::Cached, GgttPlacement{}, &at) == MemStatus::NotReady);
  CHECK(at == 0);
}

void test_engine_fails() {
  Rig r;
  r.engines.with(1, [](FakeIntelGen6Engines::Engine& e) { e.never_valid = true; });
  CHECK(r.unit->initialize() != MemStatus::Ok);
  CHECK(r.unit->failed_step() == GtStep::Engines);
  CHECK(!r.unit->running());
  CHECK(!r.valid(0) && !r.valid(1) && !r.valid(2));   // RCS, started first, was stopped again
  CHECK(r.peek(kGtier) == 0);
  CHECK(r.first(kSwReq) == -1 && r.first(kRcControl) == -1);
  CHECK(r.unit->uncore().forcewake().users(Domain::Render) == 0);
  // A second attempt with a working engine succeeds.
  r.engines.with(1, [](FakeIntelGen6Engines::Engine& e) { e.never_valid = false; });
  CHECK(r.unit->initialize() == MemStatus::Ok);
  CHECK(r.valid(0) && r.valid(1) && r.valid(2));
}

void test_reset_wedged_at_start() {
  Rig r;
  r.gt.regs.define(kGdrst).on_read([](uint64_t) -> uint64_t { return 1; });
  CHECK(r.unit->initialize() == MemStatus::Timeout);
  CHECK(r.unit->failed_step() == GtStep::Engines);
  CHECK(r.first(kCtl[0]) == -1 || !r.valid(0));
}

void test_bind() {
  Rig r;
  IntelGen6Gt& g = *r.unit;
  CHECK(g.initialize() == MemStatus::Ok);
  for (uint32_t i = 0; i < 3; ++i) (void)g.consume_directory_reload(static_cast<Engine>(i));
  hardware::driver::DmaBuffer object;
  CHECK(object.allocate(r.arena, 3 * 4096, 4096, hardware::driver::DmaZone::Below4G));
  const uint64_t bus = object.bus();
  const uint64_t pages[3] = {bus, bus + 4096, bus + 8192};
  uint64_t at = 0;
  CHECK(g.bind(ArrayView<const uint64_t>(pages, 3), CacheLevel::Cached, GgttPlacement{}, &at) == MemStatus::Ok);
  CHECK(at != 0 && at % 4096 == 0);
  for (uint32_t i = 0; i < 3; ++i) CHECK((r.gtt.entry(at + i * 4096) & 0xFFFFF000u) == static_cast<uint32_t>(pages[i]));
  // The PPGTT changed: every engine reloads the directory before its next request.
  CHECK(g.consume_directory_reload(Engine::Render));
  CHECK(g.consume_directory_reload(Engine::Video));
  CHECK(!g.consume_directory_reload(Engine::Video));
  uint64_t at2 = 0;
  GgttPlacement mappable;
  mappable.mappable = true;
  CHECK(g.bind_contiguous(bus, 5000, CacheLevel::Uncached, mappable, &at2) == MemStatus::Ok);
  CHECK(at2 < 256 * MiB);
  CHECK((r.gtt.entry(at2 + 4096) & 0xFFFFF000u) == static_cast<uint32_t>(bus + 4096));
  const uint32_t scratch = r.gtt.entry(0x7FFFF000ull);   // the last page: never used (the scratch entry)
  CHECK(g.unbind(at, 3 * 4096) == MemStatus::Ok);
  CHECK(r.gtt.entry(at) == scratch);
  CHECK(g.unbind(at2, 5000) == MemStatus::Ok);
  // Bad arguments.
  uint64_t bad = 7;
  CHECK(g.bind(ArrayView<const uint64_t>(), CacheLevel::Cached, GgttPlacement{}, &bad) == MemStatus::BadArgument);
  CHECK(g.bind_contiguous(bus + 1, 4096, CacheLevel::Cached, GgttPlacement{}, &bad) == MemStatus::BadArgument && bad == 0);
  CHECK(g.bind_contiguous(bus, 0, CacheLevel::Cached, GgttPlacement{}, &bad) == MemStatus::BadArgument);
  CHECK(g.unbind(123, 4096) == MemStatus::BadArgument);
  CHECK(g.unbind(at, 0) == MemStatus::BadArgument);
  // Too large for the GGTT.
  CHECK(g.bind_contiguous(0x1000000, 3ull << 30, CacheLevel::Cached, GgttPlacement{}, &bad) != MemStatus::Ok);
}

void test_recover() {
  Rig r;
  IntelGen6Gt& g = *r.unit;
  CHECK(g.initialize() == MemStatus::Ok);
  (void)g.consume_context_lost();
  for (uint32_t i = 0; i < 3; ++i) (void)g.consume_directory_reload(static_cast<Engine>(i));
  r.gt.regs.clear_log();
  r.gt.regs.poke(kPgtblEr, 0x10);
  ResetReport report;
  CHECK(g.recover(&report) == MemStatus::Ok);
  CHECK(!report.wedged);
  // Step 1 before the reset: interrupts off (GTIER 0) and RC6 off; then the reset; then 7.3 and the engines; RC6 last again.
  const long gtier_off = r.first(kGtier), rc6_off = r.first(kRcControl), reset = r.first(kGdrst);
  CHECK(gtier_off >= 0 && rc6_off >= 0 && reset > gtier_off && reset > rc6_off);
  CHECK(r.first(kPgtblEr) > reset);   // step 7
  CHECK(r.last(kGfxMode) > reset && r.last(kCtl[0]) > r.last(kGfxMode));
  CHECK(r.last(kRcControl) > r.last(kSwReq) && r.last(kSwReq) > r.last(kCtl[2]));
  CHECK(r.valid(0) && r.valid(1) && r.valid(2));
  CHECK(r.peek(kGtier) == (gt_irq::kRenderUser | gt_irq::kVideoUser | gt_irq::kBlitterUser));
  CHECK(r.peek(kRcControl) != 0);
  CHECK(g.consume_context_lost());
  CHECK(g.consume_directory_reload(Engine::Blitter));
  CHECK(g.running());
  // A reset that never completes: the GPU is wedged and nothing is enabled again.
  r.gt.regs.define(kGdrst).on_read([](uint64_t) -> uint64_t { return 1; });
  r.gt.regs.clear_log();
  CHECK(g.recover(&report) == MemStatus::Timeout);
  CHECK(report.wedged);
  CHECK(r.peek(kGtier) == 0);
  CHECK(r.first(kSwReq) == -1);
  CHECK(!r.valid(0) && !r.valid(1) && !r.valid(2));
}

void test_stop_suspend_resume() {
  Rig r;
  IntelGen6Gt& g = *r.unit;
  CHECK(g.initialize() == MemStatus::Ok);
  const uint64_t ring = g.engine_memory(Engine::Render).ring_ggtt;
  const uint32_t ring_entry = r.gtt.entry(ring);
  CHECK(g.suspend() == MemStatus::Ok);
  CHECK(!g.running());
  CHECK(!r.valid(0) && !r.valid(1) && !r.valid(2));
  CHECK(r.peek(kGtier) == 0 && r.peek(kRcControl) == 0);
  CHECK(g.uncore().forcewake().users(Domain::Render) == 0);
  // S3 loses the GGTT and the registers.
  r.gtt.wipe();
  r.gt.regs.poke(kCtl[0], 0);
  (void)g.consume_context_lost();
  CHECK(g.resume() == MemStatus::Ok);
  CHECK(g.running());
  CHECK(r.gtt.entry(ring) == ring_entry);   // rewritten from the shadow
  CHECK(r.valid(0) && r.valid(1) && r.valid(2));
  CHECK(r.peek(kStart[0]) == static_cast<uint32_t>(ring));
  CHECK(r.peek(kGtier) != 0 && r.peek(kRcControl) != 0);
  CHECK(g.consume_context_lost());
  CHECK(g.resume() == MemStatus::NotReady);
  CHECK(g.stop() == MemStatus::Ok);
  CHECK(!g.running());
  CHECK(!r.valid(0) && !r.valid(1) && !r.valid(2));
  CHECK(r.peek(kGtier) == 0);
  CHECK(r.irq.ier(FakeIntelGen6Irq::kPm) == 0);
  CHECK(g.stop() == MemStatus::NotReady);
  // Initialized again after a stop.
  CHECK(g.initialize() == MemStatus::Ok);
  CHECK(r.valid(0) && r.valid(1) && r.valid(2));
}

void test_dead() {
  Rig r;
  r.gt.regs.set_dead(true);
  CHECK(r.unit->initialize() != MemStatus::Ok);
  CHECK(!r.unit->running());
}

void test_threads() {
  Rig r;
  IntelGen6Gt& g = *r.unit;
  CHECK(g.initialize() == MemStatus::Ok);
  hardware::driver::DmaBuffer pool;
  CHECK(pool.allocate(r.arena, 64 * 4096, 4096, hardware::driver::DmaZone::Below4G));
  std::atomic<int> failures{0};
  std::atomic<int> reloads{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (int n = 0; n < 50; ++n) {
        const uint64_t page = pool.bus() + static_cast<uint64_t>((t * 16 + n % 16)) * 4096;
        uint64_t at = 0;
        if (g.bind_contiguous(page, 4096, CacheLevel::Cached, GgttPlacement{}, &at) != MemStatus::Ok) {
          ++failures;
          continue;
        }
        if ((r.gtt.entry(at) & 0xFFFFF000u) != static_cast<uint32_t>(page)) ++failures;
        if (g.unbind(at, 4096) != MemStatus::Ok) ++failures;
      }
    });
  }
  threads.emplace_back([&] {
    for (int n = 0; n < 200; ++n) reloads += g.consume_directory_reload(static_cast<Engine>(n % 3)) ? 1 : 0;
  });
  for (auto& th : threads) th.join();
  CHECK(failures.load() == 0);
  CHECK(reloads.load() > 0);
}

}  // namespace

int main() {
  test_context_image_bytes();
  test_create();
  test_bring_up();
  test_no_reset_option();
  test_old_blitter();
  test_bad_options();
  test_engine_fails();
  test_reset_wedged_at_start();
  test_bind();
  test_recover();
  test_stop_suspend_resume();
  test_dead();
  test_threads();
  if (g_failed) {
    printf("IntelGen6GtTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen6GtTest: all passed\n");
  return 0;
}
