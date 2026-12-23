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

// Memory-based interrupts and the VF's post-migration recovery (GuCHuC/IntelUcMemirq, IntelUcVf; docs/Hardware/Intel/GuCHuC.SrIov.md 7
// and 9.2): the page layout and its addresses (one page, and MSI-X pages), the LRC dwords of 7.2 step 1 (typed from the document and the
// command companions), the GuC's self-config KLVs before the CT channel, the handling of 7.3 (source then status, GUC2HOST assumed, software
// interrupt 0 kept until handled, unexpected values, units outside the mask), four CPUs scanning one page while the hardware keeps
// reporting, and recover_migration(): markers, the range moving (pages, CT and slots follow), VF_MIGRATED rounds, the pre-1.27 flow, the
// media GT after the primary GT moved the tile's page, and every failure.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelUcCtGuc.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "FakeIntelUcGuc.hpp"
#include "FakeIntelUcSriov.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcMemirq.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcVf.hpp"

using namespace hardware::intel_uc;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Message = FakeIntelUcCtGuc::Message;
constexpr uint32_t kRelaySuccess = 0x70000000u;
constexpr uint64_t kStart = 0x10000000, kSize = 0x4000000;

UcPlatform platform(UcPlatformId id, uint16_t graphics, bool media_gt = false, bool vf = true) {
  UcPlatform p;
  p.platform = id;
  p.graphics_ip = graphics;
  p.media_ip = media_gt ? 1300 : graphics;
  p.media_gt = media_gt;
  p.virtual_function = vf;
  return p;
}
UcPlatform lnl(bool media = false) { return platform(UcPlatformId::LunarLake, 2004, media); }

// The hardware's side of the page: byte writes by GGTT address.
void hw_set(FakeIntelUcGgtt& ggtt, uint64_t address, uint8_t value) {
  uint8_t* p = ggtt.at(address, 1);
  CHECK(p != nullptr);
  if (p) __atomic_store_n(p, value, __ATOMIC_RELEASE);
}
uint8_t hw_get(FakeIntelUcGgtt& ggtt, uint64_t address) {
  uint8_t* p = ggtt.at(address, 1);
  return p ? __atomic_load_n(p, __ATOMIC_ACQUIRE) : 0xEE;
}
uint32_t hw_dword(FakeIntelUcGgtt& ggtt, uint64_t address) {
  uint8_t* p = ggtt.at(address, 4);
  return p ? uint32_t{p[0]} | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16 | uint32_t{p[3]} << 24 : 0xDEADBEEF;
}

struct Sink final : IUcMemirqEngines {
  std::atomic<uint32_t> calls{0};
  std::vector<std::pair<uint32_t, uint16_t>> seen;   // (unit, vector); single-threaded uses only
  std::atomic<uint64_t> per_unit[kMemirqUnits] = {};
  bool record = true;
  void on_engine_interrupt(uint32_t, uint8_t unit, uint16_t vector) override {
    ++calls;
    per_unit[unit].fetch_add(1);
    if (record) seen.push_back({unit, vector});
  }
};

