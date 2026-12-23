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

// The engines of docs/Hardware/Intel/Gen12XeLP.md: forcewake wells and the 6.1 range table (D1), steering (D2), the 7.3 bring-up (E3),
// the 15.4 stop, the 10.2 context image and descriptor (H1), the 10.7 parameters (H6), against the GT model.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeIntelXeLpGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpWorkarounds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemMcr.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

using namespace hardware::intel_xelp;
using hardware::intel_mem::Domain;
using hardware::intel_mem::DomainMask;
using hardware::intel_mem::EngineClass;
using hardware::intel_mem::MemStatus;
using hardware::intel_mem::Platform;
using hardware::intel_mem::domain_bit;

static int g_failed = 0;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

static constexpr uint32_t kRender = 0x2000, kBlitter = 0x22000, kVcs0 = 0x1c0000, kVcs2 = 0x1d0000, kVecs0 = 0x1c8000;

static XeLpIdentity id_of(uint16_t device) {
  XeLpIdentity id;
  CHECK(identify(kIntelVendor, device, 0, &id));
  return id;
}

static XeLpTopology topology(uint8_t dss, uint8_t video, uint8_t vecs = 1) {
  XeLpTopology t;
  t.slice_mask = 1, t.dss_mask = dss, t.eus_per_dss = 16, t.eu_mask = 0xFFFF, t.video = video, t.video_enhance = vecs;
  t.l3_bank_pairs = 0xF;
  return t;
}

static void test_engines() {
  XeLpEngine e[kMaxXeLpEngines];
  ArrayView<XeLpEngine> view(e, kMaxXeLpEngines);
  CHECK(present_engines(id_of(0x9a49), topology(0x3f, 0x5), view) == 5);
  CHECK(e[0].engine_class == EngineClass::Render && e[0].base == kRender);
  CHECK(e[1].engine_class == EngineClass::Copy && e[1].base == kBlitter);
  CHECK(e[2].engine_class == EngineClass::Video && e[2].instance == 0 && e[2].base == kVcs0);
  CHECK(e[3].engine_class == EngineClass::Video && e[3].instance == 2 && e[3].base == kVcs2);
  CHECK(e[4].engine_class == EngineClass::VideoEnhance && e[4].base == kVecs0);
  // VCS2 and VECS0 fused off.
  CHECK(present_engines(id_of(0x9a49), topology(0x3f, 0x1, 0), view) == 3 && e[2].base == kVcs0);
  // The view is the limit.
  CHECK(present_engines(id_of(0x9a49), topology(0x3f, 0x5), ArrayView<XeLpEngine>(e, 2)) == 2);
  const hardware::intel_mem::EngineSet set = engine_set(topology(0x3f, 0x4));
  CHECK(set.render == 1 && set.copy == 1 && set.video == 4 && set.video_enhance == 1 && set.compute == 0);
  // Wells of each engine (6.1: the blitter block is in the GT domain).
  CHECK(engine_domains(e[0]) == domain_bit(Domain::Render));
  CHECK(engine_domains(XeLpEngine{EngineClass::Copy, 0, kBlitter}) == domain_bit(Domain::Gt));
  CHECK(engine_domains(XeLpEngine{EngineClass::Video, 2, kVcs2}) == domain_bit(Domain::Vdbox2));
  CHECK(engine_domains(XeLpEngine{EngineClass::VideoEnhance, 0, kVecs0}) == domain_bit(Domain::Vebox0));
}

