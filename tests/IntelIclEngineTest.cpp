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

// Gen11 engines and submission (docs/Hardware/Intel/Gen11IceLake.md 7.4, 10.2 to 10.6, 10.8) against the GT model and the engine
// model of tests/FakeIntelIclEngine.hpp: software IDs, descriptors bit by bit, CXT_SIZE, the render and non-render images dword by dword
// against the 10.2 tables, the tail rules, the default image and the repair, the request of 10.6 dword by dword on the render and the
// other engines, the 7.4 enable order, ELSQ loads, CSB processing, lite restore, preemption and its timeout, and the failures.
#include <stdio.h>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelIclEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommandTables.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

using namespace hardware;
using namespace hardware::intel_icl;
using intel_mem::MemStatus;
using drivertest::FakeIntelIclEngines;

namespace {

constexpr uint32_t kRcs = 0x2000, kBcs = 0x22000, kVcs0 = 0x1C0000, kVcs2 = 0x1D0000, kVecs = 0x1C8000;

struct Rig {
  explicit Rig(uint16_t device_id = 0x8A52, uint8_t revision = 7, uint32_t vv = 0)
      : device(make(device_id, revision)), gt(device.mem), engines(gt) {
    gt.fuses(vv, 1, 0, 0, 0);
    for (uint32_t offset : {0x2090u, 0x20D4u, 0x20ECu, 0x20E0u, 0x2580u, 0x7000u}) gt.masked(offset);
    for (uint32_t offset : {0xE18Cu, 0xE5F4u, 0xE420u, 0xE48Cu}) {
      gt.masked(offset);
      gt.multicast(offset);
    }
    for (uint32_t offset : {0xB118u, 0xB140u}) gt.multicast(offset, true);
    IclFuses f;
    if (read_fuses(gt.rig.uncore, &f) != MemStatus::Ok || decode_topology(device.platform(), f, &topology) != MemStatus::Ok) ok = false;
    steer = steer_topology(topology, f);
    mcr = std::make_unique<intel_mem::IntelMemMcr>(gt.rig.uncore, steer);
    wa = std::make_unique<IntelIclWorkarounds>(gt.rig.uncore, *mcr, device, topology);
  }
  static IclDevice make(uint16_t id, uint8_t revision) {
    IclDevice d;
    (void)identify(0x8086, id, revision, &d);
    return d;
  }
  // An engine with its status page (GGTT 0x10000 + 0x1000 * engine).
  std::unique_ptr<IntelIclEngine> engine(IclEngine e, std::vector<uint32_t>& page, bool vebox = false) {
    page.assign(1024, 0);
    engines.add(engine_info(e).base, &page, vebox);
    IclEngineConfig c;
    c.engine = e;
    c.status_page = ArrayView<uint32_t>(page.data(), page.size());
    c.status_page_ggtt = 0x10000 + 0x1000 * static_cast<uint32_t>(e);
    c.clean_status_page = false;
    c.preempt_timeout_us = 5'000;
    return std::make_unique<IntelIclEngine>(gt.rig.uncore, *wa, device, topology, c);
  }

  IclDevice device;
  drivertest::FakeIntelIclGt gt;
  FakeIntelIclEngines engines;
  IclTopology topology;
  intel_mem::SteerTopology steer;
  std::unique_ptr<intel_mem::IntelMemMcr> mcr;
  std::unique_ptr<IntelIclWorkarounds> wa;
  bool ok = true;
};

struct Image {
  explicit Image(IclEngine e) : words(IntelIclContext::image_bytes(e) / 4, 0xDEADBEEF) {}
  ArrayView<uint32_t> view() { return ArrayView<uint32_t>(words.data(), words.size()); }
  uint32_t state(uint32_t dword) const { return words[1024 + dword]; }
  std::vector<uint32_t> words;
};

IclContextSetup setup_of(IclEngine e, Image& image, uint64_t ggtt, uint32_t id) {
  IclContextSetup s;
  s.engine = e;
  s.image = image.view();
  s.image_ggtt = ggtt;
  s.ring_ggtt = 0x200000;
  s.ring_size = 16 * 1024;
  s.pml4 = 0x12'3456'7000;
  s.software_id = id;
  return s;
}

}  // namespace

