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

// The R600/R700 sequence driver (R600R700/AmdR600Asic, docs/Hardware/AMD/R600R700.md 7.1, 7.2, 7.7, 15.1 to 15.3) on the made-up
// board of tests/FakeAmdR600Board.hpp: the whole start-up of an R6xx (CP DMA path, no DMA ring) and of an R7xx (golden registers, DMA
// ring) in the order of 7.2, with the rings, the GART and the IB tests running through the CP and DMA models and the GTT; work
// submitted afterwards from several threads; the suspend order of each generation with pending fences failing; resume with the post;
// an unposted card; missing and wrong-sized microcode (mode setting only); a hung CP and a hung DMA engine (acceleration off,
// everything stopped); memory size 0 and all-ones; allocation failure at every index with nothing leaked; and recovery by soft reset,
// by the configuration reset, and the still-hung case. UVD (13.1) in the sequence: steps 8 and 12 in their places, the IB test's
// messages, the suspend position of each generation, resume, the missing file, a VCPU that never runs (UVD off, acceleration on),
// and allocation failure at every index with UVD. Power management (15.7, 7.2): prepared after the microcode, started before the
// start-up sequence on R7xx and after it on R6xx (load, resume and recovery), late-started with the installed interrupt counts, stopped
// first in the suspend order, before a recovery and at teardown, released with the memory; no late start without acceleration.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <utility>
#include <thread>
#include <vector>
#include "FakeAmdR600Board.hpp"
#include "FakeAmdR600Uvd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Pm4.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace drivertest;
using amd_radeon::RingIndex;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

AmdR600Chip rv670() { return AmdR600Chip::for_tests(Family::RV670, 0x9501); }
AmdR600Chip rv770() { return AmdR600Chip::for_tests(Family::RV770, 0x9440); }

// The index of the first write to `offset` (and of the first write with `value` when given), or -1.
long first_write(const RegisterModel& bar, uint64_t offset, int64_t value = -1) {
  const std::vector<RegisterModel::Write> writes = bar.writes();
  for (size_t i = 0; i < writes.size(); ++i) {
    if (writes[i].offset == offset && (value < 0 || writes[i].value == static_cast<uint64_t>(value))) return static_cast<long>(i);
  }
  return -1;
}
long last_write(const RegisterModel& bar, uint64_t offset) {
  const std::vector<RegisterModel::Write> writes = bar.writes();
  for (size_t i = writes.size(); i-- > 0;) {
    if (writes[i].offset == offset) return static_cast<long>(i);
  }
  return -1;
}

// One IB of type-2 filler through the scheduler, waited for.
bool submit_filler(AmdR600Asic& asic, RingIndex ring) {
  amd_radeon::PoolAllocation piece;
  if (asic.ib_pool().allocate(256, 256, &piece) != amd_radeon::PoolStatus::Ok) return false;
  const uint32_t words = ring == RingIndex::Dma0 ? 8 : 16;
  for (uint32_t i = 0; i < words; ++i) piece.words[i] = ring == RingIndex::Dma0 ? dma::kNop : pm4::kType2;
  amd_radeon::IbSubmission submission;
  submission.ring = ring;
  submission.address = piece.gpu_address;
  submission.words = words;
  amd_radeon::AmdRadeonSync sync;
  amd_radeon::RingFence fence;
  if (asic.scheduler().schedule(submission, sync, &fence) != amd_radeon::ScheduleStatus::Ok) {
    asic.ib_pool().release(piece, amd_radeon::RingFence{});
    return false;
  }
  const bool ok = asic.scheduler().wait(fence, 1'000'000) == amd_radeon::ScheduleStatus::Ok;
  asic.ib_pool().release(piece, fence);
  return ok;
}


// The UVD block of the board (tests/FakeAmdR600Uvd.hpp), the engine of the unit and made-up clocks, wired into the board's config.
class FakeUvdClocks final : public IAmdR600UvdClocks {
 public:
  bool set_uvd_clocks(uint32_t vclk, uint32_t dclk) override {
    std::lock_guard<std::mutex> guard(mutex);
    calls.push_back({vclk, dclk});
    return true;
  }
  std::vector<std::pair<uint32_t, uint32_t>> calls;
  std::mutex mutex;
};

struct UvdRig {
  explicit UvdRig(FakeAmdR600Board& b, bool with_file = true)
      : board(b), model(b.bar, b.chip.radeon().at_least(Family::RV730)), engine(make_uvd_engine(b.mmio, b.arena)) {
    model.resolve = [&b](uint64_t a, uint64_t n) { return b.resolve(a, n); };
    model.on_trap = [&b] { if (b.asic) (void)b.asic->service(); };
    if (with_file) {
      std::vector<uint8_t> image(0x3000);
      for (size_t i = 0; i < image.size(); ++i) image[i] = static_cast<uint8_t>(i * 29 + 3);
      b.files.push_back({b.chip.firmware_names().uvd, image});
      b.refresh_source();
    }
  }
  AmdR600AsicConfig config() {
    AmdR600AsicConfig c = board.config();
    c.uvd = engine.get();
    c.uvd_clocks = &clocks;
    return c;
  }
  FakeAmdR600Board& board;
  FakeAmdR600Uvd model;
  UniquePointer<IAmdR600UvdBlock> engine;
  FakeUvdClocks clocks;
};

