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

// Memory-based interrupt pages (Xe2Xe3.md 14.6) over GuCHuC's page owner and its host-memory GGTT: the source of every engine with and
// without MSI-X, the page counts, the enable mask, the GuC slots, the context-image pointers written through IntelXe2Context, the
// handler (engines by source byte only, GuCs with software interrupt 0 cleared after the report, unexpected bytes, no media GT), every
// allocation failure, and several cores handling while a "device" thread raises sources (each report seen exactly once).
#include <stdio.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "FakeIntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Memirq.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Registers.hpp"

using namespace hardware::intel_xe2;
using drivertest::FakeIntelUcGgtt;
using drivertest::FakeIntelXe2Device;
using hardware::intel_uc::UcMemirqStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kFloor = 0x00200000, kTop = 0xFEE00000;

struct Sink final : IXe2InterruptSink {
  std::mutex mutex;
  std::vector<std::pair<EngineId, uint16_t>> engines;
  std::vector<std::pair<Gt, uint16_t>> gucs;
  std::atomic<uint32_t> engine_count{0};
  void engine_interrupt(EngineId engine, uint16_t bits) override {
    std::lock_guard<std::mutex> guard(mutex);
    engines.push_back({engine, bits});
    ++engine_count;
  }
  void guc_interrupt(Gt gt, uint16_t bits) override {
    std::lock_guard<std::mutex> guard(mutex);
    gucs.push_back({gt, bits});
  }
  void other_interrupt(Xe2IrqOther, uint16_t) override {}
  void hardware_error(uint32_t) override {}
  void tile0_interrupt(Xe2Tile0Source) override {}
  void gunit_misc_interrupt(uint32_t) override {}
  void unknown_identity(uint32_t, uint32_t) override {}
};

uint8_t* byte_at(FakeIntelUcGgtt& ggtt, uint64_t address) { return ggtt.at(address, 1); }
void raise(FakeIntelUcGgtt& ggtt, uint64_t address, uint8_t value = 0xFF) { __atomic_store_n(byte_at(ggtt, address), value, __ATOMIC_RELEASE); }
uint8_t peek(FakeIntelUcGgtt& ggtt, uint64_t address) { return __atomic_load_n(byte_at(ggtt, address), __ATOMIC_ACQUIRE); }

Xe2Identity identity_of(uint16_t device, uint32_t graphics, uint32_t media) {
  Xe2PciId pci{};
  (void)match_pci(kIntelVendor, device, 3, 0, true, &pci);
  Xe2Identity id;
  CHECK(identify(pci, 0, FakeIntelXe2Device::gmd(graphics / 100, graphics % 100, 0), FakeIntelXe2Device::gmd(media / 100, media % 100, 0),
                 &id) == IdentifyStatus::Ok);
  return id;
}

constexpr EngineMask kEngines = engine_bit(EngineId::Rcs0) | engine_bit(EngineId::Bcs0) | engine_bit(EngineId::Bcs8) |
                                engine_bit(EngineId::Ccs0) | engine_bit(EngineId::Ccs1) | engine_bit(EngineId::Vcs0) |
                                engine_bit(EngineId::Vcs2) | engine_bit(EngineId::Vecs0) | engine_bit(EngineId::Vecs1) |
                                engine_bit(EngineId::Gsccs0);

