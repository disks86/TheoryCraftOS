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

// The Sandy Bridge request path (Gen6SandyBridge.md sections 10.1 to 10.6, 14.2, 15.1, 15.2, 15.5 step 10, 15.6, 15.7, 18 items 9, 11,
// 14, 15 and 22, the GoldenState and ContextImage companions) against the GT, engine, interrupt and mailbox models with the command
// streamer model of tests/FakeIntelGen6Streamer.hpp executing the rings: the golden state and the default image, breadcrumbs and
// fences on each engine, context switches and state kept per context, software ordering and hardware semaphores between engines, the
// sequence-number restart, hang detection with the heartbeat, reset and replay, the lost-semaphore release, a wedged GPU, busy
// tracking, suspend and resume, runtime power management, a full ring, allocation failures, polling and threads.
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
#include "FakeIntelGen6Streamer.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Requests.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Semaphores.hpp"

using namespace hardware::intel_gen6;
using namespace hardware::intel_mem;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelGen6Engines;
using drivertest::FakeIntelGen6Ggtt;
using drivertest::FakeIntelGen6Gt;
using drivertest::FakeIntelGen6Irq;
using drivertest::FakeIntelGen6Pcode;
using drivertest::FakeIntelGen6Streamer;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t KiB = 1024, MiB = 1024 * KiB;
constexpr uint32_t kGdrst = 0x941C, kCap = 0x145998, kCxtSize = 0x21A0, kRcControl = 0xA090, kGtimr = 0x44014;
constexpr uint32_t kMiNoop = 0, kUserInterrupt = 0x01000000, kBbStart = 0x18800000, kStoreDataImm = 0x10000002 | (1u << 22);
constexpr uint32_t kRestoreInhibitFlags = 0x109, kRestoreFlags = 0x10C;

GtOptions gt_options(uint32_t ring_bytes = 16 * KiB) {
  GtOptions o;
  o.cpu_max_mhz = 3400;
  o.ring_bytes = ring_bytes;
  return o;
}

// One GT with the streamer model, initialized; `requests` built (not started).
struct Rig {
  explicit Rig(RequestsConfig config = RequestsConfig{}, GtOptions options = gt_options())
      : engines(gt), irq(gt), mailbox(gt.regs), gtt(512 * 1024), cfg("cfg", 256), streamer(gt, engines, irq, gtt) {
    identity = identify(0x8086, 0x0116, 0x03, 0x00, 9).value();
    gt.regs.define(kGdrst).on_write([this](uint64_t v) {
      if ((v & 1u) && !gdrst_stuck.load()) streamer.reset();
    }).on_read([this](uint64_t) -> uint64_t { return gdrst_stuck.load() ? 1u : 0u; });
    cfg.define(0x50).width(2).reset_value((2u << 8) | (2u << 3));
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
    unit = IntelGen6Gt::create(identity, platform, options);
    ok = unit && unit->initialize() == MemStatus::Ok;
    if (ok) requests = IntelGen6Requests::create(*unit, arena, time, config);
    ok = ok && requests;
  }
  ~Rig() {
    requests = UniquePointer<IntelGen6Requests>();
    if (unit) (void)unit->stop();
  }

  // A batch in GGTT and PPGTT: `dwords`, then MI_BATCH_BUFFER_END and padding.
  uint32_t batch(std::vector<uint32_t> dwords) {
    buffers.emplace_back();
    hardware::driver::DmaBuffer& b = buffers.back();
    if (!b.allocate(arena, 8192, 4096, hardware::driver::DmaZone::Below4G)) return 0;
    ArrayView<uint32_t> w = b.view().cast<uint32_t>();
    dwords.push_back(0x05000000);
    if (dwords.size() % 2) dwords.push_back(kMiNoop);
    for (size_t i = 0; i < dwords.size(); ++i) w[i] = dwords[i];
    uint64_t at = 0;
    if (unit->bind_contiguous(b.bus(), b.size(), CacheLevel::Cached, GgttPlacement{}, &at) != MemStatus::Ok) return 0;
    return static_cast<uint32_t>(at);
  }
  // A batch that writes `value` to the first dword of `target`.
  uint32_t store_batch(uint32_t target, uint32_t value) { return batch({kStoreDataImm, 0, target, value}); }
  // A batch that never ends (it starts itself, 18 item 22).
  uint32_t endless_batch() {
    const uint32_t at = batch({kMiNoop, kMiNoop});
    if (at) {
      ArrayView<uint32_t> w = buffers.back().view().cast<uint32_t>();
      w[0] = kBbStart;
      w[1] = at;
    }
    return at;
  }
  // A page the batches write into: its GGTT address and CPU view.
  uint32_t target(ArrayView<uint32_t>* view) {
    buffers.emplace_back();
    hardware::driver::DmaBuffer& b = buffers.back();
    if (!b.allocate(arena, 4096, 4096, hardware::driver::DmaZone::Below4G)) return 0;
    *view = b.view().cast<uint32_t>();
    uint64_t at = 0;
    if (unit->bind_contiguous(b.bus(), b.size(), CacheLevel::Cached, GgttPlacement{}, &at) != MemStatus::Ok) return 0;
    return static_cast<uint32_t>(at);
  }
  uint64_t submit(Engine engine, uint32_t batch_address, IntelGen6Context* context = nullptr, std::vector<Dependency> after = {},
                  MemStatus* status = nullptr) {
    hardware::intel_gen6::Submission s;
    s.engine = engine;
    s.batch = batch_address;
    s.context = context;
    s.after = ArrayView<const Dependency>(after.data(), after.size());
    uint64_t fence = 0;
    const MemStatus st = requests->submit(s, &fence);
    if (status) *status = st;
    return st == MemStatus::Ok ? fence : 0;
  }
  uint32_t breadcrumb(Engine engine) {
    return unit->engine_memory(engine).status.cast<uint32_t>()[0x40];
  }
  ArrayView<uint32_t> image(const IntelGen6Context* c) { return c->image().cast<uint32_t>(); }
  bool clean() {
    const auto v = streamer.violations();
    for (const auto& s : v) printf("  model: %s\n", s.c_str());
    return v.empty();
  }

