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

// The GuC submission backend of Xe2/Xe3 (IntelXe2Submission, docs/Hardware/Intel/Xe2Xe3.md 10, 15.3, 15.4) over IntelUc's
// UcSubmission and CT channel, against the GuC CT model and the scheduler/command-streamer model of FakeIntelXe2Engine.hpp. Checks:
// the context a queue registers (descriptor = status page, class, mask, the image's ring fields), the first ring content with the
// start-of-context state, jobs of every engine class completing through the sequence buffer, user fences, ring wrap and NoSpace, the
// job timeout and the GuC's reset notification banning a queue and its teardown (disable, failed jobs, deregistration, memory
// released), kill, GT reset with resubmission, wedging, golden-image capture into the ADS and its reuse, the migration queue, failure
// paths (no GuC, bad descriptions and jobs, GGTT exhaustion without leaks) and several threads with the completion worker.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelUcCtGuc.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "FakeIntelUcGuc.hpp"
#include "FakeIntelXe2Device.hpp"
#include "FakeIntelXe2Engine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcAds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcCt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Steering.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Submission.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Topology.hpp"

using namespace hardware::intel_xe2;
using namespace hardware::intel_uc;
using namespace drivertest;
using hardware::driver::FenceStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Message = FakeIntelUcCtGuc::Message;
using Dwords = std::vector<uint32_t>;
constexpr uint64_t kFloor = 0x200000;
constexpr uint64_t kRoot = 0x0000000123456003ull;   // a VM root table entry (any value: the image only carries it)

struct HeapAllocator final : allocators::IAllocator {
  std::atomic<int64_t> live{0};
  void* allocate(uint64_t size) override { return allocate_aligned(size, 16); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    void* p = aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment);
    if (p) ++live;
    return p;
  }
  void deallocate(void* p) override {
    if (p) --live;
    free(p);
  }
};

Xe2Identity identity_of(uint16_t device, uint32_t graphics, uint32_t media) {
  Xe2PciId pci{};
  (void)match_pci(kIntelVendor, device, 3, 0, true, &pci);
  Xe2Identity id;
  CHECK(identify(pci, 0, FakeIntelXe2Device::gmd(graphics / 100, graphics % 100, 0), FakeIntelXe2Device::gmd(media / 100, media % 100, 0),
                 &id) == IdentifyStatus::Ok);
  return id;
}

UcPlatform make_platform() {
  UcPlatform p;
  p.platform = UcPlatformId::LunarLake;
  p.graphics_ip = 2004;
  p.media_ip = 2000;
  return p;
}

// One GT's GuC: the shim, the CT model, the transport and channel, and the scheduler model.
struct GucSide final : IUcCtListener {
  IntelXe2Submission* sub = nullptr;
  Gt gt;
  FakeIntelUcGuc guc;
  FakeIntelUcCtGuc ct_model;
  UcMmioTransport mmio;
  UcCtChannel ct;
  FakeIntelXe2Engine engine;
  std::atomic<uint32_t> unhandled{0}, broken{0};
  GucSide(Gt which, FakeDriverTime& time, FakeIntelUcGgtt& ggtt, const UcPlatform& p)
      : gt(which), guc(time), ct_model(guc, ggtt), mmio(guc.gt, time, p), ct(mmio, ggtt, time, p, kFloor, kGucGgttTop), engine(ggtt) {
    ct_model.on_message = [this](const Message& m) { return engine.handle(m); };
    ct.set_listener(this);
    CHECK(ct.enable() == UcCtStatus::Ok);
  }
  void on_event(uint16_t action, uint32_t data0, ArrayView<const uint32_t> payload) override {
    if (!sub || !sub->on_guc_event(gt, action, data0, payload)) ++unhandled;
  }
  void on_fast_request_failed(uint16_t fence, uint16_t action, uint16_t error, uint16_t hint) override {
    if (!sub || !sub->on_fast_request_failed(gt, fence, action, error, hint)) ++unhandled;
  }
  void on_broken(UcCtBreak) override { ++broken; }
};

// The part a rig is built for: Lunar Lake by default.
struct RigPart {
  uint16_t device = 0x64A0;
  uint32_t graphics = 2004, media = 2000;
  EngineMask engines = engine_bit(EngineId::Rcs0) | engine_bit(EngineId::Bcs0) | engine_bit(EngineId::Ccs0) | engine_bit(EngineId::Vcs0) |
                       engine_bit(EngineId::Vecs0);
};

struct Rig final : IXe2SubmissionHost {
  FakeDriverTime time;
  FakeIntelUcGgtt ggtt;
  HeapAllocator allocator;
  UcPlatform platform = make_platform();
  Xe2Identity identity;
  FakeIntelXe2Device dev;
  IntelXe2Mmio mmio{dev.regs, false};
  IntelXe2Steering steering;
  GucSide primary{Gt::Primary, time, ggtt, platform};
  GucSide media{Gt::Media, time, ggtt, platform};
  bool guc_running[2] = {true, true};
  std::atomic<uint32_t> gt_resets{0};
  EngineMask engines;
  Optional<IntelXe2Submission> sub;

  explicit Rig(const IntelXe2Migrate* migrate = nullptr, uint64_t job_timeout_us = kXe2JobTimeoutUs, const RigPart& part = RigPart())
      : identity(identity_of(part.device, part.graphics, part.media)),
        steering(mmio, time, static_cast<uint16_t>(part.graphics), static_cast<uint16_t>(part.media)),
        engines(part.engines) {
    Xe2Topology topo;
    topo.gt = Gt::Primary;
    topo.geometry_dss[0] = 0xF;
    topo.l3_banks[0] = 0x1;
    steering.set_targets(Gt::Primary, compute_steer_targets(topo, static_cast<uint16_t>(part.graphics), 4));
    Xe2SubmissionParts parts;
    parts.identity = &identity;
    parts.ggtt = &ggtt;
    parts.time = &time;
    parts.allocator = &allocator;
    parts.host = this;
    parts.steering = &steering;
    parts.migrate[0] = migrate;
    Xe2SubmissionConfig config;
    config.engines = engines;
    config.job_timeout_us = job_timeout_us;
    sub.emplace(parts, config);
    primary.sub = &*sub;
    media.sub = &*sub;
  }
  ~Rig() {
    primary.sub = nullptr;
    media.sub = nullptr;
  }
  GucSide& side(Gt gt) { return gt == Gt::Media ? media : primary; }
  UcCtChannel* guc_ct(Gt gt) override { return guc_running[gt == Gt::Media] ? &side(gt).ct : nullptr; }
  UcVersion guc_submission_version(Gt) override { return UcVersion{1, 20, 0, 0}; }
  uint64_t guc_ggtt_floor(Gt) override { return kFloor; }
  bool workaround_target(Gt gt, Xe2WaTarget* out) override {
    out->identity = &identity;
    out->gt = gt;
    out->engines = engines;
    return true;
  }
  void request_gt_reset(Gt) override { ++gt_resets; }

  void settle(uint32_t rounds = 8) {
    for (uint32_t i = 0; i < rounds; ++i) sub->poll();
  }
  // The context the model registered last.
  uint32_t last_registered(Gt gt = Gt::Primary) {
    uint32_t id = 0xFFFFFFFF;
    for (const Dwords& m : side(gt).engine.take()) {
      if ((m[0] & 0xFFFF) == 0x4502) id = m[2];
    }
    return id;
  }
  uint64_t descriptor(uint32_t id, Gt gt = Gt::Primary) {
    std::lock_guard<std::mutex> g(side(gt).engine.mutex);
    auto it = side(gt).engine.contexts.find(id);
    return it == side(gt).engine.contexts.end() ? 0 : it->second.descriptor;
  }
  uint32_t load(uint64_t address) { return side(Gt::Primary).engine.load(address); }
};

Xe2SubmitJob ppgtt_job(uint64_t batch) {
  Xe2SubmitJob j;
  j.batch_address = batch;
  return j;
}

Xe2QueueDesc queue_desc(EngineClass cls, Gt gt = Gt::Primary, uint32_t ring = kRingDefaultBytes) {
  Xe2QueueDesc d;
  d.gt = gt;
  d.engine_class = cls;
  d.ring_bytes = ring;
  d.has_vm = true;
  d.root_table_entry = kRoot;
  return d;
}

std::vector<Dwords> of_action(const std::vector<Dwords>& messages, uint32_t action) {
  std::vector<Dwords> out;
  for (const Dwords& m : messages) {
    if ((m[0] & 0xFFFF) == action) out.push_back(m);
  }
  return out;
}

// --- 10.2, 10.3, 10.6: a render queue, its registration, its image and its first jobs