static void test_ids() {
  IclContextIds ids;
  std::vector<bool> seen(2048, false);
  for (uint32_t i = 0; i < 2047; ++i) {
    uint32_t id = 0;
    CHECK(ids.allocate(&id));
    CHECK(id != 0 && id <= 0x7FF && !seen[id]);
    seen[id] = true;
  }
  uint32_t id = 0;
  CHECK(!ids.allocate(&id) && ids.count() == 2047);
  CHECK(ids.release(5) && !ids.in_use(5));
  CHECK(ids.allocate(&id) && id == 5);
  CHECK(!ids.release(0) && !ids.release(0x800));
  CHECK(ids.release(9) && !ids.release(9));
  // Threads allocating at once get distinct IDs.
  IclContextIds shared;
  std::vector<uint32_t> got[4];
  std::vector<std::thread> threads;
  for (auto& v : got)
    threads.emplace_back([&shared, &v] {
      for (uint32_t i = 0; i < 400; ++i) {
        uint32_t n = 0;
        if (shared.allocate(&n)) v.push_back(n);
      }
    });
  for (auto& t : threads) t.join();
  std::vector<bool> taken(2048, false);
  uint32_t total = 0;
  for (auto& v : got)
    for (uint32_t n : v) {
      CHECK(!taken[n]);
      taken[n] = true;
      ++total;
    }
  CHECK(total == 1600 && shared.count() == 1600);
}

static void test_descriptor() {
  const IclDevice d = Rig::make(0x8A52, 7);
  uint64_t desc = 0;
  CHECK(context_descriptor(d, IclEngine::Rcs0, 0x5000, 0x123, false, &desc) == MemStatus::Ok);
  CHECK(desc == (1u | (3u << 3) | (1u << 8) | 0x5000u | (uint64_t{0x123} << 37)));
  CHECK(context_descriptor(d, IclEngine::Vcs2, 0x7000, 0x7FF, true, &desc) == MemStatus::Ok);
  CHECK(desc == (1u | (1u << 2) | (3u << 3) | (1u << 8) | 0x7000u | (uint64_t{0x7FF} << 37) | (uint64_t{2} << 48) | (uint64_t{1} << 61)));
  CHECK(context_descriptor(d, IclEngine::Vecs0, 0x9000, 1, false, &desc) == MemStatus::Ok && (desc >> 61) == 2 && ((desc >> 48) & 0x3F) == 0);
  CHECK(context_descriptor(d, IclEngine::Bcs0, 0x9000, 1, false, &desc) == MemStatus::Ok && (desc >> 61) == 3);
  CHECK(context_descriptor(d, IclEngine::Rcs0, 0x5000, 0, false, &desc) == MemStatus::BadArgument);
  CHECK(context_descriptor(d, IclEngine::Rcs0, 0x5000, 0x800, false, &desc) == MemStatus::BadArgument);
  CHECK(context_descriptor(d, IclEngine::Rcs0, 0x5010, 1, false, &desc) == MemStatus::BadArgument);
  CHECK(context_descriptor(d, IclEngine::Rcs0, uint64_t{1} << 32, 1, false, &desc) == MemStatus::BadArgument);
}

static void test_cxt_size() {
  Rig r;
  uint32_t lines = 0;
  r.gt.regs().poke(kCxtSize, (kCxtSizeReset << 16) | (0x66u << 8));
  CHECK(render_context_fits(r.gt.rig.uncore, &lines) == MemStatus::Ok && lines == 0x15E);
  r.gt.regs().poke(kCxtSize, 0);
  CHECK(render_context_fits(r.gt.rig.uncore, &lines) == MemStatus::Invalid);
  r.gt.regs().poke(kCxtSize, (uint32_t{12 * 64} + 1) << 16);   // one line more than 12 pages
  CHECK(render_context_fits(r.gt.rig.uncore, &lines) == MemStatus::Invalid);
  r.gt.regs().poke(kCxtSize, uint32_t{12 * 64} << 16);
  CHECK(render_context_fits(r.gt.rig.uncore, &lines) == MemStatus::Ok);
  r.gt.regs().set_dead(true);
  CHECK(render_context_fits(r.gt.rig.uncore, &lines) == MemStatus::Dead);
}