  FakeIntelGen6Gt gt;
  FakeIntelGen6Engines engines;
  FakeIntelGen6Irq irq;
  FakeIntelGen6Pcode mailbox;
  FakeIntelGen6Ggtt gtt;
  RegisterModel cfg;
  FakeDriverTime time;
  FakeIntelGen6Streamer streamer;
  DmaArena arena{96 * MiB};
  std::atomic<bool> gdrst_stuck{false};
  Identity identity;
  GtPlatform platform;
  UniquePointer<IntelGen6Gt> unit;
  UniquePointer<IntelGen6Requests> requests;
  std::vector<hardware::driver::DmaBuffer> buffers;
  bool ok = false;
};

void test_create() {
  Rig r;
  CHECK(r.ok);
  RequestsConfig bad;
  bad.first_sequence = 0;
  CHECK(!IntelGen6Requests::create(*r.unit, r.arena, r.time, bad));
  bad.first_sequence = sem::kLastSequence + 1;
  CHECK(!IntelGen6Requests::create(*r.unit, r.arena, r.time, bad));
  bad = RequestsConfig{};
  bad.wait_step_us = 0;
  CHECK(!IntelGen6Requests::create(*r.unit, r.arena, r.time, bad));
  // Nothing before start(); start() needs a running GT.
  uint64_t f = 0;
  CHECK(r.requests->submit(hardware::intel_gen6::Submission{}, &f) == MemStatus::NotReady && f == 0);
  IntelGen6Context* c = nullptr;
  CHECK(r.requests->create_context(&c) == MemStatus::NotReady && !c);
  CHECK(r.unit->stop() == MemStatus::Ok);
  CHECK(r.requests->start() == MemStatus::NotReady);
}

// D11: the golden batch runs in the default image (restore inhibit), the switch to the kernel context saves it.
void test_golden_start() {
  Rig r;
  const uint64_t device_before = r.arena.live_device_allocations();
  CHECK(r.requests->start() == MemStatus::Ok);
  CHECK(r.requests->started());
  CHECK(r.unit->default_context_ready());
  const auto batches = r.streamer.batches();
  CHECK(batches.size() == 1 && batches[0].engine == 0 && batches[0].privileged);
  const auto sw = r.streamer.switches();
  CHECK(sw.size() == 2);
  if (sw.size() == 2) {
    CHECK(sw[0].image == r.unit->context_image_ggtt() && sw[0].flags == kRestoreInhibitFlags && sw[0].saved_into == 0);
    CHECK(sw[1].image == r.requests->kernel_context()->ggtt() && sw[1].flags == kRestoreInhibitFlags);
    CHECK(sw[1].saved_into == r.unit->context_image_ggtt());
  }
  // The saved default image holds the golden state: PIPELINE_SELECT (3D) and STATE_BASE_ADDRESS with the relocated bases.
  ArrayView<uint32_t> image = r.unit->context_image_view().cast<uint32_t>();
  CHECK(image[0x0F] == FakeIntelGen6Streamer::kMark);
  CHECK(image[0x60] == 0x69040000u);
  CHECK(image[0x61] == 0x61010008u && image[0x63] == batches[0].address + 1u && image[0x64] == batches[0].address + 1u);
  CHECK(image[0x66] == batches[0].address + 1u);
  CHECK(r.streamer.state_commands().size() == 23);   // every state command of the batch, MI_BATCH_BUFFER_END excluded
  CHECK(r.requests->default_context()->saved());
  CHECK(r.requests->current_context() == r.requests->kernel_context());
  // The golden buffer is gone again; the kernel context's image stays.
  CHECK(r.arena.live_device_allocations() == device_before + 1);
  CHECK(r.clean());
  CHECK(r.requests->start() == MemStatus::Busy);
  r.requests->stop();
  CHECK(!r.requests->started() && !r.unit->default_context_ready());
  CHECK(r.arena.live_device_allocations() == device_before);
}