void test_uvd(const AmdR600Chip& chip) {
  FakeAmdR600Board b(chip);
  UvdRig u(b);
  AmdR600Asic asic(b.mmio, b.arena, u.config());
  b.asic = &asic;
  CHECK(asic.init() == AmdR600AsicStatus::Ok && asic.accelerated());
  CHECK(asic.uvd_status() == AmdR600UvdStatus::Ok && asic.uvd_running() && asic.scheduler().ready(RingIndex::Uvd));
  // 7.2: the windows (step 8) after the engine defaults (5) and before the IH (9); the UVD ring (12) after the CP ring (11).
  const long engine = first_write(b.bar, r6::kGbTilingConfig);
  const long windows = first_write(b.bar, chip.r7xx() && chip.radeon().at_least(Family::RV730) ? 0xF4D8 : 0xF608);
  const long ih = first_write(b.bar, r6::kIhRbBase);
  const long cp_ring = first_write(b.bar, r6::kCpRbBase);
  const long uvd_ring = first_write(b.bar, 0xF68C);
  CHECK(engine >= 0 && engine < windows && windows < ih && cp_ring < uvd_ring);
  // The VCPU buffer above the firmware framebuffer, in one 256 MiB segment; the IB test's create and destroy (13); clocks off at the end.
  CHECK(u.model.messages().size() == 2 && u.model.handles().empty() && u.model.bad_addresses() == 0 && u.model.unknown() == 0);
  CHECK(u.clocks.calls.size() == 4 && u.clocks.calls.back() == (std::pair<uint32_t, uint32_t>{0, 0}));
  CHECK(asic.uvd_running());
  // Suspend order (7.2): R6xx halts the CP before stopping UVD, R7xx the other way round.
  b.bar.clear_log();
  CHECK(asic.suspend() == AmdR600AsicStatus::Ok && !asic.uvd_running());
  long cp = -1;   // the first CP_ME_CNTL write with the ME halt bit (R7xx also halts the PFP in the same write)
  {
    const std::vector<RegisterModel::Write> writes = b.bar.writes();
    for (size_t i = 0; i < writes.size() && cp < 0; ++i) {
      if (writes[i].offset == r6::kCpMeCntl && (writes[i].value & r6::kCpMeCntl_CpMeHalt.mask()) != 0) cp = static_cast<long>(i);
    }
  }
  const long uvd = first_write(b.bar, 0xF6A4, 0x11010101);
  CHECK(cp >= 0 && uvd >= 0 && (chip.r7xx() ? uvd < cp : cp < uvd));
  CHECK(!asic.scheduler().ready(RingIndex::Uvd));
  // Resume brings UVD back (firmware copied again, start, IB test).
  CHECK(asic.resume() == AmdR600AsicStatus::Ok && asic.uvd_running() && asic.uvd_status() == AmdR600UvdStatus::Ok);
  CHECK(u.model.messages().size() == 4);
  asic.fini();
  CHECK(!asic.uvd_running() && !u.engine->fetched());
  b.asic = nullptr;
}