static void test_render_image() {
  const IclDevice d = Rig::make(0x8A52, 7);
  Image image(IclEngine::Rcs0);
  IntelIclContext c(d);
  IclContextSetup s = setup_of(IclEngine::Rcs0, image, 0x40000, 7);
  s.power_clock_state = 0x80041000;
  CHECK(c.create(s) == MemStatus::Ok);
  CHECK(image.words.size() == 14 * 1024);
  for (uint32_t i = 0; i < 1024; ++i) CHECK(image.words[i] == 0);   // the PPHWSP is cleared
  // 10.2 render table.
  CHECK(image.state(0x00) == 0 && image.state(0x01) == 0x1108101d);
  const uint32_t offsets[] = {0x244, 0x034, 0x030, 0x038, 0x03c, 0x168, 0x140, 0x110, 0x11c, 0x114, 0x118, 0x1c0, 0x1c4, 0x1c8, 0x180};
  for (uint32_t i = 0; i < 15; ++i) CHECK(image.state(0x02 + 2 * i) == kRcs + offsets[i]);
  CHECK(image.state(0x20) == 0 && image.state(0x21) == 0x11081011);
  const uint32_t second[] = {0x3a8, 0x28c, 0x288, 0x284, 0x280, 0x27c, 0x278, 0x274, 0x270};
  for (uint32_t i = 0; i < 9; ++i) CHECK(image.state(0x22 + 2 * i) == kRcs + second[i]);
  CHECK(image.state(0x34) == 0x11081001 && image.state(0x35) == kRcs + 0x1b0);
  for (uint32_t i = 0x37; i <= 0x40; ++i) CHECK(image.state(i) == 0);
  CHECK(image.state(0x41) == 0x11080001 && image.state(0x42) == kRcs + 0x0c8);
  CHECK(image.state(0x44) == 0x05000001);
  // Initial values.
  CHECK(image.state(0x03) == 0x00090009 && c.context_control() == 0x00090009);
  CHECK(image.state(0x05) == 0 && image.state(0x07) == 0);
  CHECK(image.state(0x09) == 0x200000 && image.state(0x0b) == ((16 * 1024 - 4096) | 1));
  CHECK(image.state(0x11) == 0 && image.state(0x19) == 0 && image.state(0x1b) == 0 && image.state(0x1d) == 0);
  CHECK(image.state(0x23) == 0);   // CTX_TIMESTAMP
  CHECK(image.state(0x25) == 0 && image.state(0x27) == 0 && image.state(0x29) == 0 && image.state(0x2b) == 0);
  CHECK(image.state(0x2d) == 0 && image.state(0x2f) == 0);
  CHECK(image.state(0x31) == 0x12 && image.state(0x33) == 0x34567000);   // PDP0 upper, lower
  CHECK(image.state(0x43) == 0x80041000);
  CHECK(c.sequence_ggtt() == 0x40000 + 0x100 && c.first_request());
}

static void test_other_image() {
  const IclDevice d = Rig::make(0x8A52, 7);
  for (IclEngine e : {IclEngine::Bcs0, IclEngine::Vcs0, IclEngine::Vcs2, IclEngine::Vecs0}) {
    Image image(e);
    IntelIclContext c(d);
    CHECK(c.create(setup_of(e, image, 0x80000, 3)) == MemStatus::Ok);
    CHECK(image.words.size() == 2 * 1024);
    const uint32_t base = engine_info(e).base;
    CHECK(image.state(0x01) == 0x1108101b);
    const uint32_t first[] = {0x244, 0x034, 0x030, 0x038, 0x03c, 0x168, 0x140, 0x110, 0x11c, 0x114, 0x118, 0x1c0, 0x1c4, 0x1c8};
    for (uint32_t i = 0; i < 14; ++i) CHECK(image.state(0x02 + 2 * i) == base + first[i]);
    CHECK(image.state(0x1e) == 0 && image.state(0x20) == 0);
    CHECK(image.state(0x21) == 0x11081011 && image.state(0x22) == base + 0x3a8 && image.state(0x32) == base + 0x270);
    CHECK(image.state(0x41) == 0x11081001 && image.state(0x42) == base + 0x200);
    CHECK(image.state(0x51) == 0x11081057);
    const uint32_t third[] = {0x028, 0x09c, 0x0c0, 0x178, 0x17c, 0x358, 0x170, 0x150, 0x154, 0x158, 0x41c};
    for (uint32_t i = 0; i < 11; ++i) CHECK(image.state(0x52 + 2 * i) == base + third[i]);
    for (uint32_t i = 0; i < 32; ++i) CHECK(image.state(0x68 + 2 * i) == base + 0x600 + 4 * i);
    CHECK(image.state(0xa8) == base + 0x068 && image.state(0xaa) == 0x05000001);
    CHECK(image.state(0x03) == 0x00090009 && image.state(0x55) == 0x01000000 && image.state(0x65) == 0);
    CHECK(image.state(0x31) == 0x12 && image.state(0x33) == 0x34567000);
  }
  // Refusals.
  Image image(IclEngine::Bcs0);
  IntelIclContext c(d);
  IclContextSetup s = setup_of(IclEngine::Bcs0, image, 0x80000, 3);
  s.power_clock_state = 1;   // render only
  CHECK(c.create(s) == MemStatus::BadArgument);
  s = setup_of(IclEngine::Bcs0, image, 0x80000, 0);
  CHECK(c.create(s) == MemStatus::BadArgument);
  s = setup_of(IclEngine::Bcs0, image, 0x80000, 1);
  s.ring_size = 12 * 1024;   // not a power of two
  CHECK(c.create(s) == MemStatus::BadArgument);
  s.ring_size = 4096;
  s.pml4 = uint64_t{1} << 39;
  CHECK(c.create(s) == MemStatus::BadArgument);
  s.pml4 = 0x1000;
  s.image = image.view().first(1024);   // too small
  CHECK(c.create(s) == MemStatus::BadArgument);
  CHECK(!c.created());
  uint64_t desc = 0;
  CHECK(c.prepare_submission(0x40, &desc) == MemStatus::NotReady);
}