void test_predicates_and_layout() {
  CHECK(!uc_has_memirq(platform(UcPlatformId::TigerLake, 1200)) && uc_has_memirq(platform(UcPlatformId::Dg2, 1255)));
  CHECK(uc_guc_uses_memirq(lnl()) && !uc_guc_uses_memirq(platform(UcPlatformId::LunarLake, 2004, false, false)));
  CHECK(!uc_guc_uses_memirq(platform(UcPlatformId::TigerLake, 1200)));
  CHECK(uc_engines_use_memirq(platform(UcPlatformId::LunarLake, 2004, false, false), true));
  CHECK(!uc_engines_use_memirq(platform(UcPlatformId::LunarLake, 2004, false, false), false));
  CHECK(uc_memirq_guc_unit(lnl()) == 25 && uc_memirq_guc_unit(lnl(true)) == 24);

  FakeIntelUcGgtt ggtt;
  ggtt.next_ggtt = kStart;
  UcMemirq m(ggtt);
  CHECK(!m.valid() && m.pages() == 0);
  CHECK(m.init(0, kStart, kStart + kSize) == UcMemirqStatus::BadArgument);
  CHECK(m.init(kMemirqMaxPages + 1, kStart, kStart + kSize) == UcMemirqStatus::BadArgument);
  CHECK(m.init(1, kStart, kStart + kSize) == UcMemirqStatus::Ok);
  const uint64_t base = m.status_ggtt(0);
  CHECK(base >= kStart && (base & 0xFFF) == 0 && ggtt.blocks().back().place == UcMemoryPlace::System);
  CHECK(m.source_ggtt(0) == base + 0x400 && m.enable_ggtt() == base + 0x440);
  CHECK(m.guc_status_ggtt(25) == base + 25 * 16 && m.guc_source_ggtt(25) == base + 0x400 + 25);
  CHECK(m.guc_status_ggtt(24) == base + 0x180 && m.guc_source_ggtt(24) == base + 0x418);
  for (uint32_t i = 0; i < 4096; i += 4) CHECK(hw_dword(ggtt, base + i) == 0);
  CHECK(!m.enabled());
  m.set_enabled(true);
  CHECK(m.enabled() && hw_dword(ggtt, base + 0x440) == 1);   // GT_MI_USER_INTERRUPT
  m.set_enabled(false);
  CHECK(hw_dword(ggtt, base + 0x440) == 0);
  // MSI-X: one page per engine instance, page n at base + n x 4 KiB, the enable mask in page 0 only.
  CHECK(m.init(4, kStart, kStart + kSize) == UcMemirqStatus::Ok);
  const uint64_t b4 = m.status_ggtt(0);
  CHECK(m.pages() == 4 && m.status_ggtt(3) == b4 + 3 * 4096 && m.source_ggtt(2) == b4 + 2 * 4096 + 0x400 && m.enable_ggtt() == b4 + 0x440);
  CHECK(ggtt.live() == 1);   // the first block was given back
  const UcMemirqLrc lrc = m.engine_lrc(2, true, 7);
  CHECK(lrc.status_ggtt == b4 + 8192 && lrc.source_ggtt == b4 + 8192 + 0x400 && lrc.enable_ggtt == b4 + 0x440 && lrc.msix && lrc.vector == 7);
  // Memory: none at all, and a block outside the range.
  ggtt.fail_after(0);
  CHECK(m.init(1, kStart, kStart + kSize) == UcMemirqStatus::OutOfMemory && !m.valid());
  ggtt.fail_after(-1);
  CHECK(m.init(1, kStart, ggtt.next_ggtt) == UcMemirqStatus::OutOfMemory && ggtt.live() == 0);
  CHECK(!m.take_source(0, 25));
  uint16_t v = 0;
  CHECK(!m.take_guc(lnl(), &v));
  CHECK(ggtt.violations().empty());
}

void test_lrc_dwords() {
  uint32_t regs[0x60];
  for (uint32_t& r : regs) r = 0xA5A5A5A5;
  UcMemirqLrc lrc;
  lrc.enable_ggtt = 0x10000440;
  lrc.status_ggtt = 0x10000000;
  lrc.source_ggtt = 0x10000400;
  CHECK(uc_memirq_program_lrc(ArrayView<uint32_t>(regs, 0x60), lrc));
  // MI_LOAD_REGISTER_MEM: opcode 41 in 28:23, length 2, GGTT (22), CS MMIO offset (19); RING_IMR 0xa8.
  CHECK(regs[0x50] == 0x14C80002 && regs[0x51] == 0xa8 && regs[0x52] == 0x10000440 && regs[0x53] == 0);
  // MI_LOAD_REGISTER_IMM of 2: opcode 34, length 3, CS MMIO offset (19), force posted (12).
  CHECK(regs[0x55] == 0x11081003 && regs[0x56] == 0xac && regs[0x57] == 0x10000000 && regs[0x58] == 0xa4 && regs[0x59] == 0x10000400);
  CHECK(regs[0x54] == 0xA5A5A5A5 && regs[0x5a] == 0xA5A5A5A5 && regs[0x4f] == 0xA5A5A5A5);   // nothing else touched
  // MSI-X: three registers, CS_INT_VEC (0x1b8) = vector << 16 | vector.
  lrc.msix = true;
  lrc.vector = 0x23;
  CHECK(uc_memirq_program_lrc(ArrayView<uint32_t>(regs, 0x60), lrc));
  CHECK(regs[0x55] == 0x11081005 && regs[0x5a] == 0x1b8 && regs[0x5b] == 0x00230023 && regs[0x5c] == 0xA5A5A5A5);
  // Too short (0x5a without MSI-X, 0x5c with), and pages above 4 GiB: nothing written.
  uint32_t small[0x5b];
  for (uint32_t& r : small) r = 0;
  CHECK(!uc_memirq_program_lrc(ArrayView<uint32_t>(small, 0x5b), lrc));
  CHECK(small[0x50] == 0);
  lrc.msix = false;
  CHECK(uc_memirq_program_lrc(ArrayView<uint32_t>(small, 0x5a), lrc));
  CHECK(!uc_memirq_program_lrc(ArrayView<uint32_t>(small, 0x59), lrc));
  lrc.status_ggtt = 0x100000000ull;
  for (uint32_t& r : small) r = 0;
  CHECK(!uc_memirq_program_lrc(ArrayView<uint32_t>(small, 0x5a), lrc) && small[0x50] == 0);
  CHECK(uc_mi_lri_header(1) == 0x11000001);
}