// 6.1: the wells of the fused part only, and the Gen12 range table and shadowed registers the wave 1 uncore uses.
static void test_forcewake() {
  using hardware::intel_mem::IntelMemForcewake;
  drivertest::FakeIntelXeLpGt gt(Platform::TigerLake);
  const XeLpIdentity tgl = id_of(0x9a49);
  // Before the fuses are read: the boxes the platform can have (VCS0, VCS2, VECS0).
  IntelMemForcewake possible(gt.regs, gt.rig.time, forcewake_config(tgl, nullptr));
  const DomainMask boxes = domain_bit(Domain::Vdbox0) | domain_bit(Domain::Vdbox2) | domain_bit(Domain::Vebox0);
  CHECK((possible.domains() & boxes) == boxes);
  CHECK((possible.domains() & (domain_bit(Domain::Vdbox1) | domain_bit(Domain::Vdbox3) | domain_bit(Domain::Vebox1))) == 0);
  // After: VCS2 fused off.
  const XeLpTopology fused = topology(0x3f, 0x1);
  IntelMemForcewake fw(gt.regs, gt.rig.time, forcewake_config(tgl, &fused));
  CHECK((fw.domains() & domain_bit(Domain::Vdbox0)) && !(fw.domains() & domain_bit(Domain::Vdbox2)));
  CHECK((fw.domains() & domain_bit(Domain::Render)) && (fw.domains() & domain_bit(Domain::Gt)));
  // Rocket Lake: VCS0 only.
  const XeLpIdentity rkl = id_of(0x4c8a);
  IntelMemForcewake rk(gt.regs, gt.rig.time, forcewake_config(rkl, nullptr));
  CHECK((rk.domains() & domain_bit(Domain::Vdbox0)) && !(rk.domains() & domain_bit(Domain::Vdbox2)));
  // The request and acknowledge registers of 6.1.
  hardware::intel_mem::ForcewakeRegisters r;
  CHECK(fw.registers_of(Domain::Gt, &r) && r.request == 0xa188 && r.ack == 0x130044);
  CHECK(fw.registers_of(Domain::Render, &r) && r.request == 0xa278 && r.ack == 0xd84);
  CHECK(fw.registers_of(Domain::Vdbox0, &r) && r.request == 0xa540 && r.ack == 0xd50);
  CHECK(fw.registers_of(Domain::Vebox0, &r) && r.request == 0xa560 && r.ack == 0xd70);
  CHECK(!fw.registers_of(Domain::Vdbox2, &r));

  // The 6.1 table, both ends of every row.
  struct Row {
    uint32_t first, last;
    DomainMask domain;
  };
  const DomainMask R = domain_bit(Domain::Render), G = domain_bit(Domain::Gt), V0 = domain_bit(Domain::Vdbox0),
                   V2 = domain_bit(Domain::Vdbox2), E0 = domain_bit(Domain::Vebox0);
  const Row table[] = {
      {0x2000, 0x26ff, R},   {0x2700, 0x27ff, G},     {0x2800, 0x2aff, R},     {0x2b00, 0x2fff, G},     {0x3000, 0x3fff, R},
      {0x4000, 0x51ff, G},   {0x5200, 0x7fff, R},     {0x8000, 0x813f, G},     {0x8140, 0x815f, R},     {0x8200, 0x82ff, G},
      {0x8300, 0x84ff, R},   {0x8500, 0x94cf, G},     {0x94d0, 0x955f, R},     {0x9800, 0xafff, G},     {0xb000, 0xb3ff, R},
      {0xb400, 0xcfff, G},   {0xd800, 0xd8ff, R},     {0xd900, 0xdbff, G},     {0xdc00, 0xefff, R},     {0xf000, 0x147ff, G},
      {0x14800, 0x1ffff, R}, {0x20000, 0x20fff, V0},  {0x21000, 0x21fff, V2},  {0x22000, 0x23fff, G},   {0x24180, 0x249ff, G},
      {0x24a00, 0x251ff, R}, {0x25200, 0x255ff, G},   {0x25600, 0x2567f, V0},  {0x25a00, 0x25a7f, V0},  {0x25680, 0x259ff, V2},
      {0x25a80, 0x2ffff, V2}, {0x30000, 0x3ffff, G},  {0x1c0000, 0x1c3fff, V0}, {0x1cc000, 0x1cffff, V0}, {0x1c8000, 0x1cbfff, E0},
      {0x1d0000, 0x1d3fff, V2}, {0x40000, 0x40ffc, 0}, {0x100000, 0x100ffc, 0},
  };
  drivertest::IntelMemRig& rig = gt.rig;
  for (const Row& row : table) {
    const uint32_t points[] = {row.first, row.last & ~3u};
    for (uint32_t at : points) {
      const DomainMask got = rig.uncore.read_domains(at);
      if (got != row.domain) fprintf(stderr, "  6.1: 0x%x needs 0x%x, the uncore says 0x%x\n", at, row.domain, got);
      CHECK(got == row.domain);
    }
  }
  // Shadowed: a write needs no well, a read does.
  const uint32_t bases[] = {kRender, kBlitter, kVcs0, kVcs2, kVecs0};
  for (uint32_t base : bases) {
    const uint32_t shadowed[] = {base + 0x30, base + 0x510, base + 0x514, base + 0x518, base + 0x51c, base + 0x550};
    for (uint32_t at : shadowed) CHECK(rig.uncore.write_domains(at) == 0 && rig.uncore.read_domains(at) != 0);
  }
  const uint32_t gt_shadowed[] = {0xa008, 0xa00c, 0xa188, 0xa278, 0xa540, 0xa56c, 0xc4c8, 0xc4d4, 0xc600};
  for (uint32_t at : gt_shadowed) CHECK(rig.uncore.write_domains(at) == 0);
  CHECK(rig.uncore.write_domains(kRender + 0x29c) == R);   // RING_MODE is not shadowed
}

// 6.3 through the wave 1 IntelMemMcr with the topology of 7.2.
static void test_steering() {
  drivertest::FakeIntelXeLpGt gt(Platform::TigerLake);
  XeLpTopology t = topology(0x3c, 0x5);   // DSS 0 and 1 fused off
  t.mirror_fuse3 = 0x3;                   // bank pairs 0 and 1 fused off
  t.l3_bank_pairs = 0xc;
  gt.steered(0xe18c, 0x3c, true, 0x40);   // a per-DSS register
  gt.steered(0xb100, 0x0c, false);        // an L3 bank register: copies 2 and 3 exist
  gt.set_copy(0xb100, 2, 0x1234);
  gt.set_copy(0xb100, 3, 0x5678);
  hardware::intel_mem::IntelMemMcr mcr(gt.rig.uncore, t.steering());
  CHECK(mcr.start() == MemStatus::Ok);
  // Step 1: slice 0, subslice = the lowest present DSS (2); the multicast bit as the reset left it.
  CHECK((gt.regs.peek(0xfdc) & 0x7F000000u) == (2u << 24));
  uint32_t v = 0;
  CHECK(mcr.read(0xe18c, &v) == MemStatus::Ok && v == 0x40);
  CHECK(gt.copy_reads(0xe18c, 2) >= 1 && gt.copy_reads(0xe18c, 0) == 0);
  // Step 2: bank 2 (the default subslice index) is present: the read is the copy of a present bank.
  CHECK(mcr.read(0xb100, &v) == MemStatus::Ok && v == 0x1234);
  // The default DSS's bank fused off: the read is steered to the lowest present bank and the selector restored.
  drivertest::FakeIntelXeLpGt g2(Platform::TigerLake);
  XeLpTopology t2 = topology(0x3f, 0x5);
  t2.mirror_fuse3 = 0x1;   // bank pair 0 fused off, DSS 0 present
  g2.steered(0xb100, 0x0e, false);
  g2.set_copy(0xb100, 1, 0xabcd);
  hardware::intel_mem::IntelMemMcr m2(g2.rig.uncore, t2.steering());
  CHECK(m2.start() == MemStatus::Ok);
  const uint32_t selector = static_cast<uint32_t>(g2.regs.peek(0xfdc));
  CHECK(m2.read(0xb100, &v) == MemStatus::Ok && v == 0xabcd && g2.copy_reads(0xb100, 0) == 0);
  CHECK(static_cast<uint32_t>(g2.regs.peek(0xfdc)) == selector);
}

