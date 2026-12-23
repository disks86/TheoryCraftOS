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

// Hang detection and reset with recovery of docs/Hardware/Intel/Gen8Broadwell.md 15.4 on the GT register model: the fault decode, the
// stop of step 1 (exact write, the 1 ms + 100 ms wait, HEAD == TAIL), the engine reset sequence in its order (STOP_RING, the RESET_CTL
// request, GDRST twice, the release, RING_FAULT and EIR, execlists enabled again), the guilty context cancelled and rebuilt and an
// innocent one replayed with force restore, a full reset with the GT setup again, the escalation of an engine reset whose engine never
// gets ready, a GDRST that never clears, a dead device, a missing rebuild, and the detection (busy within the deadline, overdue with ACTHD
// still, overdue with ACTHD moving, a completion moving the deadline, idle).
//
// Model of the reset hardware (from 5.1, 5.5 and 15.4): MI_MODE reports MODE_IDLE as soon as STOP_RING is written (unless the test makes
// the streamer hang); RESET_CTL sets "ready" when the request bit is written and clears it with the request (unless the engine is made
// never ready); GDRST clears its bits on the next read (unless made stuck).
#include <stdio.h>
#include <memory>
#include <vector>
#include "FakeIntelGen8Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8ContextImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Reset.hpp"

using namespace hardware::intel_gen8;
using namespace hardware::intel_mem;
using drivertest::IntelGen8Rig;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kSeqnoDword = 0x40;
constexpr uint32_t kGdrst = 0x941c;
constexpr uint32_t kRingFault = 0x4094;
constexpr uint32_t kIdleToActive = 1u << 0;
constexpr uint32_t kDescBase = 0x1u | (3u << 3) | (1u << 5) | (1u << 8);
constexpr uint32_t kForceRestore = 1u << 2;

uint32_t base_of(Gen8Engine e) { return gen8_engine_info(e).base; }

struct TestContext {
  TestContext(IntelGen8Rig& rig, Gen8Engine engine, uint32_t index, uint32_t ring_bytes)
      : ring_memory(ring_bytes / 4, 0), timeline(1024, 0), image_writer(rig.info, rig.device) {
    params.engine = engine;
    params.image_ggtt = 0x100000 + uint64_t{index} * 0x40000;
    params.ring_ggtt = 0x800000 + uint64_t{index} * 0x200000;
    params.ring_size = ring_bytes;
    params.pml4 = 0x5000000 + uint64_t{index} * 0x1000;
    uint32_t bytes = 0;
    ok = IntelGen8ContextImage::image_bytes(rig.device, engine, &bytes) == MemStatus::Ok;
    image.assign(bytes / 4, 0);
    ok = ok && image_writer.create(params, ArrayView<uint32_t>(image.data(), image.size())) == MemStatus::Ok;
    ok = ok && ring.init(ArrayView<uint32_t>(ring_memory.data(), ring_memory.size()), params.ring_ggtt, rig.device, false) == MemStatus::Ok;
    Gen8SchedContextConfig c;
    c.ring = &ring;
    c.image = &image_writer.logical();
    c.lrca = params.image_ggtt;
    c.timeline = ArrayView<uint32_t>(timeline.data(), timeline.size());
    c.seqno_dword = kSeqnoDword;
    c.seqno_ggtt = static_cast<uint32_t>(0x40000000 + index * 0x1000 + kSeqnoDword * 4);
    sched = std::make_unique<Gen8SchedContext>(c);
  }
  // RING_HEAD and RING_TAIL as the image holds them (the dword after the register address).
  uint32_t image_value(uint32_t reg) const {
    ArrayView<uint32_t> s = image_writer.logical().register_state();
    for (uint32_t i = 0; i + 1 < s.size(); ++i)
      if (s[i] == reg) return s[i + 1];
    return 0xFFFFFFFFu;
  }
  void complete(uint32_t seqno) { __atomic_store_n(&timeline[kSeqnoDword], seqno, __ATOMIC_RELEASE); }

