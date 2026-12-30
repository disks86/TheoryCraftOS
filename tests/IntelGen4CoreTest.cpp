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

// The Gen4Gen5 unit's GPU core on the whole-board model (tests/FakeIntelGen4Board.hpp): the bring-up order of docs/Hardware/Intel/
// Gen4Gen5.md 7.1 on every group (GTT enable and fill of 7.2, the flush page, swizzle, interrupt reset, clock gating, the sanitising
// reset, the rings of 7.3, the workarounds of 7.5, interrupts enabled), the firmware's framebuffer entries kept, snooped entries on G4X
// and Ironlake only, batches end to end through the command streamer model with the chipset flush before TAIL, hang detection and the
// recovery order of 10.6, suspend and resume of 7.6 after the GPU lost its registers, every start failure with nothing left allocated,
// memory running out at every allocation, a dead device, and two threads submitting at once.
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeIntelGen4Board.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Core.hpp"

using namespace hardware::intel_gen4;
using drivertest::IntelGen4Board;
using hardware::intel_mem::BatchMode;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kG965 = 0x29A2, kGm965 = 0x2A02, kG45 = 0x2E22, kGm45 = 0x2A42, kIlkM = 0x0046, kIlkD = 0x0042;

// Index of the first write to `offset` (with `value` if given) at or after `from`; SIZE_MAX if none.
size_t find_write(const std::vector<drivertest::RegisterModel::Write>& w, uint64_t offset, size_t from = 0, int64_t value = -1) {
  for (size_t i = from; i < w.size(); ++i)
    if (w[i].offset == offset && (value < 0 || w[i].value == static_cast<uint64_t>(value))) return i;
  return SIZE_MAX;
}

struct Batch {
  hardware::driver::DmaBuffer memory;
  uint64_t gpu = 0;
  bool make(IntelGen4Board& board, IntelGen4Core& core) {
    if (!memory.allocate(board.arena, 4096, 4096, hardware::driver::DmaZone::Below4G)) return false;
    ArrayView<uint32_t> dwords = memory.view().cast<uint32_t>();
    dwords[0] = 0x05000000u;   // MI_BATCH_BUFFER_END
    dwords[1] = 0;
    const uint64_t page = memory.bus();
    return core.map(ArrayView<const uint64_t>(&page, 1), false, false, &gpu) == MemStatus::Ok;
  }
};

struct Display final : IIntelGen4DisplayReset {
  int saves = 0, restores = 0;
  bool save() override { return ++saves > 0; }
  bool restore() override { return ++restores > 0; }
};

void test_bring_up(uint16_t id) {
  IntelGen4Board board(id);
  const Group g = board.group;
  UniquePointer<IntelGen4Core> core = IntelGen4Core::create(board.config());
  CHECK(core);
  if (!core) return;
  CHECK(core->start() == MemStatus::Ok);
  CHECK(core->running() && core->failed_step() == CoreStep::None);
  const auto w = board.rig.regs.writes();
  // The flush page the firmware enabled is used as it is.
  CHECK(board.mapped_flush_page == IntelGen4Board::kFlushPage && board.bridge.writes_to(0x70).empty());
  // 7.2: G4X/ILK PGTBL_CTL2 bit 0 cleared and the size code of the 1 MiB GTT (3) written; 965 bit 0 set. GFX_FLSH_CNTL around it.
  const uint32_t pgtbl = static_cast<uint32_t>(board.rig.regs.peek(0x2020));
  if (is_gen4(g)) {
    CHECK((pgtbl & 1u) == 1u && ((pgtbl >> 1) & 7u) == 2u && core->kept_pgtbl_ctl() == pgtbl);
  } else {
    CHECK(((pgtbl >> 1) & 7u) == 3u && (pgtbl & 1u) == 0 && core->kept_pgtbl_ctl() == pgtbl);
    CHECK(find_write(w, 0x20C4) < find_write(w, 0x2020));
  }
  const size_t flush0 = find_write(w, 0x2170);
  CHECK(flush0 != SIZE_MAX);
  // Every entry is scratch except what the driver bound (rings, status pages, the PIPE_CONTROL buffer).
  const uint32_t last = static_cast<uint32_t>(board.rig.regs.peek(board.layout.gtt_offset + board.gtt_bytes() - 4));
  CHECK((last & 1u) == 1u && last == board.gtt_entry((board.gtt_bytes() / 4 - 1) * 4096ull));
  const uint32_t scratch = board.gtt_entry(0);
  CHECK(scratch == last);
  CHECK(board.translate(core->ring_ggtt(Engine::Render)) != hardware::intel_gen4::gtt_entry_address(scratch));
  // 7.1 steps 5 to 10 in order: interrupts reset, clock gating, (reset), the ring, the workarounds, interrupts enabled.
  const uint32_t imr = g == Group::Ironlake ? 0x44014u : 0x20A8u;
  const uint32_t gating = g == Group::Ironlake ? 0x46020u : 0x6204u;
  const size_t irq_reset = find_write(w, imr, 0, 0xFFFFFFFFu);
  const size_t clock = find_write(w, gating, irq_reset);
  const size_t ring_ctl = find_write(w, 0x203C, clock, (16 * 1024 - 4096) | 1);
  const size_t wa = find_write(w, 0x209C, ring_ctl, 0x00400040u);
  CHECK(flush0 < irq_reset && irq_reset < clock && clock != SIZE_MAX && ring_ctl != SIZE_MAX && wa != SIZE_MAX);
  CHECK(core->interrupts().enabled());
  CHECK(board.rig.regs.peek(0x2038) == core->ring_ggtt(Engine::Render) && board.rig.regs.peek(0x2098) == 0xFFFFFFFDu);
  // The status page: physical on the 965, a snooped GGTT page on G4X/ILK.
  if (is_gen4(g)) {
    CHECK(gtt_entry_address(static_cast<uint32_t>(board.rig.regs.peek(0x2080))) == core->status_address(Engine::Render));
  } else {
    CHECK(board.rig.regs.peek(0x2080) == core->status_address(Engine::Render));
    CHECK((board.gtt_entry(core->status_address(Engine::Render)) & 0x6u) == 0x6u);
    CHECK((board.gtt_entry(core->ring_ggtt(Engine::Render)) & 0x6u) == 0);
    CHECK(board.rig.regs.peek(0x4038) == core->ring_ggtt(Engine::Video) && (board.rig.regs.peek(0x403C) & 1u) == 1u);
  }
  // 7.1 step 7: G4X and ILK reset (the display survives it); the 965 without a display side keeps the boot display.
  CHECK(core->sanitized() == !is_gen4(g));
  CHECK((board.resets > 0) == !is_gen4(g));
  // 9.4: swizzle detected, and the Ironlake DISP_ARB_CTL bit.
  CHECK(core->swizzle().x == Swizzle::Bit9_10 && core->swizzle().y == Swizzle::Bit9);
  CHECK(((board.rig.regs.peek(0x45000) & (1u << 13)) != 0) == (g == Group::Ironlake));
  // Stolen memory from the library (8 MiB at BSM).
  CHECK(core->stolen().stolen_base == IntelGen4Board::kStolenBase && core->stolen().stolen_bytes == (8u << 20));
  core->stop();
  CHECK(!core->running());
  CHECK(!core->interrupts().enabled());
  CHECK(board.violations == 0);
}