void test_handling() {
  FakeIntelUcGgtt ggtt;
  UcMemirq m(ggtt);
  CHECK(m.init(2, 0x200000, 0xFEE00000) == UcMemirqStatus::Ok);
  const uint64_t base = m.status_ggtt(0);
  Sink sink;
  // Engine unit 3 fired its user interrupt; unit 7 fired too but is not one of the units asked for.
  hw_set(ggtt, base + 3 * 16 + 0, 0xFF);
  hw_set(ggtt, base + 0x400 + 3, 0xFF);
  hw_set(ggtt, base + 7 * 16 + 2, 0xFF);
  hw_set(ggtt, base + 0x400 + 7, 0xFF);
  CHECK(m.handle_engines(0, (1ull << 3) | (1ull << 5), sink) == 1);
  CHECK(sink.seen.size() == 1 && sink.seen[0].first == 3 && sink.seen[0].second == 0x0001);
  CHECK(hw_get(ggtt, base + 0x400 + 3) == 0 && hw_get(ggtt, base + 3 * 16) == 0);
  CHECK(hw_get(ggtt, base + 0x400 + 7) == 0xFF && hw_get(ggtt, base + 7 * 16 + 2) == 0xFF);
  CHECK(m.handle_engines(0, 1ull << 7, sink) == 1 && sink.seen.back().second == 0x0004);
  CHECK(m.handle_engines(0, ~0ull, sink) == 0);   // nothing left
  // A value other than 0xFF is unexpected and still set; a source without status gives an empty vector.
  hw_set(ggtt, base + 9 * 16 + 15, 0x01);
  hw_set(ggtt, base + 9 * 16 + 4, 0xFF);
  hw_set(ggtt, base + 0x400 + 9, 0x80);
  CHECK(m.handle_engines(0, 1ull << 9, sink) == 1 && sink.seen.back().second == 0x8010);
  CHECK(m.unexpected() == 2);
  hw_set(ggtt, base + 0x400 + 63, 0xFF);
  CHECK(m.handle_engines(0, 1ull << 63, sink) == 1 && sink.seen.back().first == 63 && sink.seen.back().second == 0);
  // MSI-X page 1 is its own page.
  hw_set(ggtt, m.status_ggtt(1) + 2 * 16, 0xFF);
  hw_set(ggtt, m.source_ggtt(1) + 2, 0xFF);
  CHECK(m.handle_engines(0, 1ull << 2, sink) == 0 && m.handle_engines(1, 1ull << 2, sink) == 1);
  CHECK(m.handle_engines(2, ~0ull, sink) == 0 && !m.take_source(2, 0) && !m.take_source(0, 64) && !m.status_set(0, 0, 16));

  // The GuC: GUC2HOST is assumed whenever its unit fired; software interrupt 0 stays until handled.
  uint16_t v = 0;
  CHECK(!m.take_guc(lnl(), &v));
  hw_set(ggtt, m.guc_source_ggtt(25), 0xFF);
  CHECK(m.take_guc(lnl(), &v) && v == 0x8000);
  hw_set(ggtt, m.guc_status_ggtt(25) + 15, 0xFF);
  hw_set(ggtt, m.guc_status_ggtt(25) + 0, 0xFF);
  hw_set(ggtt, m.guc_status_ggtt(25) + 8, 0xFF);   // fatal error
  hw_set(ggtt, m.guc_source_ggtt(25), 0xFF);
  CHECK(m.take_guc(lnl(), &v) && v == 0x8101);
  CHECK(hw_get(ggtt, m.guc_status_ggtt(25) + 15) == 0 && hw_get(ggtt, m.guc_status_ggtt(25) + 8) == 0);
  CHECK(m.guc_migration_pending(lnl()) && hw_get(ggtt, m.guc_status_ggtt(25)) == 0xFF);
  CHECK(!m.guc_migration_pending(lnl(true)));
  m.guc_handled(lnl(), 0x8000);   // a vector without it leaves it
  CHECK(m.guc_migration_pending(lnl()));
  m.guc_handled(lnl(), v);
  CHECK(!m.guc_migration_pending(lnl()) && hw_get(ggtt, m.guc_status_ggtt(25)) == 0);
  // The media GuC's unit 24 is apart from the primary's.
  hw_set(ggtt, m.guc_source_ggtt(24), 0xFF);
  CHECK(!m.take_guc(lnl(), &v) && m.take_guc(lnl(true), &v) && v == 0x8000);
  CHECK(ggtt.violations().empty());
}