  bool ok = false;
  Gen8ContextParams params;
  std::vector<uint32_t> ring_memory;
  std::vector<uint32_t> timeline;
  std::vector<uint32_t> image;
  IntelGen8ContextImage image_writer;
  IntelMemRing ring;
  std::unique_ptr<Gen8SchedContext> sched;
};

struct Engine {
  Engine(IntelGen8Rig& r, Gen8Engine e, uint32_t hwsp)
      : rig(r), which(e), page(1024, 0), execlists(rig.uncore, gen8_execlist_config(e, ArrayView<uint32_t>(page.data(), page.size()), hwsp)),
        scheduler(execlists, rig.info, rig.device, e, hwsp) {
    Gen8EngineEnable en;
    ok = gen8_enable_execlists(execlists, rig.uncore, e, &en) == MemStatus::Ok;
  }
  void csb(uint32_t low, uint32_t high) {
    write = (write + 1) % 6;
    page[0x10 + 2 * write] = low;
    page[0x11 + 2 * write] = high;
    page[0x1f] = write;
  }
  std::vector<uint64_t> elsp() const { return rig.gt.regs.writes_to(base_of(which) + 0x230); }

  IntelGen8Rig& rig;
  Gen8Engine which;
  std::vector<uint32_t> page;
  IntelMemExeclistEngine execlists;
  IntelGen8Scheduler scheduler;
  uint32_t write = 5;
  bool ok = false;
};

// The reset registers of the model.
struct ResetModel {
  explicit ResetModel(IntelGen8Rig& rig) : regs(rig.gt.regs) {
    for (uint32_t i = 0; i < kGen8EngineCount; ++i) {
      const Gen8Engine e = static_cast<Gen8Engine>(i);
      const uint32_t base = base_of(e);
      regs.define(base + 0x9c).on_write([this, base, i](uint64_t v) {
        const uint32_t value = static_cast<uint32_t>(v);
        if ((value >> 16) & 0x100u) {
          const bool stop = (value & 0x100u) != 0;
          regs.poke_bits(base + 0x9c, stop && !hung_stop[i] ? 0x200u : 0u, stop ? 0u : 0x200u);
        }
      });
      regs.define(base + 0xd0).on_write([this, base, i](uint64_t v) {
        const uint32_t value = static_cast<uint32_t>(v);
        if ((value >> 16) & 1u) {
          const bool request = (value & 1u) != 0;
          regs.poke(base + 0xd0, request && !never_ready[i] ? 0x3u : (request ? 0x1u : 0u));
        }
      });
      regs.define(base + 0xb0).write_one_to_clear();   // EIR
    }
    regs.define(kGdrst).on_read([this](uint64_t v) -> uint64_t { return stuck ? v : 0; });
  }
  drivertest::RegisterModel& regs;
  bool hung_stop[kGen8EngineCount] = {};
  bool never_ready[kGen8EngineCount] = {};
  bool stuck = false;
};

struct Rebuilder final : IGen8ContextRebuild {
  MemStatus rebuild(Gen8SchedContext& ctx) override {
    ++calls;
    last = &ctx;
    if (target == nullptr) return MemStatus::Ok;
    return target->image_writer.create(target->params, ArrayView<uint32_t>(target->image.data(), target->image.size()));
  }
  TestContext* target = nullptr;
  Gen8SchedContext* last = nullptr;
  uint32_t calls = 0;
};

ResetConfig reset_config(const IntelGen8Rig& rig) {
  const Gen8EngineClasses c = gen8_engine_classes(gen8_engines(rig.info));
  ResetConfig rc;
  rc.engines.render = c.render;
  rc.engines.video = c.video;
  rc.engines.video_enhance = c.video_enhance;
  rc.engines.copy = c.copy;
  return rc;
}

size_t index_of(const std::vector<drivertest::RegisterModel::Write>& w, uint64_t offset, uint64_t value, size_t from = 0) {
  for (size_t i = from; i < w.size(); ++i)
    if (w[i].offset == offset && w[i].value == value) return i;
  return SIZE_MAX;
}