// The engine registers 7.3 touches, as the model of section 5.2 (masked ones as masked).
static void define_engine(drivertest::FakeIntelXeLpGt& gt, uint32_t base) {
  gt.masked(base + 0x29c);   // RING_MODE
  gt.masked(base + 0x9c);    // MI_MODE
  gt.masked(base + 0xc4);    // CMD_CCTL
  gt.masked(base + 0x3a0);   // CONTEXT_STATUS_PTR
  gt.plain(base + 0x80);
  gt.plain(base + 0x98);
  gt.plain(base + 0xa8, 0xFFFFFFFFu);
  gt.regs.define(base + 0xb0).write_one_to_clear(0xFFFFFFFFu);
  gt.plain(base + 0xb4);
  gt.plain(base + 0xb8);
  for (uint32_t i = 0; i < 12; ++i) gt.plain(base + 0x4d0 + 4 * i);
}

struct EngineRig {
  explicit EngineRig(Platform platform, uint32_t engine_base, EngineClass c, uint8_t instance = 0) : gt(platform) {
    define_engine(gt, engine_base);
    page.assign(1024, 0);
    hardware::intel_mem::ExeclistConfig config;
    config.engine_class = c;
    config.instance = instance;
    config.status_page = ArrayView<uint32_t>(page.data(), page.size());
    config.status_page_ggtt = 0x10000;
    config.clean_status_page = false;
    execlist = new hardware::intel_mem::IntelMemExeclistEngine(gt.rig.uncore, config);
  }
  ~EngineRig() { delete execlist; }
  drivertest::FakeIntelXeLpGt gt;
  std::vector<uint32_t> page;
  hardware::intel_mem::IntelMemExeclistEngine* execlist = nullptr;
};

static void test_start_blitter() {
  EngineRig r(Platform::TigerLake, kBlitter, EngineClass::Copy);
  const XeLpEngine engine{EngineClass::Copy, 0, kBlitter};
  hardware::intel_mem::InterruptConfig ic;
  ic.engines = engine_set(topology(0x3f, 0x5));
  ic.execlists = true;
  hardware::intel_mem::IntelMemInterrupts irq(r.gt.rig.uncore, ic);
  const uint64_t from = r.gt.regs.write_count();
  XeLpEngineStartReport report;
  CHECK(start_engine(r.gt.rig.uncore, nullptr, id_of(0x9a49), engine, 3, *r.execlist, &irq, &report) == MemStatus::Ok);
  CHECK(report.esr == 0 && (report.ring_mode & 8u));
  // 7.3 in order: CMD_CCTL, HWSTAM, RING_MODE, MI_MODE, HWS_PGA, EMR, EIR, EMR, the CSB pointers, the whitelist, RING_IMR.
  const uint32_t cctl = (0x3FFFu << 16) | 6u | (6u << 7);
  std::vector<drivertest::RegisterModel::Write> want = {
      {kBlitter + 0xc4, cctl},        {kBlitter + 0x98, 0xFFFFFFFFu}, {kBlitter + 0x29c, 0x00080008}, {kBlitter + 0x9c, 0x01000000},
      {kBlitter + 0x80, 0x10000},     {kBlitter + 0xb4, 0xFFFFFFFFu}, {kBlitter + 0xb0, 0xFFFFFFFFu}, {kBlitter + 0xb4, 0xFFFFFFFEu},
      {kBlitter + 0x3a0, 0xffff0b0b}};
  CHECK(r.gt.regs.wrote_in_order(want));
  const XeLpWhitelist wl = whitelist(EngineClass::Copy, kBlitter);
  for (uint32_t i = 0; i < 12; ++i) CHECK(r.gt.regs.peek(kBlitter + 0x4d0 + 4 * i) == wl.slot[i]);
  // Step 9: context switch and error unmasked, the user interrupt masked (nobody waits).
  CHECK(r.gt.regs.writes_to(kBlitter + 0xa8).back() == (0xFFFFFFFFu & ~((1u << 8) | (1u << 3))));
  // Step 6: CSB entries all-ones, write pointer mirror 11.
  for (uint32_t d = 0x10; d < 0x10 + 24; ++d) CHECK(r.page[d] == 0xFFFFFFFFu);
  CHECK(r.page[0x2f] == 11);
  // CMD_CCTL came first of everything the bring-up wrote to the engine.
  const auto writes = r.gt.regs.writes();
  for (uint64_t i = from; i < writes.size(); ++i) {
    if (writes[i].offset >= kBlitter && writes[i].offset < kBlitter + 0x1000) {
      CHECK(writes[i].offset == kBlitter + 0xc4);
      break;
    }
  }
  CHECK(r.gt.regs.violations().empty());
}

