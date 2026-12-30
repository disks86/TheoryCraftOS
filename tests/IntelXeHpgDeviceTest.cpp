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

// The device bring-up of docs/Hardware/Intel/XeHPG.md 7.1, the unload of 15.4, suspend and resume of 15.7 and the resets of 15.4 with
// the per-GT initialization again, against the board model (tests/FakeIntelXeHpgBoard.hpp): DG2-G10 with local memory and one GT, Meteor
// Lake with two GTs and stolen memory. Every failure path leaves bus mastering, the tile master, RC6, power gating and the wells off and
// gives every allocation back; allocation failure is tried at every index.
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <thread>
#include "FakeIntelXeHpgBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgGtt.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::EngineClass;
using xehpgtest::FakeXeHpgBoard;
using xehpgtest::kMedia;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); fflush(stdout); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kDg2 = 0x56A0, kMtl = 0x7D55;
constexpr uint64_t kSmallBar = 256ull << 20;

// Everything a stopped or failed device must have left off.
void check_quiet(FakeXeHpgBoard& b, int line) {
  const bool bus_master = (b.pci.command() & 4u) != 0;
  const bool tile_master = (b.bar0.regs.peek(0x190008) & (1u << 31)) != 0;
  const bool msi = b.pci.msi_enabled();
  if (bus_master || tile_master || msi) {
    printf("  (from line %d: bus master %d, tile master %d, msi %d)\n", line, bus_master, tile_master, msi);
    ++g_failed;
  }
  for (uint32_t base : {0u, kMedia}) {
    // Every forcewake request released (the low half of each request register holds the request bits).
    for (uint32_t request : {0xa188u, 0xa278u, 0xa540u, 0xa548u, 0xa560u, 0xa564u, 0xa618u}) {
      if ((b.bar0.regs.read(base + request, 4) & 0xFFFFu) != 0) {
        printf("  (from line %d: forcewake request 0x%x still set)\n", line, base + request);
        ++g_failed;
      }
    }
  }
  if (b.lines.total_attached() != 0) {
    printf("  (from line %d: an interrupt routine is still attached)\n", line);
    ++g_failed;
  }
}

XeHpgDeviceOptions test_options() {
  XeHpgDeviceOptions o;
  o.msi_destination = 0;   // the host has no APIC ids: name the boot core's
  return o;
}