void test_fault_decode() {
  // Engine 3, source 0x5a, type 2, valid; address bits 47:44 = 0xa, 43:12 = 0x12345678; GGTT.
  const uint32_t ring_fault = (3u << 12) | (0x5au << 3) | (2u << 1) | 1u;
  const Gen8Fault f = gen8_decode_fault(ring_fault, 0x12345678, 0x1a);
  CHECK(f.valid && f.engine_id == 3 && f.source == 0x5a && f.type == 2 && f.ggtt);
  CHECK(f.address == ((uint64_t{0xa} << 44) | (uint64_t{0x12345678} << 12)));
  const Gen8Fault g = gen8_decode_fault(0, 0xffffffffu, 0xf);
  CHECK(!g.valid && !g.ggtt && g.address == 0x0000fffffffff000ull);
}

void test_stop() {
  IntelGen8Rig rig(0x1616);
  ResetModel model(rig);
  IntelMemReset reset(rig.uncore, reset_config(rig));
  Gen8RecoveryParts parts;
  parts.reset = &reset;
  IntelGen8Recovery rec(rig.uncore, rig.info, parts);
  bool timed_out = true, by_head = true;
  CHECK(rec.stop_engine(Gen8Engine::Rcs, &timed_out, &by_head) == MemStatus::Ok && !timed_out && !by_head);
  CHECK(rig.gt.regs.writes_to(0x209c) == std::vector<uint64_t>{0x01000100});
  CHECK(rig.gt.regs.read_count(0x209c) >= 2);   // the poll and the posting read

  // MODE_IDLE never comes, HEAD != TAIL: timed out after 1 ms of busy polling and the 100 ms stop timeout.
  model.hung_stop[static_cast<uint32_t>(Gen8Engine::Bcs)] = true;
  rig.gt.regs.poke(0x22034, 0x100);
  rig.gt.regs.poke(0x22030, 0x200);
  const uint64_t before = rig.time.total_delay_us();
  CHECK(rec.stop_engine(Gen8Engine::Bcs, &timed_out, &by_head) == MemStatus::Ok && timed_out && !by_head);
  CHECK(rig.time.total_delay_us() - before >= IntelGen8Recovery::kStopBusyUs + IntelGen8Recovery::kStopTimeoutUs);
  // The same with HEAD == TAIL (the wrap count in HEAD's bits 31:21 does not count): stopped.
  rig.gt.regs.poke(0x22034, 0x00600200);
  CHECK(rec.stop_engine(Gen8Engine::Bcs, &timed_out, &by_head) == MemStatus::Ok && !timed_out && by_head);
  // An engine the device lacks (VCS1 on GT2) and a dead device.
  CHECK(rec.stop_engine(Gen8Engine::Vcs1, &timed_out, &by_head) == MemStatus::BadArgument);
  rig.gt.regs.set_dead(true);
  CHECK(rec.stop_engine(Gen8Engine::Rcs, &timed_out, &by_head) == MemStatus::Dead);
}

