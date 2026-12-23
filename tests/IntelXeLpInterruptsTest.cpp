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

// The interrupt hierarchy of docs/Hardware/Intel/Gen12XeLP.md section 14 (L1, L2), against a model of the 14.1 registers.
//
// Assumptions of the model (each a reading of section 14): GT_INTR_DW0/1 are write-one-to-clear; writing one bit to IIR_REG_SELECTOR(b)
// makes INTR_IDENTITY_REG(b) show that source's identity with bit 31 set, after `identity_delay_reads` reads (0: at once), or never
// when the source is listed in `never_valid`; writing bit 31 to the identity clears it; GU_MISC_IIR is write-one-to-clear.
#include <stdio.h>
#include <map>
#include <mutex>
#include <set>
#include "FakeIntelXeLpGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpInterrupts.hpp"

using namespace hardware::intel_xelp;
using hardware::intel_mem::EngineClass;
using hardware::intel_mem::MemStatus;
using hardware::intel_mem::Platform;

static int g_failed = 0;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

static XeLpIdentity id_of(uint16_t device) {
  XeLpIdentity id;
  CHECK(identify(kIntelVendor, device, 0, &id));
  return id;
}

static XeLpTopology topology(uint8_t video) {
  XeLpTopology t;
  t.slice_mask = 1, t.dss_mask = 0x3f, t.eus_per_dss = 16, t.eu_mask = 0xFFFF, t.video = video, t.video_enhance = 1;
  return t;
}

struct IrqModel {
  explicit IrqModel(Platform platform) : gt(platform), regs(gt.regs) {
    for (uint32_t b = 0; b < 2; ++b) {
      regs.define(0x190018 + 4 * b).write_one_to_clear(0xFFFFFFFFu);
      regs.define(0x190070 + 4 * b).on_write([this, b](uint64_t v) { select(b, static_cast<uint32_t>(v)); });
      regs.define(0x190060 + 4 * b).on_read([this, b](uint64_t) -> uint64_t { return identity_read(b); }).on_write([this, b](uint64_t v) {
        if (v & 0x80000000u) {
          std::lock_guard<std::mutex> g(m);
          shown[b] = 0;
        }
      });
    }
    regs.define(0x444f8).write_one_to_clear(0xFFFFFFFFu);
    // The master shows the enable as written and the pending sources as they are; the DG1 tile register bit 0 when the master has any.
    regs.define(0x190010).on_read([this](uint64_t v) -> uint64_t { return (v & 0x80000000u) | top(); });
    regs.define(0x190008).on_read([this](uint64_t v) -> uint64_t { return (v & 0x80000000u) | (top() ? 1u : 0u); });
  }
  uint32_t top() {
    uint32_t t = 0;
    t |= regs.peek(0x190018) ? 1u : 0u;
    t |= regs.peek(0x19001c) ? 2u : 0u;
    t |= regs.peek(0x444f8) ? (1u << 29) : 0u;
    t |= display ? (1u << 16) : 0u;
    return t;
  }
  // Source `bit` of bank `b` is pending with this identity (class, instance, events).
  void raise(uint32_t b, uint32_t bit, EngineClass c, uint32_t instance, uint16_t events) {
    std::lock_guard<std::mutex> g(m);
    identity[b][bit] = (static_cast<uint32_t>(c) << 16) | (instance << 20) | events;
    regs.poke(0x190018 + 4 * b, regs.peek(0x190018 + 4 * b) | (1u << bit));
  }
  void select(uint32_t b, uint32_t value) {
    std::lock_guard<std::mutex> g(m);
    ++selects;
    const uint32_t bit = static_cast<uint32_t>(__builtin_ctz(value | 0x80000000u));
    selected[b] = bit;
    reads_left[b] = identity_delay_reads;
    shown[b] = never_valid.count(b * 32 + bit) ? 0 : (0x80000000u | identity[b][bit]);
  }
  uint32_t identity_read(uint32_t b) {
    std::lock_guard<std::mutex> g(m);
    if (reads_left[b] > 0) {
      --reads_left[b];
      return 0;
    }
    return shown[b];
  }

  drivertest::FakeIntelXeLpGt gt;
  drivertest::RegisterModel& regs;
  std::mutex m;
  std::map<uint32_t, uint32_t> identity[2];
  uint32_t selected[2] = {}, shown[2] = {}, reads_left[2] = {};
  uint32_t identity_delay_reads = 0;
  std::set<uint32_t> never_valid;
  uint32_t selects = 0;
  bool display = false;
};