static void test_tail_rules() {
  const IclDevice d = Rig::make(0x8A52, 7);
  Image image(IclEngine::Vcs0);
  IntelIclContext c(d);
  CHECK(c.create(setup_of(IclEngine::Vcs0, image, 0x80000, 9)) == MemStatus::Ok);
  uint64_t desc = 0;
  CHECK(c.prepare_submission(0x40, &desc) == MemStatus::Ok && (desc & 4) == 0 && image.state(0x07) == 0x40);
  CHECK(c.prepare_submission(0x40, &desc) == MemStatus::BadArgument);   // the same tail again
  CHECK(c.prepare_submission(0x80, &desc) == MemStatus::Ok && (desc & 4) == 0 && image.state(0x07) == 0x80);
  CHECK(c.prepare_submission(0x20, &desc) == MemStatus::Ok && (desc & 4) != 0);   // moved back: force restore
  CHECK(c.prepare_submission(0x24, &desc) == MemStatus::BadArgument);   // not 8-byte aligned
  CHECK(c.prepare_submission(16 * 1024, &desc) == MemStatus::BadArgument);
  CHECK(c.prepare_submission(0x60, &desc) == MemStatus::Ok && (desc & 4) == 0);
  c.submission_failed();
  CHECK(c.prepare_submission(0x60, &desc) == MemStatus::Ok && (desc & 4) != 0);   // the retry reloads the context
  // Repair after a reset: HEAD = TAIL = the next request, the next submission forces a restore.
  CHECK(c.repair(0x100, ConstByteView()) == MemStatus::Ok);
  CHECK(image.state(0x05) == 0x100 && image.state(0x07) == 0x100);
  CHECK(c.prepare_submission(0x100, &desc) == MemStatus::BadArgument);   // nothing to run
  CHECK(c.prepare_submission(0x180, &desc) == MemStatus::Ok && (desc & 4) != 0);
  CHECK(c.repair(0x104, ConstByteView()) == MemStatus::BadArgument);
}

static void test_golden() {
  const IclDevice d = Rig::make(0x8A52, 7);
  Image first(IclEngine::Rcs0);
  IntelIclContext c(d);
  CHECK(c.create(setup_of(IclEngine::Rcs0, first, 0x40000, 1)) == MemStatus::Ok);
  // The hardware saved the engine state after the default-image request.
  for (uint32_t i = 0x100; i < 13 * 1024; ++i) first.words[1024 + i] = 0xA0000000u + i;
  drivertest::DmaArena arena;
  intel_mem::IntelMemGoldenContext golden(arena);
  CHECK(golden.capture(c.logical()) == MemStatus::Ok && golden.bytes().size() == 13 * 4096);
  Image next(IclEngine::Rcs0);
  IntelIclContext n(d);
  CHECK(n.create_from_golden(setup_of(IclEngine::Rcs0, next, 0x80000, 2), golden.bytes()) == MemStatus::Ok);
  CHECK(next.state(0x03) == 0x00090008 && next.state(0x09) == 0x200000 && next.state(0x33) == 0x34567000);
  CHECK(next.state(0x200) == 0xA0000200u && n.first_request());
  // Repair from the default image keeps the sequence number in the status page.
  next.words[kPphwspSequenceDword] = 77;
  next.words[1024 + 0x200] = 0xBAD;
  CHECK(n.repair(0x40, golden.bytes()) == MemStatus::Ok);
  CHECK(n.completed_sequence() == 77 && next.state(0x200) == 0xA0000200u && next.state(0x05) == 0x40);
  CHECK(n.repair(0x40, ConstByteView(golden.bytes().data(), 100)) == MemStatus::BadArgument);
}