void test_engine_reset_guilty() {
  IntelGen8Rig rig(0x1616);
  ResetModel model(rig);
  Engine rcs(rig, Gen8Engine::Rcs, 0x10000);
  CHECK(rcs.ok);
  TestContext a(rig, Gen8Engine::Rcs, 0, 32 * 1024), b(rig, Gen8Engine::Rcs, 1, 32 * 1024);
  CHECK(a.ok && b.ok);
  IntelMemReset reset(rig.uncore, reset_config(rig));
  Rebuilder rebuild;
  rebuild.target = &a;
  Gen8RecoveryParts parts;
  parts.reset = &reset;
  parts.rebuild = &rebuild;
  parts.engines[0] = {&rcs.execlists, &rcs.scheduler};
  IntelGen8Recovery rec(rig.uncore, rig.info, parts);

  // A runs two requests (the first completed), B waits behind it (no preemption on Gen8).
  Gen8Fence fa1, fa2, fa3, fb1;
  CHECK(rcs.scheduler.submit(*a.sched, {0x100000, true}, &fa1) == MemStatus::Ok);
  rcs.csb(kIdleToActive, 0);
  CHECK(rcs.scheduler.process_interrupt() == MemStatus::Ok);
  CHECK(rcs.scheduler.submit(*a.sched, {0x100100, true}, &fa2) == MemStatus::Ok);
  CHECK(rcs.scheduler.submit(*a.sched, {0x100200, true}, &fa3) == MemStatus::Ok);
  CHECK(rcs.scheduler.submit(*b.sched, {0x200000, true}, &fb1) == MemStatus::Ok);
  a.complete(1);
  CHECK(rcs.scheduler.running_context() == a.sched.get());
  rig.gt.regs.poke(0x2238, 0x20);   // EXECLIST_STATUS_HI: A's ID
  rig.gt.regs.poke(0x20b0, 0x1);    // EIR: an instruction error
  rig.gt.regs.poke(kRingFault, (1u << 12) | 1u);
  rig.gt.regs.poke(0x4b10, 0x1234);
  rig.gt.regs.clear_log();
  const size_t elsp_before = rcs.elsp().size();   // (0: the log was cleared)

  Gen8ResetReport report;
  CHECK(rec.reset(engine_bit(Gen8Engine::Rcs), false, &report) == MemStatus::Ok);
  CHECK(report.scope == Gen8ResetScope::Engines && !report.escalated && report.engines == engine_bit(Gen8Engine::Rcs));
  CHECK(report.guilty[0] == a.sched.get());
  // The order of 15.4: stop, request, GDRST render twice, release, RING_FAULT re-armed, EIR written back, execlists enabled again.
  const auto w = rig.gt.regs.writes();
  const size_t stop = index_of(w, 0x209c, 0x01000100);
  const size_t request = index_of(w, 0x20d0, 0x00010001, stop);
  const size_t gdrst1 = index_of(w, kGdrst, 0x2, request);
  const size_t gdrst2 = index_of(w, kGdrst, 0x2, gdrst1 + 1);
  const size_t release = index_of(w, 0x20d0, 0x00010000, gdrst2);
  const size_t fault = index_of(w, kRingFault, 1u << 12, release);
  const size_t eir = index_of(w, 0x20b0, 0x1, fault);
  const size_t gfx_mode = index_of(w, 0x229c, 0x80008000, eir);
  CHECK(stop != SIZE_MAX && request != SIZE_MAX && gdrst1 != SIZE_MAX && gdrst2 != SIZE_MAX && release != SIZE_MAX);
  CHECK(fault != SIZE_MAX && eir != SIZE_MAX && gfx_mode != SIZE_MAX);
  CHECK(rig.gt.regs.writes_to(kGdrst).size() == 2);
  CHECK(report.fault.valid && report.fault.engine_id == 1 && report.fault.address == (uint64_t{0x1234} << 12));
  CHECK(report.eir[0] == 1 && report.mem.attempts == 1);
  // A's two unfinished requests are cancelled, its image rebuilt, its ring empty; waiters wake and see the failure.
  CHECK(report.cancelled == 2 && rebuild.calls == 1 && rebuild.last == a.sched.get());
  CHECK(IntelGen8Scheduler::fence_signalled(fa2) && IntelGen8Scheduler::fence_signalled(fa3));
  CHECK(rcs.scheduler.fence_failed(fa2) && rcs.scheduler.fence_failed(fa3) && !rcs.scheduler.fence_failed(fa1));
  CHECK(a.ring.head() == a.ring.tail());
  CHECK(a.image_value(0x2034) == a.ring.tail() && a.image_value(0x2030) == a.ring.tail());
  // B (never sent) goes out at once, with force restore, as element 0.
  const std::vector<uint64_t> e = rcs.elsp();
  CHECK(e.size() == elsp_before + 4);
  CHECK(e[e.size() - 2] == 0x20 && e[e.size() - 1] == (static_cast<uint32_t>(b.params.image_ggtt) | kDescBase | kForceRestore));
  CHECK(!rcs.scheduler.fence_failed(fb1) && rcs.scheduler.queued_requests() == 1);
  // A takes work again afterwards; its next fence is not a failed one.
  Gen8Fence fa4;
  CHECK(rcs.scheduler.submit(*a.sched, {0x100300, true}, &fa4) == MemStatus::Ok && fa4.seqno == 4 && !rcs.scheduler.fence_failed(fa4));
  CHECK(rec.resets() == 1);
}

