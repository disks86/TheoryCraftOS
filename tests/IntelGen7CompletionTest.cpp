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

// Per-engine completion (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md sections 10 and 14): the widening of the 32-bit status-page
// sequence number across a wrap and against stale values, waits by polling and through the user interrupt (with the interrupt tree
// of the unit over a register model: the user bit is unmasked only for the time of the wait), a breadcrumb that landed before the
// unmask, a lost interrupt found by the next slice, failures, time-outs, engines the chip lacks, the status page read from memory,
// and many waiters with a producer at once.
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Completion.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_gen7;
using drivertest::RegisterModel;
using hardware::driver::FenceStatus;
using hardware::intel_mem::MemStatus;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); g_failed.fetch_add(1); } } while (0)

namespace {

constexpr uint32_t kGtimr = 0x44014;

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

class FakePages final : public IIntelGen7StatusPages {
 public:
  uint32_t read_seqno(Engine engine) override {
    reads.fetch_add(1);
    return value[static_cast<uint32_t>(engine)].load();
  }
  std::atomic<uint32_t> value[kEngineCount] = {};
  std::atomic<uint32_t> reads{0};
};

class Bar final : public IIntelGen7IrqBar {
 public:
  explicit Bar(RegisterModel& m) : m_(m) {}
  bool try_read32(uint32_t o, uint32_t* v) override {
    *v = m_.read32(o);
    return true;
  }
  bool try_write32(uint32_t o, uint32_t v) override {
    m_.write32(o, v);
    return true;
  }
  uint32_t read32(uint32_t o) override { return m_.read32(o); }
  void write32(uint32_t o, uint32_t v) override { m_.write32(o, v); }