static void test_request_render() {
  Rig r;
  IclRequest q;
  q.engine = IclEngine::Rcs0;
  q.batch = 0x1'0000'1000;
  q.context_workarounds = true;
  q.sequence = 42;
  q.sequence_ggtt = 0x40100;
  q.preempt_ggtt = 0x100C8;
  std::vector<uint32_t> ring(512, 0x5A5A5A5A);
  intel_mem::IntelMemCommandWriter w(ArrayView<uint32_t>(ring.data(), ring.size()));
  CHECK(emit_request(r.device, r.wa.get(), q, w) == MemStatus::Ok);
  CHECK(w.count() == request_dwords(r.device, q) && (w.count() & 1) == 0);
  uint32_t at = IntelIclWorkarounds::context_workaround_dwords(r.device);
  // The block itself (checked in IntelIclWorkaroundsTest) starts with the invalidate.
  CHECK(ring[0] == 0x7a000004 && ring[1] == render_invalidate_flags());
  using namespace intel_mem::cmd;
  const uint32_t expected[] = {
      0x7a000004, render_invalidate_flags(), 0xD0, 0, 0, 0,                       // invalidate
      0x04000001, 0x18800101, 0x00001000, 0x1, 0x04000000, 0,                     // arbitration on, batch (PPGTT), off, noop
      0x7a000004, render_flush_flags(), 0xD0, 0, 0, 0,                            // flush
      0x7a000004, kPipeControlCsStall | kPipeControlTlbInvalidate | kPipeControlTileCacheFlush | kPipeControlRenderTargetCacheFlush |
                      kPipeControlDepthCacheFlush | kPipeControlDcFlushEnable, 0, 0, 0, 0,
      0x7a000004, kPipeControlFlushEnable | kPipeControlCsStall | kPipeControlQwWrite | (1u << 24), 0x40100, 0, 42, 0,
      0x01000000, 0x04000001, 0x02800000,                                          // user interrupt, arbitration on, check
      0x0e000000 | (1u << 22) | (1u << 15) | (4u << 12) | 2, 0, 0x100C8, 0,        // busy-wait: poll, GGTT, equal 0
      0, 0x02800000, 0};
  for (uint32_t i = 0; i < sizeof(expected) / 4; ++i) CHECK(ring[at + i] == expected[i]);
  at += sizeof(expected) / 4;
  CHECK(at == w.count() || (at + 1 == w.count() && ring[at] == 0));
  // No room: nothing written.
  std::vector<uint32_t> small(20, 0x5A5A5A5A);
  intel_mem::IntelMemCommandWriter ws(ArrayView<uint32_t>(small.data(), small.size()));
  CHECK(emit_request(r.device, r.wa.get(), q, ws) == MemStatus::NoSpace && ws.count() == 0 && small[0] == 0x5A5A5A5A);
  // Refusals.
  intel_mem::IntelMemCommandWriter w2(ArrayView<uint32_t>(ring.data(), ring.size()));
  IclRequest bad = q;
  bad.sequence_ggtt = 0x40104;
  CHECK(emit_request(r.device, r.wa.get(), bad, w2) == MemStatus::BadArgument);
  bad = q;
  CHECK(emit_request(r.device, nullptr, bad, w2) == MemStatus::BadArgument);
  bad.context_workarounds = false;
  bad.batch = uint64_t{1} << 48;   // past Ice Lake's 48 bits
  CHECK(emit_request(r.device, nullptr, bad, w2) == MemStatus::BadArgument);
  const IclDevice ehl = Rig::make(0x4571, 1);
  bad.batch = uint64_t{1} << 36;   // Elkhart Lake: 36 bits
  CHECK(emit_request(ehl, nullptr, bad, w2) == MemStatus::BadArgument);
  bad.batch = 0x1000;
  bad.engine = IclEngine::Bcs0;
  bad.context_workarounds = true;
  CHECK(emit_request(r.device, r.wa.get(), bad, w2) == MemStatus::BadArgument);
  CHECK(w2.count() == 0);
}

static void test_request_other() {
  const IclDevice d = Rig::make(0x8A52, 7);
  for (IclEngine e : {IclEngine::Vcs0, IclEngine::Bcs0}) {
    IclRequest q;
    q.engine = e;
    q.batch = 0x3000;
    q.sequence = 5;
    q.sequence_ggtt = 0x80100;
    q.preempt_ggtt = 0x120C8;
    std::vector<uint32_t> ring(64, 0x5A5A5A5A);
    intel_mem::IntelMemCommandWriter w(ArrayView<uint32_t>(ring.data(), ring.size()));
    CHECK(emit_request(d, nullptr, q, w) == MemStatus::Ok && w.count() == request_dwords(d, q));
    const uint32_t bsd = e == IclEngine::Vcs0 ? (1u << 7) : 0u;
    const uint32_t expected[] = {
        0x13000002 | (1u << 18) | (1u << 21) | (1u << 14) | bsd, 0xD0, 0, 0,   // MI_FLUSH_DW (4 dwords, length 2): TLB invalidate, scratch
        0x04000001, 0x18800101, 0x3000, 0, 0x04000000, 0,
        0x13000002 | (1u << 14), 0x80100 | 4u, 0, 5,                            // MI_FLUSH_DW: the sequence number, GGTT
        0x01000000, 0x04000001, 0x02800000, 0x0e40c002, 0, 0x120C8, 0, 0, 0x02800000, 0};
    for (uint32_t i = 0; i < sizeof(expected) / 4; ++i) {
      if (ring[i] != expected[i]) printf("dword %u: %#x expected %#x\n", i, ring[i], expected[i]);
      CHECK(ring[i] == expected[i]);
    }
    CHECK(w.count() == sizeof(expected) / 4);
  }
  // The default-image request: the block and the breadcrumb, no batch.
  Rig r;
  IclRequest g;
  g.has_batch = false;
  g.context_workarounds = true;
  g.sequence = 1;
  g.sequence_ggtt = 0x40100;
  g.preempt_ggtt = 0x100C8;
  std::vector<uint32_t> ring(256, 0);
  intel_mem::IntelMemCommandWriter w(ArrayView<uint32_t>(ring.data(), ring.size()));
  CHECK(emit_request(r.device, r.wa.get(), g, w) == MemStatus::Ok && w.count() == request_dwords(r.device, g));
  const uint32_t block = IntelIclWorkarounds::context_workaround_dwords(r.device);
  CHECK(ring[block] == 0x7a000004 && ring[block + 6] == 0x7a000004 && ring[block + 12] == 0x01000000);
}