// Four CPUs scan one page while the hardware reports on 16 units: every report is taken exactly once.
void test_handling_threads() {
  FakeIntelUcGgtt ggtt;
  UcMemirq m(ggtt);
  CHECK(m.init(1, 0x200000, 0xFEE00000) == UcMemirqStatus::Ok);
  const uint64_t base = m.status_ggtt(0);
  Sink sink;
  sink.record = false;
  constexpr uint32_t kReports = 20000, kUnitsUsed = 16;
  std::atomic<bool> done{false};
  std::vector<std::thread> cpus;
  for (int t = 0; t < 4; ++t) {
    cpus.emplace_back([&] {
      while (!done.load()) (void)m.handle_engines(0, (1ull << kUnitsUsed) - 1, sink);
      (void)m.handle_engines(0, (1ull << kUnitsUsed) - 1, sink);
    });
  }
  for (uint32_t i = 0; i < kReports; ++i) {
    const uint32_t unit = i % kUnitsUsed;
    while (hw_get(ggtt, base + 0x400 + unit) != 0) std::this_thread::yield();   // the previous report of this unit was taken
    hw_set(ggtt, base + unit * 16, 0xFF);
    hw_set(ggtt, base + 0x400 + unit, 0xFF);
  }
  for (uint32_t unit = 0; unit < kUnitsUsed; ++unit) {
    while (hw_get(ggtt, base + 0x400 + unit) != 0) std::this_thread::yield();
  }
  done = true;
  for (std::thread& t : cpus) t.join();
  CHECK(sink.calls == kReports);
  for (uint32_t unit = 0; unit < kUnitsUsed; ++unit) CHECK(sink.per_unit[unit] == kReports / kUnitsUsed);
  CHECK(m.unexpected() == 0);
}

// ===================================================================== VF with memirq

struct Owner final : IUcVfOwner {
  std::atomic<int> events{0}, resets{0}, migrated_calls{0};
  std::vector<std::pair<int64_t, bool>> fixups;
  bool fixups_ok = true;
  void on_guc_event(uint16_t, uint32_t, ArrayView<const uint32_t>) override { ++events; }
  void on_fast_request_failed(uint16_t, uint16_t, uint16_t, uint16_t) override {}
  void reset_requested() override { ++resets; }
  void relay_work_ready() override {}
  void migrated() override { ++migrated_calls; }
  bool migration_fixups(int64_t shift, bool memirq_moved) override {
    fixups.push_back({shift, memirq_moved});
    return fixups_ok;
  }
};

struct Rig {
  FakeDriverTime& time;
  FakeIntelUcGgtt& ggtt;
  FakeIntelUcGuc guc;
  FakeIntelUcCtGuc model;
  FakeIntelUcVfMmio vf;
  UcPlatform p;
  Owner owner;
  UcVfGuc guc_vf;