void test_submit(uint16_t id) {
  IntelGen4Board board(id);
  UniquePointer<IntelGen4Core> core = IntelGen4Core::create(board.config());
  CHECK(core->start() == MemStatus::Ok);
  Batch batch;
  CHECK(batch.make(board, *core));
  for (Engine engine : {Engine::Render, Engine::Video}) {
    const bool present = engine == Engine::Render || core->features().video_ring;
    const size_t flushes = board.flush.writes().size();
    uint32_t sequence = 0;
    const MemStatus submitted = core->submit_batch(engine, static_cast<uint32_t>(batch.gpu), BatchMode::User, &sequence);
    if (!present) {
      CHECK(submitted == MemStatus::Unsupported);
      continue;
    }
    CHECK(submitted == MemStatus::Ok && sequence != 0);
    CHECK(board.flush.writes().size() == flushes + 1);   // the chipset flush before TAIL (section 6)
    bool failed = true;
    CHECK(core->wait(engine, sequence, 100'000, &failed) == MemStatus::Ok && !failed);
    CHECK(core->passed(engine, sequence));
    uint32_t second = 0;
    CHECK(core->submit_batch(engine, static_cast<uint32_t>(batch.gpu), BatchMode::Privileged, &second) == MemStatus::Ok && second == sequence + 1);
    CHECK(core->wait(engine, second, 100'000, &failed) == MemStatus::Ok && !failed);
  }
  CHECK(board.sequence_stores > 0 && board.user_interrupts > 0 && board.violations == 0);
  bool recovered = true;
  CHECK(core->check_hang(&recovered) == MemStatus::Ok && !recovered);
  CHECK(core->unmap(batch.gpu) == MemStatus::Ok);
  CHECK(board.gtt_entry(batch.gpu) == board.gtt_entry(0));   // back to scratch
  core->stop();
  uint32_t s = 0;
  CHECK(core->submit_batch(Engine::Render, 0x1000, BatchMode::User, &s) == MemStatus::NotReady);
}

void test_firmware_framebuffer() {
  IntelGen4Board board(kG45);
  board.firmware_framebuffer(0, 16);   // the boot framebuffer: 64 KiB of stolen memory at GGTT 0
  UniquePointer<IntelGen4Core> core = IntelGen4Core::create(board.config());
  const MemStatus fb = core->start();
  CHECK(fb == MemStatus::Ok);
  CHECK(core->preserved_start() == 0 && core->preserved_bytes() == 16 * 4096);
  for (uint32_t i = 0; i < 16; ++i) CHECK(board.gtt_entry(i * 4096ull) == ((IntelGen4Board::kStolenBase + i * 4096ull) | 1u));
  CHECK(board.gtt_entry(16 * 4096ull) != board.gtt_entry(0));
  // Nothing the driver binds lands there.
  Batch batch;
  CHECK(batch.make(board, *core) && batch.gpu >= 16 * 4096ull);
  CHECK(core->ring_ggtt(Engine::Render) >= 16 * 4096ull && core->pipe_control_scratch() >= 16 * 4096ull);
}

void test_snooped() {
  for (uint16_t id : {kG965, kG45, kIlkD}) {
    IntelGen4Board board(id);
    UniquePointer<IntelGen4Core> core = IntelGen4Core::create(board.config());
    CHECK(core->start() == MemStatus::Ok);
    hardware::driver::DmaBuffer page;
    CHECK(page.allocate(board.arena, 4096, 4096, hardware::driver::DmaZone::Below4G));
    const uint64_t bus = page.bus();
    uint64_t gpu = 0, mappable = 0;
    CHECK(core->map(ArrayView<const uint64_t>(&bus, 1), true, false, &gpu) == MemStatus::Ok);
    CHECK((board.gtt_entry(gpu) & 0x6u) == (is_gen4(board.group) ? 0u : 0x6u));
    CHECK(core->map(ArrayView<const uint64_t>(&bus, 1), false, true, &mappable) == MemStatus::Ok);
    CHECK(mappable < IntelGen4Board::kApertureBytes && (board.gtt_entry(mappable) & 0x6u) == 0);
    CHECK(core->map(ArrayView<const uint64_t>(), false, false, &gpu) == MemStatus::BadArgument);
    CHECK(core->unmap(0x1234) == MemStatus::BadArgument);
    // Fences for tiled CPU access through the aperture (5.2): the library's file on this device.
    hardware::intel_mem::FenceRegion region;
    region.start = mappable;
    region.size = 4096;
    region.stride = 512;
    uint32_t index = 99;
    CHECK(core->fences().count() == 16);
    CHECK(core->fences().pin(1, region, nullptr, &index) == MemStatus::Ok && index < 16);
    CHECK(board.rig.regs.peek(0x3000 + index * 8) != 0);
  }
}

void test_hang_recovery() {
  IntelGen4Board board(kGm45);
  UniquePointer<IntelGen4Core> core = IntelGen4Core::create(board.config());
  CHECK(core->start() == MemStatus::Ok);
  Batch batch;
  CHECK(batch.make(board, *core));
  const uint32_t resets_at_start = board.resets;
  board.hang = true;
  uint32_t guilty = 0, behind = 0;
  CHECK(core->submit_batch(Engine::Render, static_cast<uint32_t>(batch.gpu), BatchMode::User, &guilty) == MemStatus::Ok);
  CHECK(core->submit_batch(Engine::Render, static_cast<uint32_t>(batch.gpu), BatchMode::User, &behind) == MemStatus::Ok);
  bool failed = false;
  CHECK(core->wait(Engine::Render, guilty, 2'000, &failed) == MemStatus::Timeout);
  bool recovered = true;
  CHECK(core->check_hang(&recovered) == MemStatus::Ok && !recovered);   // the first sample
  board.hang = false;                                                    // the reset clears the hang
  CHECK(core->check_hang(&recovered) == MemStatus::Ok && recovered);
  CHECK(core->recoveries() == 1 && board.resets > resets_at_start && core->last_reset().attempts == 1);
  CHECK(core->wait(Engine::Render, guilty, 1'000, &failed) == MemStatus::Ok && failed);
  // The request behind it runs once the ring was restarted with it queued.
  CHECK(core->wait(Engine::Render, behind, 100'000, &failed) == MemStatus::Ok && !failed);
  // After the recovery: the workarounds and interrupts again, and new work runs.
  const auto w = board.rig.regs.writes();
  const size_t reset_at = find_write(w, 0x20A8, 0, 0xFFFFFFFFu);
  CHECK(reset_at != SIZE_MAX && core->interrupts().enabled());
  uint32_t next = 0;
  CHECK(core->submit_batch(Engine::Render, static_cast<uint32_t>(batch.gpu), BatchMode::User, &next) == MemStatus::Ok);
  CHECK(core->wait(Engine::Render, next, 100'000, &failed) == MemStatus::Ok && !failed);
  // A direct recovery with nothing outstanding.
  CHECK(core->recover() == MemStatus::Ok && core->recoveries() == 2);
}

void test_suspend_resume(uint16_t id) {
  IntelGen4Board board(id);
  UniquePointer<IntelGen4Core> core = IntelGen4Core::create(board.config());
  CHECK(core->start() == MemStatus::Ok);
  Batch batch;
  CHECK(batch.make(board, *core));
  uint32_t sequence = 0;
  bool failed = false;
  CHECK(core->submit_batch(Engine::Render, static_cast<uint32_t>(batch.gpu), BatchMode::User, &sequence) == MemStatus::Ok);
  const uint32_t ring_entry = board.gtt_entry(core->ring_ggtt(Engine::Render));
  const uint32_t batch_entry = board.gtt_entry(batch.gpu);
  CHECK(core->suspend() == MemStatus::Ok && core->suspended());
  CHECK(!core->interrupts().enabled());
  CHECK((board.rig.regs.peek(0x209C) & (1u << 8)) != 0);   // the ring was stopped (STOP_RING)
  // The system sleeps: the GPU loses its registers and the GTT (a 965 table in RAM would survive; the worst case is modelled).
  for (uint64_t i = 0; i < board.gtt_bytes() / 4; i += 1) board.rig.regs.poke(board.layout.gtt_offset + i * 4, 0);
  board.rig.regs.poke(0x2020, 0);
  board.rig.regs.poke(0x203C, 0);
  const size_t before = board.rig.regs.writes().size();
  CHECK(core->resume() == MemStatus::Ok && core->running());
  // (Ironlake writes MI_MODE before every access to wake the render well, 3.2: left out.)
  std::vector<drivertest::RegisterModel::Write> w;
  const auto all = board.rig.regs.writes();
  for (size_t i = before; i < all.size(); ++i)
    if (!(board.group == Group::Ironlake && all[i].offset == 0x209C && all[i].value == 0)) w.push_back(all[i]);
  // 7.6 step 1 first: GFX_FLSH_CNTL, the kept PGTBL_CTL, GFX_FLSH_CNTL.
  CHECK(w.size() > 2 && w[0].offset == 0x2170 && w[1].offset == 0x2020 && w[1].value == core->kept_pgtbl_ctl() && w[2].offset == 0x2170);
  CHECK(board.rig.regs.peek(0x2020) == core->kept_pgtbl_ctl());
  CHECK(board.gtt_entry(core->ring_ggtt(Engine::Render)) == ring_entry && board.gtt_entry(batch.gpu) == batch_entry);
  CHECK(board.gtt_entry(0) != 0);   // scratch again
  CHECK((board.rig.regs.peek(0x203C) & 1u) == 1u && core->interrupts().enabled());
  CHECK(core->submit_batch(Engine::Render, static_cast<uint32_t>(batch.gpu), BatchMode::User, &sequence) == MemStatus::Ok);
  CHECK(core->wait(Engine::Render, sequence, 100'000, &failed) == MemStatus::Ok && !failed);
  CHECK(core->resume() == MemStatus::NotReady);
  // A request that never finishes holds the suspend back (nothing is stopped).
  board.hang = true;
  CHECK(core->submit_batch(Engine::Render, static_cast<uint32_t>(batch.gpu), BatchMode::User, &sequence) == MemStatus::Ok);
  CHECK(core->suspend() == MemStatus::Timeout && core->running());
  // 965: the enable bit does not stick on resume: the resume fails and nothing stays enabled.
  if (is_gen4(board.group)) {
    board.hang = false;
    bool rec = false;
    CHECK(core->recover() == MemStatus::Ok);
    (void)core->check_hang(&rec);
    CHECK(core->suspend() == MemStatus::Ok);
    board.rig.regs.define(0x2020).on_write([&](uint64_t v) { board.rig.regs.poke(0x2020, v & ~uint64_t{1}); });
    CHECK(core->resume() == MemStatus::Invalid && !core->running() && core->failed_step() == CoreStep::Resume);
  }
}

void test_start_failures() {
  // The flush page cannot be mapped.
  {
    IntelGen4Board board(kG45);
    board.refuse_flush_map = true;
    UniquePointer<IntelGen4Core> core = IntelGen4Core::create(board.config());
    const uint64_t device = board.arena.live_device_allocations(), heap = board.arena.live_heap_allocations();
    CHECK(core->start() == MemStatus::NotReady && core->failed_step() == CoreStep::FlushPage);
    CHECK(board.arena.live_device_allocations() == device && board.arena.live_heap_allocations() == heap);
  }
  // The firmware left IFPADDR off: without a free page the start fails; with one, IFPADDR is written (high dword first).
  {
    IntelGen4Board board(kG965);
    board.bridge.poke(0x70, 0);
    UniquePointer<IntelGen4Core> core = IntelGen4Core::create(board.config());
    CHECK(core->start() == MemStatus::BadArgument && core->failed_step() == CoreStep::FlushPage);
    IntelGen4CoreConfig c = board.config();
    c.free_bus_page = 0xFEC10000;
    UniquePointer<IntelGen4Core> second = IntelGen4Core::create(c);
    CHECK(second->start() == MemStatus::Ok);
    CHECK(board.bridge.peek(0x70) == (0xFEC10000u | 1u) && board.mapped_flush_page == 0xFEC10000u);
  }
  // A BAR 0 too small for the GTT, no aperture, and a dead device.
  {
    IntelGen4Board board(kG45);
    hardware::driver::RegisterWindow small(board.rig.regs, 0, 2u << 20);
    IntelGen4CoreConfig c = board.config();
    c.bar0 = &small;
    CHECK(IntelGen4Core::create(c)->start() == MemStatus::BadArgument);
    c = board.config();
    c.aperture_bytes = 0;
    CHECK(IntelGen4Core::create(c)->start() == MemStatus::BadArgument);
    board.rig.regs.set_dead(true);
    UniquePointer<IntelGen4Core> core = IntelGen4Core::create(board.config());
    CHECK(core->start() == MemStatus::Dead && core->failed_step() == CoreStep::Config);
  }
  // Missing parts: no core.
  {
    IntelGen4Board board(kG45);
    IntelGen4CoreConfig c = board.config();
    c.bridge = nullptr;
    CHECK(!IntelGen4Core::create(c));
  }
  // A clock-gating register that answers all-ones fails the GT at the engines step, and the GT undoes it.
  {
    IntelGen4Board board(kIlkM);
    board.rig.regs.define(0x46024).on_read([](uint64_t) { return 0xFFFFFFFFull; });
    UniquePointer<IntelGen4Core> core = IntelGen4Core::create(board.config());
    const uint64_t device = board.arena.live_device_allocations();
    const MemStatus gs = core->start();
  CHECK(gs == MemStatus::Dead && core->failed_step() == CoreStep::Gt);
    CHECK(core->gt_failed_step() == hardware::intel_mem::GtStep::Engines);
    CHECK(!core->interrupts().enabled() && board.arena.live_device_allocations() == device);
    CHECK(core->start() == MemStatus::Dead);   // and may be tried again
  }
  // A ring that never becomes valid: the engines step fails, interrupts and rings are left off.
  {
    IntelGen4Board board(kG45);
    board.rig.regs.define(0x203C).on_write([&](uint64_t v) { board.rig.regs.poke(0x203C, v & ~uint64_t{1}); });
    UniquePointer<IntelGen4Core> core = IntelGen4Core::create(board.config());
    CHECK(core->start() == MemStatus::Timeout && core->gt_failed_step() == hardware::intel_mem::GtStep::Engines);
    CHECK(board.rig.regs.peek(0x20A8) == 0xFFFFFFFFu);   // IMR: everything masked again
  }
}

void test_out_of_memory() {
  for (uint16_t id : {kG965, kIlkD}) {
    IntelGen4Board board(id);
    UniquePointer<IntelGen4Core> core = IntelGen4Core::create(board.config());
    const uint64_t device = board.arena.live_device_allocations(), heap = board.arena.live_heap_allocations();
    bool done = false;
    for (uint32_t n = 0; n < 64 && !done; ++n) {
      board.arena.fail_after(n);
      const MemStatus status = core->start();
      board.arena.clear_failures();
      if (status == MemStatus::Ok) {
        done = true;
        CHECK(n > 3);
        break;
      }
      CHECK(status == MemStatus::OutOfMemory);
      CHECK(board.arena.live_device_allocations() == device && board.arena.live_heap_allocations() == heap);
      CHECK(!core->running());
    }
    CHECK(done);
    core->stop();
    CHECK(board.arena.live_device_allocations() == device && board.arena.live_heap_allocations() == heap);
  }
}

void test_sanitize_965_with_display() {
  IntelGen4Board board(kGm965);
  Display display;
  IntelGen4CoreConfig c = board.config();
  c.display_reset = &display;
  UniquePointer<IntelGen4Core> core = IntelGen4Core::create(c);
  CHECK(core->start() == MemStatus::Ok);
  CHECK(core->sanitized() && board.resets > 0 && display.saves == 1 && display.restores == 1);
  core->stop();
  IntelGen4Board no_sanitize(kG45);
  c = no_sanitize.config();
  c.sanitize_reset = false;
  UniquePointer<IntelGen4Core> plain = IntelGen4Core::create(c);
  CHECK(plain->start() == MemStatus::Ok && !plain->sanitized() && no_sanitize.resets == 0);
}

void test_ironlake_stolen_hole() {
  IntelGen4Board board(kIlkD);
  board.rig.regs.poke(0x10048, 0x7F71);   // the top 1 MiB of the 8 MiB
  UniquePointer<IntelGen4Core> core = IntelGen4Core::create(board.config());
  CHECK(core->start() == MemStatus::Ok);
  CHECK(core->stolen().reserved_base == 0x7F700000u && core->stolen().allocatable_bytes() == (7u << 20));
}

// 5.6 / E1: a 965 whose GTT the firmware put at the top of stolen memory: the table is taken out of it.
void test_965_gtt_in_stolen() {
  IntelGen4Board board(kG965);
  const uint64_t table = IntelGen4Board::kStolenBase + (8u << 20) - (128u << 10);
  board.rig.regs.poke(0x2020, table | (2u << 1) | 1u);
  UniquePointer<IntelGen4Core> core = IntelGen4Core::create(board.config());
  CHECK(core->start() == MemStatus::Ok);
  CHECK(core->stolen().gtt_in_stolen_bytes == (128u << 10) && core->stolen().gtt_in_stolen_base == table);
  CHECK(core->stolen().stolen_end() <= table);
}

// 7.6 / D7: a fence pinned before the sleep is written again on resume.
void test_fences_after_resume() {
  IntelGen4Board board(kG45);
  UniquePointer<IntelGen4Core> core = IntelGen4Core::create(board.config());
  CHECK(core->start() == MemStatus::Ok);
  hardware::driver::DmaBuffer page;
  CHECK(page.allocate(board.arena, 4096, 4096, hardware::driver::DmaZone::Below4G));
  const uint64_t bus = page.bus();
  uint64_t mappable = 0;
  CHECK(core->map(ArrayView<const uint64_t>(&bus, 1), false, true, &mappable) == MemStatus::Ok);
  hardware::intel_mem::FenceRegion region;
  region.start = mappable;
  region.size = 4096;
  region.stride = 512;
  uint32_t index = 0;
  CHECK(core->fences().pin(7, region, nullptr, &index) == MemStatus::Ok);
  const uint64_t programmed = board.rig.regs.peek(0x3000 + index * 8);
  CHECK(programmed != 0);
  CHECK(core->suspend() == MemStatus::Ok);
  board.rig.regs.poke(0x3000 + index * 8, 0);
  board.rig.regs.poke(0x3004 + index * 8, 0);
  CHECK(core->resume() == MemStatus::Ok);
  CHECK(board.rig.regs.peek(0x3000 + index * 8) == programmed);
}

void test_threads() {
  IntelGen4Board board(kG45);
  UniquePointer<IntelGen4Core> core = IntelGen4Core::create(board.config());
  CHECK(core->start() == MemStatus::Ok);
  Batch batch;
  CHECK(batch.make(board, *core));
  int errors = 0;
  std::vector<std::thread> threads;
  std::mutex m;
  for (int t = 0; t < 3; ++t) {
    threads.emplace_back([&, t] {
      const Engine engine = t == 1 ? Engine::Video : Engine::Render;
      for (int i = 0; i < 20; ++i) {
        uint32_t sequence = 0;
        bool failed = false;
        MemStatus s = core->submit_batch(engine, static_cast<uint32_t>(batch.gpu), BatchMode::User, &sequence);
        if (s == MemStatus::Ok) s = core->wait(engine, sequence, 1'000'000, &failed);
        if (s != MemStatus::Ok || failed) {
          std::lock_guard<std::mutex> g(m);
          ++errors;
        }
        core->pump();
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(errors == 0 && board.violations == 0);
}

// 15.3 and 15.4 in the core: on Ironlake mobile the energy monitor and DRPS start after the interrupts, DE bit 25 is unmasked, a PCU
// event found by the pump moves the level, suspend undoes DRPS and resume enables it again from step 1; stop undoes it too. Ironlake
// desktop gets the energy monitor only, the older chips neither.
void define_mchbar(IntelGen4Board& board) {
  drivertest::RegisterModel& r = board.rig.regs;
  r.define(0x11001).width(1);
  r.define(0x11170).width(2).self_clearing(0x1000);
  r.define(0x11180).width(2);
  r.define(0x11184).width(2).write_one_to_clear();
  r.define(0x111CC).width(1);
  r.define(0x111F8).width(2);
  r.define(0x11214).width(2);
  r.define(0x12C10).width(2);
  r.define(0x12C20).width(2);
  r.poke(0x11190, (5u << 8) | (2u << 4) | 11u);   // levels 2..11, start 5
  r.poke(0x116C0, 100);
}

void test_power() {
  {
    IntelGen4Board board(kIlkM);
    define_mchbar(board);
    UniquePointer<IntelGen4Core> core = IntelGen4Core::create(board.config());
    CHECK(core->start() == MemStatus::Ok && core->power_status() == MemStatus::Ok);
    CHECK(core->energy().initialized() && core->energy().fuse() == 100);
    CHECK(core->drps().supported() && core->drps().enabled() && core->drps().level() == 5);
    CHECK((board.rig.regs.peek(0x44004) & (1u << 25)) == 0 && (board.rig.regs.peek(0x4400C) & (1u << 25)) != 0);
    // DRPS after the interrupts were enabled (DEIER master bit), the start point written.
    const auto w = board.rig.regs.writes();
    CHECK(find_write(w, 0x4400C, 0, (1u << 25) | (1u << 31)) < find_write(w, 0x11170));
    // A PCU event: busy above the up threshold.
    board.rig.regs.poke(0x113B8, 95000);
    board.rig.regs.poke(0x113BC, 85000);
    board.rig.regs.poke(0x11184, 0x10);
    board.rig.regs.poke(0x44008, 1u << 25);
    core->pump();
    CHECK(core->pcu_events() == 1 && core->drps().level() == 6);
    CHECK(board.rig.regs.peek(0x11184) == 0 && board.rig.regs.peek(0x44008) == 0);
    core->pump();   // nothing pending: nothing changes
    CHECK(core->pcu_events() == 1 && core->drps().level() == 6 && core->service_power() == MemStatus::Ok);
    // Suspend undoes DRPS (the slowest point), resume starts it again at the start level.
    CHECK(core->suspend() == MemStatus::Ok && !core->drps().enabled() && core->drps().level() == 2);
    CHECK(board.rig.regs.writes_to(0x11180).back() == 0x80);
    CHECK(core->resume() == MemStatus::Ok && core->drps().enabled() && core->drps().level() == 5);
    CHECK((board.rig.regs.peek(0x44004) & (1u << 25)) == 0);
    // Recovery keeps DRPS and its interrupt.
    CHECK(core->recover() == MemStatus::Ok && core->drps().enabled());
    CHECK((board.rig.regs.peek(0x44004) & (1u << 25)) == 0);
    core->stop();
    CHECK(!core->drps().enabled());
    CHECK(board.violations == 0);
  }
  // Invalid MEMMODECTL fields: DRPS stays off, the GPU still starts.
  {
    IntelGen4Board board(kIlkM);
    define_mchbar(board);
    board.rig.regs.poke(0x11190, (5u << 8) | (11u << 4) | 2u);
    UniquePointer<IntelGen4Core> core = IntelGen4Core::create(board.config());
    CHECK(core->start() == MemStatus::Ok && core->running());
    CHECK(core->power_status() == MemStatus::Invalid && !core->drps().enabled());
    CHECK((board.rig.regs.peek(0x44004) & (1u << 25)) != 0);
    core->stop();
  }
  {
    IntelGen4Board board(kIlkD);
    define_mchbar(board);
    UniquePointer<IntelGen4Core> core = IntelGen4Core::create(board.config());
    CHECK(core->start() == MemStatus::Ok && core->energy().initialized() && !core->drps().supported());
    CHECK(board.rig.regs.writes_to(0x11170).empty() && board.rig.regs.writes_to(0x11214).empty());
    core->stop();
  }
  for (uint16_t id : {kG965, kGm45}) {
    IntelGen4Board board(id);
    UniquePointer<IntelGen4Core> core = IntelGen4Core::create(board.config());
    CHECK(core->start() == MemStatus::Ok && !core->energy().initialized() && !core->drps().supported());
    CHECK(board.rig.regs.writes_to(0x11600).empty());
    core->stop();
  }
}

// Section 16, quirk 23: on Ironlake mobile with VT-d, GGTT entries are removed only once the GPU is idle; elsewhere at once.
void test_unmap_waits_for_idle() {
  struct Case {
    uint16_t id;
    bool vtd;
    bool waits;
  };
  for (const Case c : {Case{kIlkM, true, true}, Case{kIlkM, false, false}, Case{kIlkD, true, false}, Case{kGm45, true, false}}) {
    IntelGen4Board board(c.id);
    define_mchbar(board);
    IntelGen4CoreConfig config = board.config();
    config.vtd_active = c.vtd;
    UniquePointer<IntelGen4Core> core = IntelGen4Core::create(config);
    CHECK(core->start() == MemStatus::Ok);
    Batch batch, other;
    CHECK(batch.make(board, *core) && other.make(board, *core));
    const uint32_t entry = board.gtt_entry(other.gpu);
    // A request that does not finish.
    board.hang = true;
    uint32_t sequence = 0;
    CHECK(core->submit_batch(Engine::Render, static_cast<uint32_t>(batch.gpu), BatchMode::User, &sequence) == MemStatus::Ok);
    const uint64_t t0 = board.rig.time.now_us();
    const MemStatus unmapped = core->unmap(other.gpu);
    if (c.waits) {
      CHECK(unmapped == MemStatus::Timeout && board.gtt_entry(other.gpu) == entry);
      CHECK(board.rig.time.now_us() - t0 >= IntelGen4Core::kSuspendWaitUs);
    } else {
      CHECK(unmapped == MemStatus::Ok && board.gtt_entry(other.gpu) == board.gtt_entry(0));
    }
    // Idle again (the hang recovered): the entry goes.
    board.hang = false;
    CHECK(core->recover() == MemStatus::Ok);
    if (c.waits) CHECK(core->unmap(other.gpu) == MemStatus::Ok && board.gtt_entry(other.gpu) == board.gtt_entry(0));
    core->stop();
  }
}

// unmap_release: memory is never freed while a GGTT entry still points at it. On Ironlake mobile with VT-d (quirk 23) a busy GPU keeps
// the entries, so the core keeps the pages and gives both back once the rings are idle; a suspended core keeps them until resume; a
// stopped one has no GTT left and frees at once; with no memory to remember the range, the entries go to scratch before the pages go.
void test_unmap_release() {
  {  // quirk 23 with a hung request: kept, then released by the next check_hang after the recovery.
    IntelGen4Board board(kIlkM);
    define_mchbar(board);
    IntelGen4CoreConfig config = board.config();
    config.vtd_active = true;
    UniquePointer<IntelGen4Core> core = IntelGen4Core::create(config);
    CHECK(core->start() == MemStatus::Ok);
    Batch batch, other, third;
    CHECK(batch.make(board, *core) && other.make(board, *core) && third.make(board, *core));
    const uint32_t entry = board.gtt_entry(other.gpu);
    const uint32_t scratch = board.gtt_entry(0);
    CHECK(entry != scratch);
    board.hang = true;
    uint32_t sequence = 0;
    CHECK(core->submit_batch(Engine::Render, static_cast<uint32_t>(batch.gpu), BatchMode::User, &sequence) == MemStatus::Ok);
    const uint64_t live = board.arena.live_device_allocations();
    CHECK(core->unmap_release(other.gpu, static_cast<hardware::driver::DmaBuffer&&>(other.memory)) == MemStatus::Timeout);
    CHECK(!other.memory.valid());                                    // taken by the core
    CHECK(core->deferred_releases() == 1 && board.gtt_entry(other.gpu) == entry);
    CHECK(board.arena.live_device_allocations() == live);            // the pages are still there
    // Still busy: a second release is deferred as well; the first is not retried while a request is outstanding.
    CHECK(core->unmap_release(third.gpu, static_cast<hardware::driver::DmaBuffer&&>(third.memory)) == MemStatus::Timeout);
    CHECK(core->deferred_releases() == 2 && board.arena.live_device_allocations() == live);
    board.hang = false;
    CHECK(core->recover() == MemStatus::Ok);
    bool recovered = true;
    CHECK(core->check_hang(&recovered) == MemStatus::Ok && !recovered);
    CHECK(core->deferred_releases() == 0);
    CHECK(board.gtt_entry(other.gpu) == scratch && board.gtt_entry(third.gpu) == scratch);
    CHECK(board.arena.live_device_allocations() == live - 2);
    // An address that is no allocation start: the pages are freed, nothing is kept.
    Batch stray;
    CHECK(stray.memory.allocate(board.arena, 4096, 4096, hardware::driver::DmaZone::Below4G));
    CHECK(core->unmap_release(0x1234, static_cast<hardware::driver::DmaBuffer&&>(stray.memory)) == MemStatus::BadArgument);
    CHECK(core->deferred_releases() == 0 && board.arena.live_device_allocations() == live - 2);
    core->stop();
  }
  {  // Idle GPU: freed at once, on every group.
    for (uint16_t id : {kG965, kG45, kIlkM}) {
      IntelGen4Board board(id);
      define_mchbar(board);
      UniquePointer<IntelGen4Core> core = IntelGen4Core::create(board.config());
      CHECK(core->start() == MemStatus::Ok);
      Batch batch;
      CHECK(batch.make(board, *core));
      const uint64_t live = board.arena.live_device_allocations();
      CHECK(core->unmap_release(batch.gpu, static_cast<hardware::driver::DmaBuffer&&>(batch.memory)) == MemStatus::Ok);
      CHECK(board.gtt_entry(batch.gpu) == board.gtt_entry(0) && board.arena.live_device_allocations() == live - 1);
      CHECK(core->deferred_releases() == 0);
      core->stop();
    }
  }
  {  // Suspended: kept (the shadow restores the entry on resume), released after resume.
    IntelGen4Board board(kGm45);
    UniquePointer<IntelGen4Core> core = IntelGen4Core::create(board.config());
    CHECK(core->start() == MemStatus::Ok);
    Batch batch;
    CHECK(batch.make(board, *core));
    const uint32_t entry = board.gtt_entry(batch.gpu);
    const uint64_t live = board.arena.live_device_allocations();
    CHECK(core->suspend() == MemStatus::Ok);
    CHECK(core->unmap_release(batch.gpu, static_cast<hardware::driver::DmaBuffer&&>(batch.memory)) == MemStatus::NotReady);
    CHECK(core->deferred_releases() == 1 && board.arena.live_device_allocations() == live);
    CHECK(core->resume() == MemStatus::Ok);
    CHECK(core->deferred_releases() == 0 && board.arena.live_device_allocations() == live - 1);
    CHECK(board.gtt_entry(batch.gpu) != entry && board.gtt_entry(batch.gpu) == board.gtt_entry(0));
    core->stop();
  }
  {  // Kept ranges at stop: the entries and pages go with the GTT.
    IntelGen4Board board(kIlkM);
    define_mchbar(board);
    IntelGen4CoreConfig config = board.config();
    config.vtd_active = true;
    UniquePointer<IntelGen4Core> core = IntelGen4Core::create(config);
    CHECK(core->start() == MemStatus::Ok);
    Batch batch, other;
    CHECK(batch.make(board, *core) && other.make(board, *core));
    board.hang = true;
    uint32_t sequence = 0;
    CHECK(core->submit_batch(Engine::Render, static_cast<uint32_t>(batch.gpu), BatchMode::User, &sequence) == MemStatus::Ok);
    const uint64_t live = board.arena.live_device_allocations();
    CHECK(core->unmap_release(other.gpu, static_cast<hardware::driver::DmaBuffer&&>(other.memory)) == MemStatus::Timeout);
    CHECK(core->deferred_releases() == 1);
    core->stop();
    CHECK(core->deferred_releases() == 0 && board.arena.live_device_allocations() < live);
    // A stopped core frees at once.
    Batch late;
    CHECK(late.memory.allocate(board.arena, 4096, 4096, hardware::driver::DmaZone::Below4G));
    const uint64_t before = board.arena.live_device_allocations();
    CHECK(core->unmap_release(0x10000, static_cast<hardware::driver::DmaBuffer&&>(late.memory)) == MemStatus::Ok);
    CHECK(board.arena.live_device_allocations() == before - 1);
  }
  {  // No memory to remember the range: the entries go to scratch, then the pages.
    IntelGen4Board board(kIlkM);
    define_mchbar(board);
    IntelGen4CoreConfig config = board.config();
    config.vtd_active = true;
    UniquePointer<IntelGen4Core> core = IntelGen4Core::create(config);
    CHECK(core->start() == MemStatus::Ok);
    Batch batch, other;
    CHECK(batch.make(board, *core) && other.make(board, *core));
    board.hang = true;
    uint32_t sequence = 0;
    CHECK(core->submit_batch(Engine::Render, static_cast<uint32_t>(batch.gpu), BatchMode::User, &sequence) == MemStatus::Ok);
    const uint64_t live = board.arena.live_device_allocations();
    const uint64_t timeouts = core->user_unbind_timeouts();
    board.arena.fail_after(0);
    CHECK(core->unmap_release(other.gpu, static_cast<hardware::driver::DmaBuffer&&>(other.memory)) == MemStatus::Timeout);
    board.arena.clear_failures();
    CHECK(core->deferred_releases() == 0 && core->user_unbind_timeouts() == timeouts + 1);
    CHECK(board.gtt_entry(other.gpu) == board.gtt_entry(0) && board.arena.live_device_allocations() == live - 1);
    board.hang = false;
    CHECK(core->recover() == MemStatus::Ok);
    core->stop();
  }
}

}  // namespace

int main() {
  for (uint16_t id : {kG965, kGm965, kG45, kGm45, kIlkD, kIlkM}) test_bring_up(id);
  for (uint16_t id : {kG965, kGm45, kIlkM}) test_submit(id);
  test_firmware_framebuffer();
  test_snooped();
  test_hang_recovery();
  test_suspend_resume(kG965);
  test_suspend_resume(kIlkM);
  test_start_failures();
  test_out_of_memory();
  test_sanitize_965_with_display();
  test_ironlake_stolen_hole();
  test_965_gtt_in_stolen();
  test_fences_after_resume();
  test_threads();
  test_power();
  test_unmap_waits_for_idle();
  test_unmap_release();
  if (g_failed != 0) {
    printf("IntelGen4CoreTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen4CoreTest: all passed\n");
  return 0;
}