static void test_start() {
  Rig r;
  CHECK(r.ok);
  std::vector<uint32_t> page;
  auto engine = r.engine(IclEngine::Rcs0, page);
  for (uint32_t& d : page) d = 0x12345678;
  r.gt.regs().clear_log();
  uint32_t esr = 0xFFFF;
  r.gt.regs().poke(kRcs + 0xB8, 0);
  CHECK(engine->start(false, &esr) == MemStatus::Ok && esr == 0 && engine->started());
  CHECK(r.gt.regs().wrote_in_order({{0xC800, 0x5}, {0xC8FC, 0x37}, {kRcs + 0x98, 0xFFFFFFFF}, {kRcs + 0x29C, 0x00080008},
                                    {kRcs + 0x9C, 0x01000000}, {kRcs + 0x80, 0x10000}, {kRcs + 0xB4, 0xFFFFFFFF},
                                    {kRcs + 0xB0, 0xFFFFFFFF}, {kRcs + 0xB4, 0xFFFFFFFE}, {kRcs + 0x3A0, 0xFFFF0B0B},
                                    {kRcs + 0x3A0, 0xFFFF0B0B}, {kRcs + 0x3A0, 0xFFFF0B0B}, {0x2090, (1u << 21) | (1u << 5)},
                                    {kRcs + 0x4D0, 0xE194}}));
  // The CSB pointer: written, read, written again (10.5) after the status page was reset.
  const auto acc = r.gt.regs().accesses();
  int last_write = -1, read_after = -1, again = -1;
  for (int i = 0; i < static_cast<int>(acc.size()); ++i) {
    if (acc[i].offset != kRcs + 0x3A0) continue;
    if (acc[i].write && read_after < 0) last_write = i;
    else if (!acc[i].write && last_write >= 0 && read_after < 0) read_after = i;
    else if (acc[i].write && read_after >= 0 && again < 0) again = i;
  }
  CHECK(last_write >= 0 && read_after > last_write && again > read_after);
  for (uint32_t i = 0; i < 24; ++i) CHECK(page[0x10 + i] == 0xFFFFFFFF);
  CHECK(page[0x2F] == 11);
  // ESR read before EMR's last write.
  CHECK(r.gt.regs().read_count(kRcs + 0xB8) >= 1);
  // After a reset: no MOCS (15.5 step 6 runs 7.4 steps 2 to 8).
  r.gt.regs().clear_log();
  CHECK(engine->start(true) == MemStatus::Ok);
  CHECK(r.gt.regs().writes_to(0xC800).empty() && !r.gt.regs().writes_to(kRcs + 0x29C).empty());
  // The VEBOX's table and whitelist.
  std::vector<uint32_t> vpage;
  auto vecs = r.engine(IclEngine::Vecs0, vpage, true);
  CHECK(vecs->start(false) == MemStatus::Ok);
  CHECK(r.gt.regs().peek(0xCB00) == 0x5 && r.gt.regs().peek(kVecs + 0x80) == 0x10000 + 0x4000);
  CHECK(r.gt.regs().peek(kVecs + 0x4D0) == kVecs + 0x3A8 + (1u << 28));
  CHECK(r.gt.regs().violations().empty());
}

static void test_start_failures() {
  {
    Rig r(0x8A52, 7, 1u << 2);   // VCS2 fused off
    std::vector<uint32_t> page;
    auto e = r.engine(IclEngine::Vcs2, page);
    CHECK(e->start(false) == MemStatus::Unsupported);
  }
  {
    Rig r;
    std::vector<uint32_t> page;
    auto e = r.engine(IclEngine::Bcs0, page);
    r.gt.regs().set_dead(true);
    CHECK(e->start(false) != MemStatus::Ok && !e->started());
  }
  {
    Rig r;
    std::vector<uint32_t> page;
    auto e = r.engine(IclEngine::Bcs0, page);
    r.gt.wedge(intel_mem::Domain::Render);
    CHECK(e->start(false) == MemStatus::NoWake && !e->started());
  }
  {
    Rig r;
    std::vector<uint32_t> page(16, 0);
    r.engines.add(kBcs, &page);
    IclEngineConfig c;
    c.engine = IclEngine::Bcs0;
    c.status_page = ArrayView<uint32_t>(page.data(), page.size());   // too short
    c.status_page_ggtt = 0x10000;
    IntelIclEngine e(r.gt.rig.uncore, *r.wa, r.device, r.topology, c);
    CHECK(e.start(false) == MemStatus::BadArgument);
  }
}