void test_uvd_failures() {
  {  // No UVD file: acceleration on, UVD off.
    FakeAmdR600Board b(rv670());
    UvdRig u(b, false);
    AmdR600Asic asic(b.mmio, b.arena, u.config());
    b.asic = &asic;
    CHECK(asic.init() == AmdR600AsicStatus::Ok && asic.accelerated() && !asic.uvd_running());
    CHECK(asic.uvd_status() == AmdR600UvdStatus::NoFirmware && !asic.scheduler().ready(RingIndex::Uvd));
    CHECK(b.bar.writes_to(0xF608).empty() && u.clocks.calls.empty());
    b.asic = nullptr;
  }
  {  // No clocks: UVD off.
    FakeAmdR600Board b(rv670());
    UvdRig u(b);
    AmdR600AsicConfig c = u.config();
    c.uvd_clocks = nullptr;
    AmdR600Asic asic(b.mmio, b.arena, c);
    b.asic = &asic;
    CHECK(asic.init() == AmdR600AsicStatus::Ok && asic.accelerated() && !asic.uvd_running());
    CHECK(asic.uvd_status() == AmdR600UvdStatus::ClockFailed);
    b.asic = nullptr;
  }
  {  // The VCPU never runs: only UVD is off.
    FakeAmdR600Board b(rv770());
    UvdRig u(b);
    u.model.boot_after = 1000;
    AmdR600Asic asic(b.mmio, b.arena, u.config());
    b.asic = &asic;
    CHECK(asic.init() == AmdR600AsicStatus::Ok && asic.accelerated() && !asic.uvd_running());
    CHECK(asic.uvd_status() == AmdR600UvdStatus::NotResponding && !asic.scheduler().ready(RingIndex::Uvd));
    CHECK(submit_filler(asic, RingIndex::Gfx) && submit_filler(asic, RingIndex::Dma0));
    b.asic = nullptr;
  }
  {  // The messages never complete: the IB test turns UVD off again.
    FakeAmdR600Board b(rv670());
    UvdRig u(b);
    u.model.ignore_messages = true;
    AmdR600Asic asic(b.mmio, b.arena, u.config());
    b.asic = &asic;
    CHECK(asic.init() == AmdR600AsicStatus::Ok && asic.accelerated() && !asic.uvd_running());
    CHECK(asic.uvd_status() == AmdR600UvdStatus::IbTestFailed && !asic.scheduler().ready(RingIndex::Uvd));
    b.asic = nullptr;
  }
  // Allocation failure at every index with UVD: never more than UVD off or OutOfMemory, nothing leaked.
  for (const AmdR600Chip& chip : {rv670(), rv770()}) {
    bool succeeded = false;
    for (uint32_t n = 0; n < 200 && !succeeded; ++n) {
      FakeAmdR600Board b(chip);
      const uint64_t heap = b.arena.live_heap_allocations(), device = b.arena.live_device_allocations();
      {
        UvdRig u(b);
        AmdR600Asic asic(b.mmio, b.arena, u.config());
        b.asic = &asic;
        b.arena.fail_after(n);
        const AmdR600AsicStatus status = asic.init();
        b.arena.fail_after(~0u);
        succeeded = status == AmdR600AsicStatus::Ok && asic.accelerated() && asic.uvd_running();
        CHECK(status == AmdR600AsicStatus::Ok || status == AmdR600AsicStatus::OutOfMemory);
        if (status != AmdR600AsicStatus::Ok) CHECK(!asic.running() && !asic.uvd_running());
        asic.fini();
        b.asic = nullptr;
      }
      CHECK(b.arena.live_heap_allocations() == heap && b.arena.live_device_allocations() == device);
    }
    CHECK(succeeded);
  }
}

