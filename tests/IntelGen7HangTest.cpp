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

// Hang detection and recovery (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 15, hang policy items 1 to 6) against a register
// model of the GT (MI_MODE idles when STOP_RING is set; GDRST clears its bits unless told to stick), real rings filled by the unit's
// request builder, and status pages the test moves as the "GPU" progresses: heartbeats only while busy, the hang declared when a
// heartbeat is still outstanding one interval later, the RING_WAIT kick, the guilty request (fence failed, payload MI_NOOP, breadcrumb
// kept, the ring restarting at it), the innocent replay, the engine reset and its fall-back to a full reset with every engine's restart
// head, a GT that never comes back or answers all-ones (every fence fails), "no heartbeat" from failed submissions and from missed
// ticks counted once per interval (several threads at once), the ban rules, the kept report with its register capture and copies,
// copy and allocation failures, and the refused arguments.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Hang.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_gen7;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using hardware::driver::FenceStatus;
using hardware::intel_mem::BatchMode;
using hardware::intel_mem::IntelMemRing;
using hardware::intel_mem::MemStatus;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); g_failed.fetch_add(1); } } while (0)

namespace {

constexpr uint32_t kGdrst = 0x941c;
constexpr uint32_t kScratch = 0x00200000, kStatusPage = 0x00300000;
constexpr uint64_t kInterval = kDefaultHeartbeatMs * 1000;
constexpr uint32_t kRingBases[kEngineCount] = {0x2000, 0x12000, 0x22000, 0x1a000};

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

class FakePages final : public IIntelGen7StatusPages {
 public:
  uint32_t read_seqno(Engine engine) override { return value[static_cast<uint32_t>(engine)].load(); }
  std::atomic<uint32_t> value[kEngineCount] = {};
};

struct ResetHooks final : public IIntelGen7ResetHooks {
  MemStatus reinit_gt() override {
    calls.push_back("reinit");
    return MemStatus::Ok;
  }
  MemStatus bring_up_engine(Engine engine, uint32_t head) override {
    calls.push_back("bring_up " + std::to_string(static_cast<int>(engine)));
    heads[static_cast<uint32_t>(engine)] = head;
    return MemStatus::Ok;
  }
  MemStatus restore_fences() override {
    calls.push_back("fences");
    return MemStatus::Ok;
  }
  MemStatus restore_l3_remap() override {
    calls.push_back("l3");
    return MemStatus::Ok;
  }
  MemStatus restore_interrupts() override {
    calls.push_back("irq");
    return MemStatus::Ok;
  }
  MemStatus power_up() override {
    calls.push_back("power");
    return MemStatus::Ok;
  }
  void force_context_reload() override { calls.push_back("reload"); }
  bool called(const std::string& c) const {
    for (const auto& x : calls)
      if (x == c) return true;
    return false;
  }
  std::vector<std::string> calls;
  uint32_t heads[kEngineCount] = {0xdead, 0xdead, 0xdead, 0xdead};
};

struct Rig;

struct HangHooks final : public IIntelGen7HangHooks {
  explicit HangHooks(Rig& r) : rig(r) {}
  IntelMemRing* ring(Engine engine) override;
  MemStatus submit_heartbeat(Engine engine, Gen7TrackedRequest* out) override;
  bool copy_gpu_memory(uint32_t ggtt, uint32_t bytes, ByteBuffer& out) override {
    copies.push_back({ggtt, bytes});
    if (refuse_copy) return false;
    for (uint32_t i = 0; i < bytes; ++i)
      if (!out.put8(static_cast<uint8_t>(ggtt + i))) return false;
    return true;
  }
  Rig& rig;
  MemStatus beat_status = MemStatus::Ok;
  bool refuse_copy = false;
  std::vector<std::pair<uint32_t, uint32_t>> copies;
};

// The GT: MI_MODE masked with MODE_IDLE following STOP_RING; GDRST bits clear when read unless they are in `stuck`.
struct Rig {
  explicit Rig(uint16_t device)
      : v(variant(device)), m("bar0", 0x200000), mmio(m), pages(), completion(pages, nullptr, v), reset(mmio, time, v),
        commands(v, kScratch), requests(commands, v), hooks(*this),
        hang(arena, mmio, time, v, completion, reset, reset_hooks, hooks) {
    for (uint32_t base : kRingBases) {
      m.define(base + 0x9c).on_write([this, base](uint64_t value) {
        const uint32_t mask = static_cast<uint32_t>(value >> 16), bits = static_cast<uint32_t>(value) & mask;
        uint32_t& mode = mi_mode[base == 0x2000 ? 0 : base == 0x12000 ? 1 : base == 0x22000 ? 2 : 3];
        mode = (mode & ~mask) | bits;
        m.poke(base + 0x9c, (mode & kMiModeStopRing) ? (mode | kMiModeIdle) : mode);
      });
    }
    m.define(kGdrst).on_write([this](uint64_t value) { gdrst = static_cast<uint32_t>(value); })
        .on_read([this](uint64_t) -> uint64_t { return gdrst & stuck; });
    for (uint32_t e = 0; e < kEngineCount; ++e) {
      memory[e].assign(1024, 0);
      if (has_engine(v, static_cast<Engine>(e)) &&
          ring[e].init(ArrayView<uint32_t>(memory[e].data(), memory[e].size()), 0x400000 + e * 0x10000, mem_device(v), false) !=
              MemStatus::Ok) {
        printf("ring init\n");
      }
    }
  }