  Rig(UcPlatform platform_, FakeDriverTime& t, FakeIntelUcGgtt& g, UcMemirq* memirq, uint64_t start = kStart, uint64_t size = kSize)
      : time(t), ggtt(g), guc(t, false, platform_.media_gt), model(guc, g), p(platform_), guc_vf(UcVfResources{&guc.gt, &t, &g, memirq}, owner, p) {
    guc.gt.poke(kVfCapReg, 1);
    vf.provision(start, size, 256, 0);
    vf.klvs[0x3001] = {1};
    vf.klvs[0x3000] = {0x50004};
    model.other_mmio = [this](const std::vector<uint32_t>& request) { return vf.handle(request); };
    model.on_message = [](const Message& m) -> std::vector<Message> {
      std::vector<Message> out;
      if ((m.hxg[0] >> 28 & 7) == 0) out.push_back(FakeIntelUcCtGuc::reply_success(m.fence, 0));
      if ((m.hxg[0] & 0xFFFF) == 0x5103 && m.hxg.size() >= 3) {
        const uint32_t action = m.hxg[2] & 0xFFFF;
        std::vector<uint32_t> payload = {m.hxg[1]};
        if (action == 0x0001) payload.insert(payload.end(), {kRelaySuccess, 0x00010000});
        if (action == 0x0101) payload.insert(payload.end(), {kRelaySuccess, 0});   // no run-time registers
        out.push_back(FakeIntelUcCtGuc::event(0x5102, payload));
      }
      return out;
    };
  }
  std::vector<uint16_t> self_cfg_keys() const {
    std::vector<uint16_t> keys;
    for (const std::vector<uint32_t>& r : model.self_configs()) keys.push_back(static_cast<uint16_t>(r[1] >> 16));
    return keys;
  }
  // A VF using memirq writes nothing but the MMIO transport registers (no GUC_SG_INTR_ENABLE/MASK, 7.2 step 3).
  bool no_interrupt_registers() const {
    for (const RegisterModel::Write& w : guc.gt.writes()) {
      const bool data = w.offset >= 0x190240 && w.offset < 0x190250;
      const bool media_data = w.offset >= 0x190310 && w.offset < 0x190320;
      const bool doorbell = w.offset == 0x1901F0 || w.offset == 0x190304;
      if (!(data || media_data || doorbell)) return false;
    }
    return true;
  }
};

void test_vf_memirq_bring_up() {
  FakeDriverTime time;
  FakeIntelUcGgtt ggtt;
  ggtt.next_ggtt = kStart;
  UcMemirq memirq(ggtt);
  {
    // Graphics IP 12.50 and later without memirq pages: no interrupt source at all.
    Rig rig(lnl(), time, ggtt, nullptr);
    CHECK(rig.guc_vf.init() == UcVfStatus::NoMemirq && rig.guc_vf.failure().step == UcVfStep::Detect);
    Rig unready(lnl(), time, ggtt, &memirq);
    CHECK(unready.guc_vf.init() == UcVfStatus::NoMemirq);
  }
  CHECK(memirq.init(1, kStart, kStart + kSize) == UcMemirqStatus::Ok);
  Rig rig(lnl(), time, ggtt, &memirq);
  const UcVfStatus up = rig.guc_vf.init();
  if (up != UcVfStatus::Ok) printf("  init: %s at step %d\n", uc_vf_status_name(up), static_cast<int>(rig.guc_vf.failure().step));
  CHECK(up == UcVfStatus::Ok);
  // The memirq slots first (source, then status), then the six CT keys.
  const std::vector<uint16_t> keys = rig.self_cfg_keys();
  CHECK(keys.size() == 8 && keys[0] == 0x0901 && keys[1] == 0x0900 && keys[2] == 0x0903);
  CHECK(rig.model.memirq_source_ggtt() == memirq.guc_source_ggtt(25) && rig.model.memirq_status_ggtt() == memirq.guc_status_ggtt(25));
  CHECK(rig.no_interrupt_registers());
  CHECK(!rig.guc_vf.migration_pending() && rig.guc_vf.migration_supported());
  // The GuC's report: the ring is drained; software interrupt 0 reports the migration and is cleared after.
  CHECK(!rig.guc_vf.handle_memirq());
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x1002, {1})));
  hw_set(ggtt, memirq.guc_source_ggtt(25), 0xFF);
  CHECK(rig.guc_vf.handle_memirq() && rig.owner.events == 1 && rig.owner.migrated_calls == 0);
  hw_set(ggtt, memirq.guc_status_ggtt(25), 0xFF);
  CHECK(rig.guc_vf.migration_pending());
  hw_set(ggtt, memirq.guc_source_ggtt(25), 0xFF);
  CHECK(rig.guc_vf.handle_memirq() && rig.owner.migrated_calls == 1 && !rig.guc_vf.migration_pending());
  // A media GT's GuC gets unit 24 of the same page.
  Rig media(lnl(true), time, ggtt, &memirq);
  CHECK(media.guc_vf.init() == UcVfStatus::Ok);
  CHECK(media.model.memirq_source_ggtt() == memirq.guc_source_ggtt(24) && media.model.memirq_status_ggtt() == memirq.guc_status_ggtt(24));
  hw_set(ggtt, memirq.guc_source_ggtt(25), 0xFF);
  CHECK(!media.guc_vf.handle_memirq() && rig.guc_vf.handle_memirq());
  CHECK(rig.model.violations().empty() && media.model.violations().empty() && ggtt.violations().empty());
  {
    // The GuC refuses a slot, or the exchange fails: the CT channel is not brought up.
    Rig refused(lnl(), time, ggtt, &memirq);
    refused.model.refuse_self_cfg_at = 1;
    CHECK(refused.guc_vf.init() == UcVfStatus::Memirq);
    CHECK(refused.guc_vf.failure().step == UcVfStep::Memirq && refused.guc_vf.failure().memirq == UcMemirqStatus::Refused);
    CHECK(!refused.model.enabled());
  }
  {
    // Tiger Lake class: interrupt registers, no memirq; recovery needs memirq.
    FakeIntelUcGgtt g2;
    g2.next_ggtt = kStart;
    Rig tgl(platform(UcPlatformId::TigerLake, 1200), time, g2, nullptr);
    tgl.vf.own_minor = 1;
    CHECK(tgl.guc_vf.init() == UcVfStatus::Ok);
    CHECK(tgl.self_cfg_keys().size() == 6 && !tgl.guc_vf.migration_supported() && !tgl.guc_vf.handle_memirq());
    CHECK(tgl.guc_vf.recover_migration() == UcVfStatus::NotSupported);
  }
}