static void test_submission() {
  Rig r;
  std::vector<uint32_t> page;
  auto engine = r.engine(IclEngine::Vcs0, page);
  CHECK(engine->start(false) == MemStatus::Ok);
  Image ia(IclEngine::Vcs0), ib(IclEngine::Vcs0), ic(IclEngine::Bcs0);
  IntelIclContext a(r.device), b(r.device), other(r.device);
  CHECK(a.create(setup_of(IclEngine::Vcs0, ia, 0x80000, 1)) == MemStatus::Ok);
  CHECK(b.create(setup_of(IclEngine::Vcs0, ib, 0x90000, 2)) == MemStatus::Ok);
  CHECK(other.create(setup_of(IclEngine::Bcs0, ic, 0xA0000, 3)) == MemStatus::Ok);
  // One element: element 1 written as 0, then the load.
  r.gt.regs().clear_log();
  IclElement one[] = {{&a, 0x40, 11}};
  CHECK(engine->submit(one) == MemStatus::Ok);
  CHECK(r.gt.regs().wrote_exactly({{kVcs0 + 0x510, 0x80000 | 0x119}, {kVcs0 + 0x514, (1u << 5) | (1u << 29)}, {kVcs0 + 0x518, 0},
                                   {kVcs0 + 0x51C, 0}, {kVcs0 + 0x550, 1}}));
  uint64_t desc_a = 0;
  CHECK(context_descriptor(r.device, IclEngine::Vcs0, 0x80000, 1, false, &desc_a) == MemStatus::Ok);
  CHECK(r.engines.last_load(kVcs0).element0 == desc_a && r.engines.last_load(kVcs0).element1 == 0);
  // Not acknowledged: another context must wait; the same context with a larger tail is a lite restore.
  IclElement two[] = {{&b, 0x40, 12}};
  CHECK(engine->submit(two) == MemStatus::Busy);
  IclElement lite[] = {{&a, 0x80, 11}};
  CHECK(engine->submit(lite) == MemStatus::Ok && r.engines.loads(kVcs0) == 2 && ia.state(0x07) == 0x80);
  // Acknowledge, then complete.
  r.engines.promote(kVcs0);
  intel_mem::ExeclistEvent events[8];
  uint32_t n = 0;
  CHECK(engine->process_csb(events, &n) == MemStatus::Ok && n == 1 && events[0].kind == intel_mem::ExeclistEventKind::Promoted &&
        events[0].tag == 11);
  r.engines.complete(kVcs0, desc_a, true);
  CHECK(engine->process_csb(events, &n) == MemStatus::Ok && n == 2);
  CHECK(events[0].kind == intel_mem::ExeclistEventKind::SwitchedOut && events[0].completed && events[0].tag == 11);
  CHECK(events[1].kind == intel_mem::ExeclistEventKind::Idle);
  CHECK(engine->process_csb(events, &n) == MemStatus::Ok && n == 0);
  // Two elements; element 0 completes and the hardware switches to element 1 by itself.
  IclElement pair[] = {{&a, 0xC0, 21}, {&b, 0x40, 22}};
  CHECK(engine->submit(pair) == MemStatus::Ok);
  const auto load = r.engines.last_load(kVcs0);
  CHECK((load.element1 >> 37 & 0x7FF) == 2 && (load.element0 >> 37 & 0x7FF) == 1);
  r.engines.promote(kVcs0);
  CHECK(engine->process_csb(events, &n) == MemStatus::Ok && n == 1);
  r.engines.complete(kVcs0, load.element0, false);
  r.engines.complete(kVcs0, load.element1, true);
  CHECK(engine->process_csb(events, &n) == MemStatus::Ok && n == 3 && events[0].tag == 21 && events[1].tag == 22 &&
        events[2].kind == intel_mem::ExeclistEventKind::Idle);
  // Refusals.
  IclElement same[] = {{&a, 0x100, 1}, {&a, 0x108, 2}};
  CHECK(engine->submit(same) == MemStatus::BadArgument);
  IclElement wrong[] = {{&other, 0x40, 1}};
  CHECK(engine->submit(wrong) == MemStatus::BadArgument);
  IclElement again[] = {{&a, 0xC0, 1}};   // the tail it already had
  CHECK(engine->submit(again) == MemStatus::BadArgument);
  CHECK(engine->submit(ArrayView<const IclElement>()) == MemStatus::BadArgument);
  // The CSB reset forgets everything; the status page copy is reset as well.
  CHECK(engine->submit(two) == MemStatus::BadArgument);   // b's tail 0x40 was submitted already
  IclElement b2[] = {{&b, 0x80, 30}};
  CHECK(engine->submit(b2) == MemStatus::Ok);
  r.engines.reset_pointer(kVcs0);
  CHECK(engine->reset_csb() == MemStatus::Ok && page[0x2F] == 11 && !engine->execlist().pending());
  IclElement a2[] = {{&a, 0x100, 31}};
  CHECK(engine->submit(a2) == MemStatus::Ok);
  CHECK(r.gt.regs().violations().empty());
}