void test_full_reset_innocent() {
  IntelGen8Rig rig(0x1616);
  ResetModel model(rig);
  Engine rcs(rig, Gen8Engine::Rcs, 0x10000), bcs(rig, Gen8Engine::Bcs, 0x11000);
  TestContext a(rig, Gen8Engine::Rcs, 0, 32 * 1024), c(rig, Gen8Engine::Bcs, 2, 32 * 1024);
  CHECK(rcs.ok && bcs.ok && a.ok && c.ok);
  IntelMemReset reset(rig.uncore, reset_config(rig));
  Rebuilder rebuild;
  Gen8RecoveryParts parts;
  parts.reset = &reset;
  parts.rebuild = &rebuild;
  parts.engines[static_cast<uint32_t>(Gen8Engine::Rcs)] = {&rcs.execlists, &rcs.scheduler};
  parts.engines[static_cast<uint32_t>(Gen8Engine::Bcs)] = {&bcs.execlists, &bcs.scheduler};
  IntelGen8Recovery rec(rig.uncore, rig.info, parts);

  Gen8Fence fa, fc1, fc2;
  CHECK(rcs.scheduler.submit(*a.sched, {0x100000, true}, &fa) == MemStatus::Ok);
  rcs.csb(kIdleToActive, 0);
  CHECK(rcs.scheduler.process_interrupt() == MemStatus::Ok);
  CHECK(bcs.scheduler.submit(*c.sched, {0x300000, true}, &fc1) == MemStatus::Ok);
  bcs.csb(kIdleToActive, 0);
  CHECK(bcs.scheduler.process_interrupt() == MemStatus::Ok);
  CHECK(bcs.scheduler.submit(*c.sched, {0x300100, true}, &fc2) == MemStatus::Ok);   // a lite restore of C
  c.complete(1);   // C's first request finished before the reset; its second did not
  rig.gt.regs.clear_log();
  const size_t bcs_elsp = bcs.elsp().size();

  Gen8ResetReport report;
  CHECK(rec.reset(engine_bit(Gen8Engine::Rcs), true, &report) == MemStatus::Ok);
  CHECK(report.scope == Gen8ResetScope::Full && report.engines == (engine_bit(Gen8Engine::Rcs) | engine_bit(Gen8Engine::Bcs)));
  CHECK(report.guilty[0] == a.sched.get() && report.guilty[3] == nullptr);
  CHECK(report.cancelled == 1 && report.replayed_contexts == 1);
  // GDRST bit 0, twice; then the GT setup of section 7 step 7 again (the L3 LRA and the GTT cache are written after the reset).
  const auto w = rig.gt.regs.writes();
  const size_t full1 = index_of(w, kGdrst, 0x1);
  CHECK(full1 != SIZE_MAX && index_of(w, kGdrst, 0x1, full1 + 1) != SIZE_MAX);
  CHECK(index_of(w, 0x4dd4, 0x67f1427f, full1) != SIZE_MAX && index_of(w, 0x4024, 0xf0007fff, full1) != SIZE_MAX);
  // Both engines were stopped.
  CHECK(index_of(w, 0x209c, 0x01000100) != SIZE_MAX && index_of(w, 0x2209c, 0x01000100) != SIZE_MAX);
  // C runs its unfinished request again: HEAD back at the end of the finished one, force restore, its own ID again.
  CHECK(IntelGen8Scheduler::fence_signalled(fc1) && !IntelGen8Scheduler::fence_signalled(fc2) && !bcs.scheduler.fence_failed(fc2));
  CHECK(c.image_value(0x22034) == c.ring.head() && c.ring.head() != 0);
  const std::vector<uint64_t> e = bcs.elsp();
  CHECK(e.size() == bcs_elsp + 4 && e[e.size() - 2] == 0x20 && e.back() == (static_cast<uint32_t>(c.params.image_ggtt) | kDescBase | kForceRestore));
  CHECK(c.image_value(0x22030) == c.ring.tail() - 8);
  CHECK(rebuild.calls == 1 && rebuild.last == a.sched.get());
}