void test_vf_recovery() {
  FakeDriverTime time;
  FakeIntelUcGgtt ggtt;
  ggtt.next_ggtt = kStart;
  UcMemirq memirq(ggtt);
  CHECK(memirq.init(1, kStart, kStart + kSize) == UcMemirqStatus::Ok);
  memirq.set_enabled(true);
  Rig rig(lnl(), time, ggtt, &memirq);
  CHECK(rig.guc_vf.recover_migration() == UcVfStatus::WrongPhase);
  CHECK(rig.guc_vf.init() == UcVfStatus::Ok);
  const uint64_t old_page = memirq.status_ggtt(0);

  // Migrated to a host where the VF's GGTT range starts 0x8000000 higher.
  constexpr uint64_t kMoved = kStart + 0x8000000;
  rig.vf.provision(kMoved, kSize, 256, 0);
  ggtt.next_ggtt = kMoved;
  rig.vf.clear_log();
  const UcVfStatus first = rig.guc_vf.recover_migration();
  if (first != UcVfStatus::Ok) printf("  recovery: %s at step %d\n", uc_vf_status_name(first), static_cast<int>(rig.guc_vf.failure().step));
  CHECK(first == UcVfStatus::Ok);
  CHECK(rig.vf.resfix() == std::vector<uint32_t>({0x550F0001, 0x55080001}));   // START and DONE with marker 1
  CHECK(rig.guc_vf.last_marker() == 1 && rig.guc_vf.recoveries() == 1);
  CHECK(rig.owner.fixups.size() == 1 && rig.owner.fixups[0].first == 0x8000000 && rig.owner.fixups[0].second);
  CHECK(rig.guc_vf.ggtt_shift() == 0x8000000 && rig.guc_vf.config().ggtt_start == kMoved);
  // The page, the CT buffers and the GuC's slots are inside the new range; the enable mask came along.
  CHECK(memirq.status_ggtt(0) != old_page && memirq.status_ggtt(0) >= kMoved && memirq.status_ggtt(0) < kMoved + kSize && memirq.enabled());
  CHECK(rig.model.memirq_source_ggtt() == memirq.guc_source_ggtt(25) && rig.model.enabled());
  CHECK(rig.model.h2g_ring_ggtt() >= kMoved && rig.model.g2h_ring_ggtt() + rig.model.g2h_size() <= kMoved + kSize);
  // The MMIO requests of the recovery: START, the KLV queries, the CT registration's SELF_CFGs (not seen by the VF model), DONE.
  const std::vector<std::vector<uint32_t>> requests = rig.vf.requests();
  CHECK(!requests.empty() && requests.front()[0] == 0x0001550F && requests.back()[0] == 0x00015508);
  CHECK(rig.vf.keys() == std::vector<uint16_t>({0x0001, 0x0002, 0x0004, 0x0006, 0x3001, 0x3000}));

  // Migrated again to the same range: nothing moves, the marker goes on.
  rig.vf.clear_log();
  const size_t configs = rig.model.self_configs().size();
  CHECK(rig.guc_vf.recover_migration() == UcVfStatus::Ok);
  CHECK(rig.vf.resfix() == std::vector<uint32_t>({0x550F0002, 0x55080002}));
  CHECK(!rig.owner.fixups.empty() && rig.owner.fixups.back() == std::make_pair(int64_t{0}, false) && rig.model.self_configs().size() == configs);

  // Migrated twice more while fixing up: DONE answers VF_MIGRATED and the recovery starts over with a new marker.
  rig.vf.clear_log();
  rig.vf.migrate_again = 2;
  CHECK(rig.guc_vf.recover_migration() == UcVfStatus::Ok);
  CHECK(rig.vf.resfix() == std::vector<uint32_t>({0x550F0003, 0x55080003, 0x550F0004, 0x55080004, 0x550F0005, 0x55080005}));
  CHECK(rig.guc_vf.recoveries() == 3 && rig.vf.fixups_done() == 3);
  // For ever: given up after 16 rounds.
  rig.vf.migrate_again = 1000;
  CHECK(rig.guc_vf.recover_migration() == UcVfStatus::MigrationLoop && rig.guc_vf.failure().step == UcVfStep::ResfixDone);
  rig.vf.migrate_again = 0;
  // Markers are 1..256, never 0.
  for (int i = 0; i < 300; ++i) CHECK(rig.guc_vf.recover_migration() == UcVfStatus::Ok);
  CHECK(rig.guc_vf.last_marker() >= 1 && rig.guc_vf.last_marker() <= 256);
  CHECK(rig.vf.violations().empty());

  // Failures: the owner's fix-ups, an answer with data, a refused START, a configuration of another size.
  rig.owner.fixups_ok = false;
  CHECK(rig.guc_vf.recover_migration() == UcVfStatus::Owner && rig.guc_vf.failure().step == UcVfStep::Fixups);
  rig.owner.fixups_ok = true;
  rig.vf.resfix_data = true;
  CHECK(rig.guc_vf.recover_migration() == UcVfStatus::ProtocolError && rig.guc_vf.failure().step == UcVfStep::ResfixStart);
  rig.vf.resfix_data = false;
  rig.vf.fail_resfix_start = true;
  CHECK(rig.guc_vf.recover_migration() == UcVfStatus::Transport && rig.guc_vf.failure().mmio == UcMmioStatus::Failure);
  rig.vf.fail_resfix_start = false;
  rig.vf.provision(kMoved, kSize * 2, 256, 0);
  CHECK(rig.guc_vf.recover_migration() == UcVfStatus::RemoteChanged && rig.guc_vf.failure().step == UcVfStep::Config);
  rig.vf.provision(kMoved, kSize, 256, 0);
  // No GGTT memory for the moved page.
  rig.vf.provision(kStart, kSize, 256, 0);
  ggtt.fail_after(0);
  CHECK(rig.guc_vf.recover_migration() == UcVfStatus::Memirq && rig.guc_vf.failure().memirq == UcMemirqStatus::OutOfMemory);
  ggtt.fail_after(-1);
  CHECK(rig.model.violations().empty() && ggtt.violations().empty());
}