  // A request on `engine` with one user batch, tracked.
  Gen7TrackedRequest submit(Engine engine, Gen7ContextHangState* context = nullptr, uint32_t batch = 0x10000, uint32_t bytes = 64) {
    Gen7TrackedRequest t;
    t.fence = completion.next(engine);
    const Gen7Batch batches[] = {{batch, BatchMode::User}};
    Gen7Request q;
    q.engine = engine;
    q.status_page = kStatusPage;
    q.seqno = IntelGen7Completion::seqno(t.fence);
    q.batches = ArrayView<const Gen7Batch>(batches);
    if (requests.emit(ring[static_cast<uint32_t>(engine)], q, &t.span) != MemStatus::Ok) printf("emit failed\n");
    t.context = context;
    t.batch = batch;
    t.batch_bytes = bytes;
    if (engine == Engine::Render) t.context_image = 0x600000, t.context_image_bytes = 32;
    if (hang.track(engine, t) != MemStatus::Ok) printf("track failed\n");
    return t;
  }
  // The GPU finished everything up to `fence` on `engine`.
  void complete(Engine engine, uint64_t fence) {
    pages.value[static_cast<uint32_t>(engine)] = IntelGen7Completion::seqno(fence);
    // Everything done: the ring's space is free again (the device's retire path moves the software head).
    IntelMemRing& rg = ring[static_cast<uint32_t>(engine)];
    if (fence == completion.last_created(engine) && rg.set_head(rg.tail()) != MemStatus::Ok) printf("set_head\n");
  }
  uint32_t gdrst_writes() const { return static_cast<uint32_t>(m.writes_to(kGdrst).size()); }
  std::vector<uint64_t> gdrst_values() const {
    std::vector<uint64_t> out;
    for (auto value : m.writes_to(kGdrst)) out.push_back(value);
    return out;
  }