void test_render_queue() {
  Rig r;
  Xe2QueueDesc d = queue_desc(EngineClass::Render);
  d.context_start = true;
  d.start.fence_page = 0x00ABC000;
  d.start.max_compute_threads = 512;
  uint64_t q = 0;
  CHECK(r.sub->create_queue(d, &q) == Xe2SubmitStatus::Ok && q != 0);
  CHECK(r.sub->queue_count() == 1);
  CHECK(r.primary.engine.take().empty());   // registration waits for the first submission

  uint64_t f1 = 0, f2 = 0;
  CHECK(r.sub->submit(q, ppgtt_job(0x7000'0000), &f1) == Xe2SubmitStatus::Ok && f1 == 1);
  const std::vector<Dwords> sent = r.primary.engine.take();
  const std::vector<Dwords> reg = of_action(sent, 0x4502);
  CHECK(reg.size() == 1 && of_action(sent, 0x1001).size() == 1);
  CHECK(reg.size() == 1 && reg[0][3] == 0 && reg[0][4] == 1);   // render class, logical instance 0
  const uint32_t id = reg.empty() ? 0 : reg[0][2];
  const uint64_t desc = r.descriptor(id);
  CHECK((desc & 1) && ((desc >> 3) & 3) == 3 && (desc & (1u << 8)));   // valid, legacy 64-bit, own VM
  const uint32_t pphwsp = static_cast<uint32_t>(desc) & 0xFFFFF000u;
  const uint64_t ring = pphwsp - kRingDefaultBytes;   // the ring starts the buffer and the status page follows it (10.2)
  const uint64_t image = pphwsp + 4096;
  CHECK(r.load(image + 4 * reg::kCtxRingStart) == ring);
  CHECK(r.load(image + 4 * reg::kCtxRingCtl) == ring_ctl_value(kRingDefaultBytes));
  // The first ring content: MI_ARB_ON_OFF enable, then the start-of-context state of 11.2 exactly.
  CHECK(r.load(ring) == ((0x08u << 23) | 1u));
  uint32_t expect[2048];
  Xe2CommandWriter w{ArrayView<uint32_t>(expect)};
  CHECK(emit_context_start(w, EngineClass::Render, engine(EngineId::Rcs0).base, d.start));
  bool same = w.size() > 8;
  for (uint32_t i = 0; i < w.size(); ++i) same = same && r.load(ring + 4 + 4ull * i) == expect[i];
  CHECK(same);
  // The model ran it: the batch was started and the sequence number written.
  CHECK(r.primary.engine.ppgtt_batches.size() == 1 && r.primary.engine.ppgtt_batches[0] == 0x7000'0000);
  r.sub->engine_interrupt(EngineId::Rcs0, kIrqUser);
  r.sub->poll();
  CHECK(r.sub->wait(q, f1, 1000) == FenceStatus::Done);
  // The second job: SCHED_CONTEXT only.
  CHECK(r.sub->submit(q, ppgtt_job(0x7000'1000), &f2) == Xe2SubmitStatus::Ok && f2 == 2);
  const std::vector<Dwords> second = r.primary.engine.take();
  CHECK(of_action(second, 0x1000).size() == 1 && of_action(second, 0x4502).empty() && of_action(second, 0x1001).empty());
  CHECK(r.sub->wait(q, f2, 1000) == FenceStatus::Done);
  Xe2QueueState st;
  CHECK(r.sub->queue_state(q, &st) && st.pending == 0 && st.last_fence == 2 && st.completed == 2 && !st.banned && st.guc_id == id);
  // The image's tail is the ring's end of the last job, a qword multiple; the model left the head there.
  const uint32_t tail = r.load(image + 4 * reg::kCtxRingTail);
  CHECK((tail & 7) == 0 && tail != 0 && r.load(image + 4 * reg::kCtxRingHead) == tail);
  CHECK(r.primary.engine.errors.empty() && r.primary.unhandled == 0);
  CHECK(r.sub->counters().jobs == 2 && r.sub->counters().completed == 2);
}

// --- Every class of both GTs completes; the media GT has its own GuC.

void test_every_class() {
  Rig r;
  const struct {
    EngineClass cls;
    Gt gt;
    uint32_t guc_class;
  } cases[] = {{EngineClass::Copy, Gt::Primary, 3}, {EngineClass::Compute, Gt::Primary, 4}, {EngineClass::Video, Gt::Media, 1},
               {EngineClass::VideoEnhance, Gt::Media, 2}};
  for (const auto& c : cases) {
    uint64_t q = 0, f = 0;
    CHECK(r.sub->create_queue(queue_desc(c.cls, c.gt), &q) == Xe2SubmitStatus::Ok);
    CHECK(r.sub->submit(q, ppgtt_job(0x4000'0000), &f) == Xe2SubmitStatus::Ok);
    const std::vector<Dwords> reg = of_action(r.side(c.gt).engine.take(), 0x4502);
    CHECK(reg.size() == 1 && reg[0][3] == c.guc_class);
    CHECK(r.sub->wait(q, f, 1000) == FenceStatus::Done);
  }
  // A class the GT does not have, and an instance the class does not have.
  uint64_t q = 0;
  CHECK(r.sub->create_queue(queue_desc(EngineClass::Video, Gt::Primary), &q) == Xe2SubmitStatus::BadArgument);
  Xe2QueueDesc two = queue_desc(EngineClass::Copy);
  two.logical_mask = 2;
  CHECK(r.sub->create_queue(two, &q) == Xe2SubmitStatus::BadArgument);
  CHECK(r.primary.engine.errors.empty() && r.media.engine.errors.empty());
}

// --- User fences (10.6) and the ring: wrap-around, NoSpace while the engine does not run.

void test_user_fence_and_ring() {
  Rig r;
  uint64_t q = 0, f = 0;
  CHECK(r.sub->create_queue(queue_desc(EngineClass::Copy, Gt::Primary, 4096), &q) == Xe2SubmitStatus::Ok);
  Xe2SubmitJob j = ppgtt_job(0x5000'0000);
  j.user_fence = true;
  j.fence_address = 0x6000'0008;
  j.fence_value = 0x1122334455667788ull;
  CHECK(r.sub->submit(q, j, &f) == Xe2SubmitStatus::Ok);
  CHECK(r.sub->wait(q, f, 1000) == FenceStatus::Done);
  bool fenced = false;
  for (const auto& wr : r.primary.engine.ppgtt_writes) fenced = fenced || (wr.address == 0x6000'0008 && wr.value == 0x1122334455667788ull);
  CHECK(fenced);
  // An unaligned user fence is refused, and nothing is written.
  j.fence_address = 0x6000'0004;
  uint64_t bad = 0;
  CHECK(r.sub->submit(q, j, &bad) == Xe2SubmitStatus::BadArgument);
  // Many jobs through a 4 KiB ring: it wraps many times.
  for (uint32_t i = 0; i < 300; ++i) {
    CHECK(r.sub->submit(q, ppgtt_job(0x5000'0000 + i * 0x1000ull), &f) == Xe2SubmitStatus::Ok);
    if ((i & 15) == 15) CHECK(r.sub->wait(q, f, 1000) == FenceStatus::Done);
  }
  CHECK(r.sub->wait(q, f, 1000) == FenceStatus::Done && f == 301);
  // The engine stops: the ring fills up and says so, and drains once it runs again.
  r.primary.engine.paused = true;
  uint32_t taken = 0;
  Xe2SubmitStatus s = Xe2SubmitStatus::Ok;
  uint64_t last = 0;
  while (taken < 200 && (s = r.sub->submit(q, ppgtt_job(0x5100'0000), &last)) == Xe2SubmitStatus::Ok) ++taken;
  CHECK(s == Xe2SubmitStatus::NoSpace && taken > 10 && taken < 4096 / kMinJobBytes);
  Xe2QueueState st;
  CHECK(r.sub->queue_state(q, &st) && st.pending == taken);
  r.primary.engine.paused = false;
  r.primary.engine.run_all();
  CHECK(r.sub->wait(q, last, 1000) == FenceStatus::Done);
  CHECK(r.sub->submit(q, ppgtt_job(0x5200'0000), &f) == Xe2SubmitStatus::Ok);
  CHECK(r.sub->wait(q, f, 1000) == FenceStatus::Done);
  CHECK(r.primary.engine.errors.empty());
}

// --- 15.4: the job timeout bans the queue; the GuC resets the engine at the 1 us preemption; teardown in order.

void test_job_timeout() {
  Rig r;
  const uint64_t before = r.ggtt.live();
  uint64_t q = 0, ok = 0, hung = 0, after = 0;
  CHECK(r.sub->create_queue(queue_desc(EngineClass::Render), &q) == Xe2SubmitStatus::Ok);
  CHECK(r.sub->submit(q, ppgtt_job(0x1000'0000), &ok) == Xe2SubmitStatus::Ok);
  r.primary.engine.hang_batch = 0x2000'0000;
  CHECK(r.sub->submit(q, ppgtt_job(0x2000'0000), &hung) == Xe2SubmitStatus::Ok);
  CHECK(r.sub->submit(q, ppgtt_job(0x3000'0000), &after) == Xe2SubmitStatus::Ok);
  const uint32_t id = r.last_registered();
  r.settle(2);
  CHECK(r.sub->wait(q, ok, 0) == FenceStatus::Done);
  CHECK(r.sub->wait(q, hung, 0) == FenceStatus::TimedOut);
  r.time.advance(kXe2JobTimeoutUs - 10);
  r.settle(2);
  Xe2QueueState st;
  CHECK(r.sub->queue_state(q, &st) && !st.banned);
  r.time.advance(20);
  r.settle();
  CHECK(r.sub->wait(q, hung, 0) == FenceStatus::Failed && r.sub->wait(q, after, 0) == FenceStatus::Failed);
  CHECK(r.sub->queue_state(q, &st) && st.banned && st.cause == Xe2BanCause::JobTimeout && st.pending == 0);
  const std::vector<Dwords> sent = r.primary.engine.take();
  // A disable with a 1 us preemption timeout (sent again after the reset notification dropped its pending state), then deregistration.
  CHECK(of_action(sent, 0x1001).size() >= 1 && of_action(sent, 0x4503).size() == 1 && of_action(sent, 0x4503)[0][1] == id);
  CHECK(st.guc_id == kUcGucIdInvalid);
  CHECK(r.ggtt.live() == before);   // context and sequence buffer released at DEREGISTER_CONTEXT_DONE
  uint64_t f = 0;
  CHECK(r.sub->submit(q, ppgtt_job(0x1000'0000), &f) == Xe2SubmitStatus::Banned);
  CHECK(r.sub->counters().timeouts == 1 && r.sub->counters().bans == 1 && r.sub->counters().failed == 2);
  r.sub->kill_queue(q);
  CHECK(r.sub->queue_count() == 0 && r.sub->submit(q, ppgtt_job(0), &f) == Xe2SubmitStatus::NoQueue);
  CHECK(r.primary.engine.errors.empty() && r.gt_resets == 0);
}

// --- 15.4: a hang the GuC finds itself (CONTEXT_RESET_NOTIFICATION) and a CAT error.

void test_guc_reported_hang() {
  Rig r;
  uint64_t q = 0, f = 0;
  CHECK(r.sub->create_queue(queue_desc(EngineClass::Compute), &q) == Xe2SubmitStatus::Ok);
  r.primary.engine.hang_batch = 0x2000'0000;
  CHECK(r.sub->submit(q, ppgtt_job(0x2000'0000), &f) == Xe2SubmitStatus::Ok);
  const uint32_t id = r.last_registered();
  r.settle(2);
  CHECK(r.primary.ct_model.post(FakeIntelUcCtGuc::event(0x1008, {id})));
  r.settle();
  CHECK(r.sub->wait(q, f, 0) == FenceStatus::Failed);
  Xe2QueueState st;
  CHECK(r.sub->queue_state(q, &st) && st.banned && st.cause == Xe2BanCause::ContextReset && st.guc_id == kUcGucIdInvalid);
  // A CAT error on a second queue.
  uint64_t q2 = 0, f2 = 0;
  r.primary.engine.hang_batch = 0x2100'0000;
  CHECK(r.sub->create_queue(queue_desc(EngineClass::Compute), &q2) == Xe2SubmitStatus::Ok);
  CHECK(r.sub->submit(q2, ppgtt_job(0x2100'0000), &f2) == Xe2SubmitStatus::Ok);
  const uint32_t id2 = r.last_registered();
  CHECK(r.primary.ct_model.post(FakeIntelUcCtGuc::event(0x6000, {id2, 3})));
  r.settle();
  CHECK(r.sub->wait(q2, f2, 0) == FenceStatus::Failed);
  CHECK(r.sub->queue_state(q2, &st) && st.cause == Xe2BanCause::CatError);
  // A CAT error nobody owns is counted.
  CHECK(r.primary.ct_model.post(FakeIntelUcCtGuc::event(0x6000, {0xFFFFFFFF, 3})));
  r.settle(1);
  CHECK(r.sub->counters().unattributed_cat_errors == 1);
  CHECK(r.primary.engine.errors.empty() && r.primary.unhandled == 0);
}

// --- kill: preempted, jobs fail, memory goes once the GuC let it go; an unregistered queue goes at once.

void test_kill() {
  Rig r;
  const uint64_t before = r.ggtt.live();
  uint64_t idle = 0, busy = 0, f = 0;
  CHECK(r.sub->create_queue(queue_desc(EngineClass::Copy), &idle) == Xe2SubmitStatus::Ok);
  CHECK(r.sub->create_queue(queue_desc(EngineClass::Copy), &busy) == Xe2SubmitStatus::Ok);
  CHECK(r.ggtt.live() == before + 4);
  r.sub->kill_queue(idle);
  CHECK(r.sub->queue_count() == 1 && r.ggtt.live() == before + 2);
  r.primary.engine.paused = true;
  CHECK(r.sub->submit(busy, ppgtt_job(0x1000'0000), &f) == Xe2SubmitStatus::Ok);
  r.primary.engine.hold_dereg = true;
  r.sub->kill_queue(busy);
  r.settle();
  CHECK(r.sub->submit(busy, ppgtt_job(0x1000'0000), &f) == Xe2SubmitStatus::NoQueue);
  CHECK(r.sub->queue_count() == 1 && r.ggtt.live() == before + 2);   // waits for DEREGISTER_CONTEXT_DONE
  const std::vector<Dwords> sent = r.primary.engine.take();
  const std::vector<Dwords> dereg = of_action(sent, 0x4503);
  CHECK(dereg.size() == 1);
  CHECK(r.primary.ct_model.post(FakeIntelUcCtGuc::event(0x4600, {dereg.empty() ? 0 : dereg[0][1]})));
  r.settle();
  CHECK(r.sub->queue_count() == 0 && r.ggtt.live() == before);
  CHECK(r.sub->counters().failed == 1);
  CHECK(r.primary.engine.errors.empty());
}

// --- 15.4 steps 1 and 5: GT reset, resubmission from the oldest unfinished job; the banned queue is forgotten.

void test_gt_reset() {
  Rig r;
  uint64_t a = 0, b = 0, c = 0, fa = 0, fb = 0, fc = 0;
  CHECK(r.sub->create_queue(queue_desc(EngineClass::Render), &a) == Xe2SubmitStatus::Ok);
  CHECK(r.sub->create_queue(queue_desc(EngineClass::Copy), &b) == Xe2SubmitStatus::Ok);
  CHECK(r.sub->create_queue(queue_desc(EngineClass::Compute), &c) == Xe2SubmitStatus::Ok);
  r.primary.engine.hang_batch = 0x2000'0000;
  CHECK(r.sub->submit(a, ppgtt_job(0x2000'0000), &fa) == Xe2SubmitStatus::Ok);   // hangs
  CHECK(r.sub->submit(b, ppgtt_job(0x1000'0000), &fb) == Xe2SubmitStatus::Ok);   // completes
  CHECK(r.sub->submit(c, ppgtt_job(0x2000'0000), &fc) == Xe2SubmitStatus::Ok);   // hangs, then banned
  r.settle(1);
  const uint32_t id_c = r.last_registered();
  r.primary.engine.hold_mode_done = true;   // the GuC hangs: the disable of c never completes
  CHECK(r.primary.ct_model.post(FakeIntelUcCtGuc::event(0x1008, {id_c})));
  r.settle(2);
  CHECK(r.sub->wait(b, fb, 0) == FenceStatus::Done);
  // The GT is reset: scheduling stops, the GuC forgets everything and is loaded again.
  r.sub->stop_scheduling(Gt::Primary);
  uint64_t fa2 = 0;
  CHECK(r.sub->submit(a, ppgtt_job(0x3000'0000), &fa2) == Xe2SubmitStatus::Ok);   // written, not sent
  CHECK(of_action(r.primary.engine.take(), 0x1000).empty());
  r.primary.engine.forget_all();
  r.primary.engine.hang_batch = 0;
  r.primary.engine.hold_mode_done = false;
  r.sub->guc_restarted(Gt::Primary);
  r.settle();
  CHECK(r.sub->wait(a, fa, 0) == FenceStatus::Done && r.sub->wait(a, fa2, 0) == FenceStatus::Done);
  CHECK(r.sub->wait(c, fc, 0) == FenceStatus::Failed);
  Xe2QueueState st;
  CHECK(r.sub->queue_state(a, &st) && st.reset && !st.banned && st.guc_id != kUcGucIdInvalid);
  CHECK(r.sub->queue_state(c, &st) && st.banned && st.guc_id == kUcGucIdInvalid);
  // The idle queue registers again at its next job.
  CHECK(r.sub->submit(b, ppgtt_job(0x1000'2000), &fb) == Xe2SubmitStatus::Ok);
  CHECK(r.sub->wait(b, fb, 1000) == FenceStatus::Done);
  CHECK(r.sub->counters().resubmitted >= 2);
  CHECK(r.primary.engine.errors.empty());
}

// --- 15.4: a wedged GT fails everything.

void test_wedged() {
  Rig r;
  const uint64_t before = r.ggtt.live();
  uint64_t q = 0, f = 0;
  CHECK(r.sub->create_queue(queue_desc(EngineClass::Render), &q) == Xe2SubmitStatus::Ok);
  r.primary.engine.paused = true;
  CHECK(r.sub->submit(q, ppgtt_job(0x1000'0000), &f) == Xe2SubmitStatus::Ok);
  r.sub->wedged(Gt::Primary);
  CHECK(r.sub->is_wedged(Gt::Primary) && !r.sub->is_wedged(Gt::Media));
  CHECK(r.sub->wait(q, f, 0) == FenceStatus::Failed);
  uint64_t f2 = 0, q2 = 0;
  CHECK(r.sub->submit(q, ppgtt_job(0x1000'0000), &f2) == Xe2SubmitStatus::Wedged);
  CHECK(r.sub->create_queue(queue_desc(EngineClass::Copy), &q2) == Xe2SubmitStatus::Wedged);
  CHECK(r.ggtt.live() == before);
  // The media GT still works.
  CHECK(r.sub->create_queue(queue_desc(EngineClass::Video, Gt::Media), &q2) == Xe2SubmitStatus::Ok);
  CHECK(r.sub->submit(q2, ppgtt_job(0x1000'0000), &f2) == Xe2SubmitStatus::Ok);
  CHECK(r.sub->wait(q2, f2, 1000) == FenceStatus::Done);
  r.sub->kill_queue(q);
  CHECK(r.sub->queue_count() == 1);
}

// --- 10.4, 7.2 step 19: golden images into the ADS, reused by later contexts.

void test_golden_images() {
  Rig r;
  UcAdsEngine engines[3];
  engines[0] = UcAdsEngine{0, 0, 0, engine(EngineId::Rcs0).base, false, {}};
  engines[1] = UcAdsEngine{3, 0, 0, engine(EngineId::Bcs0).base, false, {}};
  engines[2] = UcAdsEngine{4, 0, 0, engine(EngineId::Ccs0).base, false, {}};
  UcAdsConfig config;
  config.platform = &r.platform;
  config.engines = ArrayView<const UcAdsEngine>(engines, 3);
  config.golden[0] = UcAdsGolden{(1 + context_image_pages(EngineClass::Render, 2004)) * 4096u, 4096};
  config.golden[3] = UcAdsGolden{(1 + context_image_pages(EngineClass::Copy, 2004)) * 4096u, 4096};
  config.golden[4] = UcAdsGolden{(1 + context_image_pages(EngineClass::Compute, 2004)) * 4096u, 4096};
  UcAds ads;
  CHECK(ads.create(r.ggtt, kFloor, kGucGgttTop, config) == UcAdsStatus::Ok);
  CHECK(r.sub->record_golden_contexts(Gt::Primary, ads));
  r.settle();
  CHECK(r.sub->queue_count() == 0 && r.sub->counters().golden_images == 3);
  // The render default-image job carried the context list and the explicit 3D state of 14019789679 (graphics 20.04).
  CHECK(!r.primary.engine.lri.empty());
  for (const uint8_t guc : {uint8_t{0}, uint8_t{3}, uint8_t{4}}) {
    const EngineClass cls = guc == 0 ? EngineClass::Render : guc == 3 ? EngineClass::Copy : EngineClass::Compute;
    const ConstByteView golden = r.sub->golden_image(Gt::Primary, cls);
    CHECK(golden.size() == config.golden[guc].context_bytes);
    const ByteView slot = ads.golden_context(guc);
    bool same = slot.size() >= golden.size() && golden.size() > FakeIntelXe2Engine::kMarkerOffset;
    for (uint64_t i = 0; same && i < golden.size(); ++i) same = slot[i] == golden[i];
    CHECK(same);
    // The saved context's status page carries the model's switch-out marker.
    uint32_t marker = 0;
    if (golden.size() > FakeIntelXe2Engine::kMarkerOffset + 4) __builtin_memcpy(&marker, golden.data() + FakeIntelXe2Engine::kMarkerOffset, 4);
    CHECK((marker & 0xFFFF0000u) == FakeIntelXe2Engine::kSavedMarker);
  }
  CHECK(r.sub->golden_image(Gt::Media, EngineClass::Video).empty());
  // A later context starts from the golden image, with its own ring fields.
  uint64_t q = 0, f = 0;
  CHECK(r.sub->create_queue(queue_desc(EngineClass::Copy), &q) == Xe2SubmitStatus::Ok);
  r.primary.engine.paused = true;
  CHECK(r.sub->submit(q, ppgtt_job(0x1000'0000), &f) == Xe2SubmitStatus::Ok);
  const uint32_t id = r.last_registered();
  const uint32_t pphwsp = static_cast<uint32_t>(r.descriptor(id)) & 0xFFFFF000u;
  const ConstByteView golden = r.sub->golden_image(Gt::Primary, EngineClass::Copy);
  uint32_t marker = 0;
  __builtin_memcpy(&marker, golden.data() + FakeIntelXe2Engine::kMarkerOffset, 4);
  CHECK(r.load(pphwsp + FakeIntelXe2Engine::kMarkerOffset) == marker);
  CHECK(r.load(pphwsp + 4096 + 4 * reg::kCtxRingStart) == pphwsp - kRingDefaultBytes);
  r.primary.engine.paused = false;
  r.primary.engine.run_all();
  CHECK(r.sub->wait(q, f, 1000) == FenceStatus::Done);
  CHECK(r.primary.engine.errors.empty());
}

// --- 9.8: the migration queue on the first copy engine with the migration VM.

void test_migration() {
  DmaArena arena;
  IntelXe2Migrate migrate(arena);
  Xe2MigrateConfig mc;
  mc.graphics_version = 2004;
  mc.uncached_pat_index = 3;
  mc.write_back_pat_index = 0;
  mc.local_pat_index = 3;
  mc.system_pat_index = 1;
  mc.mocs = 2;
  CHECK(migrate.initialize(mc) == PtStatus::Ok);
  Rig r(&migrate);
  CHECK(r.sub->create_migration(Gt::Media));   // no copy engine there: nothing to do
  CHECK(r.sub->queue_count() == 0);
  CHECK(r.sub->create_migration(Gt::Primary) && r.sub->queue_count() == 1);
  Xe2MigrationJob job;
  job.update_batch = 0x0000'0100'0000'0000ull;
  job.update_batch_ppgtt = true;
  job.copy_batch = 0x0000'0100'0001'0000ull;
  uint64_t f = 0;
  CHECK(r.sub->submit_migration(Gt::Primary, job, &f) == Xe2SubmitStatus::Ok);
  const std::vector<Dwords> reg = of_action(r.primary.engine.take(), 0x4502);
  CHECK(reg.size() == 1 && reg[0][3] == 3);
  CHECK(r.sub->wait_migration(Gt::Primary, f, 1000) == FenceStatus::Done);
  CHECK(r.primary.engine.ppgtt_batches.size() == 2);
  CHECK(r.sub->submit_migration(Gt::Media, job, &f) == Xe2SubmitStatus::NoQueue);
  r.sub->destroy_migration(Gt::Primary);
  r.settle();
  CHECK(r.sub->queue_count() == 0 && r.sub->submit_migration(Gt::Primary, job, &f) == Xe2SubmitStatus::NoQueue);
  // Without the VM it cannot be made.
  Rig bare;
  CHECK(!bare.sub->create_migration(Gt::Primary));
}

// --- Failure paths.

void test_failures() {
  Rig r;
  uint64_t q = 0, f = 0;
  // No GuC yet.
  r.guc_running[0] = false;
  CHECK(r.sub->create_queue(queue_desc(EngineClass::Render), &q) == Xe2SubmitStatus::NotReady);
  r.guc_running[0] = true;
  // Bad descriptions.
  CHECK(r.sub->create_queue(queue_desc(EngineClass::Render, Gt::Primary, 3000), &q) == Xe2SubmitStatus::BadArgument);
  CHECK(r.sub->create_queue(queue_desc(EngineClass::Render, Gt::Primary, 4 << 20), &q) == Xe2SubmitStatus::BadArgument);
  Xe2QueueDesc novm = queue_desc(EngineClass::Render);
  novm.has_vm = false;
  CHECK(r.sub->create_queue(novm, &q) == Xe2SubmitStatus::BadArgument);   // a root entry without a VM
  novm.root_table_entry = 0;
  CHECK(r.sub->create_queue(novm, nullptr) == Xe2SubmitStatus::BadArgument);
  CHECK(r.sub->create_queue(novm, &q) == Xe2SubmitStatus::Ok);
  CHECK(r.sub->submit(q, ppgtt_job(0x1000), &f) == Xe2SubmitStatus::BadArgument);   // a PPGTT batch without a VM
  Xe2SubmitJob ggtt_batch = ppgtt_job(0x1000);
  ggtt_batch.batch_ppgtt = false;
  CHECK(r.sub->submit(q, ggtt_batch, &f) == Xe2SubmitStatus::BadArgument);   // GGTT batches are the kernel's
  CHECK(r.sub->submit(q, ppgtt_job(0x1000), nullptr) == Xe2SubmitStatus::BadArgument);
  CHECK(r.sub->submit(12345, ppgtt_job(0x1000), &f) == Xe2SubmitStatus::NoQueue);
  CHECK(r.sub->wait(12345, 1, 0) == FenceStatus::TimedOut);
  Xe2QueueState st;
  CHECK(!r.sub->queue_state(12345, &st));
  r.sub->kill_queue(q);
  r.sub->kill_queue(q);   // twice: nothing
  // GGTT exhaustion at each allocation: nothing leaks.
  const uint64_t before = r.ggtt.live();
  for (int64_t n = 0; n < 2; ++n) {
    r.ggtt.fail_after(n);
    CHECK(r.sub->create_queue(queue_desc(EngineClass::Copy), &q) == Xe2SubmitStatus::OutOfMemory);
    CHECK(r.ggtt.live() == before);
  }
  r.ggtt.fail_after(-1);
  CHECK(r.sub->create_queue(queue_desc(EngineClass::Copy), &q) == Xe2SubmitStatus::Ok);
  // The GuC refuses a fast request: a GT reset is asked for.
  CHECK(r.sub->on_fast_request_failed(Gt::Primary, 1, 0x1000, 0x30, 0));
  CHECK(r.gt_resets == 1);
  CHECK(!r.sub->on_fast_request_failed(Gt::Primary, 1, 0x5503, 0x30, 0));   // not a submission action
  CHECK(!r.sub->on_guc_event(Gt::Primary, 0x7777, 0, ArrayView<const uint32_t>()));
  // Names.
  CHECK(submit_status_name(Xe2SubmitStatus::NoSpace)[0] != '?' && ban_cause_name(Xe2BanCause::JobTimeout)[0] != '?');
}

// --- Several threads, each with its own queue, and the completion worker.

void test_threads() {
  Rig r;
  r.primary.engine.on_interrupt = [&r](uint32_t guc_class) {
    r.sub->engine_interrupt(guc_class == 3 ? EngineId::Bcs0 : guc_class == 4 ? EngineId::Ccs0 : EngineId::Rcs0, kIrqUser);
  };
  CHECK(r.sub->start_worker());
  constexpr int kThreads = 4, kJobs = 60;
  std::atomic<int> done{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&r, &done, t] {
      const EngineClass cls = t % 3 == 0 ? EngineClass::Render : t % 3 == 1 ? EngineClass::Copy : EngineClass::Compute;
      uint64_t q = 0;
      if (r.sub->create_queue(queue_desc(cls, Gt::Primary, 4096), &q) != Xe2SubmitStatus::Ok) return;
      for (int i = 0; i < kJobs; ++i) {
        uint64_t f = 0;
        Xe2SubmitStatus s;
        while ((s = r.sub->submit(q, ppgtt_job(0x1000'0000 + uint64_t(t) * 0x100000 + i * 0x1000ull), &f)) == Xe2SubmitStatus::NoSpace) r.sub->poll();
        if (s != Xe2SubmitStatus::Ok) return;
        if (r.sub->wait(q, f, 10'000'000) != FenceStatus::Done) return;
      }
      r.sub->kill_queue(q);
      ++done;
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(done == kThreads);
  r.settle();
  CHECK(r.sub->queue_count() == 0 && r.sub->counters().completed == uint64_t{kThreads} * kJobs);
  CHECK(r.primary.engine.errors.empty());
}

// --- Parallel queues (1.5, 13; GuCHuC.md 10.4): registration, the work items, the semaphore meeting points, exact child content.

RigPart video_part(uint32_t extra_video = 2) {
  RigPart part;
  if (extra_video >= 1) part.engines |= engine_bit(EngineId::Vcs1);
  if (extra_video >= 2) part.engines |= engine_bit(EngineId::Vcs2);
  return part;
}

Xe2SubmitJob parallel_job(const uint64_t* batches, uint32_t n) {
  Xe2SubmitJob j;
  j.parallel_batches = ArrayView<const uint64_t>(batches, n);
  return j;
}

void test_parallel() {
  Rig r(nullptr, kXe2JobTimeoutUs, video_part());
  const uint64_t before = r.ggtt.live();
  Xe2QueueDesc d = queue_desc(EngineClass::Video, Gt::Media);
  d.width = 3;
  uint64_t q = 0, f = 0;
  CHECK(r.sub->create_queue(d, &q) == Xe2SubmitStatus::Ok);
  CHECK(r.ggtt.live() == before + 4);   // three context buffers and the sequence buffer
  const uint64_t b[3] = {0x4000'0000, 0x4100'0000, 0x4200'0000};
  Xe2SubmitJob j = parallel_job(b, 3);
  j.user_fence = true;
  j.fence_address = 0x6100'0000;
  j.fence_value = 77;
  CHECK(r.sub->submit(q, j, &f) == Xe2SubmitStatus::Ok && f == 1);
  FakeIntelXe2Engine& e = r.media.engine;
  const std::vector<Dwords> sent = e.take();
  const std::vector<Dwords> reg = of_action(sent, 0x4601);
  CHECK(reg.size() == 1 && of_action(sent, 0x4502).empty());
  if (reg.size() != 1 || reg[0].size() != 17) {
    CHECK(false);
    return;
  }
  const Dwords& m = reg[0];
  const uint32_t id = m[2];
  const uint64_t parent = m[11] | uint64_t{m[12]} << 32;
  const uint32_t pphwsp = static_cast<uint32_t>(parent) & 0xFFFFF000u;
  const uint32_t scratch = pphwsp + 2048;
  CHECK(m[1] == 1 && m[3] == 1 && m[4] == 1);   // kernel-mode flag, video class, the first instance
  CHECK(m[5] == scratch && m[6] == 0 && m[7] == scratch + 1024 && m[8] == 0 && m[9] == 1024 && m[10] == 3);
  CHECK((parent & 1) && ((parent >> 3) & 3) == 3 && (parent & (1u << 8)));
  const uint32_t child1 = m[13] & 0xFFFFF000u, child2 = m[15] & 0xFFFFF000u;
  CHECK(child1 != pphwsp && child2 != pphwsp && child1 != child2 && (m[13] & 1) && (m[15] & 1));
  // Enabled, then scheduled (GuCHuC.md 10.3: a parallel context's first submission sends both).
  const std::vector<Dwords> mode = of_action(sent, 0x1001), sched = of_action(sent, 0x1000);
  CHECK(mode.size() == 1 && sched.size() == 1 && sched[0][1] == id);
  CHECK(r.sub->wait(q, f, 1000) == FenceStatus::Done);
  bool b0 = false, b1 = false, b2 = false;
  for (const uint64_t a : e.ppgtt_batches) b0 = b0 || a == b[0], b1 = b1 || a == b[1], b2 = b2 || a == b[2];
  CHECK(b0 && b1 && b2);
  bool fenced = false;
  for (const auto& wr : e.ppgtt_writes) fenced = fenced || (wr.address == 0x6100'0000 && wr.value == 77);
  CHECK(fenced);
  // The meeting points: go, both joins and both dones hold the job's number.
  CHECK(e.load(scratch + 128) == 1 && e.load(scratch + 192) == 1 && e.load(scratch + 200) == 1);
  CHECK(e.load(scratch + 256) == 1 && e.load(scratch + 264) == 1);
  CHECK(e.semaphore_waits > 0);
  // The work item, exactly: header (type 5, length 5), parent descriptor, id and parent tail, fence id 0, the children's tails.
  const uint32_t ring = scratch + 1024;
  const uint32_t ptail = e.load(pphwsp + 4096 + 4 * reg::kCtxRingTail), t1 = e.load(child1 + 4096 + 4 * reg::kCtxRingTail),
                 t2 = e.load(child2 + 4096 + 4 * reg::kCtxRingTail);
  CHECK(e.load(ring) == (5u | (5u << 16)) && e.load(ring + 4) == static_cast<uint32_t>(parent));
  CHECK(e.load(ring + 8) == ((id & 0xFFFF) | ((ptail / 8) << 18)) && e.load(ring + 12) == 0);
  CHECK(e.load(ring + 16) == t1 / 8 && e.load(ring + 20) == t2 / 8);
  CHECK(e.load(scratch) == 24 && e.load(scratch + 4) == 24 && e.load(scratch + 12) == 1);   // head, tail, active
  // Child 1's ring: the prologue, then exactly its part of the job.
  {
    Xe2JobContext cc;
    cc.engine_class = EngineClass::Video;
    cc.context_ggtt = child1 - kRingDefaultBytes;
    cc.pphwsp_ggtt = child1;
    cc.seqno_ggtt = 0x1000;
    Xe2Job cj;
    cj.batch_address = b[1];
    cj.seqno = 1;
    Xe2ParallelSlot slot;
    slot.index = 1;
    slot.width = 3;
    slot.scratch_ggtt = scratch;
    uint32_t expect[kMaxJobDwords];
    Xe2CommandWriter w{ArrayView<uint32_t>(expect)};
    CHECK(emit_parallel_job(w, cc, cj, slot));
    const uint64_t child_ring = child1 - kRingDefaultBytes;
    bool same = w.size() > 10 && t1 == 8 + ((w.size() + 1) & ~1u) * 4;
    for (uint32_t i = 0; i < w.size(); ++i) same = same && e.load(child_ring + 8 + 4ull * i) == expect[i];
    CHECK(same);
  }
  // Later jobs: one work item and SCHED_CONTEXT each; enough of them to wrap the 1 KiB work queue (a no-op item fills its end).
  for (uint32_t i = 0; i < 60; ++i) {
    const uint64_t more[3] = {0x5000'0000 + i * 0x1000ull, 0x5100'0000 + i * 0x1000ull, 0x5200'0000 + i * 0x1000ull};
    CHECK(r.sub->submit(q, parallel_job(more, 3), &f) == Xe2SubmitStatus::Ok);
    CHECK(r.sub->wait(q, f, 1000) == FenceStatus::Done);
  }
  const std::vector<Dwords> later = e.take();
  CHECK(of_action(later, 0x1000).size() == 60 && of_action(later, 0x4601).empty() && of_action(later, 0x1001).empty());
  CHECK(e.wq_items == 61 && r.sub->counters().wq_items == 61 && f == 61);
  CHECK(e.load(scratch + 128) == 61 && e.load(scratch + 256) == 61 && e.load(scratch + 264) == 61);
  // A hung child: the parent waits for it; the job timeout bans the queue and the GuC resets the engine.
  e.hang_batch = 0x4300'0000;
  const uint64_t hung[3] = {0x4400'0000, 0x4500'0000, 0x4300'0000};
  CHECK(r.sub->submit(q, parallel_job(hung, 3), &f) == Xe2SubmitStatus::Ok);
  r.settle(2);
  CHECK(r.sub->wait(q, f, 0) == FenceStatus::TimedOut);
  r.time.advance(kXe2JobTimeoutUs + 10);
  r.settle();
  CHECK(r.sub->wait(q, f, 0) == FenceStatus::Failed);
  Xe2QueueState st;
  CHECK(r.sub->queue_state(q, &st) && st.banned && st.cause == Xe2BanCause::JobTimeout && st.guc_id == kUcGucIdInvalid);
  CHECK(of_action(e.take(), 0x4503).size() == 1);
  CHECK(r.ggtt.live() == before);   // all three context buffers and the sequence buffer released
  r.sub->kill_queue(q);
  CHECK(r.sub->queue_count() == 0);
  CHECK(e.errors.empty() && r.media.unhandled == 0 && r.gt_resets == 0);
}

void test_parallel_refused() {
  Rig r(nullptr, kXe2JobTimeoutUs, video_part());
  uint64_t q = 0, f = 0;
  Xe2QueueDesc d = queue_desc(EngineClass::Copy);
  d.width = 2;
  CHECK(r.sub->create_queue(d, &q) == Xe2SubmitStatus::BadArgument);   // video classes only
  d = queue_desc(EngineClass::Video, Gt::Media);
  d.width = 0;
  CHECK(r.sub->create_queue(d, &q) == Xe2SubmitStatus::BadArgument);
  d.width = 11;
  CHECK(r.sub->create_queue(d, &q) == Xe2SubmitStatus::BadArgument);
  d.width = 4;   // only three video engines
  CHECK(r.sub->create_queue(d, &q) == Xe2SubmitStatus::BadArgument);
  d.width = 2;
  d.logical_mask = 0x6;   // a placement on instance 2 needs instance 3 for the child
  CHECK(r.sub->create_queue(d, &q) == Xe2SubmitStatus::BadArgument);
  d.logical_mask = 0;
  d.ring_bytes = 32 * 1024;   // tails past 11 bits of qwords
  CHECK(r.sub->create_queue(d, &q) == Xe2SubmitStatus::BadArgument);
  d.ring_bytes = kRingDefaultBytes;
  d.group = Xe2GroupRole::Primary;
  CHECK(r.sub->create_queue(d, &q) == Xe2SubmitStatus::BadArgument);
  d.group = Xe2GroupRole::None;
  d.logical_mask = 0x3;   // two placements of the parent: instances 0 and 1, children on 1 and 2
  CHECK(r.sub->create_queue(d, &q) == Xe2SubmitStatus::Ok);
  const uint64_t one[1] = {0x1000};
  const uint64_t two[2] = {0x1000, 0x2000};
  CHECK(r.sub->submit(q, parallel_job(one, 1), &f) == Xe2SubmitStatus::BadArgument);
  CHECK(r.sub->submit(q, ppgtt_job(0x1000), &f) == Xe2SubmitStatus::BadArgument);
  CHECK(r.sub->submit(q, parallel_job(two, 2), &f) == Xe2SubmitStatus::Ok);
  const std::vector<Dwords> reg = of_action(r.media.engine.take(), 0x4601);
  CHECK(reg.size() == 1 && reg[0][4] == 0x3);
  CHECK(r.sub->wait(q, f, 1000) == FenceStatus::Done);
  uint64_t single = 0;
  CHECK(r.sub->create_queue(queue_desc(EngineClass::Video, Gt::Media), &single) == Xe2SubmitStatus::Ok);
  CHECK(r.sub->submit(single, parallel_job(two, 2), &f) == Xe2SubmitStatus::BadArgument);
  r.sub->kill_queue(q);
  r.sub->kill_queue(single);
  r.settle();
  // GGTT exhaustion at each of the four allocations of a width-3 queue: nothing leaks.
  const uint64_t before = r.ggtt.live();
  d.logical_mask = 0;
  d.width = 3;
  for (int64_t n = 0; n < 4; ++n) {
    r.ggtt.fail_after(n);
    CHECK(r.sub->create_queue(d, &q) == Xe2SubmitStatus::OutOfMemory);
    CHECK(r.ggtt.live() == before);
  }
  r.ggtt.fail_after(-1);
  CHECK(r.media.engine.errors.empty());
}

// 15.4 step 5 for a parallel queue: registered again and one work item with every tail; the heads go back to the oldest job.
void test_parallel_gt_reset() {
  Rig r(nullptr, kXe2JobTimeoutUs, video_part(1));
  Xe2QueueDesc d = queue_desc(EngineClass::Video, Gt::Media);
  d.width = 2;
  uint64_t q = 0, f1 = 0, f2 = 0;
  CHECK(r.sub->create_queue(d, &q) == Xe2SubmitStatus::Ok);
  FakeIntelXe2Engine& e = r.media.engine;
  // A first job runs; the second is cut short by the reset after its child met the parent and finished (its points hold 2).
  const uint64_t z[2] = {0x0F00'0000, 0x0F10'0000};
  uint64_t f0 = 0;
  CHECK(r.sub->submit(q, parallel_job(z, 2), &f0) == Xe2SubmitStatus::Ok && r.sub->wait(q, f0, 1000) == FenceStatus::Done);
  const uint32_t pphwsp = static_cast<uint32_t>(of_action(e.take(), 0x4601)[0][11]) & 0xFFFFF000u;
  const uint32_t scratch = pphwsp + 2048;
  e.paused = true;
  const uint64_t a[2] = {0x1000'0000, 0x1100'0000}, b[2] = {0x1200'0000, 0x1300'0000};
  CHECK(r.sub->submit(q, parallel_job(a, 2), &f1) == Xe2SubmitStatus::Ok);
  CHECK(r.sub->submit(q, parallel_job(b, 2), &f2) == Xe2SubmitStatus::Ok);
  r.sub->stop_scheduling(Gt::Media);
  e.forget_all();
  (void)e.take();
  for (const uint32_t at : {128u, 192u, 200u}) e.store(scratch + at, 2);
  const uint32_t wq_before = e.wq_items;
  r.sub->guc_restarted(Gt::Media);
  CHECK(e.load(scratch + 128) == 1 && e.load(scratch + 192) == 1 && e.load(scratch + 200) == 1);   // back to the job before
  e.paused = false;
  e.run_all();
  r.settle();
  CHECK(r.sub->wait(q, f1, 0) == FenceStatus::Done && r.sub->wait(q, f2, 0) == FenceStatus::Done);
  const std::vector<Dwords> sent = e.take();
  CHECK(of_action(sent, 0x4601).size() == 1 && of_action(sent, 0x1001).size() == 1);
  CHECK(e.wq_items == wq_before + 1);   // the reset queue starts empty: one item covers both jobs
  Xe2QueueState st;
  CHECK(r.sub->queue_state(q, &st) && st.reset && !st.banned && st.completed == 3);
  CHECK(e.ppgtt_batches.size() == 6);
  CHECK(e.load(scratch + 128) == 3 && e.load(scratch + 192) == 3 && e.load(scratch + 200) == 3);
  for (const std::string& error : e.errors) printf("model: %s\n", error.c_str());
  CHECK(e.errors.empty());
}

// --- Multi-queue groups (10.8, GuCHuC.md 10.8) on Nova Lake P (graphics 35.10).

RigPart nova_lake_p() {
  RigPart part;
  part.device = 0xD750;
  part.graphics = 3510;
  part.media = 3500;
  return part;
}

Xe2QueueDesc group_desc(Xe2GroupRole role, uint64_t primary, uint8_t priority, EngineClass cls = EngineClass::Compute) {
  Xe2QueueDesc d = queue_desc(cls);
  d.group = role;
  d.group_primary = primary;
  d.group_priority = priority;
  return d;
}

struct GroupPage {
  Rig& r;
  uint64_t base;
  uint32_t entry(uint32_t p) { return r.load(base + 4 * (32 + 2 * p)); }
  uint32_t owner(uint32_t p) { return r.load(base + 4 * (33 + 2 * p)); }
  uint32_t changed() { return r.load(base + 64); }
};

bool ring_has_queue_drain(Rig& r, uint32_t pphwsp) {
  const uint64_t ring = pphwsp - kRingDefaultBytes;
  for (uint32_t i = 0; i < 256; ++i) {
    const uint32_t d = r.load(ring + 4 * i);
    if ((d & 0xFFFF00FFu) == 0x7A000004u && (d & (1u << 12))) return true;
  }
  return false;
}

void test_multi_queue() {
  {
    Rig lnl;   // no multi-queue before 35.10
    uint64_t q = 0;
    CHECK(lnl.sub->create_queue(group_desc(Xe2GroupRole::Primary, 0, 1), &q) == Xe2SubmitStatus::BadArgument);
  }
  Rig r(nullptr, kXe2JobTimeoutUs, nova_lake_p());
  const uint64_t before = r.ggtt.live();
  uint64_t p = 0, s1 = 0, s2 = 0, bad = 0;
  CHECK(r.sub->create_queue(group_desc(Xe2GroupRole::Primary, 0, 2, EngineClass::Render), &bad) == Xe2SubmitStatus::BadArgument);
  CHECK(r.sub->create_queue(group_desc(Xe2GroupRole::Primary, 0, 3), &bad) == Xe2SubmitStatus::BadArgument);
  CHECK(r.sub->create_queue(group_desc(Xe2GroupRole::Primary, 0, 2), &p) == Xe2SubmitStatus::Ok);
  CHECK(r.ggtt.live() == before + 3);   // context, sequence buffer, group page
  CHECK(r.sub->create_queue(group_desc(Xe2GroupRole::Secondary, 999, 0), &bad) == Xe2SubmitStatus::NoQueue);
  Xe2QueueDesc other_vm = group_desc(Xe2GroupRole::Secondary, p, 0);
  other_vm.root_table_entry = kRoot + 0x1000;
  CHECK(r.sub->create_queue(other_vm, &bad) == Xe2SubmitStatus::BadArgument);
  CHECK(r.sub->create_queue(group_desc(Xe2GroupRole::Secondary, p, 0, EngineClass::Copy), &bad) == Xe2SubmitStatus::BadArgument);
  CHECK(r.sub->create_queue(group_desc(Xe2GroupRole::Secondary, p, 0), &s1) == Xe2SubmitStatus::Ok);
  CHECK(r.sub->create_queue(group_desc(Xe2GroupRole::Secondary, s1, 0), &bad) == Xe2SubmitStatus::BadArgument);   // not a primary
  CHECK(r.sub->create_queue(group_desc(Xe2GroupRole::Secondary, p, 1), &s2) == Xe2SubmitStatus::Ok);
  CHECK(r.primary.engine.take().empty());   // nothing reaches the GuC before the first job

  // The first job, on a secondary: the primary is registered with its group page, the secondary's entry synced, the primary enabled.
  uint64_t f = 0;
  CHECK(r.sub->submit(s1, ppgtt_job(0x1000'0000), &f) == Xe2SubmitStatus::Ok);
  std::vector<Dwords> sent = r.primary.engine.take();
  const std::vector<Dwords> reg = of_action(sent, 0x4602);
  CHECK(reg.size() == 1 && of_action(sent, 0x4502).empty());
  if (reg.size() != 1 || reg[0].size() != 8) {
    CHECK(false);
    return;
  }
  const uint32_t pid = reg[0][2];
  CHECK(reg[0][1] == 1 && reg[0][3] == 4 && reg[0][4] == 1 && reg[0][5] == 0);
  GroupPage page{r, reg[0][6] | uint64_t{reg[0][7]} << 32};
  const std::vector<Dwords> syncs = of_action(sent, 0x4603);
  CHECK(syncs.size() == 1 && syncs[0][1] == pid);
  CHECK(of_action(sent, 0x1001).size() == 1 && of_action(sent, 0x1001)[0][1] == pid);
  CHECK(((r.load(page.base) >> 8) & 0xFF) == 1);
  const uint32_t e0 = page.entry(0), e1 = page.entry(1);
  CHECK((e0 & 1) && ((e0 >> 9) & 3) == 2 && (e1 & 1) && ((e1 >> 9) & 3) == 0 && page.owner(0) == pid && page.owner(1) == pid);
  CHECK(page.changed() == 2);   // only position 1 changed with the last sync
  CHECK(r.sub->wait(s1, f, 1000) == FenceStatus::Done);
  CHECK(ring_has_queue_drain(r, e1 & 0xFFFFF000u));
  CHECK(r.load((e1 & 0xFFFFF000u) - kRingDefaultBytes + 12) == reg::engine::kRingQueueTimestamp);   // the job's first SRM
  Xe2QueueState st;
  CHECK(r.sub->queue_state(s1, &st) && st.guc_id == kUcGucIdInvalid && !st.banned);   // a secondary has no id of its own

  // The primary's own job: SCHED_CONTEXT only. The second secondary: its sync, then SCHED_CONTEXT naming the primary.
  CHECK(r.sub->submit(p, ppgtt_job(0x1100'0000), &f) == Xe2SubmitStatus::Ok);
  sent = r.primary.engine.take();
  CHECK(of_action(sent, 0x1000).size() == 1 && of_action(sent, 0x4603).empty() && of_action(sent, 0x4602).empty());
  CHECK(r.sub->wait(p, f, 1000) == FenceStatus::Done);
  CHECK(r.sub->submit(s2, ppgtt_job(0x1200'0000), &f) == Xe2SubmitStatus::Ok);
  sent = r.primary.engine.take();
  CHECK(of_action(sent, 0x4603).size() == 1 && of_action(sent, 0x1000).size() == 1 && of_action(sent, 0x1000)[0][1] == pid);
  CHECK(((page.entry(2) >> 9) & 3) == 1 && page.changed() == 4);
  CHECK(r.sub->wait(s2, f, 1000) == FenceStatus::Done);
  CHECK(r.sub->counters().group_syncs == 2);

  // Priorities and policies.
  CHECK(r.sub->set_group_priority(s2, 2) == Xe2SubmitStatus::Ok);
  CHECK(of_action(r.primary.engine.take(), 0x4603).size() == 1 && ((page.entry(2) >> 9) & 3) == 2);
  CHECK(r.sub->set_group_priority(p, 0) == Xe2SubmitStatus::BadArgument);    // registered: position 0 is not updated
  CHECK(r.sub->set_group_priority(s2, 3) == Xe2SubmitStatus::BadArgument);
  UcContextPolicies pol;
  CHECK(r.sub->set_policies(s1, pol, kUcPolicyQuantum) == Xe2SubmitStatus::BadArgument);
  CHECK(r.sub->set_policies(p, pol, kUcPolicyQuantum) == Xe2SubmitStatus::Ok);

  // Removing a secondary: its entry is cleared and synced; its memory waits in the primary.
  const uint64_t with_s1 = r.ggtt.live();
  r.sub->kill_queue(s1);
  r.settle();
  sent = r.primary.engine.take();
  CHECK(of_action(sent, 0x4603).size() == 1 && page.entry(1) == 0 && page.changed() == 2);
  CHECK(r.sub->queue_count() == 2 && r.ggtt.live() == with_s1);
  {
    std::lock_guard<std::mutex> g(r.primary.engine.mutex);
    CHECK(r.primary.engine.contexts[pid].members.count(1) == 0 && r.primary.engine.contexts[pid].members.count(2) == 1);
  }
  // A new secondary takes position 1 again.
  uint64_t s3 = 0;
  CHECK(r.sub->create_queue(group_desc(Xe2GroupRole::Secondary, p, 1), &s3) == Xe2SubmitStatus::Ok);
  CHECK(r.sub->submit(s3, ppgtt_job(0x1300'0000), &f) == Xe2SubmitStatus::Ok);
  CHECK(r.sub->wait(s3, f, 1000) == FenceStatus::Done && (page.entry(1) & 1));

  // A hung secondary: its job timeout takes the whole group down (a secondary cannot be preempted alone).
  r.primary.engine.hang_batch = 0x2000'0000;
  uint64_t fh = 0, fp = 0;
  r.primary.engine.paused = true;
  CHECK(r.sub->submit(p, ppgtt_job(0x1400'0000), &fp) == Xe2SubmitStatus::Ok);
  r.primary.engine.paused = false;
  CHECK(r.sub->submit(s2, ppgtt_job(0x2000'0000), &fh) == Xe2SubmitStatus::Ok);
  r.settle(2);
  r.time.advance(kXe2JobTimeoutUs + 10);
  r.settle();
  r.settle();
  CHECK(r.sub->wait(s2, fh, 0) == FenceStatus::Failed);
  CHECK(r.sub->queue_state(s2, &st) && st.banned && st.cause == Xe2BanCause::JobTimeout);
  CHECK(r.sub->queue_state(p, &st) && st.banned && st.cause == Xe2BanCause::JobTimeout && st.guc_id == kUcGucIdInvalid);
  CHECK(r.sub->queue_state(s3, &st) && st.banned && st.cause == Xe2BanCause::GroupGone);
  sent = r.primary.engine.take();
  CHECK(of_action(sent, 0x4503).size() == 1 && of_action(sent, 0x4503)[0][1] == pid);
  uint64_t f2 = 0;
  CHECK(r.sub->submit(s3, ppgtt_job(0x1000), &f2) == Xe2SubmitStatus::Banned);
  CHECK(r.sub->create_queue(group_desc(Xe2GroupRole::Secondary, p, 1), &bad) == Xe2SubmitStatus::Banned);
  r.sub->kill_queue(p);
  r.sub->kill_queue(s2);
  r.sub->kill_queue(s3);
  r.settle();
  CHECK(r.sub->queue_count() == 0 && r.ggtt.live() == before);
  CHECK(r.primary.engine.errors.empty() && r.primary.unhandled == 0);
}

void test_multi_queue_reset_and_errors() {
  Rig r(nullptr, kXe2JobTimeoutUs, nova_lake_p());
  const uint64_t before = r.ggtt.live();
  uint64_t p = 0, s = 0, f = 0;
  CHECK(r.sub->create_queue(group_desc(Xe2GroupRole::Primary, 0, 1, EngineClass::Copy), &p) == Xe2SubmitStatus::Ok);
  CHECK(r.sub->create_queue(group_desc(Xe2GroupRole::Secondary, p, 1, EngineClass::Copy), &s) == Xe2SubmitStatus::Ok);
  // A group priority set before registration needs no sync.
  CHECK(r.sub->set_group_priority(p, 0) == Xe2SubmitStatus::Ok);
  CHECK(r.sub->set_group_priority(s, 2) == Xe2SubmitStatus::Ok && r.primary.engine.take().empty());
  FakeIntelXe2Engine& e = r.primary.engine;
  e.paused = true;
  CHECK(r.sub->submit(s, ppgtt_job(0x1000'0000), &f) == Xe2SubmitStatus::Ok);
  // 15.4: the GT is reset with the secondary's job pending.
  r.sub->stop_scheduling(Gt::Primary);
  e.forget_all();
  (void)e.take();
  e.paused = false;
  r.sub->guc_restarted(Gt::Primary);
  r.settle();
  CHECK(r.sub->wait(s, f, 0) == FenceStatus::Done);
  std::vector<Dwords> sent = e.take();
  const std::vector<Dwords> reg = of_action(sent, 0x4602);
  CHECK(reg.size() == 1 && of_action(sent, 0x4603).size() == 1 && of_action(sent, 0x1001).size() == 1);
  const uint32_t pid = reg.empty() ? 0 : reg[0][2];
  GroupPage page{r, reg.empty() ? 0 : (reg[0][6] | uint64_t{reg[0][7]} << 32)};
  CHECK(((page.entry(0) >> 9) & 3) == 0 && ((page.entry(1) >> 9) & 3) == 2);
  Xe2QueueState st;
  CHECK(r.sub->queue_state(s, &st) && st.reset);
  // NOTIFY_MULTI_QUEUE_CGP_CONTEXT_ERROR (dword 2: the primary's id) bans the group.
  e.paused = true;
  CHECK(r.sub->submit(s, ppgtt_job(0x1100'0000), &f) == Xe2SubmitStatus::Ok);
  CHECK(r.primary.ct_model.post(FakeIntelUcCtGuc::event(0x4605, {0, 0, pid, 0, 0, 0})));
  r.settle();
  e.paused = false;
  r.settle();
  CHECK(r.sub->wait(s, f, 0) == FenceStatus::Failed);
  CHECK(r.sub->queue_state(p, &st) && st.cause == Xe2BanCause::MultiQueueError && st.guc_id == kUcGucIdInvalid);
  CHECK(r.sub->queue_state(s, &st) && st.cause == Xe2BanCause::GroupGone);
  r.sub->kill_queue(p);
  r.sub->kill_queue(s);
  r.settle();
  CHECK(r.ggtt.live() == before);
  // The GuC never answers the group sync: after 1 s the group is banned and a GT reset asked for.
  uint64_t p2 = 0, s2 = 0, f2 = 0;
  CHECK(r.sub->create_queue(group_desc(Xe2GroupRole::Primary, 0, 1), &p2) == Xe2SubmitStatus::Ok);
  CHECK(r.sub->create_queue(group_desc(Xe2GroupRole::Secondary, p2, 1), &s2) == Xe2SubmitStatus::Ok);
  e.hold_cgp_sync = true;
  const uint32_t resets = r.gt_resets;
  CHECK(r.sub->submit(s2, ppgtt_job(0x1200'0000), &f2) == Xe2SubmitStatus::Ok);
  r.settle();
  CHECK(r.gt_resets > resets);
  CHECK(r.sub->queue_state(p2, &st) && st.banned && st.cause == Xe2BanCause::GroupSyncTimeout);
  // The reset follows: the GuC forgets the group and the teardown finishes.
  e.hold_cgp_sync = false;
  r.sub->stop_scheduling(Gt::Primary);
  e.forget_all();
  r.sub->guc_restarted(Gt::Primary);
  r.settle();
  CHECK(r.sub->wait(s2, f2, 0) == FenceStatus::Failed);
  CHECK(r.sub->queue_state(s2, &st) && st.cause == Xe2BanCause::GroupGone);
  r.sub->kill_queue(p2);
  r.sub->kill_queue(s2);
  r.settle();
  CHECK(r.sub->queue_count() == 0 && r.ggtt.live() == before);
  CHECK(e.errors.empty());
}

// --- Threads: a group's queues and a parallel queue submitting at once, with the completion worker.

void test_group_threads() {
  RigPart part = nova_lake_p();
  part.engines |= engine_bit(EngineId::Vcs1);
  Rig r(nullptr, kXe2JobTimeoutUs, part);
  r.primary.engine.on_interrupt = [&r](uint32_t) { r.sub->engine_interrupt(EngineId::Ccs0, kIrqUser); };
  r.media.engine.on_interrupt = [&r](uint32_t) { r.sub->engine_interrupt(EngineId::Vcs0, kIrqUser); };
  CHECK(r.sub->start_worker());
  uint64_t p = 0;
  CHECK(r.sub->create_queue(group_desc(Xe2GroupRole::Primary, 0, 1), &p) == Xe2SubmitStatus::Ok);
  constexpr int kThreads = 4, kJobs = 40;
  std::atomic<int> done{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&r, &done, p, t] {
      uint64_t q = p;
      if (t == 3) {
        Xe2QueueDesc d = queue_desc(EngineClass::Video, Gt::Media, 4096);
        d.width = 2;
        if (r.sub->create_queue(d, &q) != Xe2SubmitStatus::Ok) return;
      } else if (t > 0) {
        Xe2QueueDesc d = group_desc(Xe2GroupRole::Secondary, p, static_cast<uint8_t>(t % 3));
        if (r.sub->create_queue(d, &q) != Xe2SubmitStatus::Ok) return;
      }
      for (int i = 0; i < kJobs; ++i) {
        uint64_t f = 0;
        const uint64_t batches[2] = {0x1000'0000 + uint64_t(t) * 0x100000 + i * 0x1000ull, 0x2000'0000 + i * 0x1000ull};
        Xe2SubmitJob j = t == 3 ? parallel_job(batches, 2) : ppgtt_job(batches[0]);
        Xe2SubmitStatus s;
        while ((s = r.sub->submit(q, j, &f)) == Xe2SubmitStatus::NoSpace) r.sub->poll();
        if (s != Xe2SubmitStatus::Ok) return;
        if (r.sub->wait(q, f, 10'000'000) != FenceStatus::Done) return;
      }
      if (t > 0) r.sub->kill_queue(q);
      ++done;
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(done == kThreads);
  r.sub->kill_queue(p);
  r.settle();
  CHECK(r.sub->queue_count() == 0 && r.sub->counters().completed == uint64_t{kThreads} * kJobs);
  CHECK(r.primary.engine.errors.empty() && r.media.engine.errors.empty());
}

}  // namespace

int main() {
  test_render_queue();
  test_every_class();
  test_user_fence_and_ring();
  test_job_timeout();
  test_guc_reported_hang();
  test_kill();
  test_gt_reset();
  test_wedged();
  test_golden_images();
  test_migration();
  test_failures();
  test_threads();
  test_parallel();
  test_parallel_refused();
  test_parallel_gt_reset();
  test_multi_queue();
  test_multi_queue_reset_and_errors();
  test_group_threads();
  if (g_failed) {
    printf("IntelXe2SubmissionTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("IntelXe2SubmissionTest: all passed\n");
  return 0;
}