void test_vf_recovery_legacy() {
  // VF ABI 1.26: no RESFIX_START, RESFIX_DONE without a marker; migration is not "supported" in the document's sense.
  FakeDriverTime time;
  FakeIntelUcGgtt ggtt;
  ggtt.next_ggtt = kStart;
  UcMemirq memirq(ggtt);
  CHECK(memirq.init(1, kStart, kStart + kSize) == UcMemirqStatus::Ok);
  Rig rig(lnl(), time, ggtt, &memirq);
  rig.vf.own_minor = 26;
  CHECK(rig.guc_vf.init() == UcVfStatus::Ok);
  CHECK(!rig.guc_vf.migration_supported());
  CHECK(rig.guc_vf.recover_migration() == UcVfStatus::Ok);
  CHECK(rig.vf.resfix() == std::vector<uint32_t>({0x55080000}));
  rig.vf.migrate_again = 1;
  rig.vf.clear_log();
  CHECK(rig.guc_vf.recover_migration() == UcVfStatus::Ok && rig.vf.resfix() == std::vector<uint32_t>({0x55080000, 0x55080000}));
}

void test_vf_recovery_media_after_primary() {
  // The media GT's VF range holds both the old and the new page; the primary GT's recovery moved the tile's page: the media GuC must be
  // given the new slots although its own range did not move.
  FakeDriverTime time;
  FakeIntelUcGgtt ggtt;
  ggtt.next_ggtt = kStart;
  UcMemirq memirq(ggtt);
  CHECK(memirq.init(1, kStart, kStart + kSize) == UcMemirqStatus::Ok);
  Rig primary(lnl(), time, ggtt, &memirq, kStart, kSize);
  Rig media(lnl(true), time, ggtt, &memirq, kStart, 2 * kSize);
  CHECK(primary.guc_vf.init() == UcVfStatus::Ok && media.guc_vf.init() == UcVfStatus::Ok);
  primary.vf.provision(kStart + kSize, kSize, 256, 0);
  ggtt.next_ggtt = kStart + kSize;
  CHECK(primary.guc_vf.recover_migration() == UcVfStatus::Ok);
  CHECK(memirq.status_ggtt(0) >= kStart + kSize);
  const size_t media_configs = media.model.self_configs().size();
  CHECK(media.guc_vf.recover_migration() == UcVfStatus::Ok);
  CHECK(media.self_cfg_keys().size() == media_configs + 2);   // only the two memirq slots: the CT stayed
  CHECK(media.model.memirq_source_ggtt() == memirq.guc_source_ggtt(24) && media.model.memirq_status_ggtt() == memirq.guc_status_ggtt(24));
  CHECK(media.owner.fixups.size() == 1 && media.owner.fixups[0] == std::make_pair(int64_t{0}, true));
  CHECK(primary.model.violations().empty() && media.model.violations().empty());
}