static void test_disable() {
  IrqModel m(Platform::TigerLake);
  m.regs.poke(0x444f8, 0x08000000);
  IntelXeLpInterrupts irq(m.gt.rig.uncore, id_of(0x9a49), topology(0x5), XeLpInterruptConfig{});
  CHECK(irq.disable() == MemStatus::Ok);
  CHECK(m.regs.peek(0x190010) == 0);
  const uint32_t enables[] = {0x190030, 0x190034, 0x19003c, 0x190038, 0x190040};
  for (uint32_t e : enables) CHECK(m.regs.writes_to(e).size() >= 1 && m.regs.peek(e) == 0);
  const uint32_t masks[] = {0x190090, 0x1900a0, 0x1900a8, 0x1900ac, 0x1900d0, 0x1900e8, 0x1900ec, 0x1900f0, 0x1900f4};
  for (uint32_t r : masks) CHECK(m.regs.peek(r) == 0xFFFFFFFFu);
  CHECK(m.regs.peek(0x444fc) == 0 && m.regs.peek(0x444f4) == 0xFFFFFFFFu && m.regs.peek(0x444f8) == 0);
  CHECK(m.regs.writes_to(0x190008).empty());   // integrated: no tile register
  // DG1 clears its tile register first.
  IrqModel d(Platform::Dg1);
  IntelXeLpInterrupts dg(d.gt.rig.uncore, id_of(0x4905), topology(0x5), XeLpInterruptConfig{});
  CHECK(dg.dg1() && dg.disable() == MemStatus::Ok);
  CHECK(d.regs.wrote_in_order({{0x190008, 0}, {0x190010, 0}}));
  IrqModel dead(Platform::TigerLake);
  dead.regs.set_dead(true);
  IntelXeLpInterrupts di(dead.gt.rig.uncore, id_of(0x9a49), topology(0x5), XeLpInterruptConfig{});
  CHECK(di.disable() == MemStatus::Dead && di.enable() == MemStatus::Dead);
}

static void test_enable() {
  // Execlists: 0x0909 per engine field; masks complement the present engines' fields.
  IrqModel m(Platform::TigerLake);
  IntelXeLpInterrupts irq(m.gt.rig.uncore, id_of(0x9a49), topology(0x5), XeLpInterruptConfig{});
  CHECK(irq.disable() == MemStatus::Ok);
  m.regs.clear_log();
  CHECK(irq.enable() == MemStatus::Ok);
  CHECK(m.regs.peek(0x190030) == 0x09090909u && m.regs.peek(0x190034) == 0x09090909u);
  CHECK(m.regs.peek(0x190090) == ~(0x0909u << 16) && m.regs.peek(0x1900a0) == ~(0x0909u << 16));
  CHECK((m.regs.peek(0x1900a8) >> 16) == (0xFFFFu & ~0x0909u) && (m.regs.peek(0x1900ac) >> 16) == (0xFFFFu & ~0x0909u));
  CHECK((m.regs.peek(0x1900d0) >> 16) == (0xFFFFu & ~0x0909u));
  CHECK(m.regs.peek(0x19003c) == 0 && (m.regs.peek(0x1900ec) >> 16) == 0xFFFFu);   // PM events masked until RPS
  CHECK(m.regs.writes_to(0x190038).empty());   // GuC not loaded: left as the reset wrote it (0)
  // GU misc before the master enable, the master last.
  CHECK(m.regs.wrote_in_order({{0x444f4, ~(1u << 27)}, {0x444fc, 1u << 27}, {0x190030, 0x09090909u}, {0x190010, 0x80000000u}}));
  CHECK(m.regs.writes().back().offset == 0x190010 || m.regs.writes_to(0x190010).back() == 0x80000000u);
  // GuC submission: user interrupt only; GuC-to-host enabled.
  IrqModel g(Platform::AlderLake);
  XeLpInterruptConfig gc;
  gc.guc_loaded = gc.guc_submission = true;
  IntelXeLpInterrupts gi(g.gt.rig.uncore, id_of(0x46a6), topology(0x5), gc);
  CHECK(gi.disable() == MemStatus::Ok && gi.enable() == MemStatus::Ok);
  CHECK(g.regs.peek(0x190030) == 0x00010001u && g.regs.peek(0x190038) == 0x80000000u && g.regs.peek(0x1900e8) == ~0x80000000u);
  // DG1: the tile register enabled last, then read to post it.
  IrqModel d(Platform::Dg1);
  IntelXeLpInterrupts di(d.gt.rig.uncore, id_of(0x4905), topology(0x5), XeLpInterruptConfig{});
  CHECK(di.disable() == MemStatus::Ok && di.enable() == MemStatus::Ok);
  CHECK(d.regs.writes().back().offset == 0x190008 && d.regs.peek(0x190008) == 0x80000000u);
}