// The golden batch hangs: start() fails and undoes everything.
void test_golden_fails() {
  RequestsConfig config;
  config.idle_timeout_us = 10'000;
  Rig r(config);
  const uint64_t device_before = r.arena.live_device_allocations(), heap_before = r.arena.live_heap_allocations();
  r.streamer.set_paused(0, true);
  CHECK(r.requests->start() == MemStatus::Timeout);
  CHECK(!r.requests->started() && !r.unit->default_context_ready());
  CHECK(r.arena.live_device_allocations() == device_before);
  // The record lists reserved by start() are kept for the next start (freed with the tracker): a second failure adds nothing.
  const uint64_t heap_after = r.arena.live_heap_allocations();
  CHECK(heap_after >= heap_before);
  CHECK(r.requests->start() == MemStatus::Timeout);
  CHECK(r.arena.live_heap_allocations() == heap_after && r.arena.live_device_allocations() == device_before);
  r.streamer.set_paused(0, false);
  r.streamer.reset();   // the hung golden batch of the model is dropped with the reset a new start would do
  r.requests = UniquePointer<IntelGen6Requests>();
  CHECK(r.arena.live_heap_allocations() < heap_before);
}

// Allocation failure at every allocation of start(): nothing leaks, and the next try succeeds.
void test_start_allocation_failures() {
  Rig r;
  const uint64_t device_before = r.arena.live_device_allocations(), heap_before = r.arena.live_heap_allocations();
  bool started = false;
  for (uint32_t n = 0; n < 64 && !started; ++n) {
    r.arena.fail_after(n);
    const MemStatus st = r.requests->start();
    r.arena.clear_failures();
    if (st == MemStatus::Ok) {
      started = true;
      break;
    }
    CHECK(st == MemStatus::OutOfMemory || st == MemStatus::NoSpace);
    CHECK(!r.requests->started());
    CHECK(r.arena.live_device_allocations() == device_before);
  }
  CHECK(started);
  r.requests->stop();
  CHECK(r.arena.live_device_allocations() == device_before);
  (void)heap_before;
}