static void test_preemption() {
  Rig r;
  std::vector<uint32_t> page;
  auto engine = r.engine(IclEngine::Rcs0, page);
  CHECK(engine->start(false) == MemStatus::Ok);
  CHECK(engine->preempt_ggtt() == 0x10000 + 0x32 * 4);
  Image ia(IclEngine::Rcs0), ib(IclEngine::Rcs0);
  IntelIclContext a(r.device), b(r.device);
  CHECK(a.create(setup_of(IclEngine::Rcs0, ia, 0x40000, 1)) == MemStatus::Ok);
  CHECK(b.create(setup_of(IclEngine::Rcs0, ib, 0x80000, 2)) == MemStatus::Ok);
  IclElement first[] = {{&a, 0x40, 1}};
  CHECK(engine->submit(first) == MemStatus::Ok);
  r.engines.promote(kRcs);
  intel_mem::ExeclistEvent events[8];
  uint32_t n = 0;
  CHECK(engine->process_csb(events, &n) == MemStatus::Ok && n == 1);
  // b preempts a; the busy-wait flag holds the engine until the switch is acknowledged.
  IclElement order[] = {{&b, 0x40, 2}, {&a, 0x80, 1}};
  CHECK(engine->preempt(order, 1000) == MemStatus::Ok && page[0x32] == 1);
  CHECK(!engine->preempt_timed_out(1000 + 4'999) && engine->preempt_timed_out(1000 + 5'000));
  r.engines.preempted(kRcs);
  CHECK(engine->process_csb(events, &n) == MemStatus::Ok && page[0x32] == 0 && !engine->preempt_timed_out(1'000'000));
  bool promoted = false, a_out = false;
  for (uint32_t i = 0; i < n; ++i) {
    promoted = promoted || (events[i].kind == intel_mem::ExeclistEventKind::Promoted && events[i].tag == 2);
    a_out = a_out || (events[i].kind == intel_mem::ExeclistEventKind::SwitchedOut && events[i].tag == 1);
  }
  CHECK(promoted && !a_out);   // a stays on the hardware as element 1
  // A preemption that is never acknowledged times out (the caller then resets the engine).
  IclElement back[] = {{&a, 0xC0, 1}};
  CHECK(engine->preempt(back, 2000) == MemStatus::Ok && engine->preempt_timed_out(7000));
  CHECK(engine->reset_csb() == MemStatus::Ok && page[0x32] == 0 && !engine->preempt_timed_out(9000));
}

// 15.5 step 1 as the stop of an engine: MI_MODE STOP_RING, then the idle bit; the engine no longer counts as started.
static void test_stop() {
  Rig r;
  std::vector<uint32_t> page;
  auto engine = r.engine(IclEngine::Bcs0, page);
  CHECK(engine->start(false) == MemStatus::Ok && engine->started());
  r.gt.regs().clear_log();
  CHECK(engine->stop() == MemStatus::Ok && !engine->started());
  const auto mode = r.gt.regs().writes_to(kBcs + 0x9C);
  CHECK(mode.size() == 1 && mode[0] == 0x01000100);
  // An engine that never reports idle: Timeout after IntelIclEngine::kStopTimeoutUs, still not started.
  CHECK(engine->start(false) == MemStatus::Ok);
  r.engines.engine(kBcs).never_idle = true;
  const uint64_t before = r.gt.rig.time.now_us();
  CHECK(engine->stop() == MemStatus::Timeout && !engine->started());
  CHECK(r.gt.rig.time.now_us() - before >= IntelIclEngine::kStopTimeoutUs);
  // An engine the topology does not have, and a device that answers all-ones.
  std::vector<uint32_t> vcs_page;
  Rig fused(0x8A52, 7, 0x4);   // VCS2 fused off
  auto vcs2 = fused.engine(IclEngine::Vcs2, vcs_page);
  CHECK(vcs2->stop() == MemStatus::Unsupported);
  r.engines.engine(kBcs).never_idle = false;
  r.gt.regs().set_dead(true);
  CHECK(engine->stop() == MemStatus::Dead);
}

int main() {
  test_ids();
  test_descriptor();
  test_cxt_size();
  test_render_image();
  test_other_image();
  test_tail_rules();
  test_golden();
  test_request_render();
  test_request_other();
  test_start();
  test_start_failures();
  test_submission();
  test_preemption();
  test_stop();
  if (g_failed) {
    printf("IntelIclEngineTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelIclEngineTest: all passed\n");
  return 0;
}
