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

// The whole Gen8 GT on the GPU model of FakeIntelGen8Gpu.hpp (docs/Hardware/Intel/Gen8Broadwell.md 7, 10.6, 15.1 to 15.4): the bring-up
// order of section 7 (forcewake, GGTT, reset, GT setup, interrupts, engines, default images, RC6, RPS), the default image recording
// of 10.6 with the 16.1 load chained into the golden state and the 16.1 read-back from a context built from the default image, the
// failure checks of section 7 (an engine carrying an ESR error is reset; a default-context request that never completes; workaround
// registers that do not come back), a dead device, memory running out at every allocation with nothing left behind, suspend and
// resume (15.3) with force restore afterwards, and hang detection with recovery through the GT's context rebuild (15.4).
#include <stdio.h>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelGen8Gpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8GoldenState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Pci.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Requests.hpp"

using namespace hardware::intel_gen8;
using namespace hardware::intel_mem;
using drivertest::FakeIntelGen8Gpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Board {
  explicit Board(uint16_t id, uint64_t arena_bytes = 64ull << 20)
      : arena(arena_bytes), gpu(id), config(gpu.pci, hardware::PciAddress{0, 2, 0}) {
    platform.registers = &gpu.regs;
    platform.gtt = &gpu.gtt;
    platform.config = &config;
    platform.time = &gpu.rig.time;
    platform.allocator = &arena;
    platform.aperture_bytes = 256ull << 20;
  }
  UniquePointer<IntelGen8Gt> make(const Gen8GtOptions& options = Gen8GtOptions{}) {
    return IntelGen8Gt::create(*gen8_find_device(gpu.rig.info.device_id), 0, platform, options);
  }
  size_t first_write(uint64_t offset, uint64_t from = 0) const {
    const auto w = gpu.regs.writes();
    for (size_t i = from; i < w.size(); ++i)
      if (w[i].offset == offset) return i;
    return SIZE_MAX;
  }
  size_t last_write(uint64_t offset) const {
    const auto w = gpu.regs.writes();
    for (size_t i = w.size(); i-- > 0;)
      if (w[i].offset == offset) return i;
    return SIZE_MAX;
  }

  drivertest::DmaArena arena;
  FakeIntelGen8Gpu gpu;
  IntelGen8PciConfig config;
  Gen8GtPlatform platform;
};

constexpr uint32_t kRcsElsp = 0x2230, kRcsHwsPga = 0x2080, kGdrst = 0x941c, kRcControl = 0xa090, kRpControl = 0xa024;

void check_default_images(Board& b, IntelGen8Gt& gt) {
  for (uint32_t i = 0; i < kGen8EngineCount; ++i) {
    const Gen8Engine e = static_cast<Gen8Engine>(i);
    FakeIntelGen8Gpu::EngineModel* m = b.gpu.engine(e);
    if (!m) {
      CHECK(gt.default_image(e).empty() && gt.kernel_context(e) == nullptr);
      continue;
    }
    if (!gt.kernel_context(e) || !gt.scheduler(e)) {
      CHECK(!"engine without its kernel context");
      continue;
    }
    // A (fresh), B (fresh, switches A out), then the kernel context built from the default image.
    CHECK(m->contexts_run == 3 && m->inhibited == 2 && m->restored == 1);
    CHECK(m->lrcas.size() == 3 && m->lrcas[2] == gt.kernel_context(e)->params().image_ggtt);
    CHECK(!gt.default_image(e).empty());
    CHECK(gt.kernel_context(e) != nullptr && gt.kernel_context(e)->completed_seqno() == 1);
    CHECK(gt.scheduler(e)->queued_requests() == 0 && gt.scheduler(e)->tags_in_use() == 0);
  }
}