void test_dg2_bring_up() {
  FakeXeHpgBoard b(kDg2, kSmallBar);
  b.arena.fail_after(~0u);
  b.arena.clear_failures();
  const uint64_t heap = b.arena.live_heap_allocations(), device_memory = b.arena.live_device_allocations();
  {
    IntelXeHpgDevice device(b.services(), b.info(), test_options());
    const XeHpgStatus started = device.start();
    if (started != XeHpgStatus::Ok) printf("  start() = %s at %s\n", xehpg_status_name(started), device_step_name(device.failed_step()));
    CHECK(started == XeHpgStatus::Ok);
    CHECK(device.running() && device.failed_step() == DeviceStep::Running);
    CHECK(device.identity().family() == Family::Dg2 && device.identity().die() == Die::G10);
    // 1: decoding and bus mastering on; 3: the FLR ran; 4: the boot firmware was asked; 5: one tile.
    CHECK((b.pci.command() & 6u) == 6u);
    CHECK(b.bar0.flr_count() == 1 && !device.flr().skipped && device.boot_firmware().complete);
    // The order of 7.1: FLR, boot firmware, the device workaround, forcewake, ..., interrupts, power.
    CHECK(b.bar0.regs.wrote_in_order({{0x101010, (1u << 31) | (1u << 7)}, {0x138124, 0x8000007e}}));
    const auto tile = b.bar0.regs.writes_to(0x190008);
    CHECK(!tile.empty() && tile.back() == (1u << 31));
    CHECK(b.bar0.regs.peek(0xa090) == ((1u << 31) | (1u << 28) | (1u << 18)));   // RC6 (15.1)
    CHECK(b.bar0.regs.peek(0xa0ac) == 0x3b9aca);
    CHECK((b.bar0.regs.peek(0xa210) & 1u) == 1u);                                  // render power gating (15.3)
    CHECK(b.bar0.regs.peek(0xa0c4) == 25 && b.bar0.regs.peek(0xa0c8) == 25);
    // Steering (6.3): the DG2 implicit defaults.
    CHECK(b.bar0.regs.peek(0xfd0) == kDg2ImplicitSteering && b.bar0.regs.peek(0xfd8) == kDg2ImplicitSteering);
    // 6: 16 GiB of local memory, the flat-CCS store from 15.5 GiB, a 256 MiB BAR.
    CHECK(device.local_memory().usable_bytes == (15ull * 1024 + 512) << 20);
    CHECK(device.local_memory().small_bar && device.local_memory().cpu_visible_bytes == kSmallBar);
    CHECK(device.vram_bytes() == device.local_memory().usable_bytes);
    // 10: the scratch page is in local memory, CPU-visible, cleared through BAR 2, and every GGTT entry points at it.
    xehpgtest::FakeXeHpgBoard* bp = &b;
    drivertest::RegisterModel* page = bp->bar2_page(device.scratch_address());
    CHECK(page != nullptr);
    if (page) {
      bool zero = true;
      for (uint64_t o = 0; o < 64 * 1024; o += 8) zero &= page->peek(o) == 0;
      CHECK(zero);
    }
    CHECK(device.scratch_address() % (64 * 1024) == 0 && device.scratch_address() < kSmallBar);
    CHECK(b.gtt.peek(8 * 100) == b.gtt.peek(8 * 200));
    CHECK((b.gtt.peek(8 * 100) & 1u) == 1u);                                         // present
    CHECK(b.bar0.regs.writes_to(0xcee8).size() >= 2);                                // GUC_TLB_INV_CR after the fill and the binds
    // 11: the engines of the fuses with one compute engine exposed (10.6): RCS0, BCS0, CCS0, VCS0, VCS2, VECS0, VECS1.
    const XeHpgGtState* gt = device.gt(GtKind::Primary);
    CHECK(gt && gt->engines.count == 7 && device.gt(GtKind::Media) == nullptr);
    CHECK(gt && gt->engines.find(EngineClass::Compute, 0) && !gt->engines.find(EngineClass::Compute, 1));
    // 14: each engine's status page in the GGTT (HWS_PGA), the legacy ring mode off.
    if (gt) {
      for (uint32_t i = 0; i < gt->engines.count; ++i) {
        const XeHpgEngine& e = gt->engines.engines[i];
        CHECK(b.bar0.regs.peek(e.base + 0x80) == gt->status_page_ggtt[i]);
        CHECK(gt->status_page_ggtt[i] >= kWopcmBytes && gt->status_page_ggtt[i] < kGgttGucTop);
        CHECK(b.bar0.regs.writes_to(e.base + 0x29c).size() == 1);
      }
      CHECK(gt->gt_list.size() > 0 && gt->ccs_list.size() > 0);
    }
    // 16: RCU_MODE with the CCS enable (masked) on the first render / compute engine.
    CHECK((b.bar0.regs.peek(0x14800) & 1u) == 1u);
    // 17: polled or attached: the MSI capability carries the vector of the message line.
    CHECK(device.interrupt_attached() && b.pci.msi_enabled() && b.pci.msi_address_low() == 0xFEE00000u);
    // 19: the wells were given back after the bring-up.
    for (uint32_t request : {0xa188u, 0xa278u}) CHECK((b.bar0.regs.read(request, 4) & 0xFFFFu) == 0);
    // 15.6 through the probe path.
    CHECK(device.temperature_millicelsius() == 55000);

    // stop(): the driver FLR at unload, everything off.
    device.stop();
    CHECK(b.bar0.flr_count() == 2);
    CHECK(!device.running());
    check_quiet(b, __LINE__);
    CHECK(device.temperature_millicelsius() == -1);
  }
  CHECK(b.arena.live_heap_allocations() == heap && b.arena.live_device_allocations() == device_memory);
  CHECK(b.pci.violations == 0);
  CHECK(b.refused_windows == 0);
}