static void test_start_failures() {
  const XeLpEngine engine{EngineClass::Copy, 0, kBlitter};
  // ESR not 0 after the clear: Invalid, the ring stopped again, no whitelist written.
  {
    EngineRig r(Platform::TigerLake, kBlitter, EngineClass::Copy);
    r.gt.regs.define(kBlitter + 0xb8).reset_value(0x10).read_only();
    XeLpEngineStartReport report;
    CHECK(start_engine(r.gt.rig.uncore, nullptr, id_of(0x9a49), engine, 3, *r.execlist, nullptr, &report) == MemStatus::Invalid);
    CHECK(report.esr == 0x10);
    CHECK(r.gt.regs.writes_to(kBlitter + 0x9c).back() == 0x01000100u);
    CHECK(r.gt.regs.writes_to(kBlitter + 0x4d0).empty());
  }
  // RING_MODE does not hold the masked write (18 item 2): Invalid.
  {
    EngineRig r(Platform::TigerLake, kBlitter, EngineClass::Copy);
    r.gt.regs.define(kBlitter + 0x29c).on_write([](uint64_t) {}).read_only();   // writes are lost
    XeLpEngineStartReport report;
    CHECK(start_engine(r.gt.rig.uncore, nullptr, id_of(0x9a49), engine, 3, *r.execlist, nullptr, &report) == MemStatus::Invalid);
    CHECK(report.ring_mode == 0 && r.gt.regs.writes_to(kBlitter + 0x9c).back() == 0x01000100u);
  }
  // A whitelist slot that does not read back.
  {
    EngineRig r(Platform::TigerLake, kBlitter, EngineClass::Copy);
    r.gt.locked(kBlitter + 0x4d0 + 4 * 11, 0);
    CHECK(start_engine(r.gt.rig.uncore, nullptr, id_of(0x9a49), engine, 3, *r.execlist, nullptr) == MemStatus::Invalid);
    CHECK(r.gt.regs.writes_to(kBlitter + 0x9c).back() == 0x01000100u);
  }
  // The device does not answer.
  {
    EngineRig r(Platform::TigerLake, kBlitter, EngineClass::Copy);
    r.gt.regs.set_dead(true);
    CHECK(start_engine(r.gt.rig.uncore, nullptr, id_of(0x9a49), engine, 3, *r.execlist, nullptr) != MemStatus::Ok);
  }
  // The execlist object of another engine.
  {
    EngineRig r(Platform::TigerLake, kVcs0, EngineClass::Video);
    CHECK(start_engine(r.gt.rig.uncore, nullptr, id_of(0x9a49), engine, 3, *r.execlist, nullptr) == MemStatus::BadArgument);
  }
  // A well that never wakes.
  {
    EngineRig r(Platform::TigerLake, kBlitter, EngineClass::Copy);
    r.gt.rig.gt.well(0xa188).mode = drivertest::FakeIntelMemGt::Mode::Never;
    CHECK(start_engine(r.gt.rig.uncore, nullptr, id_of(0x9a49), engine, 3, *r.execlist, nullptr) == MemStatus::NoWake);
    CHECK(r.gt.regs.writes_to(kBlitter + 0x29c).empty());
  }
}

// The render engine with its whole workaround list (steered entries through the MCR).
static void test_start_render() {
  EngineRig r(Platform::TigerLake, kRender, EngineClass::Render);
  const uint32_t masked_regs[] = {0x20ec, 0x2050, 0x20e0};
  r.gt.plain(0x20a0);   // FF_THREAD_MODE (bit 19: read-modify-write)
  for (uint32_t m : masked_regs) r.gt.masked(m);
  r.gt.plain(0xb004, 0x80);
  r.gt.steered(0xe18c, 0x3f, true);
  r.gt.steered(0xe4f4, 0x3f, true);
  r.gt.steered(0xe48c, 0x3f, true);
  const XeLpTopology t = topology(0x3f, 0x5);
  hardware::intel_mem::IntelMemMcr mcr(r.gt.rig.uncore, t.steering());
  CHECK(mcr.start() == MemStatus::Ok);
  const XeLpEngine engine{EngineClass::Render, 0, kRender};
  XeLpEngineStartReport rep;
  const MemStatus st = start_engine(r.gt.rig.uncore, &mcr, id_of(0x9a49), engine, 3, *r.execlist, nullptr, &rep);
  if (st != MemStatus::Ok) {
    XeLpWorkaroundList l;
    (void)engine_workarounds(id_of(0x9a49), EngineClass::Render, kRender, 3, &l);
    fprintf(stderr, "  render start: %s at entry %u (0x%x)\n", hardware::intel_mem::mem_status_name(st), rep.failed_workaround,
            rep.failed_workaround + 1 < l.count() ? l.view()[rep.failed_workaround + 1].offset : 0);
  }
  CHECK(st == MemStatus::Ok);
  CHECK((r.gt.regs.peek(0xb004) & 0x80) == 0 && (r.gt.masked_value(0x20ec) & 2u));
  for (uint32_t i = 0; i < 6; ++i) CHECK((r.gt.copy(0xe18c, i) & 0x8001u) == 0x8001u);
  CHECK(r.gt.regs.violations().empty());
}