void test_escalation_and_failures() {
  // RCS never gets ready: the engine reset times out (one attempt), the whole GT is reset (its first attempt skipped, the second goes on).
  {
    IntelGen8Rig rig(0x1616);
    ResetModel model(rig);
    model.never_ready[0] = true;
    Engine rcs(rig, Gen8Engine::Rcs, 0x10000);
    IntelMemReset reset(rig.uncore, reset_config(rig));
    Gen8RecoveryParts parts;
    parts.reset = &reset;
    parts.engines[0] = {&rcs.execlists, &rcs.scheduler};
    IntelGen8Recovery rec(rig.uncore, rig.info, parts);
    rig.gt.regs.clear_log();
    Gen8ResetReport report;
    CHECK(rec.reset(engine_bit(Gen8Engine::Rcs), false, &report) == MemStatus::Ok);
    CHECK(report.escalated && report.scope == Gen8ResetScope::Full && report.mem.attempts == 1);
    CHECK(rig.gt.regs.writes_to(kGdrst) == (std::vector<uint64_t>{0x1, 0x1}));
  }
  // GDRST never clears: Timeout, nothing enabled again or resubmitted.
  {
    IntelGen8Rig rig(0x1616);
    ResetModel model(rig);
    model.stuck = true;
    Engine rcs(rig, Gen8Engine::Rcs, 0x10000);
    TestContext a(rig, Gen8Engine::Rcs, 0, 32 * 1024);
    IntelMemReset reset(rig.uncore, reset_config(rig));
    Rebuilder rebuild;
    Gen8RecoveryParts parts;
    parts.reset = &reset;
    parts.rebuild = &rebuild;
    parts.engines[0] = {&rcs.execlists, &rcs.scheduler};
    IntelGen8Recovery rec(rig.uncore, rig.info, parts);
    CHECK(rcs.scheduler.submit(*a.sched, {0x100000, true}, nullptr) == MemStatus::Ok);
    rcs.csb(kIdleToActive, 0);
    CHECK(rcs.scheduler.process_interrupt() == MemStatus::Ok);
    rig.gt.regs.clear_log();
    Gen8ResetReport report;
    CHECK(rec.reset(engine_bit(Gen8Engine::Rcs), false, &report) == MemStatus::Timeout);
    CHECK(rig.gt.regs.writes_to(0x229c).empty() && rig.gt.regs.writes_to(0x2230).empty() && rebuild.calls == 0);
    CHECK(rcs.scheduler.queued_requests() == 1);
    // The release still happened: no request bit left set.
    CHECK(!rig.gt.regs.writes_to(0x20d0).empty() && rig.gt.regs.writes_to(0x20d0).back() == 0x00010000);
  }
  // A guilty context without a rebuild: NotReady before anything is written.
  {
    IntelGen8Rig rig(0x1616);
    ResetModel model(rig);
    Engine rcs(rig, Gen8Engine::Rcs, 0x10000);
    TestContext a(rig, Gen8Engine::Rcs, 0, 32 * 1024);
    IntelMemReset reset(rig.uncore, reset_config(rig));
    Gen8RecoveryParts parts;
    parts.reset = &reset;
    parts.engines[0] = {&rcs.execlists, &rcs.scheduler};
    IntelGen8Recovery rec(rig.uncore, rig.info, parts);
    CHECK(rcs.scheduler.submit(*a.sched, {0x100000, true}, nullptr) == MemStatus::Ok);
    rcs.csb(kIdleToActive, 0);
    CHECK(rcs.scheduler.process_interrupt() == MemStatus::Ok);
    rig.gt.regs.clear_log();
    Gen8ResetReport report;
    CHECK(rec.reset(engine_bit(Gen8Engine::Rcs), false, &report) == MemStatus::NotReady);
    CHECK(rig.gt.regs.writes().empty() && rec.resets() == 0);
    // Bad arguments: nothing hung without a full reset, an engine without a slot, an engine the device lacks.
    CHECK(rec.reset(0, false, &report) == MemStatus::BadArgument);
    CHECK(rec.reset(engine_bit(Gen8Engine::Bcs), false, &report) == MemStatus::BadArgument);
    CHECK(rec.reset(engine_bit(Gen8Engine::Vcs1), false, &report) == MemStatus::BadArgument);
    Gen8HangVerdict v;
    CHECK(rec.check(Gen8Engine::Bcs, &v) == MemStatus::BadArgument);
    // A dead device.
    rig.gt.regs.set_dead(true);
    CHECK(rec.reset(0, true, &report) == MemStatus::Dead);
  }
  // No IntelMemReset at all.
  {
    IntelGen8Rig rig(0x1616);
    Gen8RecoveryParts parts;
    IntelGen8Recovery rec(rig.uncore, rig.info, parts);
    Gen8ResetReport report;
    CHECK(rec.reset(0, true, &report) == MemStatus::BadArgument);
  }
}