void test_mtl_bring_up() {
  FakeXeHpgBoard b(kMtl, 256ull << 20);
  IntelXeHpgDevice device(b.services(), b.info(), test_options());
  const XeHpgStatus started = device.start();
  if (started != XeHpgStatus::Ok) printf("  start() = %s at %s\n", xehpg_status_name(started), device_step_name(device.failed_step()));
  CHECK(started == XeHpgStatus::Ok);
  for (uint32_t base : {0x2000u, 0x22000u, 0x1a000u, 0x1c0000u, 0x1d0000u, 0x1c8000u}) {
    const xehpgtest::FakeXeHpgExeclists::EngineLog* log = b.execlists.log(base);
    if (started != XeHpgStatus::Ok && log)
      printf("  engine 0x%x: %zu loads, %u batches\n", base, log->descriptors.size(), log->batches);
  }
  CHECK(device.identity().family() == Family::MeteorLake && device.identity().graphics_version == 1270);
  CHECK(b.bar0.flr_count() == 0 && b.bar0.pcode_commands() == 0);   // integrated: no FLR, no boot firmware wait
  const XeHpgGtState* primary = device.gt(GtKind::Primary);
  const XeHpgGtState* media = device.gt(GtKind::Media);
  CHECK(primary && media);
  if (primary && media) {
    CHECK(primary->engines.find(EngineClass::Render, 0) && primary->engines.find(EngineClass::Compute, 0));
    CHECK(media->engines.find(EngineClass::Video, 0) && media->engines.find(EngineClass::Video, 2) &&
          media->engines.find(EngineClass::VideoEnhance, 0) && !media->engines.find(EngineClass::Render, 0));
    CHECK(media->status_page_ggtt[0] != 0 && media->status_page_ggtt[0] != primary->status_page_ggtt[0]);
    CHECK(b.bar0.regs.peek(media->engines.engines[0].base + 0x80) == media->status_page_ggtt[0]);
    CHECK(primary->clock.crystal_hz == 19'200'000);
  }
  // 9.2: 16 MiB of stolen memory minus a 1 MiB WOPCM; the scratch page in system memory.
  CHECK(device.stolen().bytes == 15ull << 20 && device.vram_bytes() == 15ull << 20);
  CHECK(b.arena.device_range_ok(device.scratch_address(), 4096));
  // Power gating on both GTs (render on the primary, media and the VCS bits on the media GT).
  CHECK((b.bar0.regs.peek(0xa210) & 1u) == 1u);
  CHECK((b.bar0.regs.peek(kMedia + 0xa210) & 2u) == 2u);
  CHECK(b.bar0.regs.peek(kMedia + 0xa090) == ((1u << 31) | (1u << 28) | (1u << 18)));
  CHECK(device.temperature_millicelsius() == -1);   // 15.6: no GPU sensor on Meteor Lake
  device.stop();
  check_quiet(b, __LINE__);
}