void test_sources() {
  struct Row {
    EngineId id;
    uint8_t plain, msix;
    uint32_t page;
  };
  const Row rows[] = {
      {EngineId::Rcs0, 0, 0, 0},    {EngineId::Ccs0, 4, 4, 0},    {EngineId::Ccs3, 7, 4, 3},     {EngineId::Bcs0, 15, 15, 0},
      {EngineId::Bcs1, 14, 15, 1},  {EngineId::Bcs7, 8, 15, 7},   {EngineId::Bcs8, 23, 15, 8},   {EngineId::Vcs0, 32, 32, 0},
      {EngineId::Vcs7, 39, 32, 7},  {EngineId::Vecs0, 63, 63, 0}, {EngineId::Vecs3, 60, 63, 3},  {EngineId::Gsccs0, 31, 31, 6},
  };
  for (const Row& r : rows) {
    CHECK(memirq_source(r.id, false) == r.plain);
    CHECK(memirq_source(r.id, true) == r.msix);
    CHECK(memirq_page(r.id, false) == 0 && memirq_page(r.id, true) == r.page);
  }
  // Every engine: a source below 64 that is not a GuC's, and distinct sources without MSI-X.
  uint64_t seen = 0;
  for (const Xe2Engine& e : engines()) {
    const uint8_t s = memirq_source(e.id, false);
    CHECK(s < 64 && s != kMemirqUnitGuc && s != kMemirqUnitMediaGuc && (seen & (uint64_t{1} << s)) == 0);
    seen |= uint64_t{1} << s;
  }
  CHECK(memirq_pages(kEngines, false) == 1);
  CHECK(memirq_pages(kEngines, true) == 9);
  CHECK(memirq_pages(kEngines & ~engine_bit(EngineId::Bcs8), true) == 7);   // gsccs0 is instance 6
  CHECK(memirq_pages(engine_bit(EngineId::Rcs0), true) == 1);
  CHECK(memirq_pages(0, true) == 0 && memirq_pages(0, false) == 1);
}

void test_pages() {
  FakeIntelUcGgtt ggtt;
  {
    IntelXe2Memirq m(ggtt, kEngines, true, true);
    CHECK(m.pages() == 9 && !m.valid());
    Xe2ContextSetup s;
    CHECK(!m.context_setup(EngineId::Rcs0, 1, &s) && !s.memory_interrupts);   // not allocated yet
    Sink sink;
    CHECK(m.handle(sink) == 0);
    CHECK(m.init(kFloor, kTop) == UcMemirqStatus::Ok && m.valid());
    const auto blocks = ggtt.blocks();
    CHECK(blocks.size() == 1 && blocks[0].bytes == 9 * 4096 && blocks[0].place == hardware::intel_uc::UcMemoryPlace::System);
    const uint64_t base = blocks[0].ggtt;
    bool zero = true;
    for (uint64_t i = 0; i < blocks[0].bytes; ++i) zero &= blocks[0].memory[i] == 0;
    CHECK(zero && !m.enabled());
    m.set_enabled(true);
    uint32_t mask = 0;
    for (uint32_t b = 0; b < 4; ++b) mask |= uint32_t{peek(ggtt, base + 0x440 + b)} << (8 * b);
    CHECK(mask == 1 && m.enabled());
    m.set_enabled(false);
    CHECK(peek(ggtt, base + 0x440) == 0 && !m.enabled());
    // The GuC slots (keys 0x0901 and 0x0900).
    CHECK(m.guc_source_ggtt(Gt::Primary) == base + 0x400 + 25 && m.guc_status_ggtt(Gt::Primary) == base + 16 * 25);
    CHECK(m.guc_source_ggtt(Gt::Media) == base + 0x400 + 24 && m.guc_status_ggtt(Gt::Media) == base + 16 * 24);
    m.release();
    CHECK(!m.valid() && ggtt.live() == 0);
  }
  // Allocation failures and the empty MSI-X case.
  ggtt.fail_after(0);
  IntelXe2Memirq failing(ggtt, kEngines, false, true);
  CHECK(failing.init(kFloor, kTop) == UcMemirqStatus::OutOfMemory && !failing.valid());
  ggtt.fail_after(-1);
  IntelXe2Memirq empty(ggtt, 0, true, false);
  CHECK(empty.init(kFloor, kTop) == UcMemirqStatus::BadArgument);
  IntelXe2Memirq plain(ggtt, kEngines, false, true);
  CHECK(plain.init(kFloor, kTop) == UcMemirqStatus::Ok && plain.pages() == 1);
  CHECK(ggtt.violations().empty());
}