// 18 items 9 and 11: a request on each engine; the breadcrumb, the fence, the user interrupt; the second request's exact ring commands.
void test_requests() {
  Rig r;
  CHECK(r.requests->start() == MemStatus::Ok);
  ArrayView<uint32_t> x;
  const uint32_t t = r.target(&x);
  const uint32_t render = r.store_batch(t, 0x11), blit = r.store_batch(t + 4, 0x22), video = r.batch({kMiNoop, kMiNoop});
  const uint64_t fr = r.submit(Engine::Render, render), fv = r.submit(Engine::Video, video), fb = r.submit(Engine::Blitter, blit);
  CHECK(fr && fv && fb);
  CHECK(r.requests->wait(Engine::Render, fr, 100'000) == MemStatus::Ok);
  CHECK(r.requests->wait(Engine::Video, fv, 100'000) == MemStatus::Ok);
  CHECK(r.requests->wait(Engine::Blitter, fb, 100'000) == MemStatus::Ok);
  CHECK(x[0] == 0x11 && x[1] == 0x22);
  CHECK(r.breadcrumb(Engine::Render) == r.requests->next_sequence(Engine::Render) - 1);
  CHECK(r.breadcrumb(Engine::Video) == 1 && r.breadcrumb(Engine::Blitter) == 1);
  CHECK(r.streamer.interrupts(1) == 1 && r.streamer.interrupts(2) == 1);
  CHECK(r.requests->in_flight(Engine::Blitter) == 0);
  // The second blitter request: no directory reload any more: invalidate (MI_FLUSH_DW + TLB invalidate, MI_NOOP), the unprivileged
  // batch start, the tail (MI_FLUSH_DW storing the sequence, the identification MI_NOOP, MI_USER_INTERRUPT, MI_NOOP).
  const size_t before = r.streamer.ring_commands(2).size();
  const uint64_t fb2 = r.submit(Engine::Blitter, blit);
  CHECK(r.requests->wait(Engine::Blitter, fb2, 100'000) == MemStatus::Ok);
  const auto cmds = r.streamer.ring_commands(2);
  const std::vector<uint32_t> got(cmds.begin() + static_cast<long>(before), cmds.end());
  const uint32_t flush_dw = 0x13000001u | (1u << 21) | (1u << 14);
  const std::vector<uint32_t> expect = {flush_dw | (1u << 18), kMiNoop, kBbStart | (1u << 8), flush_dw, (1u << 22) | 2u, kUserInterrupt, kMiNoop};
  CHECK(got == expect);
  CHECK(r.breadcrumb(Engine::Blitter) == 2);
  // Waiting opened the user interrupts and closed them again (14.2).
  CHECK(r.unit->interrupts().waiters(Engine::Render) == 0 && r.irq.imr(FakeIntelGen6Irq::kGt) == 0xFFFFFFFFu);
  // Bad submissions.
  MemStatus st = MemStatus::Ok;
  CHECK(r.submit(Engine::Render, render + 2, nullptr, {}, &st) == 0 && st == MemStatus::BadArgument);
  CHECK(r.submit(Engine::Video, video, r.requests->kernel_context(), {}, &st) == 0 && st == MemStatus::BadArgument);
  CHECK(r.submit(Engine::Video, video, nullptr, {{Engine::Render, 999}}, &st) == 0 && st == MemStatus::BadArgument);
  CHECK(r.requests->wait(Engine::Render, 0, 10) == MemStatus::BadArgument);
  CHECK(r.requests->wait(Engine::Render, 999, 10) == MemStatus::BadArgument);
  CHECK(r.clean());
}

// 18 item 14: contexts keep their own state; restore flags; destroying the current context switches to the kernel context first.
void test_contexts() {
  Rig r;
  CHECK(r.requests->start() == MemStatus::Ok);
  IntelGen6Context *a = nullptr, *b = nullptr;
  CHECK(r.requests->create_context(&a) == MemStatus::Ok && a && a->saved());
  CHECK(r.requests->create_context(&b) == MemStatus::Ok && b);
  // A copy of the saved default image.
  CHECK(r.image(a)[0x60] == 0x69040000u && r.image(a)[0x0F] == FakeIntelGen6Streamer::kMark);
  const uint32_t media = r.batch({0x69040001u});   // PIPELINE_SELECT media
  const uint32_t plain = r.batch({kMiNoop, kMiNoop});
  CHECK(r.requests->wait(Engine::Render, r.submit(Engine::Render, media, a), 100'000) == MemStatus::Ok);
  CHECK(r.streamer.pipeline_select() == 0x69040001u);
  CHECK(r.requests->wait(Engine::Render, r.submit(Engine::Render, plain, b), 100'000) == MemStatus::Ok);
  CHECK(r.streamer.pipeline_select() == 0x69040000u);   // B restored the golden state
  CHECK(r.image(a)[0x60] == 0x69040001u);               // A's state saved into A
  CHECK(r.requests->wait(Engine::Render, r.submit(Engine::Render, plain, a), 100'000) == MemStatus::Ok);
  CHECK(r.streamer.pipeline_select() == 0x69040001u);
  // Keeping the current context: no switch.
  const size_t switches = r.streamer.switches().size();
  CHECK(r.requests->wait(Engine::Render, r.submit(Engine::Render, plain), 100'000) == MemStatus::Ok);
  CHECK(r.streamer.switches().size() == switches);
  const auto sw = r.streamer.switches();
  CHECK(sw.size() >= 5 && sw[2].image == a->ggtt() && sw[2].flags == kRestoreFlags && sw[3].image == b->ggtt() && sw[3].saved_into == a->ggtt());
  CHECK(r.requests->current_context() == a);
  // Destroying A (current): a switch to the kernel context, which saves A, then A goes.
  CHECK(r.requests->destroy_context(a) == MemStatus::Ok);
  const auto after = r.streamer.switches();
  CHECK(after.back().image == r.requests->kernel_context()->ggtt() && after.back().saved_into == sw.back().image);
  CHECK(r.requests->current_context() == r.requests->kernel_context());
  CHECK(r.requests->destroy_context(b) == MemStatus::Ok);
  CHECK(r.requests->destroy_context(b) == MemStatus::BadArgument);
  CHECK(r.requests->destroy_context(r.requests->kernel_context()) == MemStatus::BadArgument);
  CHECK(r.clean());
}

// 10.6, the recommended design: a dependency on another engine is held in software until it completed.
void test_software_ordering() {
  Rig r;
  CHECK(r.requests->start() == MemStatus::Ok);
  ArrayView<uint32_t> x;
  const uint32_t t = r.target(&x);
  r.streamer.set_paused(0, true);
  const uint64_t fr = r.submit(Engine::Render, r.store_batch(t, 1));
  const uint64_t fb = r.submit(Engine::Blitter, r.store_batch(t, 2), nullptr, {{Engine::Render, fr}});
  CHECK(fr && fb);
  CHECK(r.requests->pending(Engine::Blitter) == 1 && r.requests->in_flight(Engine::Blitter) == 0);
  CHECK(r.requests->wait(Engine::Blitter, fb, 1'000) == MemStatus::Timeout);
  CHECK(x[0] == 0);
  r.streamer.set_paused(0, false);
  CHECK(r.requests->wait(Engine::Blitter, fb, 100'000) == MemStatus::Ok);
  CHECK(r.requests->completed(Engine::Render, fr));
  CHECK(x[0] == 2);   // the blitter ran last
  const auto runs = r.streamer.batches();
  CHECK(runs.size() >= 3 && runs[runs.size() - 2].engine == 0 && runs.back().engine == 2);
  CHECK(r.streamer.semaphore_waits(2) == 0);
  CHECK(r.clean());
}

// 10.6 with hardware semaphores: the waiter is written at once with MI_SEMAPHORE_MBOX, parks, and goes on when the signal arrives.
void test_semaphores() {
  RequestsConfig config;
  config.semaphores = true;
  Rig r(config);
  CHECK(r.requests->start() == MemStatus::Ok);
  ArrayView<uint32_t> x;
  const uint32_t t = r.target(&x);
  r.streamer.set_paused(0, true);
  const uint64_t fr = r.submit(Engine::Render, r.store_batch(t, 1));
  const uint64_t fb = r.submit(Engine::Blitter, r.store_batch(t, 2), nullptr, {{Engine::Render, fr}});
  CHECK(r.requests->pending(Engine::Blitter) == 0 && r.requests->in_flight(Engine::Blitter) == 1);
  CHECK(r.streamer.parked(2) && r.streamer.semaphore_waits(2) == 1);
  CHECK(x[0] == 0);
  r.streamer.set_paused(0, false);   // the render request runs and signals BRSYNC (0x22040)
  CHECK(r.requests->wait(Engine::Blitter, fb, 100'000) == MemStatus::Ok);
  CHECK(x[0] == 2 && !r.streamer.parked(2));
  CHECK(static_cast<uint32_t>(r.gt.regs.peek(0x22040)) == r.requests->next_sequence(Engine::Render) - 1);
  CHECK(static_cast<uint32_t>(r.gt.regs.peek(0x12044)) == r.requests->next_sequence(Engine::Render) - 1);
  CHECK(r.clean());
}

// 10.6: numbers restart at 1 before they could wrap: engines idle, mailboxes and image copies cleared.
void test_sequence_restart() {
  RequestsConfig config;
  config.semaphores = true;
  config.first_sequence = sem::kLastSequence - 3;
  Rig r(config);
  CHECK(r.requests->start() == MemStatus::Ok);   // the golden pair takes two numbers on the render engine
  CHECK(r.requests->next_sequence(Engine::Render) == sem::kLastSequence - 1);
  const uint32_t plain = r.batch({kMiNoop, kMiNoop});
  std::vector<uint64_t> fences;
  for (int i = 0; i < 5; ++i) fences.push_back(r.submit(Engine::Render, plain));
  for (uint64_t f : fences) CHECK(f && r.requests->wait(Engine::Render, f, 100'000) == MemStatus::Ok);
  CHECK(r.requests->restarts() == 1);
  CHECK(r.requests->next_sequence(Engine::Render) == 4);   // 1, 2, 3 after the restart
  CHECK(r.breadcrumb(Engine::Render) == 3);
  CHECK(r.requests->next_sequence(Engine::Blitter) == 1);
  // The mailboxes were cleared, then written again by the requests after the restart.
  CHECK(static_cast<uint32_t>(r.gt.regs.peek(0x22040)) == 3 && static_cast<uint32_t>(r.gt.regs.peek(0x12044)) == 3);
  CHECK(r.unit->context_image_view().cast<uint32_t>()[0x58] == 0);
  CHECK(r.clean());
}

// 18 item 22, 15.5 step 10, 15.6: an endless batch is found by the heartbeat, the GT reset, the guilty request failed, the rest replayed.
void test_hang_and_replay() {
  RequestsConfig config;
  Rig r(config);
  CHECK(r.requests->start() == MemStatus::Ok);
  IntelGen6Context* c = nullptr;
  CHECK(r.requests->create_context(&c) == MemStatus::Ok);
  ArrayView<uint32_t> x;
  const uint32_t t = r.target(&x);
  const uint32_t endless = r.endless_batch();
  const uint64_t fa = r.submit(Engine::Render, r.store_batch(t, 0xA), c);
  const uint64_t fh = r.submit(Engine::Render, endless, c);
  const uint64_t fb = r.submit(Engine::Render, r.store_batch(t + 4, 0xB), c);
  const uint64_t fv = r.submit(Engine::Video, r.batch({kMiNoop, kMiNoop}), nullptr, {{Engine::Render, fb}});
  CHECK(fa && fh && fb && fv);
  CHECK(r.streamer.hung(0) && x[0] == 0xA && x[1] == 0);
  CHECK(r.requests->pending(Engine::Video) == 1);
  HeartbeatReport report;
  int calls = 0;
  while (r.requests->hangs() == 0 && calls < 10) {
    CHECK(r.requests->heartbeat(&report) == MemStatus::Ok);
    ++calls;
  }
  CHECK(r.requests->hangs() == 1 && calls >= 2);
  CHECK(report.hung == 1 && report.recovery == MemStatus::Ok);
  CHECK(r.streamer.resets() >= 2);   // the one of the bring-up and the recovery
  CHECK(r.requests->last_error().engines[0].acthd == endless);
  CHECK(r.requests->wait(Engine::Render, fa, 10) == MemStatus::Ok);
  CHECK(r.requests->wait(Engine::Render, fh, 10) == MemStatus::Invalid);
  CHECK(r.requests->wait(Engine::Render, fb, 100'000) == MemStatus::Ok);
  CHECK(r.requests->wait(Engine::Video, fv, 100'000) == MemStatus::Ok);
  CHECK(x[1] == 0xB);
  CHECK(r.requests->replayed() >= 1);
  // The first switch after the reset saves nothing (CCID 0) and restores C from the default image.
  const auto sw = r.streamer.switches();
  bool found = false;
  for (size_t i = 2; i < sw.size(); ++i) found = found || (sw[i].image == c->ggtt() && sw[i].saved_into == 0 && sw[i].flags == kRestoreFlags);
  CHECK(found);
  // Later work still runs (18 item 22).
  const uint64_t again = r.submit(Engine::Render, r.store_batch(t + 8, 0xC), c);
  CHECK(r.requests->wait(Engine::Render, again, 100'000) == MemStatus::Ok && x[2] == 0xC);
  CHECK(r.clean());
}

// 15.6: a semaphore wait whose signal was lost is ended with RING_CTL bit 10, without a reset.
void test_lost_signal() {
  RequestsConfig config;
  config.semaphores = true;
  Rig r(config);
  CHECK(r.requests->start() == MemStatus::Ok);
  r.streamer.set_paused(0, true);
  r.streamer.set_lose_signals(true);
  const uint64_t fr = r.submit(Engine::Render, r.batch({kMiNoop, kMiNoop}));
  const uint64_t fb = r.submit(Engine::Blitter, r.batch({kMiNoop, kMiNoop}), nullptr, {{Engine::Render, fr}});
  CHECK(r.streamer.parked(2));
  r.streamer.set_paused(0, false);
  CHECK(r.requests->wait(Engine::Render, fr, 100'000) == MemStatus::Ok);
  CHECK(!r.requests->completed(Engine::Blitter, fb) && r.streamer.parked(2));
  HeartbeatReport report;
  for (int i = 0; i < 6 && r.requests->released_waits() == 0; ++i) CHECK(r.requests->heartbeat(&report) == MemStatus::Ok);
  CHECK(r.requests->released_waits() == 1 && r.requests->hangs() == 0);
  CHECK(r.requests->wait(Engine::Blitter, fb, 100'000) == MemStatus::Ok);
  CHECK(r.clean());
}

// A reset that never completes: the GPU is wedged, every fence fails, new work is refused.
void test_wedged() {
  Rig r;
  CHECK(r.requests->start() == MemStatus::Ok);
  const uint64_t fh = r.submit(Engine::Render, r.endless_batch());
  const uint64_t fn = r.submit(Engine::Render, r.batch({kMiNoop, kMiNoop}));
  r.streamer.set_paused(1, true);
  const uint64_t fv = r.submit(Engine::Video, r.batch({kMiNoop, kMiNoop}));
  r.gdrst_stuck = true;
  CHECK(r.requests->recover(1) == MemStatus::Timeout);
  CHECK(r.requests->wedged() && r.requests->last_reset().wedged);
  CHECK(r.requests->wait(Engine::Render, fh, 10) == MemStatus::Invalid);
  CHECK(r.requests->wait(Engine::Render, fn, 10) == MemStatus::Invalid);
  CHECK(r.requests->wait(Engine::Video, fv, 10) == MemStatus::Invalid);
  MemStatus st = MemStatus::Ok;
  CHECK(r.submit(Engine::Blitter, 0, nullptr, {}, &st) == 0 && st == MemStatus::Invalid);
  IntelGen6Context* c = nullptr;
  CHECK(r.requests->create_context(&c) == MemStatus::Invalid);
  r.gdrst_stuck = false;
  r.streamer.set_paused(1, false);
}

// 18 item 15: busy tracking turns reads and writes into dependencies.
void test_activity() {
  Rig r;
  CHECK(r.requests->start() == MemStatus::Ok);
  IntelGen6Activity object;
  Dependency deps[IntelGen6Activity::kMaxDependencies];
  CHECK(object.dependencies(true, deps) == 0 && !object.busy(*r.requests));
  r.streamer.set_paused(2, true);
  const uint64_t w = r.submit(Engine::Blitter, r.batch({kMiNoop, kMiNoop}));
  object.mark(Engine::Blitter, w, true);
  CHECK(object.busy(*r.requests));
  // A reader follows the write.
  CHECK(object.dependencies(false, deps) == 1 && deps[0].engine == Engine::Blitter && deps[0].fence == w);
  const uint64_t rd = r.submit(Engine::Render, r.batch({kMiNoop, kMiNoop}), nullptr, {deps[0]});
  object.mark(Engine::Render, rd, false);
  CHECK(r.requests->pending(Engine::Render) == 1);
  // A writer follows the write and the read.
  const uint32_t n = object.dependencies(true, deps);
  CHECK(n == 2);
  CHECK(object.wait(*r.requests, false, 1'000) == MemStatus::Timeout);
  r.streamer.set_paused(2, false);
  CHECK(object.wait(*r.requests, true, 100'000) == MemStatus::Ok);
  CHECK(!object.busy(*r.requests));
  object.mark(Engine::Video, r.submit(Engine::Video, 0), true);
  CHECK(object.dependencies(true, deps) == 1 && deps[0].engine == Engine::Video);
  CHECK(r.clean());
}

// 15.7: suspend waits and leaves the render engine in the kernel context; after resume the next request loads its context again.
void test_suspend_resume() {
  Rig r;
  CHECK(r.requests->start() == MemStatus::Ok);
  IntelGen6Context* c = nullptr;
  CHECK(r.requests->create_context(&c) == MemStatus::Ok);
  const uint32_t media = r.batch({0x69040001u});
  CHECK(r.requests->wait(Engine::Render, r.submit(Engine::Render, media, c), 100'000) == MemStatus::Ok);
  CHECK(r.requests->suspend() == MemStatus::Ok);
  const auto sw = r.streamer.switches();
  CHECK(sw.back().image == r.requests->kernel_context()->ggtt() && sw.back().saved_into == c->ggtt());
  CHECK(r.image(c)[0x60] == 0x69040001u);   // its state saved before the power went
  MemStatus st = MemStatus::Ok;
  CHECK(r.submit(Engine::Render, media, c, {}, &st) == 0 && st == MemStatus::NotReady);
  r.streamer.reset();   // the power was off: the engines know nothing
  CHECK(r.requests->resume() == MemStatus::Ok);
  const uint64_t f = r.submit(Engine::Render, r.batch({kMiNoop, kMiNoop}), c);
  CHECK(r.requests->wait(Engine::Render, f, 100'000) == MemStatus::Ok);
  const auto after = r.streamer.switches();
  CHECK(after.back().image == c->ggtt() && after.back().saved_into == 0 && after.back().flags == kRestoreFlags);
  CHECK(r.streamer.pipeline_select() == 0x69040001u);
  CHECK(r.requests->resume() == MemStatus::NotReady);
  CHECK(r.clean());
}

// 15.1, 15.2, 15.7: parked when the last request retired, unparked when work arrives.
void test_runtime_power() {
  Rig r;
  CHECK(r.requests->start() == MemStatus::Ok);
  r.requests->retire();
  CHECK(r.unit->parked());
  CHECK(static_cast<uint32_t>(r.gt.regs.peek(kRcControl)) == kRc6ParkedControl);
  r.streamer.set_paused(2, true);
  const uint64_t f = r.submit(Engine::Blitter, 0);
  CHECK(!r.unit->parked());
  CHECK(static_cast<uint32_t>(r.gt.regs.peek(kRcControl)) == kRc6ControlValue);
  r.streamer.set_paused(2, false);
  CHECK(r.requests->wait(Engine::Blitter, f, 100'000) == MemStatus::Ok);
  CHECK(r.unit->parked());
  CHECK(r.clean());
}

// 15.8: while the OA unit counts, parking leaves RC6 alone (RPS still parks).
void test_runtime_power_oa() {
  Rig r;
  r.unit->set_oa_active(true);
  CHECK(r.requests->start() == MemStatus::Ok);
  r.requests->retire();
  CHECK(r.unit->parked());
  CHECK(static_cast<uint32_t>(r.gt.regs.peek(kRcControl)) == kRc6ControlValue);
  r.unit->set_oa_active(false);
  const uint64_t f = r.submit(Engine::Blitter, 0);
  CHECK(r.requests->wait(Engine::Blitter, f, 100'000) == MemStatus::Ok);
  CHECK(r.unit->parked());
  CHECK(static_cast<uint32_t>(r.gt.regs.peek(kRcControl)) == kRc6ParkedControl);
  CHECK(r.clean());
}

// 10.1: a full ring holds requests back until the head moves; max_pending bounds what is held.
void test_full_ring() {
  RequestsConfig config;
  config.max_pending = 8;
  Rig r(config, gt_options(4 * KiB));
  CHECK(r.requests->start() == MemStatus::Ok);
  r.streamer.set_paused(2, true);
  std::vector<uint64_t> fences;
  MemStatus st = MemStatus::Ok;
  for (int i = 0; i < 400; ++i) {
    const uint64_t f = r.submit(Engine::Blitter, 0, nullptr, {}, &st);
    if (!f) break;
    fences.push_back(f);
  }
  CHECK(st == MemStatus::Busy);
  CHECK(r.requests->pending(Engine::Blitter) == 8);
  CHECK(fences.size() > 100 && fences.size() < 200);   // (4096 - 64) / 24 fit, then eight are held
  r.streamer.set_paused(2, false);
  CHECK(r.requests->wait(Engine::Blitter, fences.back(), 100'000) == MemStatus::Ok);
  for (uint64_t f : fences) CHECK(r.requests->completed(Engine::Blitter, f));
  CHECK(r.requests->pending(Engine::Blitter) == 0);
  CHECK(r.clean());
}

struct CountingPoll final : IIntelGen6Poll {
  std::atomic<int> calls{0};
  void poll() override { ++calls; }
};

// No interrupt line: waits poll through the hook; with a line they sleep on the timeline between checks.
void test_polling() {
  CountingPoll poll;
  RequestsConfig config;
  config.poll = &poll;
  Rig r(config);
  CHECK(r.requests->start() == MemStatus::Ok);
  r.streamer.set_paused(1, true);
  const uint64_t f = r.submit(Engine::Video, 0);
  FakeIntelGen6Streamer* s = &r.streamer;
  r.time.at(500, [s]() { s->set_paused(1, false); });
  CHECK(r.requests->wait(Engine::Video, f, 100'000) == MemStatus::Ok);
  CHECK(poll.calls.load() >= 1);
  CHECK(r.clean());

  RequestsConfig irq;
  irq.interrupts = true;
  irq.wait_step_us = 200;
  Rig q(irq);
  CHECK(q.requests->start() == MemStatus::Ok);
  q.streamer.set_paused(0, true);
  const uint64_t g = q.submit(Engine::Render, 0);
  std::thread later([&q]() {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    q.streamer.set_paused(0, false);
    q.requests->on_interrupt(split_gt_events(gt_irq::kRenderUser));
  });
  CHECK(q.requests->wait(Engine::Render, g, 2'000'000) == MemStatus::Ok);
  later.join();
  CHECK(q.clean());
}

// Several threads submitting and waiting on the three engines, one more running the heartbeat.
void test_threads() {
  RequestsConfig config;
  config.semaphores = true;
  Rig r(config);
  CHECK(r.requests->start() == MemStatus::Ok);
  std::atomic<bool> stop{false};
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  std::vector<uint64_t> last(3, 0);
  std::mutex last_m;
  for (uint32_t e = 0; e < 3; ++e) {
    threads.emplace_back([&, e]() {
      for (int i = 0; i < 60; ++i) {
        std::vector<Dependency> after;
        {
          std::lock_guard<std::mutex> g(last_m);
          const uint32_t other = (e + 1) % 3;
          if (last[other]) after.push_back({static_cast<Engine>(other), last[other]});
        }
        hardware::intel_gen6::Submission s;
        s.engine = static_cast<Engine>(e);
        s.after = ArrayView<const Dependency>(after.data(), after.size());
        uint64_t f = 0;
        if (r.requests->submit(s, &f) != MemStatus::Ok) {
          ++failures;
          continue;
        }
        {
          std::lock_guard<std::mutex> g(last_m);
          last[e] = f;
        }
        if (r.requests->wait(s.engine, f, 1'000'000) != MemStatus::Ok) ++failures;
      }
    });
  }
  std::thread beat([&]() {
    while (!stop.load()) {
      HeartbeatReport report;
      if (r.requests->heartbeat(&report) != MemStatus::Ok || report.hung != 0) ++failures;
      std::this_thread::yield();
    }
  });
  for (auto& t : threads) t.join();
  stop = true;
  beat.join();
  CHECK(failures.load() == 0);
  CHECK(r.requests->hangs() == 0);
  CHECK(r.clean());
}

}  // namespace

int main() {
  test_create();
  test_golden_start();
  test_golden_fails();
  test_start_allocation_failures();
  test_requests();
  test_contexts();
  test_software_ordering();
  test_semaphores();
  test_sequence_restart();
  test_hang_and_replay();
  test_lost_signal();
  test_wedged();
  test_activity();
  test_suspend_resume();
  test_runtime_power();
  test_runtime_power_oa();
  test_full_ring();
  test_polling();
  test_threads();
  if (g_failed) {
    printf("IntelGen6RequestsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen6RequestsTest: all passed\n");
  return 0;
}