 private:
  RegisterModel& m_;
};

void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

void test_widen() {
  CHECK(IntelGen7Completion::widen(5, 3, 10) == 5);
  CHECK(IntelGen7Completion::widen(3, 3, 10) == 3);     // nothing new
  CHECK(IntelGen7Completion::widen(2, 3, 10) == 3);     // stale
  CHECK(IntelGen7Completion::widen(9, 3, 5) == 3);      // beyond the last created: garbage
  CHECK(IntelGen7Completion::widen(0, 0, 0) == 0);      // a fresh page
  CHECK(IntelGen7Completion::widen(1, 0xfffffffeull, 0x100000002ull) == 0x100000001ull);   // across the wrap
  CHECK(IntelGen7Completion::widen(0, 0xffffffffull, 0x100000000ull) == 0x100000000ull);
  CHECK(IntelGen7Completion::widen(0xffffffffu, 0x100000001ull, 0x100000005ull) == 0x100000001ull);   // stale across the wrap
  CHECK(IntelGen7Completion::seqno(0x100000007ull) == 7);
}

void test_polling() {
  FakePages pages;
  IntelGen7Completion c(pages, nullptr, variant(0x0162));
  const uint64_t a = c.next(Engine::Render), b = c.next(Engine::Render), d = c.next(Engine::Render);
  CHECK(a == 1 && b == 2 && d == 3 && c.last_created(Engine::Render) == 3);
  CHECK(c.next(Engine::VideoEnhance) == 0 && c.wait(Engine::VideoEnhance, 1, 1000) == FenceStatus::TimedOut);
  CHECK(c.wait(Engine::Render, 4, 1000) == FenceStatus::TimedOut);   // not created yet
  pages.value[0] = 2;
  CHECK(c.update(Engine::Render) == 2 && c.finished(Engine::Render, 2) && !c.finished(Engine::Render, 3));
  CHECK(c.wait(Engine::Render, 1, 0) == FenceStatus::Done && c.wait(Engine::Render, 3, 0) == FenceStatus::TimedOut);
  // Engines are independent.
  CHECK(c.next(Engine::Blitter) == 1 && c.last_signalled(Engine::Blitter) == 0);
  // A wait that polls: the page changes during the wait.
  std::thread later([&] {
    sleep_ms(5);
    pages.value[0] = 3;
  });
  CHECK(c.wait(Engine::Render, 3, 2'000'000) == FenceStatus::Done);
  later.join();
  // Time-out.
  const uint64_t e = c.next(Engine::Render);
  const auto start = std::chrono::steady_clock::now();
  CHECK(c.wait(Engine::Render, e, 3'000) == FenceStatus::TimedOut);
  CHECK(std::chrono::steady_clock::now() - start >= std::chrono::microseconds(3'000));
  // Failure.
  c.fail_through(Engine::Render, e);
  CHECK(c.wait(Engine::Render, e, 0) == FenceStatus::Failed && c.wait(Engine::Render, 3, 0) == FenceStatus::Done);
  c.fail_through(Engine::Render, 100);   // clamped to the last created
  CHECK(c.last_signalled(Engine::Render) == e);
}

struct IrqRig {
  explicit IrqRig(uint16_t device) : v(variant(device)), m("bar0", 0x200000), bar(m), mmio(m), irq(bar, mmio, v, {}), c(pages, &irq, v) {
    m.define(0x44018).write_one_to_clear();
    if (irq.enable() != MemStatus::Ok) printf("enable failed\n");
  }
  Gen7Variant v;
  RegisterModel m;
  Bar bar;
  IntelGen7RawMmio mmio;
  IntelGen7Interrupts irq;
  FakePages pages;
  IntelGen7Completion c;
};

// The breadcrumb lands, the GT raises the user interrupt, the routine and the thread half run.
void breadcrumb(IrqRig& r, Engine engine, uint32_t seqno) {
  r.pages.value[static_cast<uint32_t>(engine)] = seqno;
  r.m.poke_bits(0x44018, IntelGen7Interrupts::user_bit(engine));
  (void)r.irq.gt_interrupt(0);
  r.c.on_events(r.irq.take_events());
}

void test_interrupts() {
  {
    IrqRig r(0x0412);
    const uint32_t masked = r.irq.gtimr();
    const uint64_t f = r.c.next(Engine::Video);
    std::atomic<bool> seen_unmasked{false};
    std::thread producer([&] {
      for (int i = 0; i < 200 && r.irq.waiters(Engine::Video) == 0; ++i) sleep_ms(1);
      seen_unmasked = (r.irq.gtimr() & (1u << 12)) == 0 && r.m.peek(0x120a8) == ~(1u << 12);
      breadcrumb(r, Engine::Video, static_cast<uint32_t>(f));
    });
    CHECK(r.c.wait(Engine::Video, f, 5'000'000) == FenceStatus::Done);
    producer.join();
    CHECK(seen_unmasked.load());
    CHECK(r.irq.waiters(Engine::Video) == 0 && r.irq.gtimr() == masked && r.m.peek(0x120a8) == 0xffffffffu);
  }
  // Already complete before the wait: no waiter at all.
  {
    IrqRig r(0x0162);
    const uint64_t f = r.c.next(Engine::Render);
    r.pages.value[0] = static_cast<uint32_t>(f);
    r.m.clear_log();
    CHECK(r.c.wait(Engine::Render, f, 1000) == FenceStatus::Done && r.m.writes_to(kGtimr).empty());
  }
  // Completed between the first look and the unmask: found by the read after the unmask.
  {
    IrqRig r(0x0162);
    const uint64_t f = r.c.next(Engine::Blitter);
    r.m.define(0x220a8).on_write([&](uint64_t) { r.pages.value[2] = static_cast<uint32_t>(f); });
    r.m.clear_log();
    CHECK(r.c.wait(Engine::Blitter, f, 5'000'000) == FenceStatus::Done);
    CHECK(r.m.writes_to(kGtimr).size() == 2 && r.irq.waiters(Engine::Blitter) == 0 && r.c.late_completions() == 0);
  }
  // A lost interrupt: the next slice's read finds it.
  {
    IrqRig r(0x0422);
    const uint64_t f = r.c.next(Engine::VideoEnhance);
    std::thread producer([&] {
      for (int i = 0; i < 200 && r.irq.waiters(Engine::VideoEnhance) == 0; ++i) sleep_ms(1);
      r.pages.value[3] = static_cast<uint32_t>(f);   // (no interrupt)
    });
    const auto start = std::chrono::steady_clock::now();
    CHECK(r.c.wait(Engine::VideoEnhance, f, 5'000'000) == FenceStatus::Done);
    producer.join();
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));
    CHECK(r.c.late_completions() == 1 && r.irq.waiters(Engine::VideoEnhance) == 0 && r.irq.pmimr() == 0xffffffffu);
  }
  // Failed while waiting (hang recovery).
  {
    IrqRig r(0x0162);
    const uint64_t f = r.c.next(Engine::Render);
    std::thread recovery([&] {
      for (int i = 0; i < 200 && r.irq.waiters(Engine::Render) == 0; ++i) sleep_ms(1);
      r.c.fail_through(Engine::Render, f);
    });
    CHECK(r.c.wait(Engine::Render, f, 5'000'000) == FenceStatus::Failed);
    recovery.join();
    CHECK(r.irq.waiters(Engine::Render) == 0);
  }
  // The waiter cannot be added (RING_IMR unreachable): the wait polls.
  {
    FakePages pages;
    RegisterModel m("bar0", 0x200000);
    Bar bar(m);
    class Failing final : public IIntelGen7Mmio {
     public:
      bool read32(uint32_t, uint32_t*) override { return false; }
      bool write32(uint32_t, uint32_t) override { return false; }
    } failing;
    IntelGen7Interrupts irq(bar, failing, variant(0x0162), {});
    IntelGen7Completion c(pages, &irq, variant(0x0162));
    const uint64_t f = c.next(Engine::Render);
    std::thread later([&] {
      sleep_ms(3);
      pages.value[0] = 1;
    });
    CHECK(c.wait(Engine::Render, f, 2'000'000) == FenceStatus::Done);
    later.join();
    CHECK(irq.waiters(Engine::Render) == 0);
  }
}

void test_memory_pages() {
  static uint32_t page0[1024] = {}, page2[1024] = {};
  const uint32_t* const pages[kEngineCount] = {page0, nullptr, page2, nullptr};
  IntelGen7StatusPageMemory mem(pages);
  page0[0x40] = 17;
  page2[0x40] = 5;
  page0[0x41] = 99;
  CHECK(mem.read_seqno(Engine::Render) == 17 && mem.read_seqno(Engine::Blitter) == 5 && mem.read_seqno(Engine::Video) == 0);
  CHECK(mem.read_seqno(static_cast<Engine>(7)) == 0);
}

// Many waiters on one engine and a producer completing the requests in order through interrupts.
void test_threads() {
  IrqRig r(0x0412);
  constexpr int kRequests = 64;
  std::vector<uint64_t> fences;
  for (int i = 0; i < kRequests; ++i) fences.push_back(r.c.next(Engine::Render));
  std::atomic<int> done{0};
  std::vector<std::thread> waiters;
  for (int t = 0; t < 6; ++t) {
    waiters.emplace_back([&, t] {
      for (int i = t; i < kRequests; i += 6) {
        if (r.c.wait(Engine::Render, fences[i], 10'000'000) == FenceStatus::Done) done.fetch_add(1);
      }
    });
  }
  std::thread producer([&] {
    for (int i = 0; i < kRequests; ++i) {
      std::this_thread::sleep_for(std::chrono::microseconds(200));
      breadcrumb(r, Engine::Render, static_cast<uint32_t>(fences[i]));
    }
  });
  for (auto& w : waiters) w.join();
  producer.join();
  CHECK(done.load() == kRequests && r.irq.waiters(Engine::Render) == 0 && r.irq.gtimr() == 0xffffffdfu);
}

}  // namespace

int main() {
  test_widen();
  test_polling();
  test_interrupts();
  test_memory_pages();
  test_threads();
  if (g_failed.load() != 0) {
    printf("IntelGen7CompletionTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("IntelGen7CompletionTest: all passed\n");
  return 0;
}