void test_r6xx_startup() {
  FakeAmdR600Board b(rv670());
  AmdR600Asic asic(b.mmio, b.arena, b.config());
  b.asic = &asic;
  CHECK(asic.init() == AmdR600AsicStatus::Ok);
  CHECK(asic.running() && asic.accelerated() && asic.accel_status() == AmdR600AsicStatus::Ok);
  CHECK(asic.failed_step() == AmdR600AsicStep::Done);
  CHECK(b.posts == 0);                                    // posted by the firmware already
  CHECK(!asic.uses_dma_ring() && !asic.scheduler().ready(RingIndex::Dma0) && asic.scheduler().ready(RingIndex::Gfx));
  CHECK(b.bar.writes_to(r6::kDmaRbCntl).empty() || (b.bar.peek(r6::kDmaRbCntl) & 1) == 0);   // R6xx never starts the DMA ring
  CHECK(b.cp.ibs() == 1 && b.cp.bad_addresses() == 0 && b.cp.unknown_packets() == 0);
  CHECK(b.gtt_hits > 0);                                  // the CP reached its ring, write-back page and IB through the GTT
  // Memory: the table and the scratch page above the firmware's 16 MiB, the default page programmed with the scratch page.
  const uint64_t vram_start = asic.address_map().layout.vram_start;
  CHECK(asic.gart_table_mc() >= vram_start + kDefaultReservedVram && asic.vram_scratch_mc() >= vram_start + kDefaultReservedVram);
  const AmdR600GenerationRegisters& regs = generation_registers(AmdR600Generation::R6xx);
  CHECK(b.bar.peek(regs.mc_aperture_default) == asic.vram_scratch_mc() >> 12);
  CHECK(b.bar.peek(regs.vm_context0_table_base) == asic.gart_table_mc() >> 12);
  CHECK(asic.gart().enabled());
  // 7.2 order: MC (3), GART (4), engine defaults (5), IH off and RLC (9), IH on, CP microcode and ring (10, 11).
  const long mc = first_write(b.bar, regs.mc_fb_location);
  const long gart = first_write(b.bar, regs.vm_context0_table_base);
  const long engine = first_write(b.bar, r6::kGbTilingConfig);
  const long rlc = first_write(b.bar, r6::kRlcCntl, r6::kRlcCntl_RlcEnable.mask());
  const long ih = first_write(b.bar, r6::kIhRbBase);
  const long me = first_write(b.bar, r6::kCpMeRamWaddr);
  const long ring = first_write(b.bar, r6::kCpRbBase);
  CHECK(mc >= 0 && mc < gart && gart < engine && engine < rlc && rlc < ih && ih < me && me < ring);
  CHECK((b.bar.peek(r6::kIhRbCntl) & r6::kIhRbCntl_IhRbEnable.mask()) != 0);
  CHECK(asic.irq().enabled());
  CHECK(asic.writeback().enabled() && asic.writeback().gpu >= asic.address_map().layout.gtt_start);
  // Work after start-up, from several threads at once.
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&] {
      for (int i = 0; i < 8; ++i) {
        if (!submit_filler(asic, RingIndex::Gfx)) ++failures;
        (void)asic.service();
        (void)asic.handle_interrupt();
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(failures == 0);
  CHECK(b.cp.ibs() == 1 + 32 && b.cp.bad_addresses() == 0);
  CHECK(asic.gfx_fences().last_complete() == asic.gfx_fences().last_emitted());
  asic.fini();
  CHECK(!asic.running() && !asic.gart().enabled());
  asic.fini();   // twice is harmless
  // A second life on new memory: the pool, the GART table window and the rings all point at the new allocations.
  const uint64_t ibs = b.cp.ibs();
  CHECK(asic.init() == AmdR600AsicStatus::Ok && asic.accelerated());
  CHECK(submit_filler(asic, RingIndex::Gfx));
  CHECK(b.cp.ibs() == ibs + 2 && b.cp.bad_addresses() == 0);
  asic.fini();
  b.asic = nullptr;
}

void test_r7xx_startup_suspend_resume() {
  FakeAmdR600Board b(rv770());
  const uint64_t heap = b.arena.live_heap_allocations(), device = b.arena.live_device_allocations();
  {
    AmdR600Asic asic(b.mmio, b.arena, b.config());
    b.asic = &asic;
    CHECK(asic.init() == AmdR600AsicStatus::Ok && asic.accelerated());
    CHECK(asic.uses_dma_ring() && asic.scheduler().ready(RingIndex::Dma0));
    CHECK(b.dma.ibs() == 1 && b.dma.bad_addresses() == 0 && b.dma.unknown() == 0);
    CHECK(b.cp.ibs() == 1);
    // R7xx: the golden registers before the memory configuration was read (7.1 step 3).
    const AmdR600GoldenPlan plan = golden_plan(b.chip);
    CHECK(plan.count > 0 && plan.tables[0].size() > 0);
    const long golden = first_write(b.bar, plan.tables[0][0].reg);
    CHECK(golden >= 0 && golden < first_write(b.bar, generation_registers(AmdR600Generation::R7xx).mc_fb_location));
    // The DMA ring starts after the CP ring (11).
    CHECK(first_write(b.bar, r6::kCpRbBase) < first_write(b.bar, r6::kDmaRbBase));
    CHECK(submit_filler(asic, RingIndex::Dma0) && submit_filler(asic, RingIndex::Gfx));

    // A fence emitted but never reached: suspend completes it as failed.
    b.cp.set_hung(true);
    amd_radeon::PoolAllocation piece;
    CHECK(asic.ib_pool().allocate(256, 256, &piece) == amd_radeon::PoolStatus::Ok);
    piece.words[0] = pm4::kType2;
    amd_radeon::IbSubmission submission;
    submission.address = piece.gpu_address;
    submission.words = 1;
    amd_radeon::AmdRadeonSync sync;
    amd_radeon::RingFence fence;
    CHECK(asic.scheduler().schedule(submission, sync, &fence) == amd_radeon::ScheduleStatus::Ok);
    asic.ib_pool().release(piece, fence);
    CHECK(!asic.scheduler().fence_signalled(fence));

    b.bar.clear_log();
    CHECK(asic.suspend() == AmdR600AsicStatus::Ok && asic.suspended() && !asic.accelerated());
    CHECK(asic.gfx_fences().last_complete() == asic.gfx_fences().last_emitted());   // forced complete (as failed)
    CHECK(asic.ib_pool().pending() == 0);
    // R7xx order: halt the CP (ME and PFP), stop the DMA ring, IH off, RLC stopped, GART off.
    const long cp = first_write(b.bar, r6::kCpMeCntl, r6::kCpMeCntl_CpMeHalt.mask() | r6::kCpMeCntl_CpPfpHalt.mask());
    const long dma = last_write(b.bar, r6::kDmaRbCntl);
    const long ih = first_write(b.bar, r6::kIhRbCntl);
    const long rlc = first_write(b.bar, r6::kRlcCntl, 0);
    const long gart = first_write(b.bar, r6::kVmContext0Cntl, 0);
    CHECK(cp >= 0 && cp < dma && dma < ih && ih < rlc && rlc < gart);
    CHECK((b.bar.peek(r6::kDmaRbCntl) & r6::kDmaRbCntl_DmaRbEnable.mask()) == 0);
    CHECK(b.bar.peek(r6::kScratchUmsk) == 0);
    CHECK(asic.suspend() == AmdR600AsicStatus::NotRunning);

    b.cp.set_hung(false);
    const uint32_t posts = b.posts;
    CHECK(asic.resume() == AmdR600AsicStatus::Ok && !asic.suspended() && asic.accelerated());
    CHECK(b.posts == posts + 1);                          // 7.2: resume is preceded by asic_init
    CHECK(b.cp.ibs() >= 3 && b.dma.ibs() >= 3);           // the IB tests ran again
    CHECK(submit_filler(asic, RingIndex::Gfx) && submit_filler(asic, RingIndex::Dma0));
    CHECK(asic.resume() == AmdR600AsicStatus::NotRunning);
    b.asic = nullptr;
  }
  CHECK(b.arena.live_heap_allocations() == heap && b.arena.live_device_allocations() == device);
}

void test_r6xx_suspend_order() {
  FakeAmdR600Board b(rv670());
  AmdR600Asic asic(b.mmio, b.arena, b.config());
  b.asic = &asic;
  CHECK(asic.init() == AmdR600AsicStatus::Ok);
  b.bar.clear_log();
  CHECK(asic.suspend() == AmdR600AsicStatus::Ok);
  const long cp = first_write(b.bar, r6::kCpMeCntl, r6::kCpMeCntl_CpMeHalt.mask());
  const long ih = first_write(b.bar, r6::kIhRbCntl);
  const long gart = first_write(b.bar, r6::kVmContext0Cntl, 0);
  CHECK(cp >= 0 && cp < ih && ih < gart);
  CHECK(b.bar.writes_to(r6::kDmaRbCntl).empty());         // R6xx: no DMA ring to stop
  b.asic = nullptr;
}

void test_posting() {
  FakeAmdR600Board b(rv670(), false);
  AmdR600Asic asic(b.mmio, b.arena, b.config());
  b.asic = &asic;
  CHECK(asic.init() == AmdR600AsicStatus::Ok && b.posts == 1 && asic.accelerated());
  b.asic = nullptr;

  FakeAmdR600Board dead(rv670(), false);
  dead.post_works = false;
  const uint64_t heap = dead.arena.live_heap_allocations(), device = dead.arena.live_device_allocations();
  {
    AmdR600Asic a(dead.mmio, dead.arena, dead.config());
    CHECK(a.init() == AmdR600AsicStatus::NotPosted && a.failed_step() == AmdR600AsicStep::Post && !a.running());
    CHECK(a.suspend() == AmdR600AsicStatus::NotRunning && a.recover() == AmdR600AsicStatus::NotRunning);
  }
  CHECK(dead.arena.live_heap_allocations() == heap && dead.arena.live_device_allocations() == device);

  FakeAmdR600Board noboard(rv670(), false);
  AmdR600AsicConfig config = noboard.config();
  config.board = nullptr;
  AmdR600Asic n(noboard.mmio, noboard.arena, config);
  CHECK(n.init() == AmdR600AsicStatus::NotPosted);

  FakeAmdR600Board lost(rv670());
  lost.bar.poke(r6::kConfigMemsize, 0xFFFFFFFFu);
  AmdR600Asic l(lost.mmio, lost.arena, lost.config());
  CHECK(l.init() == AmdR600AsicStatus::DeviceLost && l.failed_step() == AmdR600AsicStep::MemoryConfig);

  FakeAmdR600Board empty(rv670(), false);   // posting "works" but the size stays 0
  empty.post_works = true;
  AmdR600AsicConfig c = empty.config();
  struct ZeroPost final : IAmdR600Board {
    bool post() override { return true; }
  } zero;
  c.board = &zero;
  AmdR600Asic e(empty.mmio, empty.arena, c);
  CHECK(e.init() == AmdR600AsicStatus::NoMemory);
}

void test_firmware() {
  FakeAmdR600Board b(rv770());
  AmdR600AsicConfig config = b.config();
  config.firmware = nullptr;
  {
    AmdR600Asic asic(b.mmio, b.arena, config);
    CHECK(asic.init() == AmdR600AsicStatus::Ok && asic.running() && !asic.accelerated());
    CHECK(asic.accel_status() == AmdR600AsicStatus::NoFirmware && asic.failed_step() == AmdR600AsicStep::Firmware);
    CHECK(first_write(b.bar, generation_registers(AmdR600Generation::R7xx).mc_fb_location) >= 0);   // mode setting: the MC is set
    CHECK(b.bar.writes_to(r6::kCpRbBase).empty());
    CHECK(asic.suspend() == AmdR600AsicStatus::Ok && asic.resume() == AmdR600AsicStatus::Ok && !asic.accelerated());
  }
  FakeAmdR600Board missing(rv770());
  missing.files.erase(missing.files.begin() + 2);   // the RLC image
  missing.refresh_source();
  AmdR600Asic m(missing.mmio, missing.arena, missing.config());
  CHECK(m.init() == AmdR600AsicStatus::Ok && !m.accelerated() && m.accel_status() == AmdR600AsicStatus::NoFirmware);

  FakeAmdR600Board wrong(rv670());
  wrong.files[1].second.resize(wrong.files[1].second.size() - 4);
  wrong.refresh_source();
  AmdR600Asic w(wrong.mmio, wrong.arena, wrong.config());
  CHECK(w.init() == AmdR600AsicStatus::Ok && !w.accelerated() && w.accel_status() == AmdR600AsicStatus::BadFirmware);
}

void test_hung_engines() {
  FakeAmdR600Board b(rv670());
  b.cp.set_hung(true);
  {
    AmdR600Asic asic(b.mmio, b.arena, b.config());
    b.asic = &asic;
    CHECK(asic.init() == AmdR600AsicStatus::Ok && !asic.accelerated());
    CHECK(asic.accel_status() == AmdR600AsicStatus::RingTestFailed && asic.failed_step() == AmdR600AsicStep::GfxRingTest);
    CHECK(!asic.gart().enabled() && !asic.irq().enabled() && !asic.scheduler().ready(RingIndex::Gfx));
    CHECK(b.bar.peek(r6::kCpMeCntl) == r6::kCpMeCntl_CpMeHalt.mask());
    CHECK(b.bar.peek(r6::kRlcCntl) == 0);
    b.asic = nullptr;
  }

  FakeAmdR600Board d(rv770());
  d.dma.set_hung(true);
  AmdR600Asic asic(d.mmio, d.arena, d.config());
  d.asic = &asic;
  CHECK(asic.init() == AmdR600AsicStatus::Ok && !asic.accelerated());
  CHECK(asic.accel_status() == AmdR600AsicStatus::RingTestFailed && asic.failed_step() == AmdR600AsicStep::DmaRingTest);
  CHECK((d.bar.peek(r6::kDmaRbCntl) & r6::kDmaRbCntl_DmaRbEnable.mask()) == 0);
  d.asic = nullptr;
}

void test_allocation_failures() {
  for (const AmdR600Chip& chip : {rv670(), rv770()}) {
    bool succeeded = false;
    for (uint32_t n = 0; n < 200 && !succeeded; ++n) {
      FakeAmdR600Board b(chip);
      const uint64_t heap = b.arena.live_heap_allocations(), device = b.arena.live_device_allocations();
      {
        AmdR600Asic asic(b.mmio, b.arena, b.config());
        b.asic = &asic;
        b.arena.fail_after(n);
        const AmdR600AsicStatus status = asic.init();
        b.arena.fail_after(~0u);
        succeeded = status == AmdR600AsicStatus::Ok && asic.accelerated();
        CHECK(status == AmdR600AsicStatus::Ok || status == AmdR600AsicStatus::OutOfMemory);
        if (status != AmdR600AsicStatus::Ok) CHECK(!asic.running() && b.arena.live_device_allocations() == device);
        b.asic = nullptr;
      }
      CHECK(b.arena.live_heap_allocations() == heap && b.arena.live_device_allocations() == device);
    }
    CHECK(succeeded);
  }
}

void test_recover() {
  // A lockup the status bits no longer show: soft reset of GFX and CP, start-up again, the hang flag cleared.
  FakeAmdR600Board b(rv670());
  AmdR600Asic asic(b.mmio, b.arena, b.config());
  b.asic = &asic;
  CHECK(asic.init() == AmdR600AsicStatus::Ok);
  {
    const AmdR600AsicStatus r = asic.recover();
    if (r != AmdR600AsicStatus::Ok) printf("recover: %s at %s (accel %s)\n", asic_status_name(r), asic_step_name(asic.failed_step()), asic_status_name(asic.accel_status()));
    CHECK(r == AmdR600AsicStatus::Ok && asic.accelerated());
  }
  CHECK(asic.last_reset().grbm_bits != 0);
  CHECK((b.bar.peek(kBiosScratch3) & kAtomS3AsicGuiEngineHung) == 0);
  CHECK(!b.bar.writes_to(kBiosScratch3).empty());
  CHECK(submit_filler(asic, RingIndex::Gfx));
  b.asic = nullptr;

  // GRBM stays busy after the soft reset; the configuration reset clears it, then the card is posted again.
  FakeAmdR600Board s(rv770());
  AmdR600Asic a(s.mmio, s.arena, s.config());
  s.asic = &a;
  CHECK(a.init() == AmdR600AsicStatus::Ok);
  s.bar.poke(r6::kGrbmStatus, kGrbmGfxBusyMask | (1u << 31));
  s.on_pci_reset = [&s] { s.bar.poke(r6::kGrbmStatus, 0); };
  const uint32_t posts = s.posts;
  CHECK(a.recover() == AmdR600AsicStatus::Ok && a.accelerated());
  CHECK(s.posts == posts + 1);
  CHECK(!s.config_writes.empty() && s.config_writes.back().offset == kPciResetOffset);
  CHECK(submit_filler(a, RingIndex::Dma0));
  s.asic = nullptr;

  // Still hung, and no PCI control to reset it with.
  FakeAmdR600Board h(rv670());
  AmdR600AsicConfig config = h.config();
  config.pci = nullptr;
  AmdR600Asic stuck(h.mmio, h.arena, config);
  h.asic = &stuck;
  CHECK(stuck.init() == AmdR600AsicStatus::Ok);
  h.bar.poke(r6::kGrbmStatus, kGrbmGfxBusyMask | (1u << 31));
  CHECK(stuck.recover() == AmdR600AsicStatus::StillHung && !stuck.accelerated());
  CHECK((h.bar.peek(kBiosScratch3) & kAtomS3AsicGuiEngineHung) != 0);   // the flag stays while the chip is hung
  h.asic = nullptr;
}

// A power manager that records each call with the number of BAR 2 writes made before it.
class FakePm final : public IAmdR600PowerManagement {
 public:
  explicit FakePm(RegisterModel& bar) : bar_(bar) {}
  void prepare(const AmdR600Microcode& microcode) override {
    record("prepare");
    had_rlc = microcode.has_rlc();
  }
  void start() override { record("start"); }
  void late_start(amd_radeon::AmdRadeonIrq& irq) override {
    record("late");
    late_irq = &irq;
  }
  void stop() override { record("stop"); }
  void release() override { record("release"); }
  struct Call {
    std::string name;
    long at;
  };
  long at(const char* name, size_t nth = 0) const {
    for (const Call& c : calls) {
      if (c.name == name && nth-- == 0) return c.at;
    }
    return -1;
  }
  size_t count(const char* name) const {
    size_t n = 0;
    for (const Call& c : calls) n += c.name == name;
    return n;
  }
  std::string sequence() const {
    std::string out;
    for (const Call& c : calls) out += (out.empty() ? "" : " ") + c.name;
    return out;
  }
  void clear() { calls.clear(); }
  std::vector<Call> calls;
  bool had_rlc = false;
  amd_radeon::AmdRadeonIrq* late_irq = nullptr;

 private:
  void record(const char* name) { calls.push_back({name, static_cast<long>(bar_.writes().size())}); }
  RegisterModel& bar_;
};

void test_power_management(const AmdR600Chip& chip) {
  FakeAmdR600Board b(chip);
  FakePm pm(b.bar);
  AmdR600AsicConfig c = b.config();
  c.pm = &pm;
  const bool r7xx = chip.r7xx();
  {
    AmdR600Asic asic(b.mmio, b.arena, c);
    b.asic = &asic;
    CHECK(asic.init() == AmdR600AsicStatus::Ok && asic.accelerated());
    CHECK(pm.sequence() == "prepare start late" && pm.had_rlc && pm.late_irq == &asic.irq_counts());
    // R7xx: start between the memory configuration (golden registers first) and the MC programming; R6xx: after the IB tests.
    const long mc = first_write(b.bar, generation_registers(r7xx ? AmdR600Generation::R7xx : AmdR600Generation::R6xx).mc_fb_location);
    const long ring = first_write(b.bar, r6::kCpRbBase);
    CHECK(pm.at("prepare") <= pm.at("start"));
    if (r7xx) {
      CHECK(pm.at("start") <= mc);
      const AmdR600GoldenPlan plan = golden_plan(chip);
      CHECK(first_write(b.bar, plan.tables[0][0].reg) < pm.at("start"));
    } else {
      CHECK(pm.at("start") > ring && pm.at("start") > mc);
    }
    CHECK(pm.at("late") > ring);   // the handler is installed by then
    // Suspend: stop before everything else (before the CP halt).
    b.bar.clear_log();
    pm.clear();
    CHECK(asic.suspend() == AmdR600AsicStatus::Ok);
    CHECK(pm.sequence() == "stop" && pm.at("stop") == 0);
    CHECK(first_write(b.bar, r6::kCpMeCntl) >= 0);
    // Resume: R7xx restores the power state after the post and the golden registers and before the start-up sequence.
    b.bar.clear_log();
    pm.clear();
    CHECK(asic.resume() == AmdR600AsicStatus::Ok && asic.accelerated());
    CHECK(pm.sequence() == "start late");
    const long mc2 = first_write(b.bar, generation_registers(r7xx ? AmdR600Generation::R7xx : AmdR600Generation::R6xx).mc_fb_location);
    if (r7xx) {
      const AmdR600GoldenPlan plan = golden_plan(chip);
      CHECK(first_write(b.bar, plan.tables[0][0].reg) < pm.at("start") && pm.at("start") <= mc2);
    } else {
      CHECK(pm.at("start") > first_write(b.bar, r6::kCpRbBase));
    }
    // Recovery: stopped before the engines, started again on the resume path.
    b.bar.clear_log();
    pm.clear();
    CHECK(asic.recover() == AmdR600AsicStatus::Ok);
    CHECK(pm.sequence() == "stop start late" && pm.at("stop") <= first_write(b.bar, r6::kCpMeCntl));
    // Teardown: stopped, then released with the memory.
    pm.clear();
    asic.fini();
    CHECK(pm.sequence() == "stop release");
    // Suspended teardown: no second stop.
    CHECK(asic.init() == AmdR600AsicStatus::Ok);
    CHECK(asic.suspend() == AmdR600AsicStatus::Ok);
    pm.clear();
    asic.fini();
    CHECK(pm.sequence() == "release");
    b.asic = nullptr;
  }
  {  // No microcode: prepared without the RLC image, started (the manager refuses), never late-started (no handler).
    FakeAmdR600Board n(chip);
    FakePm pm2(n.bar);
    AmdR600AsicConfig c2 = n.config();
    c2.firmware = nullptr;
    c2.pm = &pm2;
    AmdR600Asic asic(n.mmio, n.arena, c2);
    CHECK(asic.init() == AmdR600AsicStatus::Ok && !asic.accelerated());
    CHECK(pm2.sequence() == "prepare start" && !pm2.had_rlc);
    asic.fini();
  }
  {  // An allocation failure after prepare() (the first device allocation) releases what prepare() was given, before the microcode.
    FakeAmdR600Board z(chip);
    FakePm pm3(z.bar);
    AmdR600AsicConfig c3 = z.config();
    c3.pm = &pm3;
    AmdR600Asic asic(z.mmio, z.arena, c3);
    z.arena.fail_after(0);
    const AmdR600AsicStatus status = asic.init();
    z.arena.fail_after(~0u);
    CHECK(status == AmdR600AsicStatus::OutOfMemory);
    CHECK(pm3.sequence() == "prepare release");
  }
}

void test_names() {
  CHECK(asic_status_name(AmdR600AsicStatus::StillHung)[0] != 0 && asic_step_name(AmdR600AsicStep::DmaIbTest)[0] != 0);
  CHECK(asic_step_name(static_cast<AmdR600AsicStep>(200))[0] == 'u');
}

}  // namespace