static void test_handler() {
  IrqModel m(Platform::TigerLake);
  IntelXeLpInterrupts irq(m.gt.rig.uncore, id_of(0x9a49), topology(0x5), XeLpInterruptConfig{});
  CHECK(irq.disable() == MemStatus::Ok && irq.enable() == MemStatus::Ok);
  // Nothing pending: not ours, master enabled again at once.
  XeLpPending p;
  CHECK(!irq.fast_check(&p) && p.master == 0 && m.regs.peek(0x190010) == 0x80000000u);
  // Render user interrupt (DW0 bit 0), VCS2 context switch (DW1 bit 2), GU misc and display.
  m.raise(0, 0, EngineClass::Render, 0, 0x0001);
  m.raise(1, 2, EngineClass::Video, 2, 0x0100);
  m.display = true;
  m.regs.poke(0x444f8, 1u << 27);
  m.identity_delay_reads = 3;
  CHECK(irq.fast_check(&p) && (p.master & 3u) == 3u);
  CHECK(m.regs.writes_to(0x190010).back() == 0);   // left disabled for the thread half
  XeLpInterruptReport report;
  CHECK(irq.service(p, &report) == MemStatus::Ok);
  CHECK(report.gt.events_of(EngineClass::Render, 0) == 0x0001 && report.gt.events_of(EngineClass::Video, 2) == 0x0100);
  CHECK(report.display && !report.pcu && report.gu_misc == (1u << 27) && m.regs.peek(0x444f8) == 0);
  CHECK(m.regs.peek(0x190018) == 0 && m.regs.peek(0x19001c) == 0);   // banks acknowledged after their sources
  CHECK(m.regs.wrote_in_order({{0x190070, 1u}, {0x190018, 1u}}));
  CHECK((m.regs.writes_to(0x190060).back() & 0x80000000u) != 0);   // the identity acknowledged
  CHECK(m.regs.writes_to(0x190010).back() == 0x80000000u);
  // An identity that never becomes valid: lost after ~100 us, the bank still cleared.
  m.identity_delay_reads = 0;
  m.never_valid.insert(15);
  m.raise(0, 15, EngineClass::Copy, 0, 0x0001);
  const uint64_t before = m.gt.rig.time.total_delay_us();
  CHECK(irq.fast_check(&p) && irq.service(p, &report) == MemStatus::Ok);
  CHECK(report.gt.lost_identities == 1 && m.gt.rig.time.total_delay_us() - before >= 100 && m.regs.peek(0x190018) == 0);
  // The device stops answering.
  m.regs.set_dead(true);
  CHECK(!irq.fast_check(&p) && p.master == 0xFFFFFFFFu && irq.service(p, &report) == MemStatus::Dead);
}

static void test_dg1_handler() {
  IrqModel m(Platform::Dg1);
  IntelXeLpInterrupts irq(m.gt.rig.uncore, id_of(0x4905), topology(0x5), XeLpInterruptConfig{});
  CHECK(irq.disable() == MemStatus::Ok && irq.enable() == MemStatus::Ok);
  XeLpPending p;
  // Tile 0 not pending: not ours, the tile register enabled again.
  CHECK(!irq.fast_check(&p) && m.regs.writes_to(0x190008).back() == 0x80000000u);
  // Blitter user interrupt (DW0 bit 15) behind tile 0.
  m.raise(0, 15, EngineClass::Copy, 0, 0x0001);
  const uint64_t from = m.regs.write_count();
  CHECK(irq.fast_check(&p) && p.tile == 1 && (p.master & 1u));
  // 0 to the tile register, then the master value written back to acknowledge it.
  CHECK(m.regs.wrote_exactly({{0x190008, 0}, {0x190010, p.master}}, from));
  XeLpInterruptReport report;
  CHECK(irq.service(p, &report) == MemStatus::Ok && report.gt.events_of(EngineClass::Copy, 0) == 1);
  CHECK(m.regs.writes().back().offset == 0x190008 && m.regs.writes().back().value == 0x80000000u);
  m.regs.set_dead(true);
  CHECK(!irq.fast_check(&p) && p.master == 0xFFFFFFFFu);
}

int main() {
  test_disable();
  test_enable();
  test_handler();
  test_dg1_handler();
  if (g_failed) {
    fprintf(stderr, "IntelXeLpInterruptsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeLpInterruptsTest: all passed\n");
  return 0;
}
