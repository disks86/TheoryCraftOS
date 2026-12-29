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


// The Gen11 GT's life cycle (docs/Hardware/Intel/Gen11IceLake.md 7.1, 7.3, 9.3, 10.2, 15.5, 17) on the whole-adapter model of
// tests/FakeIntelIclBoard.hpp: the firmware framebuffer's GGTT range, the bring-up from fuses to the default images with each engine's
// first request run by the model's command streamer, the sanitising full reset when the firmware left an engine running, kernel requests
// on every engine, a failure at each step (and every allocation failure) leaving nothing behind, suspend and resume with the GGTT lost,
// the full GT reset and re-initialisation after an engine reset that fails, and several threads submitting and waiting at once.
#include <stdio.h>
#include <chrono>
#include <thread>
#include <vector>
#include "FakeIntelIclBoard.hpp"
#include "FakeIntelUcImages.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclGt.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

using namespace hardware;
using namespace hardware::intel_icl;
using drivertest::FakeIntelIclBoard;
using intel_mem::MemStatus;

namespace {

constexpr uint32_t kRcs = 0x2000;

IclGtResources resources_of(FakeIntelIclBoard& b) {
  IclGtResources r;
  r.device = b.device;
  r.mmio = &b.gt.regs();
  r.gtt = &b.gtt;
  r.bus.bar0_bytes = kBar0Bytes;
  r.bus.bar2_bytes = 256 * FakeIntelIclBoard::kMiB;
  r.bus.config = &b.config;
  r.time = &b.gt.rig.time;
  r.allocator = &b.arena;
  return r;
}

IclGtOptions quick() {
  IclGtOptions o;
  o.first_request_timeout_us = 20'000;
  o.request_timeout_us = 20'000;
  o.poll_interval_us = 10;
  return o;
}

uint32_t present_engines(const IclTopology& t) {
  uint32_t n = 0;
  for (uint32_t i = 0; i < kIclEngineCount; ++i) n += t.has(static_cast<IclEngine>(i));
  return n;
}

void report(IntelIclGt& gt, MemStatus st) {
  if (st != MemStatus::Ok)
    printf("  start: status %u at %s (bring-up step %u)\n", static_cast<unsigned>(st), gt_step_name(gt.failed_step()),
           static_cast<unsigned>(gt.bring_up_step()));
}

// A request on `e` and its wait.
driver::FenceStatus run_one(IntelIclGt& gt, IclEngine e) {
  IclRequest r;
  uint64_t fence = 0;
  if (gt.submit_kernel(e, r, &fence) != MemStatus::Ok) return driver::FenceStatus::Failed;
  return gt.wait(e, fence, 200'000);
}

}  // namespace

static void test_framebuffer() {
  uint64_t bytes = 0;
  // Linear: stride in 64-byte units, height in rows.
  CHECK(firmware_plane_bytes(0x80000000u, 1920 * 4 / 64, (1079u << 16) | 1919u, &bytes) && bytes == 1920ull * 4 * 1080);
  // X tiled: 512-byte units, rows rounded up to 8.
  CHECK(firmware_plane_bytes(0x80000000u | (1u << 10), 15, (1079u << 16), &bytes) && bytes == 15ull * 512 * 1080);
  CHECK(firmware_plane_bytes(0x80000000u | (1u << 10), 15, (1081u << 16), &bytes) && bytes == 15ull * 512 * 1088);
  // Y: 128-byte units, 32 rows.
  CHECK(firmware_plane_bytes(0x80000000u | (4u << 10), 60, (1079u << 16), &bytes) && bytes == 60ull * 128 * 1088);
  // A tiling the document gives no rule for, or a rotation: an upper bound, not exact.
  CHECK(!firmware_plane_bytes(0x80000000u | (2u << 10), 10, (99u << 16), &bytes) && bytes == 10ull * 512 * 128);
  CHECK(!firmware_plane_bytes(0x80000000u | 1u, 10, (99u << 16), &bytes) && bytes == 10ull * 512 * 128);

  drivertest::FakeIntelIclGt gt(FakeIntelIclBoard::make(0x8A52).mem);
  auto& r = gt.regs();
  IclFirmwareFramebuffer fb;
  CHECK(read_firmware_framebuffer(r, &fb) == MemStatus::Ok && fb.planes == 0 && fb.bytes == 0);
  // Pipe A at 0 (linear 4 x 1080 rows of 7680 bytes), pipe B at 16 MiB (X tiled): the range spans both, page rounded.
  r.poke(kPlaneCtl, 0x80000000u);
  r.poke(kPlaneStride, 120);
  r.poke(kPlaneSize, 1079u << 16);
  r.poke(kPlaneSurf, 0);
  r.poke(kPlaneCtl + kPipeBlockStride, 0x80000000u | (1u << 10));
  r.poke(kPlaneStride + kPipeBlockStride, 15);
  r.poke(kPlaneSize + kPipeBlockStride, 99u << 16);
  r.poke(kPlaneSurf + kPipeBlockStride, 0x01000000u | 0xFFFu);   // the low bits are not address
  CHECK(read_firmware_framebuffer(r, &fb) == MemStatus::Ok && fb.planes == 2 && fb.start == 0);
  CHECK(fb.bytes == 0x01000000u + ((15ull * 512 * 104 + 4095) & ~4095ull));
  // A disabled plane is ignored whatever its registers say.
  r.poke(kPlaneCtl, 0);
  CHECK(read_firmware_framebuffer(r, &fb) == MemStatus::Ok && fb.planes == 1 && fb.start == 0x01000000u);
  // A device that answers all-ones.
  r.set_dead(true);
  CHECK(read_firmware_framebuffer(r, &fb) == MemStatus::Dead);
}

static void test_start_and_requests(uint16_t id, uint32_t vv) {
  FakeIntelIclBoard b(id, vv);
  const uint64_t heap = b.arena.live_heap_allocations(), device = b.arena.live_device_allocations();
  {
    IntelIclGt gt(resources_of(b), quick());
    const MemStatus st = gt.start(false);
    report(gt, st);
    CHECK(st == MemStatus::Ok && gt.running() && !gt.sanitized() && gt.failed_step() == IclGtStep::None);
    const uint32_t engines = present_engines(b.topology);
    CHECK(engines == present_engines(gt.topology()));
    // 7.1 step 12: one request per engine ran to completion, each engine has its default image.
    CHECK(b.runs == engines && b.bad_commands == 0 && b.post_writes >= engines && b.user_interrupts == engines);
    if (g_failed) printf("  runs %u bad %u posts %u interrupts %u of %u\n", b.runs.load(), b.bad_commands.load(), b.post_writes.load(), b.user_interrupts.load(), engines);
    for (uint32_t i = 0; i < kIclEngineCount; ++i) {
      const IclEngine e = static_cast<IclEngine>(i);
      if (!b.topology.has(e)) {
        CHECK(gt.engine(e) == nullptr && gt.default_image(e).empty());
        continue;
      }
      CHECK(gt.kernel_context(e) && gt.kernel_context(e)->created() && !gt.kernel_context(e)->first_request());
      CHECK(gt.default_image(e).size() == IntelIclContext::image_bytes(e) - 4096);   // everything after the status page
      CHECK(gt.kernel_context(e)->completed_sequence() == 1);
    }
    // The memory map: stolen memory from BDSM, the reserved top, the GGTT of GGMS.
    CHECK(gt.memory().stolen.stolen_base == FakeIntelIclBoard::kStolenBase && gt.memory().stolen.stolen_bytes == 64 * FakeIntelIclBoard::kMiB);
    CHECK(gt.ggtt() != nullptr && b.gtt.violations().empty());
    // The scratch page fills the GGTT outside the kernel's buffers.
    CHECK((b.gtt.entry(b.gtt.length() / 8 - 1) & 1) == 1);
    // Requests on every engine.
    for (uint32_t i = 0; i < kIclEngineCount; ++i) {
      const IclEngine e = static_cast<IclEngine>(i);
      if (!b.topology.has(e)) {
        uint64_t fence = 0;
        CHECK(gt.submit_kernel(e, IclRequest{}, &fence) == MemStatus::Unsupported);
        continue;
      }
      for (uint32_t n = 0; n < 3; ++n) {
        const driver::FenceStatus fs = run_one(gt, e);
        CHECK(fs == driver::FenceStatus::Done);
        if (fs != driver::FenceStatus::Done) printf("  engine %u request %u: fence status %d, runs %u completed %u last %u posts %u full %u\n", i, n, static_cast<int>(fs), b.runs.load(), gt.kernel_context(e)->completed_sequence(), gt.kernel_context(e)->last_sequence(), b.post_writes.load(), gt.full_resets());
      }
      CHECK(gt.kernel_context(e)->completed_sequence() == 4);
    }
    CHECK(b.runs == engines * 4);
    // Many requests: the ring wraps (16 KiB, each render request about 100 bytes).
    for (uint32_t n = 0; n < 300; ++n) {
      if (run_one(gt, IclEngine::Rcs0) != driver::FenceStatus::Done) {
        CHECK(!"request failed after wrap");
        break;
      }
    }
    CHECK(b.bad_commands == 0 && gt.kernel_context(IclEngine::Rcs0)->completed_sequence() == 304);
    gt.stop();
    CHECK(!gt.running() && gt.engine(IclEngine::Rcs0) == nullptr);
    uint64_t fence = 0;
    CHECK(gt.submit_kernel(IclEngine::Rcs0, IclRequest{}, &fence) == MemStatus::NotReady);
    // A second start on the same object works from the top.
    const uint32_t before = b.runs;
    CHECK(gt.start(false) == MemStatus::Ok && b.runs == before + engines);
    CHECK(gt.start(false) == MemStatus::Busy);
  }
  CHECK(b.arena.live_heap_allocations() == heap && b.arena.live_device_allocations() == device);
}

static void test_sanitize() {
  FakeIntelIclBoard b;
  b.gt.regs().poke(kRcs + 0x3C, 1);   // RING_CTL: valid, the firmware left the render ring running
  IntelIclGt gt(resources_of(b), quick());
  const MemStatus st = gt.start(false);
  report(gt, st);
  CHECK(st == MemStatus::Ok && gt.sanitized());
  bool full = false;
  for (uint32_t v : b.engines.gdrst_written) full |= (v & 1u) != 0;
  CHECK(full);
  // A GDRST that never clears: the start fails at the sanitising step.
  FakeIntelIclBoard s;
  s.gt.regs().poke(kRcs + 0x3C, 1);
  s.engines.gdrst_stuck = 1;
  IntelIclGt g2(resources_of(s), quick());
  CHECK(g2.start(false) == MemStatus::Timeout && g2.failed_step() == IclGtStep::Sanitize && !g2.running());
}

static void test_failures() {
  {
    FakeIntelIclBoard b;
    b.gt.regs().set_dead(true);
    IntelIclGt gt(resources_of(b), quick());
    CHECK(gt.start(false) == MemStatus::Dead && gt.failed_step() == IclGtStep::Topology);
  }
  {
    FakeIntelIclBoard b;
    b.gt.wedge(intel_mem::Domain::Gt);
    IntelIclGt gt(resources_of(b), quick());
    CHECK(gt.start(false) == MemStatus::NoWake && gt.failed_step() == IclGtStep::Topology);
  }
  {
    FakeIntelIclBoard b;
    b.gt.regs().poke(0xD00, 4u << 3);   // a crystal that is not listed
    IntelIclGt gt(resources_of(b), quick());
    CHECK(gt.start(false) == MemStatus::Invalid && gt.failed_step() == IclGtStep::Clocks);
  }
  {
    FakeIntelIclBoard b;
    b.pci.set(0x50, 2u << 8);   // GGMS 0: no GGTT
    IntelIclGt gt(resources_of(b), quick());
    CHECK(gt.start(false) == MemStatus::Invalid && gt.failed_step() == IclGtStep::Memory);
  }
  {
    // A plane scanning out beyond the GGTT.
    FakeIntelIclBoard b;
    b.gt.regs().poke(kPlaneCtl, 0x80000000u);
    b.gt.regs().poke(kPlaneStride, 120);
    b.gt.regs().poke(kPlaneSize, 1079u << 16);
    b.gt.regs().poke(kPlaneSurf, 0x3FFFF000u);
    IntelIclGt gt(resources_of(b), quick());
    CHECK(gt.start(false) == MemStatus::Invalid && gt.failed_step() == IclGtStep::Memory);
  }
  {
    FakeIntelIclBoard b;
    b.gt.regs().poke(0x21A8, 0);   // CXT_SIZE reports nothing
    IntelIclGt gt(resources_of(b), quick());
    CHECK(gt.start(false) == MemStatus::Invalid && gt.failed_step() == IclGtStep::BringUp &&
          gt.bring_up_step() == intel_mem::GtStep::GoldenContexts);
  }
  {
    // The render engine never finishes its first request.
    FakeIntelIclBoard b;
    b.hung.insert(kRcs);
    const uint64_t heap = b.arena.live_heap_allocations(), device = b.arena.live_device_allocations();
    {
      IntelIclGt gt(resources_of(b), quick());
      CHECK(gt.start(false) == MemStatus::Timeout && gt.failed_step() == IclGtStep::BringUp && !gt.running());
    }
    CHECK(b.arena.live_heap_allocations() == heap && b.arena.live_device_allocations() == device);
  }
  {
    // Bad resources and options.
    FakeIntelIclBoard b;
    IclGtResources r = resources_of(b);
    r.gtt = nullptr;
    IntelIclGt gt(r, quick());
    CHECK(gt.start(false) == MemStatus::BadArgument);
    IclGtOptions o = quick();
    o.ring_bytes = 12 * 1024;
    IntelIclGt g2(resources_of(b), o);
    CHECK(g2.start(false) == MemStatus::BadArgument);
  }
  {
    // Pre-production Ice Lake.
    FakeIntelIclBoard b;
    IclGtResources r = resources_of(b);
    r.device.revision = 3;
    IntelIclGt gt(r, quick());
    CHECK(gt.start(false) == MemStatus::Unsupported && gt.failed_step() == IclGtStep::Identify);
  }
}

// Every allocation of the start failing in turn: each start fails and gives everything back; then one succeeds.
static void test_allocation_failures() {
  FakeIntelIclBoard b;
  const uint64_t heap = b.arena.live_heap_allocations(), device = b.arena.live_device_allocations();
  uint32_t failures = 0;
  for (uint32_t n = 0; n < 400; ++n) {
    MemStatus st;
    {
      IntelIclGt gt(resources_of(b), quick());
      b.arena.fail_after(n);
      st = gt.start(false);
      b.arena.clear_failures();
      if (st == MemStatus::Ok) gt.stop();
      else CHECK(!gt.running() && gt.failed_step() != IclGtStep::None);
    }
    CHECK(b.arena.live_heap_allocations() == heap && b.arena.live_device_allocations() == device);
    if (st == MemStatus::Ok) break;
    ++failures;
  }
  CHECK(failures > 10 && failures < 400);
}

static void test_suspend_resume() {
  FakeIntelIclBoard b;
  IntelIclGt gt(resources_of(b), quick());
  CHECK(gt.start(false) == MemStatus::Ok);
  CHECK(run_one(gt, IclEngine::Rcs0) == driver::FenceStatus::Done);
  CHECK(gt.suspend(10'000) == MemStatus::Ok && gt.suspended() && !gt.running());
  uint64_t fence = 0;
  CHECK(gt.submit_kernel(IclEngine::Rcs0, IclRequest{}, &fence) == MemStatus::NotReady);
  CHECK(gt.suspend(10'000) == MemStatus::NotReady);
  // The GGTT and the engines' registers are lost while the device sleeps.
  b.gtt.wipe();
  for (uint32_t i = 0; i < kIclEngineCount; ++i) {
    if (!b.topology.has(static_cast<IclEngine>(i))) continue;
    const uint32_t base = engine_info(static_cast<IclEngine>(i)).base;
    b.gt.regs().poke(base + 0x80, 0);
    b.engines.reset_pointer(base);
  }
  const MemStatus st = gt.resume();
  report(gt, st);
  CHECK(st == MemStatus::Ok && gt.running() && !gt.suspended());
  CHECK((b.gtt.entry(0) & 1) == 1);   // restored from the shadow
  for (uint32_t i = 0; i < kIclEngineCount; ++i) {
    const IclEngine e = static_cast<IclEngine>(i);
    if (b.topology.has(e)) CHECK(run_one(gt, e) == driver::FenceStatus::Done);
  }
  CHECK(gt.resume() == MemStatus::NotReady);
  gt.stop();
}

// 15.5: an engine reset that does not complete escalates to the full GT reset; the GT is re-initialised and runs again.
static void test_gt_reset() {
  FakeIntelIclBoard b;
  IntelIclGt gt(resources_of(b), quick());
  CHECK(gt.start(false) == MemStatus::Ok);
  b.hung.insert(kRcs);
  b.engines.gdrst_stuck = 1u << 1;   // the render engine's reset does not complete
  const size_t gdrst_before = b.engines.gdrst_written.size();
  IclRequest r;
  uint64_t fence = 0;
  CHECK(gt.submit_kernel(IclEngine::Rcs0, r, &fence) == MemStatus::Ok);
  CHECK(gt.wait(IclEngine::Rcs0, fence, 2'000'000) == driver::FenceStatus::Failed);
  CHECK(gt.full_resets() == 1 && gt.running());
  bool full = false;
  for (size_t i = gdrst_before; i < b.engines.gdrst_written.size(); ++i) full |= (b.engines.gdrst_written[i] & 1u) != 0;
  CHECK(full);
  // The engine works again.
  b.hung.clear();
  b.engines.gdrst_stuck = 0;
  b.engines.reset_pointer(kRcs);
  CHECK(run_one(gt, IclEngine::Rcs0) == driver::FenceStatus::Done);
  CHECK(run_one(gt, IclEngine::Bcs0) == driver::FenceStatus::Done);
  // A full reset that fails stops the GT.
  b.engines.gdrst_stuck = 1;
  CHECK(gt.reset_and_reinitialize() == MemStatus::Timeout && !gt.running());
  CHECK(gt.reset_and_reinitialize() == MemStatus::NotReady);
  gt.stop();
}

// Several threads submit and wait on the engines at once (the polled thread half runs in whichever waits).
static void test_threads() {
  FakeIntelIclBoard b;
  IntelIclGt gt(resources_of(b), quick());
  CHECK(gt.start(false) == MemStatus::Ok);
  const IclEngine engines[] = {IclEngine::Rcs0, IclEngine::Bcs0, IclEngine::Vcs0, IclEngine::Vecs0, IclEngine::Rcs0, IclEngine::Bcs0};
  std::atomic<uint32_t> done{0}, failed{0};
  std::vector<std::thread> threads;
  for (IclEngine e : engines) {
    threads.emplace_back([&, e] {
      for (uint32_t n = 0; n < 60; ++n) {
        if (run_one(gt, e) == driver::FenceStatus::Done) ++done;
        else ++failed;
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(failed == 0 && done == 6 * 60);
  CHECK(gt.kernel_context(IclEngine::Rcs0)->completed_sequence() == 1 + 120);
  gt.stop();
}

// The interrupt-driven thread half (14.3): the fast routine claims a pending GT interrupt and the thread retires the request without
// anyone polling; an engine error event resets the engine and fails its request.
static void test_interrupts() {
  FakeIntelIclBoard b;
  b.enable_interrupt_model();
  IntelIclGt gt(resources_of(b), quick());
  const MemStatus st = gt.start(true);
  report(gt, st);
  CHECK(st == MemStatus::Ok && gt.interrupts_delivered());
  // The first requests raised interrupts while nothing serviced them: clear the slate.
  (void)gt.on_interrupt();
  for (uint32_t n = 0; n < 2000 && gt.interrupts_serviced() == 0; ++n) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  const uint32_t serviced = gt.interrupts_serviced();
  uint64_t fence = 0;
  CHECK(gt.submit_kernel(IclEngine::Rcs0, IclRequest{}, &fence) == MemStatus::Ok);
  CHECK(gt.on_interrupt());   // the fast routine: ours
  driver::FenceTimeline& s = gt.kernel_context(IclEngine::Rcs0)->timeline();
  for (uint32_t n = 0; n < 2000 && !s.finished(fence); ++n) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  CHECK(s.finished(fence) && s.wait(fence, 0) == driver::FenceStatus::Done);
  CHECK(gt.interrupts_serviced() > serviced);
  CHECK(!gt.on_interrupt());   // nothing pending: not ours
  // A blitter error while a request is outstanding.
  b.hung.insert(0x22000);
  CHECK(gt.submit_kernel(IclEngine::Bcs0, IclRequest{}, &fence) == MemStatus::Ok);
  b.raise(0, 15, 3, 0, 0x0008);
  CHECK(gt.on_interrupt());
  driver::FenceTimeline& blit = gt.kernel_context(IclEngine::Bcs0)->timeline();
  for (uint32_t n = 0; n < 2000 && !blit.finished(fence); ++n) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  CHECK(blit.finished(fence) && blit.wait(fence, 0) == driver::FenceStatus::Failed);
  b.hung.clear();
  b.engines.reset_pointer(0x22000);
  CHECK(run_one(gt, IclEngine::Bcs0) == driver::FenceStatus::Done);
  gt.stop();
  CHECK(!gt.on_interrupt());
}

// 8 (checklist L1): the GuC and HuC as the GT runs them. Not wanted by default; wanted without files or on a part whose GuC does not boot
// (this board has no GuC: tests/IntelIclUcTest.cpp loads one on the GuC model), the GT runs on execlists and keeps nothing of the
// attempt; the GuC's GGTT memory (IntelIclUcGgtt) on the GT's real GGTT: above the GuC's floor, below 0xFEE00000, bound to the buffer.
static void test_uc() {
  {
    FakeIntelIclBoard b;
    IntelIclGt gt(resources_of(b), quick());
    CHECK(gt.start(false) == MemStatus::Ok && gt.uc() == nullptr && gt.uc_state() == IclUcState::Off && gt.huc_status() == -95);
    gt.stop();
  }
  {
    FakeIntelIclBoard b;
    const uint64_t heap = b.arena.live_heap_allocations(), device = b.arena.live_device_allocations();
    IclGtOptions o = quick();
    o.uc.load = true;
    {
      IntelIclGt gt(resources_of(b), o);
      CHECK(gt.start(false) == MemStatus::Ok && gt.running() && gt.uc_state() == IclUcState::Missing && gt.uc() != nullptr);
      CHECK(gt.uc()->guc() == nullptr && run_one(gt, IclEngine::Rcs0) == driver::FenceStatus::Done && gt.huc_status() == -65);
      // The GuC's GGTT memory over the GT's GGTT (configured with the GuC's floor because the GuC was wanted).
      IntelIclUcGgtt memory(*gt.ggtt(), b.arena);
      const uint64_t floor = icl_guc_ggtt_floor(b.device);
      CHECK(floor >= 2 * FakeIntelIclBoard::kMiB);
      intel_uc::UcGgttBlock blocks[3];
      const uint64_t sizes[3] = {4096, 10000, 65536};
      for (uint32_t i = 0; i < 3; ++i) {
        CHECK(memory.allocate(sizes[i], intel_uc::UcMemoryPlace::System, &blocks[i]));
        const intel_uc::UcGgttBlock& k = blocks[i];
        CHECK(k.ggtt >= floor && k.ggtt + k.cpu.size() <= kGucTopAddress && (k.ggtt & 0xFFF) == 0 && k.cpu.size() >= sizes[i]);
        bool zero = true;
        for (uint8_t byte : k.cpu) zero = zero && byte == 0;
        CHECK(zero);
        // The GGTT entries point at the block, page by page.
        for (uint64_t off = 0; off < k.cpu.size(); off += 4096) CHECK(b.translate(k.ggtt + off) == k.cpu.data() + off);
      }
      CHECK(memory.live() == 3 && blocks[0].ggtt != blocks[1].ggtt);
      // Device-local asks get system memory on an integrated part; stolen memory (the GSC's) and an empty block are refused.
      intel_uc::UcGgttBlock extra;
      CHECK(memory.allocate(4096, intel_uc::UcMemoryPlace::DeviceLocal, &extra) && memory.live() == 4);
      memory.release(extra);
      CHECK(!memory.allocate(4096, intel_uc::UcMemoryPlace::Stolen, &extra) && !memory.allocate(0, intel_uc::UcMemoryPlace::System, &extra));
      // Released: the entries go back to the scratch page; a second release and a foreign block are ignored.
      memory.release(blocks[1]);
      CHECK(memory.live() == 2 && b.translate(blocks[1].ggtt) != blocks[1].cpu.data());
      memory.release(blocks[1]);
      intel_uc::UcGgttBlock foreign;
      foreign.cookie = 99;
      memory.release(foreign);
      CHECK(memory.live() == 2);
      // At most kBlocks at once.
      uint32_t more = 0;
      intel_uc::UcGgttBlock spare;
      while (memory.allocate(4096, intel_uc::UcMemoryPlace::System, &spare)) ++more;
      CHECK(more == IntelIclUcGgtt::kBlocks - 2 && memory.live() == IntelIclUcGgtt::kBlocks);
      // Forcewake for the GuC: every well taken and given back.
      IntelIclUcForcewake wake(gt.uncore()->forcewake());
      CHECK(wake.get_all());
      wake.put_all();
      // (the remaining blocks go with `memory`)
    }
    CHECK(b.arena.live_heap_allocations() == heap && b.arena.live_device_allocations() == device);
  }
  {
    // GuC and HuC files present, but the GuC never comes out of reset on this board: Failed, the GT runs and keeps nothing of it; a
    // full GT reset and suspend/resume leave it Failed.
    FakeIntelIclBoard b;
    const uint64_t heap = b.arena.live_heap_allocations(), device = b.arena.live_device_allocations();
    drivertest::CssSpec guc_spec;
    guc_spec.release = (70u << 16) | (1u << 8) | 1;
    drivertest::CssSpec huc_spec;
    huc_spec.release = 9u << 16;
    const std::vector<uint8_t> guc_file = drivertest::make_css(guc_spec), huc_file = drivertest::make_css(huc_spec);
    const driver::MemoryFirmwareSource::Image images[] = {
        {StringView("i915/icl_guc_70.1.1.bin"), ConstByteView(guc_file.data(), guc_file.size())},
        {StringView("i915/icl_huc_9.0.0.bin"), ConstByteView(huc_file.data(), huc_file.size())}};
    driver::MemoryFirmwareSource source{ArrayView<const driver::MemoryFirmwareSource::Image>(images, 2)};
    IclGtResources r = resources_of(b);
    r.firmware = &source;
    IclGtOptions o = quick();
    o.uc.load = true;
    {
      IntelIclGt gt(r, o);
      CHECK(gt.start(false) == MemStatus::Ok && gt.running() && gt.uc_state() == IclUcState::Failed);
      CHECK(gt.uc() && gt.uc()->guc() == nullptr && gt.uc()->failure().step != intel_uc::UcGucStep::None && gt.huc_status() < 0);
      CHECK(run_one(gt, IclEngine::Rcs0) == driver::FenceStatus::Done && run_one(gt, IclEngine::Bcs0) == driver::FenceStatus::Done);
      CHECK(gt.reset_and_reinitialize() == MemStatus::Ok && gt.uc_state() == IclUcState::Failed);
      CHECK(gt.suspend() == MemStatus::Ok && gt.resume() == MemStatus::Ok && gt.uc_state() == IclUcState::Failed);
      CHECK(run_one(gt, IclEngine::Rcs0) == driver::FenceStatus::Done);
      gt.stop();
      CHECK(gt.uc() == nullptr && gt.uc_state() == IclUcState::Off);
    }
    CHECK(b.arena.live_heap_allocations() == heap && b.arena.live_device_allocations() == device);
  }
}

int main() {
  test_framebuffer();
  test_start_and_requests(0x8A52, 0);     // Ice Lake GT2: RCS, BCS, VCS0, VCS2, VECS0, VECS1
  test_start_and_requests(0x8A52, 0x4);   // VCS2 fused off
  test_start_and_requests(0x4571, 0);     // Elkhart Lake
  test_sanitize();
  test_failures();
  test_allocation_failures();
  test_suspend_resume();
  test_gt_reset();
  test_threads();
  test_interrupts();
  test_uc();
  if (g_failed) {
    printf("IntelIclGtTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("IntelIclGtTest: all checks passed\n");
  return 0;
}