// 7.2 step 14 and the suspend order: HDMI audio (the real AmdR600Audio over the board's registers) starts after the IB tests, takes
// its format-change interrupt reference through the sequence's counts, gets format changes from the IRQ events, stops before the CP
// halt in the suspend order, starts again on resume, stops at teardown; without microcode (mode setting only) it still starts.
void test_audio() {
  FakeAmdR600Board b(rv670());
  AmdR600Audio audio(b.mmio);
  AmdR600AsicConfig c = b.config();
  c.audio = &audio;
  {
    AmdR600Asic asic(b.mmio, b.arena, c);
    b.asic = &asic;
    CHECK(asic.audio_status() == AmdR600AudioStatus::NotStarted);
    CHECK(asic.init() == AmdR600AsicStatus::Ok && asic.accelerated());
    CHECK(asic.audio_status() == AmdR600AudioStatus::Ok && audio.started());
    const long az = last_write(b.bar, r6::kAzHotPlugControl);
    CHECK(az >= 0 && az > first_write(b.bar, r6::kCpRbBase));
    CHECK(audio.detect(0, true) == AmdR600AudioStatus::Ok);
    CHECK(audio.enable(0, AmdR600HdmiStream::Tmdsa, true) == AmdR600AudioStatus::Ok);
    CHECK(asic.irq_counts().count(amd_radeon::irq_afmt(0)) == 1);
    // A format change (6 channels) arrives as an IRQ event.
    b.bar.poke(legacy::kR600AudioRateBpsChannel, 0x5);
    asic.irq_counts().note_audio_format(0);
    bool updated = false;
    for (int i = 0; i < 2000 && !updated; ++i) {
      (void)asic.service();
      updated = (b.bar.peek(r6::kHdmi0AudioInfo0) >> 8 & 0xFF) == 5;
      if (!updated) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(updated);
    b.bar.clear_log();
    CHECK(asic.suspend() == AmdR600AsicStatus::Ok);
    const long stop = first_write(b.bar, r6::kAzHotPlugControl);
    const long cp = first_write(b.bar, r6::kCpMeCntl, r6::kCpMeCntl_CpMeHalt.mask());
    CHECK(stop >= 0 && stop < cp);
    CHECK(!audio.started() && (b.bar.peek(r6::kAzHotPlugControl) >> 31) == 0);
    CHECK(asic.irq_counts().count(amd_radeon::irq_afmt(0)) == 0);
    CHECK(asic.resume() == AmdR600AsicStatus::Ok && audio.started());
    asic.fini();
    CHECK(!audio.started() && asic.audio_status() == AmdR600AudioStatus::NotStarted);
    b.asic = nullptr;
  }
  // No microcode: acceleration off, mode setting and audio on.
  FakeAmdR600Board n(rv770());
  AmdR600Audio audio2(n.mmio);
  AmdR600AsicConfig c2 = n.config();
  c2.firmware = nullptr;
  c2.audio = &audio2;
  AmdR600Asic asic2(n.mmio, n.arena, c2);
  CHECK(asic2.init() == AmdR600AsicStatus::Ok && !asic2.accelerated());
  CHECK(asic2.audio_status() == AmdR600AudioStatus::Ok && audio2.started());
  asic2.fini();
  CHECK(!audio2.started());
}

int main() {
  test_r6xx_startup();
  test_r7xx_startup_suspend_resume();
  test_r6xx_suspend_order();
  test_posting();
  test_firmware();
  test_hung_engines();
  test_allocation_failures();
  test_recover();
  test_names();
  test_uvd(rv670());
  test_uvd(rv770());
  test_uvd(AmdR600Chip::for_tests(Family::RV730, 0x9490));
  test_uvd_failures();
  test_audio();
  test_power_management(rv670());
  test_power_management(rv770());
  if (g_failed) {
    printf("AmdR600AsicTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600AsicTest: all passed\n");
  return 0;
}