// 15.4 "Stopping an engine".
static void test_stop() {
  const XeLpEngine render{EngineClass::Render, 0, kRender};
  CHECK(idle_message_register(render) == 0x8000 && idle_message_register(XeLpEngine{EngineClass::Video, 2, kVcs2}) == 0x80c0);
  CHECK(idle_message_register(XeLpEngine{EngineClass::Copy, 0, kBlitter}) == 0x800c);
  CHECK(idle_message_register(XeLpEngine{EngineClass::Video, 0, kVcs0}) == 0x8004 &&
        idle_message_register(XeLpEngine{EngineClass::VideoEnhance, 0, kVecs0}) == 0x8010);
  CHECK(idle_message_register(XeLpEngine{EngineClass::Video, 1, 0x1c4000}) == 0);
  // Idle at once: preempt dword, STOP_RING, pre-parser stop.
  {
    drivertest::FakeIntelXeLpGt gt(Platform::TigerLake);
    gt.regs.define(kRender + 0x9c).on_write([&](uint64_t v) {
      if ((v & 0x01000100u) == 0x01000100u) gt.regs.poke(kRender + 0x9c, 0x300);   // stopped and idle
    });
    gt.plain(0x8000, 0);
    uint32_t preempt = 0;
    XeLpEngineStopReport report;
    CHECK(stop_engine(gt.rig.uncore, render, ArrayView<uint32_t>(&preempt, 1), &report) == MemStatus::Ok);
    CHECK(preempt == 1 && report.idle && report.pending_wakes == 0);
    CHECK(gt.regs.wrote_in_order({{kRender + 0x9c, 0x01000100}, {kRender + 0x29c, 0x04000400}}));
  }
  // Never idle, head == tail: accepted after the 1 ms and 100 ms waits.
  {
    drivertest::FakeIntelXeLpGt gt(Platform::TigerLake);
    gt.plain(kRender + 0x34, 0x00200040);
    gt.plain(kRender + 0x30, 0x40);   // the same offset (bits 20:2); the head's wrap count above it
    gt.plain(0x8000, 0);
    const uint64_t before = gt.rig.time.total_delay_us();
    XeLpEngineStopReport report;
    CHECK(stop_engine(gt.rig.uncore, render, ArrayView<uint32_t>(), &report) == MemStatus::Ok);
    CHECK(!report.idle && report.head_equals_tail);
    CHECK(gt.rig.time.total_delay_us() - before >= 101'000);
  }
  // Never idle, head != tail: Timeout.
  {
    drivertest::FakeIntelXeLpGt gt(Platform::TigerLake);
    gt.plain(kRender + 0x34, 0x40);
    gt.plain(kRender + 0x30, 0x80);
    gt.plain(0x8000, 0);
    CHECK(stop_engine(gt.rig.uncore, render, ArrayView<uint32_t>(), nullptr) == MemStatus::Timeout);
  }
  // A forced wake-up in flight (Wa_22011802037): domains (value & value >> 16 & 0x3e00) >> 9 = 3, PWRGT_DOMAIN_STATUS shows them.
  {
    drivertest::FakeIntelXeLpGt gt(Platform::TigerLake);
    gt.regs.define(kRender + 0x9c).reset_value(0x200);
    gt.plain(0x8000, 0x06000600);
    gt.plain(0xa2a0, 0x3);
    XeLpEngineStopReport report;
    CHECK(stop_engine(gt.rig.uncore, render, ArrayView<uint32_t>(), &report) == MemStatus::Ok && report.pending_wakes == 3);
  }
  // ... and they never complete: Timeout after 5 ms.
  {
    drivertest::FakeIntelXeLpGt gt(Platform::TigerLake);
    gt.regs.define(kRender + 0x9c).reset_value(0x200);
    gt.plain(0x8000, 0x06000600);
    gt.plain(0xa2a0, 0x1);
    const uint64_t before = gt.rig.time.total_delay_us();
    CHECK(stop_engine(gt.rig.uncore, render, ArrayView<uint32_t>(), nullptr) == MemStatus::Timeout);
    CHECK(gt.rig.time.total_delay_us() - before >= 5'000);
  }
  // Dead.
  {
    drivertest::FakeIntelXeLpGt gt(Platform::TigerLake);
    gt.regs.set_dead(true);
    CHECK(stop_engine(gt.rig.uncore, render, ArrayView<uint32_t>(), nullptr) != MemStatus::Ok);
  }
  {
    drivertest::FakeIntelXeLpGt gt(Platform::TigerLake);
    CHECK(stop_engine(gt.rig.uncore, XeLpEngine{EngineClass::Video, 1, 0x1c4000}, ArrayView<uint32_t>(), nullptr) == MemStatus::BadArgument);
  }
}

// 10.2: the wave 1 image built from the Xe-LP set-up, checked dword by dword.
static void test_context_image() {
  const XeLpIdentity tgl = id_of(0x9a49);
  const hardware::intel_mem::IntelMemDevice device = mem_device(tgl);
  const XeLpEngine engines[] = {{EngineClass::Render, 0, kRender}, {EngineClass::Copy, 0, kBlitter}, {EngineClass::Video, 2, kVcs2}};
  for (const XeLpEngine& engine : engines) {
    const bool render = engine.engine_class == EngineClass::Render;
    hardware::intel_mem::ContextImageLayout layout;
    CHECK(hardware::intel_mem::context_image_layout(device, engine.engine_class, hardware::intel_mem::DriverFlavour::I915, &layout) == MemStatus::Ok);
    // 10.2: 14 pages on render, 2 elsewhere (status page included, as the wave 1 table counts them), then the two batch pages.
    CHECK(layout.image_pages == (render ? 14u : 2u) && layout.total_bytes == (layout.image_pages + 2) * 4096);
    CHECK(layout.indirect_context_batch != 0);
    XeLpContextParams p;
    p.engine = engine;
    p.image_ggtt = 0x200000;
    p.ring_ggtt = 0x300000;
    p.ring_size = 0x8000;
    p.pml4 = 0x12345000;
    p.indirect_context_bytes = 128;
    hardware::intel_mem::ContextSetup setup;
    CHECK(context_setup(tgl, p, &setup) == MemStatus::Ok);
    CHECK(setup.indirect_context_batch == 0x200000 + layout.indirect_context_batch && setup.levels == 4);
    std::vector<uint32_t> image(layout.total_bytes / 4, 0xdeadbeef);
    hardware::intel_mem::IntelMemLogicalContext context(device);
    CHECK(context.create(setup, ArrayView<uint32_t>(image.data(), image.size())) == MemStatus::Ok);
    ArrayView<const uint32_t> state(image.data() + 1024, image.size() - 1024);
    const XeLpImageCheckResult check = check_register_state(engine, state, false);
    if (check.result != XeLpImageCheck::Ok)
      fprintf(stderr, "  10.2 %s: dword 0x%x is 0x%x, expected 0x%x\n", render ? "render" : "other", check.dword, check.found, check.expected);
    CHECK(check.result == XeLpImageCheck::Ok);
    // The initial values of 10.2 (the first image: restore inhibit).
    CHECK(state[0x03] == kContextControlFirstImage);
    CHECK(state[0x05] == 0 && state[0x07] == 0 && state[0x09] == 0x300000 && state[0x0b] == ((0x8000u - 4096) | 1));
    CHECK(state[0x13] == 0);
    CHECK(state[0x15] == (setup.indirect_context_batch | 2u));
    CHECK(state[0x17] == kIndirectContextOffsetValue);
    CHECK(state[0x23] == 0 && state[0x31] == 0 && state[0x33] == 0x12345000 && state[0x25] == 0 && state[0x27] == 0);
    if (render) CHECK(state[0x43] == 0 && state[0x61] == 0x01000000 && state[0x71] == 0);
    // A corrupted header, offset, padding and end.
    std::vector<uint32_t> bad(state.begin(), state.end());
    bad[0x21] ^= 1;
    CHECK(check_register_state(engine, ArrayView<const uint32_t>(bad.data(), bad.size()), false).result == XeLpImageCheck::Header);
    bad = std::vector<uint32_t>(state.begin(), state.end());
    bad[0x18] = 0x2180;
    const XeLpImageCheckResult off = check_register_state(engine, ArrayView<const uint32_t>(bad.data(), bad.size()), false);
    CHECK(off.result == (engine.base == kRender ? XeLpImageCheck::Ok : XeLpImageCheck::Offset));
    bad[0x18] = engine.base + 0x184;
    CHECK(check_register_state(engine, ArrayView<const uint32_t>(bad.data(), bad.size()), false).result == XeLpImageCheck::Offset);
    bad = std::vector<uint32_t>(state.begin(), state.end());
    bad[0x1c] = 1;
    CHECK(check_register_state(engine, ArrayView<const uint32_t>(bad.data(), bad.size()), false).result == XeLpImageCheck::Padding);
    bad = std::vector<uint32_t>(state.begin(), state.end());
    const uint32_t end = render ? 0xb9 : 0x34;
    bad[end] = 0x05000000;
    CHECK(check_register_state(engine, ArrayView<const uint32_t>(bad.data(), bad.size()), false).result == XeLpImageCheck::End);
    CHECK(check_register_state(engine, ArrayView<const uint32_t>(bad.data(), bad.size()), true).result == XeLpImageCheck::Ok);
    bad[end] = 0;
    CHECK(check_register_state(engine, ArrayView<const uint32_t>(bad.data(), bad.size()), true).result == XeLpImageCheck::End);
    CHECK(check_register_state(engine, ArrayView<const uint32_t>(bad.data(), end), false).result == XeLpImageCheck::Short);
    // Every truncated prefix and every bit flip of the checked dwords is noticed or harmless (it never reads past the view).
    for (uint32_t n = 0; n <= end; ++n) CHECK(check_register_state(engine, ArrayView<const uint32_t>(state.begin(), n), false).result == XeLpImageCheck::Short);
    uint32_t flips_caught = 0;
    for (uint32_t d = 0; d <= end; ++d) {
      for (uint32_t b = 0; b < 32; ++b) {
        bad = std::vector<uint32_t>(state.begin(), state.end());
        bad[d] ^= 1u << b;
        flips_caught += check_register_state(engine, ArrayView<const uint32_t>(bad.data(), bad.size()), false).result != XeLpImageCheck::Ok;
      }
    }
    const uint32_t listed = render ? 109u : 31u;
    CHECK(flips_caught == listed * 32);
  }
  // Set-up refusals.
  XeLpContextParams p;
  p.engine = engines[0];
  p.image_ggtt = 0x200000, p.ring_ggtt = 0x300000, p.ring_size = 0x8000;
  hardware::intel_mem::ContextSetup setup;
  p.ring_size = 0x1000 + 4;
  CHECK(context_setup(tgl, p, &setup) == MemStatus::BadArgument);
  p.ring_size = 4u << 20;
  CHECK(context_setup(tgl, p, &setup) == MemStatus::BadArgument);
  p.ring_size = 0x8000, p.indirect_context_bytes = 65;
  CHECK(context_setup(tgl, p, &setup) == MemStatus::BadArgument);
  p.indirect_context_bytes = 0, p.image_ggtt = 0x200800;
  CHECK(context_setup(tgl, p, &setup) == MemStatus::BadArgument);
  p.image_ggtt = 0x200000, p.per_context_batch = 0x400000, p.force_per_context_batch = true;
  CHECK(context_setup(tgl, p, &setup) == MemStatus::Ok && setup.per_context_batch == (0x400000u | 5u));
  CHECK(context_setup(XeLpIdentity{}, p, &setup) == MemStatus::BadArgument);
}

static void test_descriptor() {
  const XeLpIdentity tgl = id_of(0x9a49);
  uint64_t d = 0;
  CHECK(context_descriptor(tgl, XeLpEngine{EngineClass::Video, 2, kVcs2}, 0x200000, 0x7fe, 1, false, &d) == MemStatus::Ok);
  CHECK((d & 1) && ((d >> 3) & 3) == 3 && (d & (1u << 8)) && ((d >> 9) & 3) == 1);
  CHECK((d & 0xFFFFF000u) == 0x200000 && ((d >> 37) & 0x7ff) == 0x7fe && ((d >> 48) & 0x3f) == 2 && (d >> 61) == 1);
  CHECK(context_descriptor(tgl, XeLpEngine{EngineClass::Render, 0, kRender}, 0x200000, 5, 2, true, &d) == MemStatus::Ok);
  CHECK(((d >> 9) & 3) == 2 && (d & 4) && (d >> 61) == 0);
  CHECK(context_descriptor(tgl, XeLpEngine{EngineClass::Render, 0, kRender}, 0x200000, 0x7ff, 1, false, &d) == MemStatus::BadArgument);
  CHECK(context_descriptor(tgl, XeLpEngine{EngineClass::Render, 0, kRender}, 0x200000, 1, 3, false, &d) == MemStatus::BadArgument);
  CHECK(context_descriptor(tgl, XeLpEngine{EngineClass::Copy, 0, kBlitter}, 0x200000, 1, 2, false, &d) == MemStatus::BadArgument);
}

// 10.3 and 10.4 on the wave 1 engine: two contexts in two ports, promotion, completion in order, preemption, the all-ones race.
static uint64_t csb(bool new_queue, uint32_t to, uint32_t away, uint32_t detail = 0) {
  const uint32_t low = (new_queue ? 1u : 0u) | (3u << 3) | ((to & 0x7ffu) << 15);
  const uint32_t high = (detail & 0xFu) | ((away & 0x7ffu) << 15);
  return (uint64_t{high} << 32) | low;
}

static void test_submission() {
  CHECK(csb_mmio_offset(0) == 0x370 && csb_mmio_offset(5) == 0x398 && csb_mmio_offset(6) == 0x3c0 && csb_mmio_offset(11) == 0x3e8);
  CHECK(csb_mmio_offset(12) == 0);
  EngineRig r(Platform::TigerLake, kBlitter, EngineClass::Copy);
  const XeLpIdentity tgl = id_of(0x9a49);
  const XeLpEngine engine{EngineClass::Copy, 0, kBlitter};
  CHECK(start_engine(r.gt.rig.uncore, nullptr, tgl, engine, 3, *r.execlist, nullptr) == MemStatus::Ok);
  uint64_t a = 0, b = 0;
  CHECK(context_descriptor(tgl, engine, 0x100000, 1, 1, false, &a) == MemStatus::Ok);
  CHECK(context_descriptor(tgl, engine, 0x200000, 2, 1, false, &b) == MemStatus::Ok);
  const hardware::intel_mem::ExeclistElement two[] = {{a, 10}, {b, 20}};
  const uint64_t from = r.gt.regs.write_count();
  CHECK(r.execlist->submit(ArrayView<const hardware::intel_mem::ExeclistElement>(two, 2)) == MemStatus::Ok);
  // Both ports, low then high, then EXECLIST_CONTROL load.
  const auto w = r.gt.regs.writes();
  std::vector<drivertest::RegisterModel::Write> sq;
  for (uint64_t i = from; i < w.size(); ++i)
    if (w[i].offset >= kBlitter + 0x510 && w[i].offset <= kBlitter + 0x550) sq.push_back(w[i]);
  CHECK(sq.size() == 5 && sq.back().offset == kBlitter + 0x550 && sq.back().value == 1);
  CHECK(r.gt.regs.peek(kBlitter + 0x510) == static_cast<uint32_t>(a) && r.gt.regs.peek(kBlitter + 0x514) == static_cast<uint32_t>(a >> 32));
  CHECK(r.gt.regs.peek(kBlitter + 0x518) == static_cast<uint32_t>(b) && r.gt.regs.peek(kBlitter + 0x51c) == static_cast<uint32_t>(b >> 32));
  // A second load before the first is acknowledged: refused.
  const hardware::intel_mem::ExeclistElement other[] = {{b, 20}};
  CHECK(r.execlist->submit(ArrayView<const hardware::intel_mem::ExeclistElement>(other, 1)) == MemStatus::Busy);

  uint32_t write = 11;
  auto post = [&](uint64_t entry) {
    write = (write + 1) % kCsbEntries;
    r.page[kCsbStatusPageDword + 2 * write] = static_cast<uint32_t>(entry);
    r.page[kCsbStatusPageDword + 2 * write + 1] = static_cast<uint32_t>(entry >> 32);
    r.page[kCsbWritePointerDword] = write;
  };
  hardware::intel_mem::ExeclistEvent events[8];
  uint32_t count = 0;
  ArrayView<hardware::intel_mem::ExeclistEvent> ev(events, 8);
  // Promotion: the engine was idle (away 0x7ff), the queue became active.
  post(csb(true, 1, kCsbIdleId));
  CHECK(r.execlist->process_csb(ev, &count) == MemStatus::Ok && count == 1);
  CHECK(events[0].kind == hardware::intel_mem::ExeclistEventKind::Promoted && events[0].tag == 10);
  // The entry was consumed: all ones again.
  CHECK(r.page[kCsbStatusPageDword] == 0xFFFFFFFFu && r.page[kCsbStatusPageDword + 1] == 0xFFFFFFFFu);
  // Completion of port 0; port 1 moves up. Then the second completes to idle.
  post(csb(false, 2, 1));
  post(csb(false, kCsbIdleId, 2));
  CHECK(r.execlist->process_csb(ev, &count) == MemStatus::Ok && count == 3);
  CHECK(events[0].kind == hardware::intel_mem::ExeclistEventKind::SwitchedOut && events[0].tag == 10 && events[0].completed);
  CHECK(events[1].kind == hardware::intel_mem::ExeclistEventKind::SwitchedOut && events[1].tag == 20 && events[1].completed);
  CHECK(events[2].kind == hardware::intel_mem::ExeclistEventKind::Idle);
  CHECK(r.execlist->process_csb(ev, &count) == MemStatus::Ok && count == 0);   // nothing new

  // Preemption: A runs, B is loaded over it with the busy-wait flag; the promotion clears the flag; A was preempted (detail 5).
  const hardware::intel_mem::ExeclistElement one_a[] = {{a, 10}};
  CHECK(r.execlist->submit(ArrayView<const hardware::intel_mem::ExeclistElement>(one_a, 1)) == MemStatus::Ok);
  post(csb(true, 1, kCsbIdleId));
  CHECK(r.execlist->process_csb(ev, &count) == MemStatus::Ok && count == 1);
  CHECK(r.execlist->preempt(ArrayView<const hardware::intel_mem::ExeclistElement>(other, 1)) == MemStatus::Ok);
  CHECK(r.page[kPreemptDword] == 1);
  post(csb(true, 2, 1, 5));
  CHECK(r.execlist->process_csb(ev, &count) == MemStatus::Ok && count == 2);
  CHECK(events[0].kind == hardware::intel_mem::ExeclistEventKind::SwitchedOut && events[0].tag == 10 && !events[0].completed);
  CHECK(events[1].kind == hardware::intel_mem::ExeclistEventKind::Promoted && events[1].tag == 20 && r.page[kPreemptDword] == 0);

  // The Tiger Lake race (16.5): the pointer moved before the entry became visible; it appears 4 us later, within the 10 us window.
  const uint32_t next = (write + 1) % kCsbEntries;
  r.page[kCsbWritePointerDword] = next;
  write = next;
  const uint64_t late = csb(false, kCsbIdleId, 2);
  r.gt.rig.time.at(4, [&] {
    r.page[kCsbStatusPageDword + 2 * next] = static_cast<uint32_t>(late);
    r.page[kCsbStatusPageDword + 2 * next + 1] = static_cast<uint32_t>(late >> 32);
  });
  const uint32_t torn_before = r.execlist->torn_reads();
  CHECK(r.execlist->process_csb(ev, &count) == MemStatus::Ok && count == 2 && events[0].tag == 20 && events[0].completed);
  CHECK(r.execlist->torn_reads() == torn_before);   // the re-read found it: no MMIO fallback
  // A write pointer out of range is refused, nothing consumed.
  r.page[kCsbWritePointerDword] = 12;
  CHECK(r.execlist->process_csb(ev, &count) == MemStatus::Invalid && count == 0);
  CHECK(r.gt.regs.violations().empty());
}

static void test_scheduling() {
  const XeLpSchedulingParameters r = scheduling_parameters(EngineClass::Render);
  const XeLpSchedulingParameters b = scheduling_parameters(EngineClass::Copy);
  CHECK(r.preempt_timeout_ms == 7500 && b.preempt_timeout_ms == 640);
  CHECK(r.heartbeat_ms == 2500 && r.stop_timeout_ms == 100 && r.timeslice_ms == 1 && r.semaphore_spin_us == 8);
}

int main() {
  test_engines();
  test_forcewake();
  test_steering();
  test_start_blitter();
  test_start_failures();
  test_start_render();
  test_stop();
  test_context_image();
  test_descriptor();
  test_submission();
  test_scheduling();
  if (g_failed) {
    fprintf(stderr, "IntelXeLpEngineTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeLpEngineTest: all passed\n");
  return 0;
}