void check_render_recording(Board& b, IntelGen8Gt& gt) {
  FakeIntelGen8Gpu::EngineModel* rcs = b.gpu.engine(Gen8Engine::Rcs);
  // A's batch: the 16.1 prefix (page 2) chained into the golden state (page 3); B's and K's batches: empty (page 0) and read-back (1).
  CHECK(rcs->batches.size() == 4);
  CHECK(rcs->batches[0] == gt.batch_ggtt(2) && rcs->batches[1] == gt.batch_ggtt(3));
  CHECK(rcs->batches[2] == gt.batch_ggtt(0) && rcs->batches[3] == gt.batch_ggtt(1));
  CHECK(rcs->primitives == 1);   // the golden state's one 3DPRIMITIVE
  // The relocated golden copy: each base address = batch address + 1 (modify enable), the high halves the carry (0 here).
  uint32_t value = 0;
  for (uint32_t offset : golden::kRelocationOffsets) {
    CHECK(b.gpu.read32(gt.batch_ggtt(3) + offset, &value) && value == static_cast<uint32_t>(gt.batch_ggtt(3) + 1));
    CHECK(b.gpu.read32(gt.batch_ggtt(3) + offset + 4, &value) && value == 0);
  }
  CHECK(b.gpu.read32(gt.batch_ggtt(3) + 944 * 4, &value) && value == 0x05000000u);   // the appended MI_BATCH_BUFFER_END
  // The default image carries the 16.1 registers (page 2 of the image = page 1 of the copy) with the values the list loads.
  Gen8RegisterValue list[kMaxContextWorkarounds];
  const uint32_t count = IntelGen8ContextWorkarounds::list(gt.device(), list);
  ConstByteView image = gt.default_image(Gen8Engine::Rcs);
  CHECK(image.size() >= 2 * 4096);
  ArrayView<const uint32_t> saved = image.subview(4096, 4096).cast<const uint32_t>();
  CHECK(saved[0] >= count);
  for (uint32_t i = 0; i < count; ++i) {
    bool found = false;
    for (uint32_t k = 0; k < saved[0]; ++k)
      if (saved[1 + 2 * k] == list[i].offset) found = IntelGen8ContextWorkarounds::verify(gt.device(), list[i].offset, saved[2 + 2 * k]);
    CHECK(found);
  }
  // The read-back stored by the kernel context (16.1).
  for (uint32_t i = 0; i < count; ++i) {
    CHECK(b.gpu.read32(gt.batch_ggtt(1) + IntelGen8Gt::kReadbackOffset + 4 * i, &value));
    CHECK(IntelGen8ContextWorkarounds::verify(gt.device(), list[i].offset, value));
  }
}

void test_bringup(uint16_t id) {
  Board b(id);
  const uint64_t heap = b.arena.live_heap_allocations(), device = b.arena.live_device_allocations();
  UniquePointer<IntelGen8Gt> gt = b.make();
  CHECK(gt);
  const MemStatus started = gt->initialize();
  CHECK(started == MemStatus::Ok);
  if (started != MemStatus::Ok) {
    printf("  bring-up %04x: status %d failure %d step %d\n", id, int(started), int(gt->failure()), int(gt->mem_step()));
    for (const std::string& v : b.gpu.violations_copy()) printf("  model: %s\n", v.c_str());
    return;
  }
  CHECK(gt->running() && gt->failure() == Gen8GtFailure::None);
  CHECK(b.gpu.violations_copy().empty());
  for (const std::string& v : b.gpu.violations_copy()) printf("  model: %s\n", v.c_str());
  // Section 7's order: forcewake requests cleared (step 2), the full reset (5), the GT setup (7), the interrupt master (8), the render
  // status page and execlists (9), ELSP (10), RC6 (11) and RPS (12).
  const size_t reset = b.first_write(kGdrst), hws = b.first_write(kRcsHwsPga), elsp = b.first_write(kRcsElsp);
  const size_t master = b.first_write(0x44200), rc6 = b.last_write(kRcControl), rps = b.last_write(kRpControl);
  CHECK(reset != SIZE_MAX && hws != SIZE_MAX && elsp != SIZE_MAX && master != SIZE_MAX && rc6 != SIZE_MAX && rps != SIZE_MAX);
  CHECK(reset < master && master < hws && hws < elsp && elsp < rc6 && rc6 < rps);
  CHECK(b.gpu.full_resets >= 1 && b.gpu.engine_resets == 0);
  CHECK((b.gpu.regs.peek(0x44200) & 0x80000000u) != 0);   // standalone: the master enabled
  CHECK(gt->rc6_enabled() && gt->rps_enabled());
  CHECK(gt->stolen().stolen_bytes != 0);
  {
    // Section 17: the facts of the running GT, answered by GETPARAM.
    hardware::intel_mem::I915DeviceFacts facts;
    CHECK(gt->i915_facts(4ull << 30, 3ull << 30, &facts) == MemStatus::Ok);
    CHECK(facts.pci_device_id == id && facts.engine_count == static_cast<uint32_t>(__builtin_popcount(gt->engines())));
    CHECK(facts.has_llc == (gt->device().platform == Gen8Platform::Broadwell) && facts.cs_timestamp_hz == 12'500'000);
    CHECK(facts.topology.eu_total() == gt->topology().eus && facts.region_count >= 1);
    CHECK(gt->i915_facts(0, 0, &facts) == MemStatus::BadArgument);
  }
  check_default_images(b, *gt);
  if (gt->device().platform == Gen8Platform::Broadwell || gt->device().platform == Gen8Platform::Cherryview) check_render_recording(b, *gt);
  // The status pages' busy-wait word is 0 (10.8 step 6).
  CHECK(gt->stop() == MemStatus::Ok);
  CHECK(!gt->running());
  {
    hardware::intel_mem::I915DeviceFacts facts;
    CHECK(gt->i915_facts(4ull << 30, 3ull << 30, &facts) == MemStatus::NotReady);
  }
  CHECK((b.gpu.regs.peek(0x44200) & 0x80000000u) == 0);
  CHECK(b.gpu.regs.peek(kRcControl) == 0);
  gt = UniquePointer<IntelGen8Gt>();
  CHECK(b.arena.live_device_allocations() == device && b.arena.live_heap_allocations() == heap);
}