// Interrupts through the MSI vector with the thread half in its own thread (HostThreads.cpp), and polling without a vector.
void test_interrupts() {
  {
    FakeXeHpgBoard b(kDg2, kSmallBar);
    IntelXeHpgDevice device(b.services(), b.info(), test_options());
    CHECK(device.start() == XeHpgStatus::Ok);
    CHECK(device.interrupt_attached());
    b.irq.raise_engine(0, 0, 0, 0, 1);   // RCS0 user interrupt
    CHECK(b.lines.raise(1000));
    for (int i = 0; i < 2000 && device.interrupts_serviced() == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(device.interrupts_serviced() == 1);
    CHECK((b.bar0.regs.peek(0x190008) & (1u << 31)) != 0);   // the thread half enabled the master again
    CHECK(!b.lines.raise(1000));                              // nothing pending: not ours
    device.stop();
    check_quiet(b, __LINE__);
  }
  {
    FakeXeHpgBoard b(kDg2, kSmallBar);
    b.pci.has_msi = false;
    IntelXeHpgDevice device(b.services(), b.info(), test_options());
    CHECK(device.start() == XeHpgStatus::Ok);
    CHECK(!device.interrupt_attached() && b.lines.total_attached() == 0);
    CHECK(!device.poll());
    b.irq.raise_engine(1, 0, 1, 0, 1);   // VCS0 user interrupt
    CHECK(device.poll());
    CHECK(device.interrupts_serviced() == 1);
    CHECK(device.last_report().gt.events_of(EngineClass::Video, 0) == 1);
    CHECK((b.bar0.regs.peek(0x190008) & (1u << 31)) != 0);
  }
}

// 7.1 step 18 (10.2): every engine class of each GT recorded once, on its first engine, through the direct port: the recording context
// (a fresh software ID) ran the batch with the context workaround list, then the idle context (software ID 0, 10.3) switched it out, and
// the template is the image as the engine saved it.
void check_default_contexts(FakeXeHpgBoard& b, IntelXeHpgDevice& device, GtKind kind, int line) {
  const XeHpgGtState* gt = device.gt(kind);
  if (!gt) {
    printf("  (from line %d: no GT)\n", line);
    ++g_failed;
    return;
  }
  bool seen[kEngineClassSlots] = {};
  for (uint32_t i = 0; i < gt->engines.count; ++i) {
    const XeHpgEngine& engine = gt->engines.engines[i];
    const uint32_t slot = static_cast<uint32_t>(engine.engine_class);
    xehpgtest::FakeXeHpgExeclists::EngineLog* log = b.execlists.log(engine.base);   // engine registers are not moved on the media GT
    CHECK(log != nullptr);
    if (!log) continue;
    if (engine.engine_class == EngineClass::Other || seen[slot]) {
      CHECK(log->descriptors.empty());   // a class is recorded once; the GSC gets no template
      continue;
    }
    seen[slot] = true;
    const hardware::intel_mem::IntelMemGoldenContext* golden = device.default_context(kind, engine.engine_class);
    CHECK(golden != nullptr && golden->valid());
    if (!golden) continue;
    CHECK(golden->bytes().size() == (uint64_t{context_image_pages(engine.engine_class)} - 1) * 4096);
    // Two submissions: the recording context, then the idle one (software context ID 0, descriptor bits 54:39), both valid and privileged.
    CHECK(log->descriptors.size() == 2);
    if (log->descriptors.size() == 2) {
      const uint32_t first = static_cast<uint32_t>(log->descriptors[0] >> 39) & 0xFFFF;
      const uint32_t second = static_cast<uint32_t>(log->descriptors[1] >> 39) & 0xFFFF;
      CHECK(first >= 1 && first < 0xFFFF && second == 0);
      CHECK((log->descriptors[0] & 0x119u) == 0x119u && (log->descriptors[1] & 0x119u) == 0x119u);
      CHECK((log->descriptors[0] & 0xFFFFF000u) != (log->descriptors[1] & 0xFFFFF000u));
    }
    // The recording ring ran one privileged batch (the idle ring has none), and the batch loaded every masked or full-value register of
    // the class's context list with its value.
    CHECK(log->batches == 1);
    for (const WaEntry& e : gt->context_lists[i].entries()) {
      if ((e.reg_flags & kWaRegMasked) == 0 && !e.full_value()) continue;
      const uint32_t value = (e.reg_flags & kWaRegMasked) ? e.masked_value() : e.set;
      bool found = false;
      for (const auto& [offset, v] : log->loads) found = found || (offset == e.offset && v == value);
      if (!found) {
        printf("  (from line %d: %s: register 0x%x not loaded with 0x%x)\n", line, engine.name, e.offset, value);
        ++g_failed;
      }
    }
    // The template is the register state as saved (HEAD caught up with TAIL, the loaded registers kept by the model), page for page.
    ConstByteView bytes = golden->bytes();
    bool same = !log->saved.empty() && log->saved[0].size() == 1024 && bytes.size() >= 4096;
    for (uint32_t d = 0; same && d < 1024; ++d) {
      const uint32_t w = uint32_t{bytes[4 * d]} | (uint32_t{bytes[4 * d + 1]} << 8) | (uint32_t{bytes[4 * d + 2]} << 16) |
                         (uint32_t{bytes[4 * d + 3]} << 24);
      same = w == log->saved[0][d];
    }
    if (!same) {
      printf("  (from line %d: %s: the template is not the saved image)\n", line, engine.name);
      ++g_failed;
    }
  }
}

void test_default_contexts() {
  {
    FakeXeHpgBoard b(kDg2, kSmallBar);
    IntelXeHpgDevice device(b.services(), b.info(), test_options());
    CHECK(device.start() == XeHpgStatus::Ok);
    check_default_contexts(b, device, GtKind::Primary, __LINE__);
    for (EngineClass c : {EngineClass::Render, EngineClass::Copy, EngineClass::Compute, EngineClass::Video, EngineClass::VideoEnhance})
      CHECK(device.default_context(GtKind::Primary, c) != nullptr);
    CHECK(device.default_context(GtKind::Media, EngineClass::Video) == nullptr);
    CHECK(device.default_context(GtKind::Primary, EngineClass::Other) == nullptr);
    CHECK(b.execlists.submissions() == 10);
    // The templates survive a GT reset and a suspend / resume without being recorded again.
    const hardware::intel_mem::IntelMemGoldenContext* render = device.default_context(GtKind::Primary, EngineClass::Render);
    CHECK(device.reset_gt(GtKind::Primary) == XeHpgStatus::Ok);
    CHECK(device.suspend() == XeHpgStatus::Ok && device.resume() == XeHpgStatus::Ok);
    CHECK(render && device.default_context(GtKind::Primary, EngineClass::Render) == render && render->valid());
    CHECK(b.execlists.submissions() == 10);
    device.stop();
    CHECK(device.default_context(GtKind::Primary, EngineClass::Render) == nullptr);
  }
  {
    FakeXeHpgBoard b(kMtl, 256ull << 20);
    IntelXeHpgDevice device(b.services(), b.info(), test_options());
    CHECK(device.start() == XeHpgStatus::Ok);
    check_default_contexts(b, device, GtKind::Primary, __LINE__);
    check_default_contexts(b, device, GtKind::Media, __LINE__);
    CHECK(device.default_context(GtKind::Media, EngineClass::Video) != nullptr);
    CHECK(device.default_context(GtKind::Media, EngineClass::VideoEnhance) != nullptr);
    CHECK(device.default_context(GtKind::Media, EngineClass::Render) == nullptr);
    CHECK(device.default_context(GtKind::Primary, EngineClass::Video) == nullptr);
  }
}

// One failure per step of 7.1: the step is named, the status is the one the document's procedure gives, and nothing is left on.
template <class Setup>
void expect_failure(uint16_t id, Setup setup, DeviceStep step, XeHpgStatus status, int line) {
  FakeXeHpgBoard b(id, kSmallBar);
  setup(b);
  const uint64_t heap = b.arena.live_heap_allocations(), device_memory = b.arena.live_device_allocations();
  IntelXeHpgDevice device(b.services(), b.info(), test_options());
  const XeHpgStatus st = device.start();
  if (st != status || device.failed_step() != step) {
    printf("FAILED line %d: start() = %s at %s, wanted %s at %s\n", line, xehpg_status_name(st), device_step_name(device.failed_step()),
           xehpg_status_name(status), device_step_name(step));
    ++g_failed;
  }
  CHECK(!device.running());
  check_quiet(b, line);
  CHECK(b.arena.live_heap_allocations() == heap && b.arena.live_device_allocations() == device_memory);
}

void test_failures() {
  expect_failure(kDg2, [](FakeXeHpgBoard& b) { b.pci.dead = true; }, DeviceStep::Pci, XeHpgStatus::Dead, __LINE__);
  expect_failure(kDg2, [](FakeXeHpgBoard& b) { b.pci.stuck_in_d3 = true; }, DeviceStep::Pci, XeHpgStatus::Timeout, __LINE__);
  expect_failure(kDg2, [](FakeXeHpgBoard& b) { b.bar0.flr_hangs = true; }, DeviceStep::Flr, XeHpgStatus::Timeout, __LINE__);
  expect_failure(kDg2, [](FakeXeHpgBoard& b) { b.bar0.flr_never_reports = true; }, DeviceStep::Flr, XeHpgStatus::Timeout, __LINE__);
  expect_failure(kDg2, [](FakeXeHpgBoard& b) { b.bar0.pcode_ready_after = ~0u; }, DeviceStep::BootFirmware, XeHpgStatus::Timeout, __LINE__);
  expect_failure(kDg2, [](FakeXeHpgBoard& b) { b.bar0.regs.poke(0x101010, 0); }, DeviceStep::BootFirmware,
                 XeHpgStatus::LocalMemoryNotReady, __LINE__);
  expect_failure(kDg2, [](FakeXeHpgBoard& b) { b.bar0.regs.poke(0x101800, 1u << 8); }, DeviceStep::Tiles, XeHpgStatus::Unsupported,
                 __LINE__);
  expect_failure(kDg2, [](FakeXeHpgBoard& b) { b.bar0.deaf.insert(0x130044); }, DeviceStep::Forcewake, XeHpgStatus::NoWake, __LINE__);
  expect_failure(kDg2, [](FakeXeHpgBoard& b) { b.bar0.regs.poke(0x9134, 0); b.bar0.regs.poke(0x913c, 0); b.bar0.regs.poke(0x9144, 0); },
                 DeviceStep::Forcewake, XeHpgStatus::Invalid, __LINE__);
  // 9.1: the flat-CCS store above the GGTT store: the regions do not nest.
  expect_failure(kDg2, [](FakeXeHpgBoard& b) { b.bar0.set_local_memory(16, 0, 16 * 1024 - 10, 16 * 1024 - 100, 16 * 1024 - 60, 2); },
                 DeviceStep::Memory, XeHpgStatus::Invalid, __LINE__);
  expect_failure(kDg2, [](FakeXeHpgBoard& b) { b.refuse_bar2 = true; }, DeviceStep::Ggtt, XeHpgStatus::NotReady, __LINE__);
  // 9.6: a MOCS register that does not keep what was written.
  expect_failure(kDg2, [](FakeXeHpgBoard& b) { b.bar0.regs.define(0xb020).read_only(); }, DeviceStep::Mocs, XeHpgStatus::Invalid, __LINE__);
  // 14.3: the CSC firmware failed before the driver loaded.
  expect_failure(kDg2, [](FakeXeHpgBoard& b) { b.irq.raise_error(2, 1u << 17); }, DeviceStep::Interrupts, XeHpgStatus::FirmwareFailed,
                 __LINE__);
  // Meteor Lake: the media GT's GMD_ID names another IP; the GSC well of the media GT never wakes (no GSC: the GT well instead).
  expect_failure(kMtl, [](FakeXeHpgBoard& b) { b.bar0.regs.poke(kMedia + 0xd8c, 12u << 22); }, DeviceStep::Identify,
                 XeHpgStatus::WrongVersion, __LINE__);
  expect_failure(kMtl, [](FakeXeHpgBoard& b) { b.bar0.deaf.insert(kMedia + 0xdfc); b.bar0.deaf.insert(kMedia + 0x130044); },
                 DeviceStep::Forcewake, XeHpgStatus::NoWake, __LINE__);
  expect_failure(kMtl, [](FakeXeHpgBoard& b) { b.bar0.regs.poke(0x108040, (0x05u << 8) | (3u << 6)); }, DeviceStep::Memory,
                 XeHpgStatus::Invalid, __LINE__);
  // 18: an engine that never switches (a hung GPU), and one whose recording context leaves without completing.
  expect_failure(kDg2, [](FakeXeHpgBoard& b) { b.execlists.set_silent(0x2000, true); }, DeviceStep::DefaultContext, XeHpgStatus::Timeout,
                 __LINE__);
  expect_failure(kDg2, [](FakeXeHpgBoard& b) { b.execlists.set_preempt(0x1a000, true); }, DeviceStep::DefaultContext,
                 XeHpgStatus::Invalid, __LINE__);
  expect_failure(kMtl, [](FakeXeHpgBoard& b) { b.execlists.set_silent(0x1c8000, true); }, DeviceStep::DefaultContext,
                 XeHpgStatus::Timeout, __LINE__);
  // 13.4: an ATS-M virtual function (VF_CAP_REG bit 0) is not driven as a physical function; a dead VF_CAP_REG is Dead.
  expect_failure(0x56C0, [](FakeXeHpgBoard& b) { b.bar0.regs.poke(0x1901f8, 1); }, DeviceStep::Identify, XeHpgStatus::Unsupported,
                 __LINE__);
  expect_failure(0x56C0, [](FakeXeHpgBoard& b) { b.bar0.regs.poke(0x1901f8, 0xffffffffu); }, DeviceStep::Identify, XeHpgStatus::Dead,
                 __LINE__);
  // Unknown device: refused before anything is touched.
  {
    FakeXeHpgBoard b(0x1234, kSmallBar);
    IntelXeHpgDevice device(b.services(), b.info(), test_options());
    CHECK(device.start() == XeHpgStatus::NoDevice && device.failed_step() == DeviceStep::Identify);
    CHECK(b.pci.writes.empty());
  }
  // Missing services.
  {
    FakeXeHpgBoard b(kDg2, kSmallBar);
    hardware::driver::DriverServices s = b.services();
    s.time = nullptr;
    IntelXeHpgDevice device(s, b.info(), test_options());
    CHECK(device.start() == XeHpgStatus::NotReady && b.pci.writes.empty());
  }
}

// Allocation failure at every index of start(): each failure names a step, leaves nothing on and gives everything back.
void test_allocation_failures() {
  uint32_t n = 0;
  for (; n < 400; ++n) {
    FakeXeHpgBoard b(kMtl, 256ull << 20);
    const uint64_t heap = b.arena.live_heap_allocations(), device_memory = b.arena.live_device_allocations();
    IntelXeHpgDevice device(b.services(), b.info(), test_options());
    b.arena.fail_after(n);
    const XeHpgStatus st = device.start();
    b.arena.clear_failures();
    if (st == XeHpgStatus::Ok) {
      device.stop();
      break;
    }
    CHECK(st == XeHpgStatus::OutOfMemory);
    CHECK(device.failed_step() != DeviceStep::None && device.failed_step() != DeviceStep::Running);
    check_quiet(b, __LINE__);
    CHECK(b.arena.live_heap_allocations() == heap && b.arena.live_device_allocations() == device_memory);
  }
  CHECK(n > 5 && n < 400);
}

void test_suspend_resume() {
  FakeXeHpgBoard b(kDg2, kSmallBar);
  IntelXeHpgDevice device(b.services(), b.info(), test_options());
  CHECK(device.resume() == XeHpgStatus::NotReady);
  CHECK(device.start() == XeHpgStatus::Ok);
  const XeHpgGtState* gt = device.gt(GtKind::Primary);
  const uint64_t hws = gt ? gt->status_page_ggtt[0] : 0;
  const uint32_t pcode_before = b.bar0.pcode_commands();

  CHECK(device.suspend() == XeHpgStatus::Ok);
  CHECK(device.suspended());
  CHECK(b.bar0.regs.peek(0xa090) == 0 && b.bar0.regs.peek(0xa210) == 0);   // RC6 and power gating off (15.7 step 3)
  CHECK((b.bar0.regs.peek(0x190008) & (1u << 31)) == 0);                    // interrupts off (step 4)
  CHECK(b.bar0.regs.peek(0x190030) == 0);
  CHECK(device.suspend() == XeHpgStatus::NotReady);

  // D3cold: the card loses its registers and local memory.
  b.bar0.regs.poke(0x2080, 0);
  b.bar0.regs.poke(0x14800, 0);
  b.bar0.regs.poke(0xb020, 0);
  b.bar0.regs.poke(0x4800, 0);
  b.bar0.regs.poke(0xfd0, 0);
  for (uint64_t i = 0; i < 16; ++i) b.gtt.poke(8 * i, 0);
  drivertest::RegisterModel* page = b.bar2_page(device.scratch_address());
  if (page) page->poke(0, 0xDEAD);

  CHECK(device.resume() == XeHpgStatus::Ok);
  CHECK(device.running());
  CHECK(b.bar0.pcode_commands() > pcode_before);                         // resume step 1: the boot firmware asked again
  CHECK(b.bar0.flr_count() == 1);                                        // no FLR on resume
  CHECK(b.bar0.regs.peek(0x2080) == hws);                                // the status page address again
  CHECK((b.bar0.regs.peek(0x14800) & 1u) == 1u);                         // CCS mode
  CHECK(b.bar0.regs.peek(0xb020) != 0);                                  // MOCS
  CHECK(b.bar0.regs.peek(0x4800) != 0);                                  // PAT
  CHECK(b.bar0.regs.peek(0xfd0) == kDg2ImplicitSteering);
  CHECK(b.gtt.peek(0) != 0);                                             // the GGTT from its shadow
  CHECK(!page || page->peek(0) == 0);                                    // the scratch page cleared again
  CHECK((b.bar0.regs.peek(0x190008) & (1u << 31)) != 0);
  CHECK(b.bar0.regs.peek(0xa090) != 0);

  // A resume whose boot firmware never reports: the device is stopped and nothing is left on.
  CHECK(device.suspend() == XeHpgStatus::Ok);
  b.bar0.pcode_ready_after = ~0u;
  CHECK(device.resume() == XeHpgStatus::Timeout);
  CHECK(device.failed_step() == DeviceStep::BootFirmware && !device.running() && !device.suspended());
  check_quiet(b, __LINE__);
}

void test_resets() {
  FakeXeHpgBoard b(kDg2, kSmallBar);
  IntelXeHpgDevice device(b.services(), b.info(), test_options());
  CHECK(device.reset_gt(GtKind::Primary) == XeHpgStatus::NotReady);
  CHECK(device.start() == XeHpgStatus::Ok);
  CHECK(device.reset_gt(GtKind::Media) == XeHpgStatus::Unsupported);

  // Engine reset of BCS0: its status page and engine list again.
  b.bar0.regs.poke(0x22080, 0);
  CHECK(device.reset_engine(GtKind::Primary, EngineClass::Copy, 0) == XeHpgStatus::Ok);
  const XeHpgGtState* gt = device.gt(GtKind::Primary);
  const XeHpgEngine* bcs = gt ? gt->engines.find(EngineClass::Copy, 0) : nullptr;
  CHECK(bcs && b.bar0.regs.peek(0x22080) == gt->status_page_ggtt[bcs - gt->engines.engines]);
  // Engine reset of CCS0 takes RCS0 along (one render domain): RCU_MODE written again.
  b.bar0.regs.poke(0x14800, 0);
  CHECK(device.reset_engine(GtKind::Primary, EngineClass::Compute, 0) == XeHpgStatus::Ok);
  CHECK((b.bar0.regs.peek(0x14800) & 1u) == 1u);

  // Full GT reset: the GT is initialized again (PAT, MOCS, workarounds, engines, RC6, interrupts).
  b.bar0.regs.poke(0x4800, 0);
  b.bar0.regs.poke(0xa090, 0);
  b.bar0.regs.poke(0x190008, 0);
  CHECK(device.reset_gt(GtKind::Primary) == XeHpgStatus::Ok);
  CHECK(b.bar0.regs.peek(0x4800) != 0 && b.bar0.regs.peek(0xa090) != 0);
  CHECK((b.bar0.regs.peek(0x190008) & (1u << 31)) != 0);
  CHECK(device.running());
  for (uint32_t request : {0xa188u, 0xa278u}) CHECK((b.bar0.regs.read(request, 4) & 0xFFFFu) == 0);

  // 13 / 15.4 step 3: the SFC of VCS0 is in use (bit 0 of base + 0x890) and acknowledges the forced lock (bit 1): it is locked, reset
  // with its engine (GDRST bit 17 + VCS instance / 2) and released. HSW_PAVP_FUSE1 bit 24 says SFC0 exists (12.55 and later).
  b.bar0.regs.poke(0x911c, 1u << 24);
  b.bar0.regs.poke(0x1c0890, 3u);
  b.primary_reset.gdrst_writes.clear();
  CHECK(device.reset_engine(GtKind::Primary, EngineClass::Video, 0) == XeHpgStatus::Ok);
  CHECK(b.primary_reset.gdrst_writes.size() == 1 && b.primary_reset.gdrst_writes[0] == ((1u << 5) | (1u << 17)));
  CHECK(b.bar0.regs.writes_to(0x1c088c).size() == 2 && b.bar0.regs.peek(0x1c088c) == 0);
  // The VECS0 SFC (usage bit 0 of base + 0x2014, ack bit 0 of base + 0x2018): GDRST bit 13 + 17.
  b.bar0.regs.poke(0x1ca014, 1u);
  b.bar0.regs.poke(0x1ca018, 1u);
  b.primary_reset.gdrst_writes.clear();
  CHECK(device.reset_engine(GtKind::Primary, EngineClass::VideoEnhance, 0) == XeHpgStatus::Ok);
  CHECK(b.primary_reset.gdrst_writes.size() == 1 && b.primary_reset.gdrst_writes[0] == ((1u << 13) | (1u << 17)));
  CHECK(b.bar0.regs.peek(0x1ca01c) == 0 && b.bar0.regs.writes_to(0x1ca01c).size() == 2);
  // An SFC in use that never acknowledges: no reset, Timeout, the lock released again; the device keeps running.
  b.bar0.regs.poke(0x1ca018, 0);
  b.primary_reset.gdrst_writes.clear();
  CHECK(device.reset_engine(GtKind::Primary, EngineClass::VideoEnhance, 0) == XeHpgStatus::Timeout);
  CHECK(b.primary_reset.gdrst_writes.empty() && b.bar0.regs.peek(0x1ca01c) == 0);
  // Fused off (fuse bit 24 + 1 clear for VECS1): no lock attempted.
  b.bar0.regs.poke(0x1ca014, 0);
  b.bar0.regs.poke(0x1d8014, 1u);
  b.primary_reset.gdrst_writes.clear();
  CHECK(device.reset_engine(GtKind::Primary, EngineClass::VideoEnhance, 1) == XeHpgStatus::Ok);
  CHECK(b.bar0.regs.writes_to(0x1d801c).empty());
  CHECK(b.primary_reset.gdrst_writes.size() == 1 && b.primary_reset.gdrst_writes[0] == (1u << 14));
  b.bar0.regs.poke(0x1c0890, 0);
  CHECK(device.running());

  // A GT reset that never completes: the device is stopped.
  b.primary_reset.gdrst_hangs = true;
  CHECK(device.reset_gt(GtKind::Primary) == XeHpgStatus::Timeout);
  CHECK(!device.running());
  check_quiet(b, __LINE__);
}

}  // namespace

int main() {
  test_dg2_bring_up();
  test_mtl_bring_up();
  test_interrupts();
  test_default_contexts();
  test_failures();
  test_allocation_failures();
  test_suspend_resume();
  test_resets();
  if (g_failed == 0) printf("IntelXeHpgDeviceTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