void test_context_setup() {
  FakeIntelUcGgtt ggtt;
  IntelXe2Memirq m(ggtt, kEngines, true, true);
  CHECK(m.init(kFloor, kTop) == UcMemirqStatus::Ok);
  const uint64_t base = ggtt.blocks()[0].ggtt;
  Xe2ContextSetup s;
  CHECK(m.context_setup(EngineId::Vcs2, 1, &s));
  CHECK(s.memory_interrupts && s.msix && s.msix_vector == 1);
  CHECK(s.interrupt_enable_ggtt == base + 0x440 && s.interrupt_status_ggtt == base + 2 * 4096 && s.interrupt_source_ggtt == base + 2 * 4096 + 0x400);
  Xe2ContextSetup untouched;
  CHECK(!m.context_setup(EngineId::Vcs1, 1, &untouched) && !untouched.memory_interrupts);   // not fused in

  // Written into a video context image by IntelXe2Context (10.3 dwords 0x50 to 0x5B).
  const Xe2Identity lnl = identity_of(0x64A0, 2004, 2000);
  CHECK(context_layout(EngineClass::Video, 2004, kRingDefaultBytes, false, false, &s.layout));
  std::vector<uint32_t> image(context_image_pages(EngineClass::Video, 2004) * 1024u, 0);
  const ArrayView<uint32_t> view(image.data(), image.size());
  CHECK(write_image_skeleton(view, EngineId::Vcs2, 2004, true, true));
  CHECK(write_context_values(view, ArrayView<uint32_t>(), EngineId::Vcs2, 2004, lnl, s, false));
  CHECK(image[reg::kCtxIntMaskEnablePtr] == base + 0x440);
  CHECK(image[reg::kCtxIntStatusReportPtr] == base + 2 * 4096 && image[reg::kCtxIntSrcReportPtr] == base + 2 * 4096 + 0x400);
  CHECK(image[reg::kCtxCsIntVecData] == 0x00010001);

  // Without MSI-X: page 0, no vector.
  IntelXe2Memirq p(ggtt, kEngines, false, true);
  CHECK(p.init(kFloor, kTop) == UcMemirqStatus::Ok);
  const uint64_t pbase = ggtt.blocks().back().ggtt;
  Xe2ContextSetup q;
  CHECK(p.context_setup(EngineId::Vcs2, 5, &q) && !q.msix && q.msix_vector == 0);
  CHECK(q.interrupt_status_ggtt == pbase && q.interrupt_source_ggtt == pbase + 0x400 && q.interrupt_enable_ggtt == pbase + 0x440);
}