  DmaArena arena;
  Gen7Variant v;
  RegisterModel m;
  FakeDriverTime time;
  IntelGen7RawMmio mmio;
  FakePages pages;
  IntelGen7Completion completion;
  IntelGen7Reset reset;
  IntelGen7Commands commands;
  IntelGen7Requests requests;
  ResetHooks reset_hooks;
  HangHooks hooks;
  std::vector<uint32_t> memory[kEngineCount];
  IntelMemRing ring[kEngineCount];
  IntelGen7Hang hang;
  uint32_t mi_mode[kEngineCount] = {};
  uint32_t gdrst = 0;
  uint32_t stuck = 0;
};

IntelMemRing* HangHooks::ring(Engine engine) {
  return has_engine(rig.v, engine) ? &rig.ring[static_cast<uint32_t>(engine)] : nullptr;
}

MemStatus HangHooks::submit_heartbeat(Engine engine, Gen7TrackedRequest* out) {
  if (beat_status != MemStatus::Ok) return beat_status;
  out->fence = rig.completion.next(engine);
  Gen7Request q;
  q.engine = engine;
  q.status_page = kStatusPage;
  q.seqno = IntelGen7Completion::seqno(out->fence);
  return rig.requests.emit(rig.ring[static_cast<uint32_t>(engine)], q, &out->span);
}

bool all_noop(const std::vector<uint32_t>& memory, uint32_t from, uint32_t to) {
  for (uint32_t i = from / 4; i < to / 4; ++i)
    if (memory[i] != mi::kNoop) return false;
  return true;
}

void test_ban_rules() {
  Gen7ClientHangState client;
  Gen7ContextHangState c;
  c.client = &client;
  CHECK(!record_guilty_hang(c, 1'000'000) && !record_guilty_hang(c, 2'000'000));
  CHECK(record_guilty_hang(c, 100'000'000) && c.banned && c.hangs == 3 && client.bans == 1 && !admit(c));
  CHECK(record_guilty_hang(c, 500'000'000) && client.bans == 1);   // stays banned, counted once
  // Spaced out: the older of the two previous hangs is 120 s or more ago.
  Gen7ContextHangState d;
  CHECK(!record_guilty_hang(d, 0) && !record_guilty_hang(d, 60'000'000));
  CHECK(!record_guilty_hang(d, 120'000'000));          // exactly 120 s after the first: not "less than"
  CHECK(record_guilty_hang(d, 179'999'999) && d.banned);   // 60 s and 120 s ago -> 119.99 s window
  // Not recoverable: banned at once; not bannable: never, even when not recoverable.
  Gen7ContextHangState e;
  e.recoverable = false;
  CHECK(record_guilty_hang(e, 5) && admit(e) == false);
  Gen7ContextHangState f;
  f.bannable = false;
  f.recoverable = false;
  for (uint64_t t = 0; t < 10; ++t) CHECK(!record_guilty_hang(f, t));
  CHECK(f.hangs == 10 && admit(f));
}

void test_heartbeat_only_while_busy() {
  Rig r(0x0162);
  r.time.advance(10 * kInterval);
  CHECK(r.hang.tick() == MemStatus::Ok && r.hang.counters().heartbeats == 0);
  const auto a = r.submit(Engine::Render);
  r.time.advance(kInterval - 1);
  CHECK(r.hang.tick() == MemStatus::Ok && r.hang.counters().heartbeats == 0);
  r.time.advance(1);
  const uint32_t tail = r.ring[0].tail();
  CHECK(r.hang.tick() == MemStatus::Ok && r.hang.counters().heartbeats == 1);
  CHECK(r.ring[0].tail() != tail && r.hang.in_flight(Engine::Render) == 2);
  // The heartbeat (fence a + 1) completes: no hang at the next interval, and once everything is done no more heartbeats.
  r.complete(Engine::Render, a.fence + 1);
  r.time.advance(kInterval);
  CHECK(r.hang.tick() == MemStatus::Ok && r.hang.counters().hangs == 0 && r.hang.in_flight(Engine::Render) == 0);
  r.time.advance(5 * kInterval);
  CHECK(r.hang.tick() == MemStatus::Ok && r.hang.counters().heartbeats == 1 && r.gdrst_writes() == 0);
  // An engine that keeps finishing work: each heartbeat comes back within its interval, and new work keeps it busy for many intervals.
  for (int i = 0; i < 6; ++i) {
    (void)r.submit(Engine::Video);
    r.time.advance(kInterval);
    CHECK(r.hang.tick() == MemStatus::Ok);
    r.complete(Engine::Video, r.completion.last_created(Engine::Video));   // the work and the heartbeat behind it complete
  }
  CHECK(r.hang.counters().hangs == 0 && r.hang.counters().heartbeats == 7);
}

void test_hang_engine_reset() {
  Rig r(0x0162);
  Gen7ClientHangState client;
  Gen7ContextHangState ctx;
  ctx.client = &client;
  const auto done = r.submit(Engine::Render);
  r.complete(Engine::Render, done.fence);
  const auto guilty = r.submit(Engine::Render, &ctx, 0x20000, 128);
  const auto innocent = r.submit(Engine::Render, nullptr, 0x30000);
  const auto video = r.submit(Engine::Video);
  // The guilty request's breadcrumb is after its payload; remember it.
  const std::vector<uint32_t> tail_of_guilty(r.memory[0].begin() + guilty.span.payload_end / 4, r.memory[0].begin() + guilty.span.end / 4);
  r.m.poke(0x20b0, 0x10);   // EIR: something to capture and clear

  r.time.advance(kInterval);
  CHECK(r.hang.tick() == MemStatus::Ok && r.hang.counters().heartbeats == 2);   // render and video
  r.complete(Engine::Video, r.completion.last_created(Engine::Video));
  r.time.advance(kInterval);
  CHECK(r.hang.tick() == MemStatus::Ok);
  const Gen7HangCounters c = r.hang.counters();
  CHECK(c.hangs == 1 && c.engine_resets == 1 && c.full_resets == 0 && c.failed_resets == 0);
  // Engine reset: render bit, twice (the no-op second reset).
  CHECK(r.gdrst_values() == std::vector<uint64_t>({kGdrstRender, kGdrstRender}));
  // Blame: the guilty fence failed, the earlier one stays done, the innocent ones not signalled.
  CHECK(r.completion.wait(Engine::Render, guilty.fence, 0) == FenceStatus::Failed);
  CHECK(r.completion.wait(Engine::Render, done.fence, 0) == FenceStatus::Done);
  CHECK(!r.completion.finished(Engine::Render, innocent.fence));
  CHECK(all_noop(r.memory[0], guilty.span.payload_start, guilty.span.payload_end));
  CHECK(std::vector<uint32_t>(r.memory[0].begin() + guilty.span.payload_end / 4, r.memory[0].begin() + guilty.span.end / 4) ==
        tail_of_guilty);
  CHECK(!all_noop(r.memory[0], innocent.span.payload_start, innocent.span.payload_end));
  // The ring restarts at the guilty request; only the render engine was brought up again, then interrupts and the context reload.
  CHECK(r.reset_hooks.heads[0] == guilty.span.start && r.reset_hooks.heads[1] == 0xdead);
  CHECK(r.reset_hooks.calls == std::vector<std::string>({"bring_up 0", "irq", "reload"}));
  CHECK(ctx.hangs == 1 && !ctx.banned && r.hang.in_flight(Engine::Render) == 2);   // the innocent request and the heartbeat
  // The report: registers, the ring, the guilty batch and context image.
  const Gen7HangReport* report = r.hang.report();
  CHECK(report != nullptr);
  if (report) {
    CHECK(report->engine == Engine::Render && report->reason == Gen7HangReason::Heartbeat && report->reset == Gen7ResetKind::Engine);
    CHECK(report->reset_status == MemStatus::Ok && report->registers_valid && report->registers_cleared);
    CHECK(report->registers.eir == 0x10);
    CHECK(report->guilty && report->guilty_fence == guilty.fence && !report->guilty_kernel && !report->banned);
    CHECK(report->ring_head == guilty.span.start && report->copies_complete);
    CHECK(report->batch.size() == 128 && report->batch.view()[0] == 0x00 && report->context_image.size() == 32);
    CHECK(report->ring.size() == r.memory[0].size() * 4);
  }
  CHECK(r.hooks.copies == std::vector<std::pair<uint32_t, uint32_t>>({{0x20000, 128}, {0x600000, 32}}));
  CHECK(r.m.writes_to(0x20b0).size() == 1);   // EIR cleared by writing it back
  // The video engine's work was not touched.
  CHECK(r.completion.wait(Engine::Video, video.fence, 0) == FenceStatus::Done);

  // The replay finishes: no new hang.
  r.complete(Engine::Render, r.completion.last_created(Engine::Render));
  r.time.advance(3 * kInterval);
  CHECK(r.hang.tick() == MemStatus::Ok && r.hang.counters().hangs == 1 && r.hang.in_flight(Engine::Render) == 0);
  CHECK(r.completion.wait(Engine::Render, innocent.fence, 0) == FenceStatus::Done);

  // A second hang: the first report is kept, the second dropped; after clear_report the next one is kept.
  const auto g2 = r.submit(Engine::Render, &ctx);
  CHECK(r.hang.force_reset(Engine::Render) == MemStatus::Ok);
  CHECK(r.hang.counters().dropped_reports == 1 && r.hang.report()->guilty_fence == guilty.fence);
  CHECK(r.completion.wait(Engine::Render, g2.fence, 0) == FenceStatus::Failed);
  r.hang.clear_report();
  CHECK(r.hang.report() == nullptr);
  // Third hang of the context within 120 s: banned.
  const auto g3 = r.submit(Engine::Render, &ctx);
  CHECK(r.hang.force_reset(Engine::Render) == MemStatus::Ok);
  CHECK(ctx.banned && client.bans == 1 && r.hang.report() && r.hang.report()->banned && r.hang.report()->reason == Gen7HangReason::Forced);
  CHECK(r.hang.report()->guilty_fence == g3.fence);
}

void test_ring_wait_kick() {
  Rig r(0x0162);
  (void)r.submit(Engine::Blitter);
  r.m.poke(0x22000 + 0x3c, 0x0001f001u | kRingCtlWait);
  r.time.advance(kInterval);
  CHECK(r.hang.tick() == MemStatus::Ok);   // heartbeat
  r.time.advance(kInterval);
  CHECK(r.hang.tick() == MemStatus::Ok && r.hang.counters().kicks == 1 && r.hang.counters().hangs == 0);
  CHECK(r.m.writes_to(0x2203c).size() == 1 && r.m.writes_to(0x2203c)[0] == (0x0001f001u | kRingCtlWait));
  r.time.advance(kInterval - 1);
  CHECK(r.hang.tick() == MemStatus::Ok && r.hang.counters().hangs == 0);
  r.time.advance(1);
  CHECK(r.hang.tick() == MemStatus::Ok && r.hang.counters().hangs == 1 && r.hang.counters().kicks == 1);
  CHECK(r.gdrst_values() == std::vector<uint64_t>({kGdrstBlitter, kGdrstBlitter}));
}

void test_full_reset_fallback() {
  Rig r(0x0412);   // Haswell GT2: four engines
  const auto g = r.submit(Engine::Video);
  const auto other = r.submit(Engine::Render);
  r.stuck = kGdrstMedia;   // the engine reset never acknowledges
  CHECK(r.hang.force_reset(Engine::Video) == MemStatus::Ok);
  const Gen7HangCounters c = r.hang.counters();
  CHECK(c.failed_resets == 1 && c.full_resets == 1 && c.engine_resets == 0);
  const auto writes = r.gdrst_values();
  CHECK(writes.size() == 3 && writes[0] == kGdrstMedia && writes[1] == kGdrstFull && writes[2] == kGdrstFull);
  // Every engine brought up: the hung one at its guilty request, the render engine at its first incomplete request, the idle ones at
  // their tails (empty).
  CHECK(r.reset_hooks.called("reinit") && r.reset_hooks.called("fences") && r.reset_hooks.called("power"));
  CHECK(r.reset_hooks.heads[1] == g.span.start && r.reset_hooks.heads[0] == other.span.start);
  CHECK(r.reset_hooks.heads[2] == r.ring[2].tail() && r.reset_hooks.heads[3] == r.ring[3].tail());
  CHECK(r.hang.report() && r.hang.report()->reset == Gen7ResetKind::Full && r.hang.report()->reset_status == MemStatus::Ok);
  CHECK(!r.completion.finished(Engine::Render, other.fence) && !r.hang.lost());
}

void test_lost() {
  // Neither reset acknowledges: the GT is lost, every fence fails, nothing more is accepted.
  Rig r(0x0162);
  const auto a = r.submit(Engine::Render);
  const auto b = r.submit(Engine::Render);
  const auto c = r.submit(Engine::Video);
  r.stuck = kGdrstRender | kGdrstFull;
  CHECK(r.hang.force_reset(Engine::Render) == MemStatus::Timeout && r.hang.lost());
  CHECK(r.completion.wait(Engine::Render, a.fence, 0) == FenceStatus::Failed);
  CHECK(r.completion.wait(Engine::Render, b.fence, 0) == FenceStatus::Failed);
  CHECK(r.completion.wait(Engine::Video, c.fence, 0) == FenceStatus::Failed);
  CHECK(r.hang.tick() == MemStatus::Dead && r.hang.force_reset(Engine::Render) == MemStatus::Dead);
  Gen7TrackedRequest t;
  t.fence = 99;
  CHECK(r.hang.track(Engine::Render, t) == MemStatus::Dead);
  CHECK(r.hang.report() && r.hang.report()->reset_status == MemStatus::Timeout && r.hang.in_flight(Engine::Render) == 0);

  // A device that answers all-ones.
  Rig d(0x0162);
  const auto x = d.submit(Engine::Blitter);
  d.time.advance(kInterval);
  CHECK(d.hang.tick() == MemStatus::Ok);
  d.m.set_dead(true);
  d.time.advance(kInterval);
  CHECK(d.hang.tick() == MemStatus::Dead && d.hang.lost());
  CHECK(d.completion.wait(Engine::Blitter, x.fence, 0) == FenceStatus::Failed);
  CHECK(d.completion.wait(Engine::Blitter, d.completion.last_created(Engine::Blitter), 0) == FenceStatus::Failed);
  CHECK(d.hang.report() && !d.hang.report()->registers_valid);
}

void test_no_heartbeat() {
  // Submissions refused twice in a row (one interval apart).
  Rig r(0x0162);
  const auto a = r.submit(Engine::Render);
  r.hooks.beat_status = MemStatus::Busy;
  r.time.advance(kInterval);
  CHECK(r.hang.tick() == MemStatus::Ok && r.hang.counters().missed_heartbeats == 1 && r.hang.counters().hangs == 0);
  r.time.advance(kInterval / 2);
  CHECK(r.hang.tick() == MemStatus::Ok && r.hang.counters().missed_heartbeats == 1);   // not yet due again
  r.time.advance(kInterval / 2);
  CHECK(r.hang.tick() == MemStatus::Ok && r.hang.counters().hangs == 1);
  CHECK(r.hang.report() && r.hang.report()->reason == Gen7HangReason::NoHeartbeat);
  CHECK(r.completion.wait(Engine::Render, a.fence, 0) == FenceStatus::Failed);
  // A submission that succeeds in between resets the count.
  Rig s(0x0162);
  (void)s.submit(Engine::Render);
  s.hooks.beat_status = MemStatus::NoSpace;
  s.time.advance(kInterval);
  CHECK(s.hang.tick() == MemStatus::Ok);
  s.hooks.beat_status = MemStatus::Ok;
  s.time.advance(kInterval);
  CHECK(s.hang.tick() == MemStatus::Ok && s.hang.counters().heartbeats == 1);
  s.complete(Engine::Render, s.completion.last_created(Engine::Render));
  s.hooks.beat_status = MemStatus::Busy;
  (void)s.submit(Engine::Render);
  s.time.advance(kInterval);
  CHECK(s.hang.tick() == MemStatus::Ok && s.hang.counters().hangs == 0);
  // Another failure is passed up and is no hang.
  Rig f(0x0162);
  (void)f.submit(Engine::Render);
  f.hooks.beat_status = MemStatus::NoWake;
  f.time.advance(kInterval);
  CHECK(f.hang.tick() == MemStatus::NoWake && f.hang.counters().hangs == 0);

  // Missed ticks: counted only once a heartbeat is due, once per interval.
  Rig m(0x0162);
  (void)m.submit(Engine::Render);
  m.hang.note_missed_tick(Engine::Render);   // not due
  m.time.advance(kInterval);
  m.hang.note_missed_tick(Engine::Render);
  m.hang.note_missed_tick(Engine::Render);   // same interval: not counted again
  m.hooks.beat_status = MemStatus::Ok;
  CHECK(m.hang.tick() == MemStatus::Ok && m.hang.counters().hangs == 0);   // one miss, then a heartbeat sent: count reset
  CHECK(m.hang.counters().heartbeats == 1);
  Rig n(0x0162);
  (void)n.submit(Engine::Render);
  n.time.advance(kInterval);
  n.hang.note_missed_tick(Engine::Render);
  n.time.advance(kInterval);
  n.hang.note_missed_tick(Engine::Render);
  CHECK(n.hang.tick() == MemStatus::Ok && n.hang.counters().hangs == 1 && n.hang.report()->reason == Gen7HangReason::NoHeartbeat);
  // Many timers missing at once count one miss.
  Rig t(0x0162);
  (void)t.submit(Engine::Video);
  t.time.advance(kInterval);
  std::vector<std::thread> threads;
  for (int i = 0; i < 8; ++i)
    threads.emplace_back([&t] {
      for (int k = 0; k < 100; ++k) t.hang.note_missed_tick(Engine::Video);
    });
  for (auto& th : threads) th.join();
  t.hooks.beat_status = MemStatus::Busy;   // one more failure would make two
  CHECK(t.hang.tick() == MemStatus::Ok && t.hang.counters().hangs == 1);   // the counted miss plus this failure
  Rig u(0x0162);
  (void)u.submit(Engine::Video);
  u.time.advance(kInterval);
  std::vector<std::thread> more;
  for (int i = 0; i < 8; ++i)
    more.emplace_back([&u] {
      for (int k = 0; k < 100; ++k) u.hang.note_missed_tick(Engine::Video);
    });
  for (auto& th : more) th.join();
  CHECK(u.hang.tick() == MemStatus::Ok && u.hang.counters().hangs == 0 && u.hang.counters().heartbeats == 1);
}

void test_detection_off_and_arguments() {
  Rig r(0x0162);
  CHECK(r.hang.heartbeat_interval_ms(Engine::Render) == kDefaultHeartbeatMs);
  CHECK(r.hang.set_heartbeat_interval_ms(Engine::Render, 0) == MemStatus::Ok && r.hang.heartbeat_interval_ms(Engine::Render) == 0);
  CHECK(r.hang.set_heartbeat_interval_ms(Engine::VideoEnhance, 100) == MemStatus::BadArgument);   // Ivy Bridge has no VEBOX
  CHECK(r.hang.set_heartbeat_interval_ms(Engine::Render, UINT64_MAX) == MemStatus::BadArgument);
  (void)r.submit(Engine::Render);
  r.hang.note_missed_tick(Engine::Render);
  for (int i = 0; i < 5; ++i) {
    r.time.advance(kInterval);
    r.hang.note_missed_tick(Engine::Render);
    CHECK(r.hang.tick() == MemStatus::Ok);
  }
  CHECK(r.hang.counters().heartbeats == 0 && r.hang.counters().hangs == 0);
  // A shorter interval.
  CHECK(r.hang.set_heartbeat_interval_ms(Engine::Render, 100) == MemStatus::Ok);
  r.time.advance(100'000);
  CHECK(r.hang.tick() == MemStatus::Ok && r.hang.counters().heartbeats == 1);
  r.time.advance(100'000);
  CHECK(r.hang.tick() == MemStatus::Ok && r.hang.counters().hangs == 1);

  // Tracking: fences must grow; the table fills.
  Rig t(0x0162);
  Gen7TrackedRequest q;
  q.fence = 5;
  CHECK(t.hang.track(Engine::Render, q) == MemStatus::Ok && t.hang.track(Engine::Render, q) == MemStatus::BadArgument);
  CHECK(t.hang.track(Engine::VideoEnhance, q) == MemStatus::BadArgument && t.hang.force_reset(Engine::VideoEnhance) == MemStatus::BadArgument);
  for (uint32_t i = 1; i < kMaxTrackedRequests; ++i) {
    q.fence = 5 + i;
    CHECK(t.hang.track(Engine::Render, q) == MemStatus::Ok);
  }
  q.fence = 1000;
  CHECK(t.hang.track(Engine::Render, q) == MemStatus::NoSpace && t.hang.in_flight(Engine::Render) == kMaxTrackedRequests);
  // Once the GPU reports them done, retiring makes room (track retires by itself when full).
  t.pages.value[0] = 5 + kMaxTrackedRequests - 1;
  for (uint32_t i = 0; i < kMaxTrackedRequests + 5; ++i) (void)t.completion.next(Engine::Render);
  CHECK(t.hang.track(Engine::Render, q) == MemStatus::Ok && t.hang.in_flight(Engine::Render) == 1);
}

void test_copies() {
  // The hook refuses: the copies are empty and marked incomplete; recovery still goes on.
  {
    Rig r(0x0162);
    r.hooks.refuse_copy = true;
    (void)r.submit(Engine::Render);
    CHECK(r.hang.force_reset(Engine::Render) == MemStatus::Ok);
    CHECK(r.hang.report() && !r.hang.report()->copies_complete && r.hang.report()->batch.size() == 0);
    CHECK(r.hang.report()->ring.size() == 4096);
  }
  // A batch larger than the cap is cut.
  {
    Rig r(0x0162);
    (void)r.submit(Engine::Video, nullptr, 0x40000, kMaxReportCopyBytes + 4096);
    CHECK(r.hang.force_reset(Engine::Video) == MemStatus::Ok);
    CHECK(r.hang.report() && !r.hang.report()->copies_complete && r.hang.report()->batch.size() == kMaxReportCopyBytes);
    CHECK(r.hang.report()->context_image.size() == 0);   // no context image off the render engine
  }
  // Allocation failure at every index of the report's copies: never a crash, nothing left allocated after the report is cleared.
  for (uint32_t n = 0; n < 8; ++n) {
    Rig r(0x0162);
    (void)r.submit(Engine::Render);
    const uint64_t before = r.arena.live_heap_allocations();
    r.arena.fail_after(n);
    CHECK(r.hang.force_reset(Engine::Render) == MemStatus::Ok);
    r.arena.fail_after(UINT32_MAX);
    const Gen7HangReport* report = r.hang.report();
    CHECK(report != nullptr || r.hang.counters().unrecorded_reports == 1);
    if (report && report->copies_complete) CHECK(report->ring.size() == 4096 && report->batch.size() == 64);
    r.hang.clear_report();
    CHECK(r.arena.live_heap_allocations() == before);
  }
  // A hang with nothing in flight: no guilty request, the ring restarts empty.
  {
    Rig r(0x0162);
    CHECK(r.hang.force_reset(Engine::Blitter) == MemStatus::Ok);
    CHECK(r.hang.report() && !r.hang.report()->guilty && r.reset_hooks.heads[2] == r.ring[2].tail());
  }
}

}  // namespace

int main() {
  test_ban_rules();
  test_heartbeat_only_while_busy();
  test_hang_engine_reset();
  test_ring_wait_kick();
  test_full_reset_fallback();
  test_lost();
  test_no_heartbeat();
  test_detection_off_and_arguments();
  test_copies();
  if (g_failed.load() != 0) {
    printf("IntelGen7HangTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("IntelGen7HangTest: all passed\n");
  return 0;
}