// Interrupts keep arriving through the page while the owner's worker sends over CT.
void test_vf_memirq_threads() {
  FakeDriverTime time;
  FakeIntelUcGgtt ggtt;
  ggtt.next_ggtt = kStart;
  UcMemirq memirq(ggtt);
  CHECK(memirq.init(1, kStart, kStart + kSize) == UcMemirqStatus::Ok);
  Rig rig(lnl(), time, ggtt, &memirq);
  CHECK(rig.guc_vf.init() == UcVfStatus::Ok);
  constexpr int kEvents = 2000;
  std::atomic<bool> done{false};
  std::thread irq([&] {
    while (!done.load()) {
      (void)rig.guc_vf.handle_memirq();
      std::this_thread::yield();
    }
  });
  for (int i = 0; i < kEvents; ++i) {
    while (!rig.model.post(FakeIntelUcCtGuc::event(0x1002, {static_cast<uint32_t>(i)}))) std::this_thread::yield();
    hw_set(ggtt, memirq.guc_status_ggtt(25) + 15, 0xFF);
    hw_set(ggtt, memirq.guc_source_ggtt(25), 0xFF);
  }
  for (int spin = 0; rig.owner.events < kEvents && spin < 2000000; ++spin) {
    hw_set(ggtt, memirq.guc_source_ggtt(25), 0xFF);
    std::this_thread::yield();
  }
  done = true;
  irq.join();
  CHECK(rig.owner.events == kEvents);
  CHECK(rig.model.violations().empty());
}

}  // namespace

int main() {
  test_predicates_and_layout();
  test_lrc_dwords();
  test_handling();
  test_handling_threads();
  test_vf_memirq_bring_up();
  test_vf_recovery();
  test_vf_recovery_legacy();
  test_vf_recovery_media_after_primary();
  test_vf_memirq_threads();
  if (g_failed) {
    printf("IntelUcMemirqTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcMemirqTest: all passed\n");
  return 0;
}