void test_handle() {
  FakeIntelUcGgtt ggtt;
  IntelXe2Memirq m(ggtt, kEngines, true, true);
  CHECK(m.init(kFloor, kTop) == UcMemirqStatus::Ok);
  const uint64_t base = ggtt.blocks()[0].ggtt;
  auto source = [&](uint32_t page, uint32_t unit) { return base + page * 4096 + 0x400 + unit; };
  auto status = [&](uint32_t page, uint32_t unit, uint32_t bit) { return base + page * 4096 + 16 * unit + bit; };
  Sink sink;
  CHECK(m.handle(sink) == 0 && sink.engines.empty() && sink.gucs.empty());

  // rcs0 (page 0, unit 0), vcs2 (page 2, unit 32), bcs8 (page 8, unit 15), the primary GuC with GuC-to-host and software interrupt 0.
  raise(ggtt, source(0, 0));
  raise(ggtt, status(0, 0, 0));   // the engine's status byte is not read and stays as it is
  raise(ggtt, source(2, 32));
  raise(ggtt, source(8, 15));
  raise(ggtt, source(0, 25));
  raise(ggtt, status(0, 25, 15));
  raise(ggtt, status(0, 25, 0));
  CHECK(m.handle(sink) == 4);
  CHECK(sink.engines.size() == 3);
  CHECK(sink.engines[0].first == EngineId::Rcs0 && sink.engines[1].first == EngineId::Bcs8 && sink.engines[2].first == EngineId::Vcs2);
  for (const auto& e : sink.engines) CHECK(e.second == kIrqUser);
  CHECK(sink.gucs.size() == 1 && sink.gucs[0].first == Gt::Primary && sink.gucs[0].second == ((1u << 15) | 1u));
  CHECK(peek(ggtt, source(0, 0)) == 0 && peek(ggtt, source(2, 32)) == 0 && peek(ggtt, source(8, 15)) == 0 && peek(ggtt, source(0, 25)) == 0);
  CHECK(peek(ggtt, status(0, 0, 0)) == 0xFF);
  CHECK(peek(ggtt, status(0, 25, 0)) == 0 && peek(ggtt, status(0, 25, 15)) == 0);   // software interrupt 0 cleared after the report
  CHECK(m.handle(sink) == 0);

  // A source of an engine that is not fused in, and a source on the wrong page: nothing.
  raise(ggtt, source(1, 32));   // vcs1 is not present
  raise(ggtt, source(0, 1));
  CHECK(m.handle(sink) == 0 && sink.engines.size() == 3);
  // The media GuC, with an unexpected byte value (still treated as set, and counted).
  raise(ggtt, source(0, 24), 0x7F);
  raise(ggtt, status(0, 24, 15));
  CHECK(m.handle(sink) == 1 && sink.gucs.size() == 2 && sink.gucs[1].first == Gt::Media && (sink.gucs[1].second & (1u << 15)));
  CHECK(m.unexpected() >= 1);

  // A tile without a media GT ignores unit 24.
  IntelXe2Memirq solo(ggtt, engine_bit(EngineId::Rcs0), false, false);
  CHECK(solo.init(kFloor, kTop) == UcMemirqStatus::Ok);
  const uint64_t sbase = ggtt.blocks().back().ggtt;
  raise(ggtt, sbase + 0x400 + 24);
  Sink s2;
  CHECK(solo.handle(s2) == 0 && s2.gucs.empty() && peek(ggtt, sbase + 0x400 + 24) == 0xFF);
  FakeIntelXe2Device dev;
  drivertest::FakeDriverTime time;
  hardware::intel_uc::UcPlatform platform;
  platform.graphics_ip = 2004;
  hardware::intel_uc::UcMmioTransport transport(dev.regs, time, platform);
  hardware::intel_uc::UcMmioReply reply;
  CHECK(solo.register_guc(transport, Gt::Media, &reply) == UcMemirqStatus::BadArgument);
  IntelXe2Memirq unready(ggtt, kEngines, false, true);
  CHECK(unready.register_guc(transport, Gt::Primary, &reply) == UcMemirqStatus::NotReady);
  CHECK(dev.regs.accesses().empty());
}

// Four cores handle while a device thread raises every engine's source over and over: every raise is reported once.
void test_threads() {
  FakeIntelUcGgtt ggtt;
  IntelXe2Memirq m(ggtt, kEngines, true, true);
  CHECK(m.init(kFloor, kTop) == UcMemirqStatus::Ok);
  const uint64_t base = ggtt.blocks()[0].ggtt;
  Sink sink;
  std::atomic<bool> stop{false};
  std::vector<std::thread> handlers;
  for (uint32_t t = 0; t < 4; ++t) {
    handlers.emplace_back([&] {
      while (!stop.load()) (void)m.handle(sink);
    });
  }
  uint32_t raised = 0;
  for (uint32_t round = 0; round < 300; ++round) {
    for (const Xe2Engine& e : engines()) {
      if ((kEngines & engine_bit(e.id)) == 0) continue;
      const uint64_t at = base + memirq_page(e.id, true) * 4096 + 0x400 + memirq_source(e.id, true);
      while (peek(ggtt, at) != 0) std::this_thread::yield();   // the previous report taken
      raise(ggtt, at);
      ++raised;
    }
  }
  while (sink.engine_count.load() < raised) std::this_thread::yield();
  stop = true;
  for (auto& h : handlers) h.join();
  CHECK(sink.engine_count.load() == raised);
  CHECK(sink.gucs.empty());
}

}  // namespace

int main() {
  test_sources();
  test_pages();
  test_context_setup();
  test_handle();
  test_threads();
  if (g_failed) {
    printf("IntelXe2MemirqTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2MemirqTest: all passed\n");
  return 0;
}