void test_detection() {
  IntelGen8Rig rig(0x1616);
  Engine rcs(rig, Gen8Engine::Rcs, 0x10000);
  TestContext a(rig, Gen8Engine::Rcs, 0, 32 * 1024);
  IntelMemReset reset(rig.uncore, reset_config(rig));
  Gen8RecoveryParts parts;
  parts.reset = &reset;
  parts.engines[0] = {&rcs.execlists, &rcs.scheduler};
  IntelGen8Recovery rec(rig.uncore, rig.info, parts);
  Gen8HangVerdict v = Gen8HangVerdict::Hung;
  CHECK(rec.check(Gen8Engine::Rcs, &v) == MemStatus::Ok && v == Gen8HangVerdict::Idle);

  CHECK(rcs.scheduler.submit(*a.sched, {0x100000, true}, nullptr) == MemStatus::Ok);
  CHECK(rcs.scheduler.submit(*a.sched, {0x100100, true}, nullptr) == MemStatus::Ok);
  rcs.csb(kIdleToActive, 0);
  CHECK(rcs.scheduler.process_interrupt() == MemStatus::Ok);
  CHECK(rec.check(Gen8Engine::Rcs, &v) == MemStatus::Ok && v == Gen8HangVerdict::Progressing);   // within the deadline
  rig.time.advance(IntelGen8Recovery::kHangTimeoutUs);
  // Overdue, ACTHD moved since the last sample: still progressing (one long batch).
  rig.gt.regs.poke(0x2074, 0x1000);
  CHECK(rec.check(Gen8Engine::Rcs, &v) == MemStatus::Ok && v == Gen8HangVerdict::Progressing);
  // Overdue and nothing moved: hung.
  Gen8EngineMask hung = 0;
  CHECK(rec.check_all(&hung) == MemStatus::Ok && hung == engine_bit(Gen8Engine::Rcs));
  // A completion moves the deadline: progressing again.
  a.complete(1);
  CHECK(rcs.scheduler.kick() == MemStatus::Ok && rcs.scheduler.retired_total() == 1);
  CHECK(rec.check(Gen8Engine::Rcs, &v) == MemStatus::Ok && v == Gen8HangVerdict::Progressing);
  rig.time.advance(IntelGen8Recovery::kHangTimeoutUs / 2);
  CHECK(rec.check(Gen8Engine::Rcs, &v) == MemStatus::Ok && v == Gen8HangVerdict::Progressing);
  // A dead device while busy.
  rig.gt.regs.set_dead(true);
  CHECK(rec.check(Gen8Engine::Rcs, &v) == MemStatus::Dead);
  rig.gt.regs.set_dead(false);
  // All done: idle.
  a.complete(2);
  CHECK(rcs.scheduler.kick() == MemStatus::Ok && !rcs.scheduler.busy());
  CHECK(rec.check(Gen8Engine::Rcs, &v) == MemStatus::Ok && v == Gen8HangVerdict::Idle);
}

}  // namespace

int main() {
  test_fault_decode();
  test_stop();
  test_engine_reset_guilty();
  test_full_reset_innocent();
  test_escalation_and_failures();
  test_detection();
  if (g_failed != 0) {
    printf("IntelGen8ResetTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8ResetTest: all passed\n");
  return 0;
}