void test_gt3_second_video_engine() {
  Board b(0x162b);
  UniquePointer<IntelGen8Gt> gt = b.make();
  CHECK(gt && gt->initialize() == MemStatus::Ok);
  CHECK(b.gpu.engine(Gen8Engine::Vcs1) != nullptr && b.gpu.engine(Gen8Engine::Vcs1)->contexts_run == 3);
  CHECK(gt->kernel_context(Gen8Engine::Vcs1) != nullptr);
  CHECK(b.gpu.violations_copy().empty());
}

void test_submit(uint16_t id) {
  Board b(id);
  UniquePointer<IntelGen8Gt> gt = b.make();
  CHECK(gt && gt->initialize() == MemStatus::Ok);
  for (Gen8Engine e : {Gen8Engine::Rcs, Gen8Engine::Bcs, Gen8Engine::Vcs0, Gen8Engine::Vecs}) {
    UniquePointer<IntelGen8Context> c = gt->create_context(e);
    CHECK(c);
    if (!c) continue;
    Gen8Fence f1, f2;
    CHECK(gt->submit(*c, {gt->batch_ggtt(0), false}, &f1) == MemStatus::Ok);
    CHECK(gt->submit(*c, {gt->batch_ggtt(0), false}, &f2) == MemStatus::Ok);
    CHECK(gt->wait(e, f2, 100'000) == MemStatus::Ok && IntelGen8Scheduler::fence_signalled(f1));
    CHECK(c->completed_seqno() == 2);
    // A context from the default image is restored, not inhibited.
    CHECK(b.gpu.engine(e)->restored >= 2);
    gt->destroy_context(c);
  }
  CHECK(b.gpu.violations_copy().empty());
}

void test_engine_error_at_start() {
  Board b(0x1616);
  b.gpu.esr_at_enable[static_cast<uint32_t>(Gen8Engine::Bcs)] = 0x4;
  UniquePointer<IntelGen8Gt> gt = b.make();
  CHECK(gt && gt->initialize() == MemStatus::Ok);
  CHECK(gt->engine_reset_at_start(Gen8Engine::Bcs) && !gt->engine_reset_at_start(Gen8Engine::Rcs));
  CHECK(b.gpu.engine_resets >= 1);
  // The engine reset ran before the default images (no ELSP write on BCS before its GDRST bit).
  const auto w = b.gpu.regs.writes();
  size_t gdrst_bcs = SIZE_MAX, elsp_bcs = SIZE_MAX;
  for (size_t i = 0; i < w.size(); ++i) {
    if (w[i].offset == kGdrst && w[i].value == (1u << 3) && gdrst_bcs == SIZE_MAX) gdrst_bcs = i;
    if (w[i].offset == 0x22230 && elsp_bcs == SIZE_MAX) elsp_bcs = i;
  }
  CHECK(gdrst_bcs != SIZE_MAX && gdrst_bcs < elsp_bcs);
}

void test_default_context_hang() {
  Board b(0x1616);
  const uint64_t device = b.arena.live_device_allocations(), heap = b.arena.live_heap_allocations();
  b.gpu.engine(Gen8Engine::Bcs)->hang = true;
  UniquePointer<IntelGen8Gt> gt = b.make();
  CHECK(gt);
  const uint64_t before = b.gpu.rig.time.now_us();
  CHECK(gt->initialize() == MemStatus::Timeout);
  CHECK(b.gpu.rig.time.now_us() - before >= 500'000);
  CHECK(gt->failure() == Gen8GtFailure::BringUp && gt->mem_step() == GtStep::GoldenContexts && !gt->running());
  CHECK((b.gpu.regs.peek(0x44200) & 0x80000000u) == 0);   // interrupts off again
  CHECK(b.gpu.regs.peek(kRcControl) == 0);
  gt = UniquePointer<IntelGen8Gt>();
  CHECK(b.arena.live_device_allocations() == device && b.arena.live_heap_allocations() == heap);
}

void test_dead_device() {
  Board b(0x1616);
  b.gpu.regs.set_dead(true);
  UniquePointer<IntelGen8Gt> gt = b.make();
  CHECK(gt);
  const MemStatus s = gt->initialize();
  CHECK(s == MemStatus::Dead || s == MemStatus::Timeout || s == MemStatus::NoWake);
  CHECK(gt->failure() == Gen8GtFailure::BringUp && !gt->running());
}

void test_allocation_failures() {
  bool done = false;
  for (uint32_t n = 0; n < 400 && !done; ++n) {
    Board b(0x1616);
    const uint64_t device = b.arena.live_device_allocations(), heap = b.arena.live_heap_allocations();
    b.arena.fail_after(n);
    UniquePointer<IntelGen8Gt> gt = b.make();
    MemStatus s = MemStatus::OutOfMemory;
    if (gt) s = gt->initialize();
    if (s == MemStatus::Ok) {
      done = true;
      CHECK(gt->stop() == MemStatus::Ok);
    } else {
      CHECK(s == MemStatus::OutOfMemory || s == MemStatus::NoSpace);
      if (gt) CHECK(!gt->running());
    }
    gt = UniquePointer<IntelGen8Gt>();
    b.arena.clear_failures();
    CHECK(b.arena.live_device_allocations() == device && b.arena.live_heap_allocations() == heap);
  }
  CHECK(done);
}

void test_suspend_resume() {
  Board b(0x1616);
  UniquePointer<IntelGen8Gt> gt = b.make();
  CHECK(gt && gt->initialize() == MemStatus::Ok);
  UniquePointer<IntelGen8Context> c = gt->create_context(Gen8Engine::Bcs);
  CHECK(c);
  Gen8Fence f;
  CHECK(gt->submit(*c, {gt->batch_ggtt(0), false}, &f) == MemStatus::Ok && gt->wait(Gen8Engine::Bcs, f, 100'000) == MemStatus::Ok);
  const uint32_t bcs_runs = b.gpu.engine(Gen8Engine::Bcs)->contexts_run;
  const uint64_t gtt_writes = b.gpu.gtt.writes();
  const uint32_t full_resets = b.gpu.full_resets;

  CHECK(gt->suspend() == MemStatus::Ok);
  // 15.3: every engine switched to its kernel context first.
  CHECK(b.gpu.engine(Gen8Engine::Bcs)->contexts_run == bcs_runs + 1);
  CHECK(b.gpu.engine(Gen8Engine::Bcs)->lrcas.back() == gt->kernel_context(Gen8Engine::Bcs)->params().image_ggtt);
  CHECK(b.gpu.regs.peek(kRcControl) == 0 && b.gpu.regs.peek(kRpControl) == 0);
  CHECK((b.gpu.regs.peek(0x44200) & 0x80000000u) == 0);
  Gen8Fence refused;
  CHECK(gt->submit(*c, {gt->batch_ggtt(0), false}, &refused) == MemStatus::NotReady);
  CHECK(gt->suspend() == MemStatus::NotReady);

  CHECK(gt->resume() == MemStatus::Ok);
  CHECK(b.gpu.gtt.writes() > gtt_writes);   // every GGTT entry written again from the shadow
  CHECK(b.gpu.full_resets > full_resets);
  CHECK((b.gpu.regs.peek(0x44200) & 0x80000000u) != 0);
  CHECK(gt->rc6_enabled() && gt->rps_enabled());
  // The first submission after resume restores by force (descriptor bit 2).
  CHECK(gt->submit(*c, {gt->batch_ggtt(0), false}, &f) == MemStatus::Ok && gt->wait(Gen8Engine::Bcs, f, 100'000) == MemStatus::Ok);
  const std::vector<uint64_t> elsp = b.gpu.regs.writes_to(0x22230);
  CHECK(elsp.size() >= 4 && (elsp[elsp.size() - 1] & (1u << 2)) != 0);
  CHECK(gt->resume() == MemStatus::NotReady);
  gt->destroy_context(c);
  CHECK(b.gpu.violations_copy().empty());
}

void test_hang_recovery() {
  Board b(0x1616);
  UniquePointer<IntelGen8Gt> gt = b.make();
  CHECK(gt && gt->initialize() == MemStatus::Ok);
  UniquePointer<IntelGen8Context> c = gt->create_context(Gen8Engine::Bcs);
  CHECK(c);
  b.gpu.engine(Gen8Engine::Bcs)->hang = true;
  Gen8Fence f;
  CHECK(gt->submit(*c, {gt->batch_ggtt(0), false}, &f) == MemStatus::Ok);
  Gen8EngineMask hung = 0;
  CHECK(gt->heartbeat(&hung) == MemStatus::Ok && hung == 0);   // the deadline starts now
  b.gpu.rig.time.advance(IntelGen8Recovery::kHangTimeoutUs + 1);
  for (uint32_t i = 0; i < 4 && hung == 0; ++i) {
    b.gpu.rig.time.advance(1000);
    CHECK(gt->heartbeat(&hung) == MemStatus::Ok);
  }
  CHECK(hung == engine_bit(Gen8Engine::Bcs));
  CHECK(b.gpu.engine_resets >= 1);
  // The guilty context's request failed (the waiter wakes) and its image was rebuilt from the default image.
  const MemStatus cancelled = gt->wait(Gen8Engine::Bcs, f, 10'000);
  CHECK(cancelled == MemStatus::Invalid);
  if (cancelled != MemStatus::Invalid) printf("  wait after reset: %d, seqno %u\n", int(cancelled), c->completed_seqno());
  b.gpu.engine(Gen8Engine::Bcs)->hang = false;
  Gen8Fence next;
  CHECK(gt->submit(*c, {gt->batch_ggtt(0), false}, &next) == MemStatus::Ok);
  CHECK(gt->wait(Gen8Engine::Bcs, next, 100'000) == MemStatus::Ok);
  gt->destroy_context(c);
}

void test_refusals() {
  Board b(0x1616);
  Gen8GtPlatform missing = b.platform;
  missing.gtt = nullptr;
  CHECK(!IntelGen8Gt::create(*gen8_find_device(0x1616), 0, missing, Gen8GtOptions{}));
  UniquePointer<IntelGen8Gt> gt = b.make();
  CHECK(gt);
  CHECK(gt->stop() == MemStatus::NotReady && gt->suspend() == MemStatus::NotReady && gt->resume() == MemStatus::NotReady);
  CHECK(!gt->create_context(Gen8Engine::Rcs));
  Gen8EngineMask hung = 0;
  CHECK(gt->heartbeat(&hung) == MemStatus::NotReady);
  CHECK(gt->initialize() == MemStatus::Ok);
  CHECK(gt->initialize() == MemStatus::Busy);
  CHECK(!gt->create_context(Gen8Engine::Vcs1));   // GT2 has no second video engine
  Gen8Fence none;
  CHECK(gt->wait(Gen8Engine::Rcs, none, 10) == MemStatus::BadArgument);
}

// 17.2: a GVT-g guest. The PVINFO page of the model gives 64 MiB of the 256 MiB aperture and 256 MiB of the rest of the 1 GiB GGTT.
void poke_pvinfo(Board& b, uint32_t capabilities, uint32_t mappable_base = 64u << 20) {
  b.gpu.regs.poke(0x78000, 0x76544776u);   // "vGTvGTvG", low dword first
  b.gpu.regs.poke(0x78004, 0x47765447u);
  b.gpu.regs.poke(0x78008, 1);             // version 1.0
  b.gpu.regs.poke(0x7800c, 3);             // vGPU 3
  b.gpu.regs.poke(0x78010, capabilities);
  b.gpu.regs.poke(0x78040, mappable_base);
  b.gpu.regs.poke(0x78044, 64u << 20);
  b.gpu.regs.poke(0x78048, 512u << 20);
  b.gpu.regs.poke(0x7804c, 256u << 20);
  b.gpu.regs.poke(0x78050, 4);
}

bool in_share(uint64_t address, uint64_t bytes) {
  const bool mappable = address >= (64ull << 20) && address + bytes <= (128ull << 20);
  const bool unmappable = address >= (512ull << 20) && address + bytes <= (768ull << 20);
  return mappable || unmappable;
}

std::vector<uint64_t> notify_messages(Board& b, size_t from = 0) {
  std::vector<uint64_t> out;
  const auto w = b.gpu.regs.writes();
  for (size_t i = from; i < w.size(); ++i)
    if (w[i].offset == 0x78818) out.push_back(w[i].value);
  return out;
}

size_t count_of(const std::vector<uint64_t>& v, uint64_t value) {
  size_t n = 0;
  for (uint64_t x : v) n += x == value;
  return n;
}

// The register value last written at `offset` before write index `before`.
uint64_t written_before(Board& b, uint64_t offset, size_t before) {
  const auto w = b.gpu.regs.writes();
  uint64_t value = ~uint64_t{0};
  for (size_t i = 0; i < before && i < w.size(); ++i)
    if (w[i].offset == offset) value = w[i].value;
  return value;
}

void test_guest(uint16_t id) {
  Board b(id);
  const bool cherryview = b.gpu.rig.info.platform == Gen8Platform::Cherryview;
  const uint64_t heap = b.arena.live_heap_allocations(), device = b.arena.live_device_allocations();
  poke_pvinfo(b, (1u << 2) | (1u << 3));
  UniquePointer<IntelGen8Gt> gt = b.make();
  CHECK(gt);
  if (!gt) return;
  const MemStatus started = gt->initialize();
  CHECK(started == MemStatus::Ok);
  if (started != MemStatus::Ok) return;
  CHECK(gt->guest() && gt->vgpu().vgpu_id == 3 && gt->vgpu().fence_count == 4 && gt->vgpu_notifier() != nullptr);
  // Rule 4: no stolen memory, no RC6, and not one write to a forcewake request register.
  CHECK(!gt->stolen().stolen_usable && !gt->rc6_enabled());
  CHECK(b.first_write(kRcControl) == SIZE_MAX || written_before(b, kRcControl, SIZE_MAX) == 0);
  for (uint32_t d = 0; d < kDomainCount; ++d) {
    ForcewakeRegisters r;
    if (b.gpu.rig.fw.registers_of(static_cast<Domain>(d), &r)) CHECK(b.first_write(r.request) == SIZE_MAX);
  }
  // Rule 3: the four balloons, and everything the GT placed in the GGTT inside the shares.
  CHECK(gt->balloon_count() == 4);
  CHECK(gt->balloon(0).start == 0 && gt->balloon(0).end == (64ull << 20));
  CHECK(gt->balloon(1).start == (128ull << 20) && gt->balloon(1).end == (256ull << 20));
  CHECK(gt->balloon(2).start == (256ull << 20) && gt->balloon(2).end == (512ull << 20));
  CHECK(gt->balloon(3).start == (768ull << 20) && gt->balloon(3).end == (1ull << 30));
  CHECK(in_share(gt->batch_ggtt(0), IntelGen8Gt::kBatchPages * 4096));
  uint32_t engines = 0;
  for (uint32_t i = 0; i < kGen8EngineCount; ++i) {
    const Gen8Engine e = static_cast<Gen8Engine>(i);
    if (!gt->kernel_context(e)) continue;
    ++engines;
    CHECK(in_share(gt->engine_status_page(e), 4096));
    CHECK(in_share(gt->kernel_context(e)->params().image_ggtt, 4096));
  }
  CHECK(engines >= 4);
  // Rule 6: the kernel PPGTT first (its roots written before the message), then per engine the two default-image contexts created and
  // destroyed, then the kernel contexts.
  const std::vector<uint64_t> messages = notify_messages(b);
  CHECK(!messages.empty() && messages[0] == (cherryview ? 2u : 4u));
  CHECK(count_of(messages, 6) == 3 * engines && count_of(messages, 7) == 2 * engines);
  uint64_t pdp[4];
  CHECK(gt->kernel_vm() && gt->kernel_vm()->context_pdps(pdp));
  const size_t first_message = b.first_write(0x78818);
  for (uint32_t n = 0; n < (cherryview ? 4u : 1u); ++n) {
    CHECK(written_before(b, 0x78838 + 8 * n, first_message) == static_cast<uint32_t>(pdp[n]));
    CHECK(written_before(b, 0x7883c + 8 * n, first_message) == static_cast<uint32_t>(pdp[n] >> 32));
  }
  if (!cherryview) CHECK(b.first_write(0x78840) == SIZE_MAX);   // a 4-level table uses pdp[0] only

  // A user address space and a context in it: created, announced, destroyed, announced.
  size_t mark = b.gpu.regs.writes().size();
  UniquePointer<IntelGen8AddressSpace> vm = gt->create_address_space();
  CHECK(vm && vm->ready());
  CHECK(notify_messages(b, mark) == std::vector<uint64_t>{cherryview ? 2u : 4u});
  UniquePointer<IntelGen8Context> context = gt->create_context(Gen8Engine::Bcs, vm.get());
  CHECK(context);
  if (context) {
    const size_t message = b.last_write(0x78818);
    CHECK(written_before(b, 0x78818, message + 1) == 6);
    const uint64_t low = written_before(b, 0x78858, message);
    CHECK((low & ~uint64_t{0xFFF}) == context->params().image_ggtt && (low & 1) != 0);   // the image and the valid bit
    CHECK(written_before(b, 0x7885c, message) == 0);
    mark = b.gpu.regs.writes().size();
    gt->destroy_context(context);
    CHECK(notify_messages(b, mark) == std::vector<uint64_t>{7});
  }
  mark = b.gpu.regs.writes().size();
  gt->destroy_address_space(vm);
  CHECK(!vm && notify_messages(b, mark) == std::vector<uint64_t>{cherryview ? 3u : 5u});
  // stop(): every kernel context's destroy message, then the kernel PPGTT's.
  mark = b.gpu.regs.writes().size();
  CHECK(gt->stop() == MemStatus::Ok);
  const std::vector<uint64_t> last = notify_messages(b, mark);
  CHECK(last.size() == engines + 1 && count_of(last, 7) == engines && last.back() == (cherryview ? 3u : 5u));
  gt = UniquePointer<IntelGen8Gt>();
  CHECK(b.arena.live_heap_allocations() == heap && b.arena.live_device_allocations() == device);
}

void test_guest_refused() {
  // Rule 1: a host without HWSP emulation (or full PPGTT) is refused before anything is touched.
  for (uint32_t caps : {1u << 2, 1u << 3, 0u}) {
    Board b(0x1616);
    poke_pvinfo(b, caps);
    UniquePointer<IntelGen8Gt> gt = b.make();
    CHECK(gt && gt->initialize() == MemStatus::Unsupported);
    CHECK(gt->failure() == Gen8GtFailure::Guest && !gt->running() && gt->guest() == false);
    CHECK(b.first_write(kRcsElsp) == SIZE_MAX && b.gpu.gtt.writes() == 0);
  }
  // Rule 3: a mappable share outside the aperture fails the bring-up with nothing left behind.
  Board b(0x1616);
  const uint64_t heap = b.arena.live_heap_allocations(), device = b.arena.live_device_allocations();
  poke_pvinfo(b, (1u << 2) | (1u << 3), 224u << 20);   // [224 MiB, 288 MiB): crosses the 256 MiB aperture
  UniquePointer<IntelGen8Gt> gt = b.make();
  CHECK(gt && gt->initialize() == MemStatus::Invalid);
  CHECK(gt->failure() == Gen8GtFailure::Guest && !gt->running());
  CHECK(b.first_write(kRcsElsp) == SIZE_MAX);
  gt = UniquePointer<IntelGen8Gt>();
  CHECK(b.arena.live_heap_allocations() == heap && b.arena.live_device_allocations() == device);
  // Bare metal: the PVINFO page reads 0, nothing changes (the bring-up tests above), and no message is ever written.
  Board bare(0x1616);
  UniquePointer<IntelGen8Gt> metal = bare.make();
  CHECK(metal && metal->initialize() == MemStatus::Ok && !metal->guest() && metal->vgpu_notifier() == nullptr);
  CHECK(metal->balloon_count() == 0 && bare.first_write(0x78818) == SIZE_MAX);
  UniquePointer<IntelGen8AddressSpace> vm = metal->create_address_space();
  CHECK(vm && bare.first_write(0x78818) == SIZE_MAX);
  metal->destroy_address_space(vm);
}

// 17.1: an OA session on the whole GT.
void test_oa_session(uint16_t id) {
  Board b(id);
  const bool cherryview = b.gpu.rig.info.platform == Gen8Platform::Cherryview;
  const uint64_t heap = b.arena.live_heap_allocations(), device = b.arena.live_device_allocations();
  UniquePointer<IntelGen8Gt> gt = b.make();
  CHECK(gt && gt->initialize() == MemStatus::Ok);
  if (!gt || !gt->running()) return;
  const bool rc6_before = gt->rc6_enabled();
  UniquePointer<IntelGen8Context> before = gt->create_context(Gen8Engine::Rcs);
  CHECK(before);
  const oa::MetricSet* set = gen8_oa_find_set(cherryview ? Gen8Platform::Cherryview : Gen8Platform::Broadwell, "RenderBasic");
  CHECK(set != nullptr);
  if (!set || !before) return;

  // Refusals first: a set of the other platform, a bad size, a bad exponent, a format that does not exist.
  Gen8OaOptions options;
  options.set = gen8_oa_find_set(cherryview ? Gen8Platform::Broadwell : Gen8Platform::Cherryview, "RenderBasic");
  options.buffer_bytes = 128 * 1024;
  CHECK(gt->open_oa(options) == MemStatus::BadArgument);
  options.set = set;
  options.buffer_bytes = 100 * 1024;
  CHECK(gt->open_oa(options) == MemStatus::BadArgument);
  options.buffer_bytes = 128 * 1024;
  options.exponent = 32;
  CHECK(gt->open_oa(options) == MemStatus::BadArgument);
  options.exponent = 16;
  options.format = static_cast<Gen8OaFormat>(1);
  CHECK(gt->open_oa(options) == MemStatus::BadArgument);
  options.format = Gen8OaFormat::A32u40A4u32B8C8;
  CHECK(!gt->oa_open());
  Gen8OaReadResult result;
  CHECK(gt->read_oa(ByteView(), &result) == MemStatus::NotReady && gt->close_oa() == MemStatus::Ok);

  const uint32_t rcs_runs = b.gpu.engine(Gen8Engine::Rcs)->contexts_run;
  CHECK(gt->open_oa(options) == MemStatus::Ok && gt->oa_open());
  CHECK(gt->open_oa(options) == MemStatus::Busy);
  CHECK(!gt->rc6_enabled());   // step 1
  CHECK((gt->oa_buffer_ggtt() & (128 * 1024 - 1)) == 0);   // step 2: aligned to its size
  // Steps 3 and 4: the kernel context ran one batch: the context registers, then the set.
  FakeIntelGen8Gpu::EngineModel* rcs = b.gpu.engine(Gen8Engine::Rcs);
  CHECK(rcs->contexts_run == rcs_runs + 1 && rcs->lrcas.back() == gt->kernel_context(Gen8Engine::Rcs)->params().image_ggtt);
  const uint64_t batch = rcs->batches.back();
  uint32_t value = 0;
  CHECK(b.gpu.read32(batch, &value) && value == (0x11000000u | 15));
  CHECK(b.gpu.read32(batch + 4, &value) && value == 0x2360);
  CHECK(b.gpu.read32(batch + 8, &value) && value == gen8_oa_context_control(16, true));
  CHECK(b.gpu.read32(batch + 16, &value) && value == 0x5004u);   // EU_PERF_CNT_CTL0 (both platforms' Render Basic)
  CHECK(b.gpu.read32(batch + 17 * 4, &value) && (value & 0xff000000u) == 0x11000000u);   // the set's first LRI
  CHECK(b.gpu.read32(batch + 18 * 4, &value) && value == 0x9840);
  CHECK(b.gpu.read32(batch + 19 * 4, &value) && value == 0xa0);
  // Every render context image carries the values (OACTXCONTROL at 0x121 of the register-state page), and so does a new one.
  UniquePointer<IntelGen8Context> during = gt->create_context(Gen8Engine::Rcs);
  CHECK(during);
  for (IntelGen8Context* c : {before.get(), during.get(), gt->kernel_context(Gen8Engine::Rcs)}) {
    if (!c) continue;
    CHECK(b.gpu.read32(c->params().image_ggtt + 4096 + 0x121 * 4, &value) && value == gen8_oa_context_control(16, true));
    CHECK(b.gpu.read32(c->params().image_ggtt + 4096 + 0x2cf * 4, &value) && value == 0x5004u);
  }
  // Steps 5 and 6.
  CHECK(b.gpu.regs.peek(0x2b14) == (gt->oa_buffer_ggtt() | 1u) && b.gpu.regs.peek(0x2b0c) == gt->oa_buffer_ggtt());
  CHECK(b.gpu.regs.peek(0x2b00) == ((5u << 2) | 1u));
  CHECK(gt->suspend() == MemStatus::Busy);

  // A report written by the "hardware", then read.
  for (uint32_t i = 0; i < 64; ++i) CHECK(b.gpu.write32(gt->oa_buffer_ggtt() + 4 * i, i == 0 ? kOaIdReasonTimer : 0x500 + i));
  b.gpu.regs.poke(0x2b10, gt->oa_buffer_ggtt() + 256);
  std::vector<uint8_t> out(1024);
  CHECK(gt->read_oa(ByteView(out.data(), out.size()), &result) == MemStatus::Ok && result.reports == 1);
  Gen8OaReport report;
  CHECK(gen8_oa_decode(Gen8OaFormat::A32u40A4u32B8C8, ConstByteView(out.data(), 256), &report) && report.timestamp == 0x501);
  CHECK(b.gpu.read32(gt->oa_buffer_ggtt(), &value) && value == 0);   // the consumed report's ID zeroed in memory

  // Disabling.
  b.gpu.regs.poke(0x9840, 0xa0);
  CHECK(gt->close_oa() == MemStatus::Ok && !gt->oa_open());
  CHECK(b.gpu.regs.peek(0x2b00) == 0 && b.gpu.regs.peek(0x9840) == 0x20);
  for (IntelGen8Context* c : {before.get(), during.get(), gt->kernel_context(Gen8Engine::Rcs)}) {
    if (!c) continue;
    CHECK(b.gpu.read32(c->params().image_ggtt + 4096 + 0x121 * 4, &value) && value == 0);
    CHECK(b.gpu.read32(c->params().image_ggtt + 4096 + 0x2cf * 4, &value) && value == 0);
  }
  CHECK(gt->rc6_enabled() == rc6_before);
  // A second session works, and stop() ends an open one.
  CHECK(gt->open_oa(options) == MemStatus::Ok);
  gt->destroy_context(during);
  gt->destroy_context(before);
  CHECK(gt->stop() == MemStatus::Ok && !gt->oa_open());
  gt = UniquePointer<IntelGen8Gt>();
  CHECK(b.arena.live_heap_allocations() == heap && b.arena.live_device_allocations() == device);
  CHECK(b.gpu.violations_copy().empty());
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_bringup(0x1616);   // Broadwell GT2
  test_bringup(0x1606);   // Broadwell GT1
  test_bringup(0x22b0);   // Cherryview
  test_gt3_second_video_engine();
  test_submit(0x1616);
  test_submit(0x22b0);
  test_engine_error_at_start();
  test_default_context_hang();
  test_dead_device();
  test_allocation_failures();
  test_suspend_resume();
  test_hang_recovery();
  test_refusals();
  test_guest(0x1616);
  test_guest(0x22b0);
  test_guest_refused();
  test_oa_session(0x1616);
  test_oa_session(0x22b0);
  if (g_failed) {
    printf("IntelGen8GtTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8GtTest: all passed\n");
  return 0;
}
