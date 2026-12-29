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

// The Gen9 unit as a whole (docs/Hardware/Intel/Gen9Skylake.md 4, 7.1, 7.5, 15.6, 15.8, 17; DriverArchitecture.md 3.14): registered,
// matched and started through the registry and a DriverHost on the board model of tests/FakeIntelSklBoard.hpp, with real threads.
//
//  - the PCI match table (every ID of 1.1, display class) and the factory's refusals;
//  - a cold start in the order of 7.1: memory decoding and bus mastering, the GT reset, the GGTT with the firmware framebuffer kept and
//    every other entry at scratch, the GT workarounds and MOCS before the first engine starts, every engine's start sequence, the render
//    kernel context running the context workarounds and the golden batch (and its image kept), RC6, the interrupt master, RPS last;
//  - probe(), the i915 facts, polling without a message line and the MSI path with one;
//  - suspend (master off, RC6 and RPS off, forcewake cleared) and resume (every engine's kernel context loaded, the render engine's first);
//  - the full GT reset with the re-initialisation of 7.5;
//  - start() failing at each step with the function left as it was and every allocation given back: a dead function, a foreign or
//    unknown ID, a wrong BAR 0, a GVT-g vGPU without full PPGTT or status-buffer emulation or with ranges outside the GGTT, a well that never wakes, a golden batch that never completes, an engine whose ESR does not
//    clear, and memory running out at every allocation;
//  - an LP part (Broxton) whose firmware did not set RC6 up: it runs without RC6 and without the ring table;
//  - a GVT-g guest (15.8): no forcewake, the GGTT ballooned and only the vGPU's entries written, RC6 off, the address space announced
//    and withdrawn, the guest's facts.
#include <stdio.h>
#include <string.h>
#include <string>
#include "FakeIntelSklBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapiI915.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

using namespace hardware::intel_skl;
using hardware::intel_mem::MemStatus;
using drivertest::FakeIntelSklBoard;
using hardware::driver::DriverHost;
using hardware::driver::DriverRegistry;

namespace {

constexpr uint32_t kRcs = 0x2000, kBcs = 0x22000, kVcs0 = 0x12000, kVecs = 0x1A000;
constexpr uint32_t kRcControl = 0xA090, kRpControl = 0xA024, kMaster = 0x44200, kGdrst = 0x941C;

// The position of the first write of `value` to `offset` in the access log (or SIZE_MAX).
size_t first_write(const drivertest::RegisterModel& model, uint64_t offset, uint64_t value) {
  const auto accesses = model.accesses();
  for (size_t i = 0; i < accesses.size(); ++i) {
    if (accesses[i].write && accesses[i].offset == offset && accesses[i].value == value) return i;
  }
  return SIZE_MAX;
}
size_t first_write_any(const drivertest::RegisterModel& model, uint64_t offset) {
  const auto accesses = model.accesses();
  for (size_t i = 0; i < accesses.size(); ++i) {
    if (accesses[i].write && accesses[i].offset == offset) return i;
  }
  return SIZE_MAX;
}

IntelSklInstance* start_on(FakeIntelSklBoard& board, DriverRegistry& registry, DriverHost& host) {
  register_intel_skl(registry);
  hardware::driver::IDriverInstance* instance = host.bind_pci(board.pci().info());
  if (!instance) {   // say why
    UniquePointer<hardware::driver::IDriverInstance> probe = registry.by_name("intel-skl")->create(board.context());
    if (probe && !probe->start()) {
      const IntelSklInstance* skl = static_cast<const IntelSklInstance*>(probe.get());
      printf("  start: %s (%s, %s)\n", probe->status(), hardware::intel_mem::gt_step_name(skl->failed_mem_step()),
             hardware::intel_mem::mem_status_name(skl->failed_status()));
    }
  }
  return static_cast<IntelSklInstance*>(instance);
}

void test_registration() {
  DriverRegistry registry;
  register_intel_skl(registry);
  CHECK(registry.count() == 1);
  const hardware::driver::DriverDescription* d = registry.by_name("intel-skl");
  CHECK(d != nullptr);
  if (!d) return;
  CHECK(d->pci.size() == kDeviceCount && d->kind == hardware::driver::DriverKind::Gpu);
  bool all = true;
  for (uint32_t i = 0; i < kDeviceCount; ++i) {
    all &= d->pci[i].vendor == 0x8086 && d->pci[i].device == kDeviceTable[i].device_id && d->pci[i].class_code == 0x03;
  }
  CHECK(all);
  hardware::PciDeviceInfo info{{0, 2, 0}, 0x8086, 0x5912, 0x03, 0x00, 0x00};   // KBL GT2
  CHECK(registry.match_pci(info, 0).description == d);
  info.device_id = 0x1234;
  CHECK(!registry.match_pci(info, 0));
  info.device_id = 0x5912;
  info.class_code = 0x02;
  CHECK(!registry.match_pci(info, 0));
  // The factory refuses missing services.
  FakeIntelSklBoard board(0x1912, 0x7);
  hardware::driver::DriverBindContext context = board.context();
  context.services.pci = nullptr;
  CHECK(!d->create(context));
  context = board.context();
  context.services.register_spaces = nullptr;
  CHECK(!d->create(context));
  context = board.context();
  context.pci_device.device_id = 0x1234;
  CHECK(!d->create(context));
}

void test_cold_start() {
  FakeIntelSklBoard board(0x1912, 0x7);   // SKL GT2
  board.firmware_plane(7680, 1080, 0);    // 1920 x 1080 x 4 at GGTT 0
  const uint16_t command_before = board.pci().command();
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  // This board has no display model (IntelSklDisplayTest has one): the display does not come up, the GT runs on without it.
  CHECK(strcmp(instance->status(), "running (polling: no message interrupt; no display)") == 0);
  CHECK(instance->display() == nullptr && instance->panel() == nullptr && instance->display_step() != SklDisplayStep::Running);
  CHECK(strcmp(instance->name(), "Intel(R) HD Graphics 530") == 0);
  CHECK((board.pci().command() & 0x6) == 0x6);
  IntelSklGt* gt = instance->gt();
  CHECK(gt && gt->running());
  if (!gt) return;
  drivertest::RegisterModel& bar0 = board.bar0();

  // Step 2: the full reset (GDRST bit 0) before anything is programmed.
  const size_t reset_at = first_write(bar0, kGdrst, 1);
  CHECK(reset_at != SIZE_MAX);
  // Step 4: the firmware framebuffer's entries kept (2025 pages from GGTT 0), except the two the GGTT keeps for itself, which go to
  // scratch with every entry past the framebuffer.
  const uint64_t scratch = gt->ggtt()->scratch_entry();
  CHECK(scratch != 0 && bar0.peek(0x800000) == scratch && bar0.peek(0x800008) == scratch);
  CHECK(bar0.peek(0x800000 + 2 * 8) == ((0x7B800000ull + 2 * 4096) | 1u));
  CHECK(bar0.peek(0x800000 + 2024 * 8) == ((0x7B800000ull + 2024 * 4096) | 1u));
  CHECK(bar0.peek(0x800000 + ((1u << 18) - 1) * 8) == scratch);
  // Steps 6 to 9: the MOCS tables before the render engine's execlist enable.
  const size_t mocs_at = first_write_any(bar0, 0xC800);
  const size_t rcs_mode_at = first_write(bar0, kRcs + 0x29C, 0x80008000u);
  CHECK(reset_at < mocs_at && mocs_at != SIZE_MAX && mocs_at < rcs_mode_at && rcs_mode_at != SIZE_MAX);
  for (uint32_t base : {kBcs, kVcs0, kVecs}) CHECK(first_write(bar0, base + 0x29C, 0x80008000u) != SIZE_MAX);
  // Step 10: the render kernel context ran once (ELSP) and its image is the golden one.
  const auto subs = board.submissions();
  CHECK(subs.size() == 1 && subs[0].base == kRcs);
  CHECK(gt->golden() && gt->golden()->valid());
  IntelSklGt::KernelContextView view;
  CHECK(gt->kernel_context(Engine::Rcs0, &view));
  CHECK(view.tail > 0 && (view.tail % 8) == 0);
  // The ring: the flush, the context workaround MI_LOAD_REGISTER_IMM, ..., an MI_BATCH_BUFFER_START of the golden batch.
  bool lri = false, bbs = false;
  for (uint32_t i = 0; i < view.tail / 4; ++i) {
    lri |= (view.ring[i] >> 23) == 0x22;   // MI_LOAD_REGISTER_IMM
    bbs |= (view.ring[i] >> 23) == 0x31;   // MI_BATCH_BUFFER_START
  }
  CHECK(lri && bbs);
  CHECK(gt->completions(Engine::Rcs0) == 1);
  // Steps 11 and 12: RC6, the master, then RPS.
  const size_t rc6_at = first_write_any(bar0, kRcControl);
  const size_t master_at = first_write(bar0, kMaster, 0x80000000u);
  const size_t rps_at = first_write(bar0, kRpControl, 0xD92);
  CHECK(gt->rc6_enabled() && gt->rps_enabled());
  CHECK(rcs_mode_at < rc6_at && rc6_at < master_at && master_at < rps_at && rps_at != SIZE_MAX);
  // probe() and the facts of 17.
  hardware::IGpuProbe* probe = instance->probe();
  CHECK(probe && probe->start() && probe->vram_bytes() == (64ull << 20) && probe->temperature_millicelsius() == -1);
  const hardware::intel_mem::I915DeviceFacts* facts = instance->i915();
  CHECK(facts && facts->pci_device_id == 0x1912 && facts->cs_timestamp_hz == 12'000'000 && facts->engine_count == 4);
  CHECK(bar0.violations().empty());
  for (const auto& v : bar0.violations()) printf("  %s\n", v.c_str());

  // 7.5 suspend: the master off, RC6 and RPS off, the request registers cleared.
  bar0.clear_log();
  CHECK(instance->suspend());
  CHECK(strcmp(instance->status(), "suspended") == 0);
  CHECK(gt->suspended());
  CHECK((bar0.peek(kMaster) & 0x80000000u) == 0);
  CHECK(bar0.writes_to(kRcControl).size() >= 1 && bar0.writes_to(kRcControl).back() == 0);
  CHECK(bar0.writes_to(kRpControl).size() >= 1 && bar0.writes_to(kRpControl).back() == 0);
  CHECK((bar0.peek(0xA278) & 0xFFFFu) == 0 && (bar0.peek(0xA188) & 0xFFFFu) == 0);
  // Resume: every engine's kernel context, the render engine's first, then the power management again.
  bar0.clear_log();
  const size_t before = board.submissions().size();
  CHECK(instance->resume());
  // This board has no display model (IntelSklDisplayTest has one): the display does not come up, the GT runs on without it.
  CHECK(strcmp(instance->status(), "running (polling: no message interrupt; no display)") == 0);
  CHECK(instance->display() == nullptr && instance->panel() == nullptr && instance->display_step() != SklDisplayStep::Running);
  const auto after = board.submissions();
  CHECK(after.size() == before + 4);
  if (after.size() == before + 4) {
    CHECK(after[before].base == kRcs);
    CHECK((after[before].descriptor & (1u << 2)) != 0);   // force restore: the same tail as before
  }
  CHECK(first_write(bar0, kRcs + 0x29C, 0x80008000u) != SIZE_MAX);
  CHECK(gt->rc6_enabled() && gt->rps_enabled());

  // 15.6 full reset and 7.5's re-initialisation.
  bar0.clear_log();
  CHECK(gt->reset_gt() == MemStatus::Ok);
  CHECK(first_write(bar0, kGdrst, 1) != SIZE_MAX);
  CHECK(first_write(bar0, 0x40E0, pat_values(board.identity()).low) != SIZE_MAX);
  CHECK(first_write(bar0, kRcs + 0x29C, 0x80008000u) != SIZE_MAX);
  CHECK(board.submissions().size() == before + 8);
  CHECK(gt->running() && gt->rc6_enabled());

  // stop(): everything back.
  host.stop_all();
  CHECK(board.pci().command() == command_before);
  CHECK(board.arena().live_device_allocations() == 0);
  CHECK(board.bar0().violations().empty());
}

void test_message_interrupt() {
  FakeIntelSklBoard board(0x5912, 0x2);   // KBL GT2
  DriverRegistry registry;
  register_intel_skl(registry);
  const hardware::driver::DriverDescription* d = registry.by_name("intel-skl");
  CHECK(d != nullptr);
  if (!d) return;
  UniquePointer<hardware::driver::IDriverInstance> owned = d->create(board.context(true));
  CHECK(owned);
  if (!owned) return;
  IntelSklInstance* instance = static_cast<IntelSklInstance*>(owned.get());
  instance->set_message_destination(0);   // APIC 0
  CHECK(instance->start());
  CHECK(strcmp(instance->status(), "running (no display)") == 0);
  CHECK(board.pci().msi_enabled());
  CHECK(board.pci().get32(0x94) == 0xFEE00000u);
  instance->stop();
  CHECK(!board.pci().msi_enabled());
  CHECK(strcmp(instance->status(), "stopped") == 0);
  CHECK(board.arena().live_device_allocations() == 0);
}

// A start that fails must leave the function as it was.
// 15.8: the PVINFO page a GVT-g host shows (ranges in MiB, four fences).
void pvinfo_page(FakeIntelSklBoard& board, uint32_t caps, uint32_t mbase, uint32_t msize, uint32_t hbase, uint32_t hsize) {
  drivertest::RegisterModel& bar0 = board.bar0();
  bar0.poke(0x78000, 0x76544776u);
  bar0.poke(0x78004, 0x47765447u);
  bar0.poke(0x78008, 1);
  bar0.poke(0x7800C, 3);
  bar0.poke(0x78010, caps);
  bar0.poke(0x78040, mbase << 20);
  bar0.poke(0x78044, msize << 20);
  bar0.poke(0x78048, hbase << 20);
  bar0.poke(0x7804C, hsize << 20);
  bar0.poke(0x78050, 4);
}

// A GVT-g guest (15.8): started in guest mode. No forcewake request reaches the device, no GGTT entry outside the vGPU's ranges is
// written, every object lies inside them, RC6 stays off, the kernel address space is announced (code 4 with the PML4 in PDP0) and
// withdrawn at stop (code 5), and the i915 facts carry the four fences and no preemption or semaphores. With the huge-page capability
// the kernel address space allows 64 KiB pages.
void test_gvt_guest(bool huge) {
  FakeIntelSklBoard board(0x1912, 0x7);
  pvinfo_page(board, huge ? 0x1C : 0x0C, 64, 64, 512, 256);
  board.firmware_plane(7680, 1080, 0);   // a plane the host's virtual display shows: not kept by a guest
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  CHECK(strcmp(instance->status(), "running (GVT-g vGPU, polling: no message interrupt)") == 0);
  CHECK(instance->vgpu() && instance->vgpu_info().instance_id == 3 && instance->vgpu_info().fences == 4);
  IntelSklGt* gt = instance->gt();
  CHECK(gt && gt->running() && gt->vgpu());
  if (!gt) return;
  const IntelSklVgpuInfo& vgpu = instance->vgpu_info();
  drivertest::RegisterModel& bar0 = board.bar0();
  // Rule 5: the wells were never asked for; the handshake was answered on the guest's side.
  for (uint32_t offset : {0xA278u, 0xA188u, 0xA270u, 0x0D84u, 0x130044u, 0x0D88u}) {
    CHECK(bar0.writes_to(offset).empty() && bar0.read_count(offset) == 0);
  }
  CHECK(gt->vgpu_wells() && gt->vgpu_wells()->absorbed_writes() > 0);
  CHECK(!gt->policy().forcewake && !gt->policy().rc6 && !gt->policy().semaphores && !gt->policy().preemption && !gt->policy().time_slicing);
  CHECK(gt->policy().pages_64k == huge && gt->kernel_vm() && gt->kernel_vm()->allows_64k() == huge);
  // Rule 3: four spans reserved, and no entry write outside the ranges (the framebuffer's entries included).
  CHECK(gt->balloon().size() == 4);
  bool inside = true;
  uint64_t entry_writes = 0;
  for (const auto& a : bar0.accesses()) {
    if (!a.write || a.offset < 0x800000) continue;
    ++entry_writes;
    inside &= vgpu.owns(((a.offset - 0x800000) / 8) * 4096, 4096);
  }
  CHECK(inside && entry_writes >= (64u + 256u) * 256u);
  CHECK(gt->vgpu_gtt() && gt->vgpu_gtt()->dropped_writes() > 0);
  for (Engine e : {Engine::Rcs0, Engine::Bcs0, Engine::Vcs0, Engine::Vecs0}) {
    IntelSklGt::KernelContextView view;
    CHECK(gt->kernel_context(e, &view));
    CHECK(vgpu.owns(view.image_ggtt, view.image.size() * 4) && vgpu.owns(view.ring_ggtt, view.ring.size() * 4));
  }
  // Rule 5: RC6 never enabled; RPS runs (the host emulates its registers).
  CHECK(!gt->rc6_enabled() && bar0.writes_to(kRcControl).empty());
  // The address space announced: PDP0 = the PML4, then code 4.
  const uint64_t pml4 = gt->kernel_vm()->pml4();
  CHECK(bar0.wrote_in_order({{0x78838, static_cast<uint32_t>(pml4)}, {0x7883C, static_cast<uint32_t>(pml4 >> 32)}, {0x78818, 4}}));
  CHECK(bar0.writes_to(0x78804).empty());   // the display is not taken over (K1)
  // Rules 4 and 5 in the facts.
  const hardware::intel_mem::I915DeviceFacts* facts = instance->i915();
  CHECK(facts && facts->fence_count == 4);
  namespace u = hardware::intel_mem::uapi_i915;
  CHECK(facts && (facts->scheduler_caps & (u::kI915SchedulerCapPreemption | u::kI915SchedulerCapSemaphores)) == 0);
  CHECK(facts && (facts->scheduler_caps & u::kI915SchedulerCapEnabled) != 0);
  // Suspend and resume keep guest mode (no RC6 after resume either).
  CHECK(instance->suspend());
  CHECK(instance->resume());
  CHECK(!gt->rc6_enabled() && bar0.writes_to(kRcControl).empty());
  CHECK(strcmp(instance->status(), "running (GVT-g vGPU, polling: no message interrupt)") == 0);
  // Stop: the address space withdrawn (code 5 with the same root) before it is freed.
  host.stop_all();
  const std::vector<uint64_t> codes = bar0.writes_to(0x78818);
  CHECK(codes.size() == 2 && codes[0] == 4 && codes[1] == 5);
  CHECK(bar0.peek(0x78838) == static_cast<uint32_t>(pml4));
  CHECK(board.arena().live_device_allocations() == 0);
}

void expect_failure(FakeIntelSklBoard& board, const char* status) {
  const uint16_t command = board.pci().command();
  DriverRegistry registry;
  register_intel_skl(registry);
  const hardware::driver::DriverDescription* d = registry.by_name("intel-skl");
  UniquePointer<hardware::driver::IDriverInstance> owned = d ? d->create(board.context()) : UniquePointer<hardware::driver::IDriverInstance>();
  CHECK(owned);
  if (!owned) return;
  CHECK(!owned->start());
  if (strcmp(owned->status(), status) != 0) printf("  status: %s (wanted %s)\n", owned->status(), status);
  CHECK(strcmp(owned->status(), status) == 0);
  CHECK(owned->probe() == nullptr);
  CHECK(board.pci().command() == command);
  CHECK(board.arena().live_device_allocations() == 0);
}

void test_failures() {
  {
    FakeIntelSklBoard board(0x1912, 0x7);
    board.pci().dead = true;
    expect_failure(board, "the function does not answer");
  }
  {
    FakeIntelSklBoard board(0x1912, 0x7);
    board.pci().set32(0x00, 0x19121002u);
    expect_failure(board, "not an Intel device");
  }
  {
    FakeIntelSklBoard board(0x1912, 0x7);
    board.pci().set32(0x00, 0x12348086u);
    expect_failure(board, "not a Gen9 device");
  }
  {
    FakeIntelSklBoard board(0x1912, 0x7);
    board.pci().set_bar(0x10, 0x4, 32ull << 20, 0xF0000000ull);
    expect_failure(board, "BAR 0 is not a 16 MiB 64-bit BAR");
  }
  {
    FakeIntelSklBoard board(0x1912, 0x7);
    board.pci().stuck_command = true;
    expect_failure(board, "memory decoding and bus mastering would not switch on");
  }
  {
    FakeIntelSklBoard board(0x1912, 0x7);   // 15.8 rule 2: a vGPU without full PPGTT
    pvinfo_page(board, 0x08, 64, 64, 512, 256);
    expect_failure(board, "GVT-g vGPU without full PPGTT");
  }
  {
    FakeIntelSklBoard board(0x1912, 0x7);   // without status-buffer emulation
    pvinfo_page(board, 0x04, 64, 64, 512, 256);
    expect_failure(board, "GVT-g vGPU without status-buffer emulation");
  }
  {
    FakeIntelSklBoard board(0x1912, 0x7);   // rule 3: the mappable range beyond the 256 MiB aperture
    pvinfo_page(board, 0x0C, 224, 64, 512, 256);
    expect_failure(board, "start failed: GVT-g GGTT ranges");
  }
  {
    FakeIntelSklBoard board(0x1912, 0x7);   // the non-mappable range beyond the 1 GiB GGTT
    pvinfo_page(board, 0x0C, 64, 64, 896, 256);
    expect_failure(board, "start failed: GVT-g GGTT ranges");
  }
  {
    FakeIntelSklBoard board(0x1912, 0x7);
    board.gt().refuse_wake(true);
    expect_failure(board, "start failed: forcewake");
  }
  {
    FakeIntelSklBoard board(0x1912, 0x7);   // the golden batch never completes: 100 ms, then nothing left running
    board.hang(kRcs);
    const uint64_t t0 = board.time().now_us();
    expect_failure(board, "start failed: GT bring-up");
    CHECK(board.time().now_us() - t0 >= 100'000);
    CHECK(board.bar0().writes_to(kRcs + 0x9C).size() >= 1 && board.bar0().writes_to(kRcs + 0x9C).back() == 0x01000100u);
  }
  {
    FakeIntelSklBoard board(0x1912, 0x7);   // ESR of the blitter does not clear (7.2 step 5)
    board.bar0().define(kBcs + 0xB8).reset_value(0x10).read_only();
    expect_failure(board, "start failed: GT bring-up");
  }
}

// Memory running out at every allocation of start(): each failure leaves nothing behind, and the start that succeeds is clean.
void test_allocation_failures(bool guest) {
  for (uint32_t n = 0;; ++n) {
    FakeIntelSklBoard board(0x1912, 0x7);
    if (guest) pvinfo_page(board, 0x0C, 64, 64, 512, 256);
    const uint64_t heap = board.arena().live_heap_allocations();
    DriverRegistry registry;
    register_intel_skl(registry);
    const hardware::driver::DriverDescription* d = registry.by_name("intel-skl");
    UniquePointer<hardware::driver::IDriverInstance> owned = d->create(board.context());
    if (!owned) {
      CHECK(false);
      return;
    }
    board.arena().fail_after(n);
    const bool started = owned->start();
    board.arena().clear_failures();
    if (started) {
      owned->stop();
      CHECK(board.arena().live_device_allocations() == 0);
      printf("  %sstart succeeded after %u allocations\n", guest ? "guest " : "", n);
      return;
    }
    CHECK(board.arena().live_device_allocations() == 0);
    CHECK(board.pci().command() == 0);
    owned->stop();
    owned = UniquePointer<hardware::driver::IDriverInstance>();
    CHECK(board.arena().live_heap_allocations() == heap);
    if (n > 400) {
      CHECK(false);
      return;
    }
  }
}

void test_broxton() {
  FakeIntelSklBoard board(0x5A84, 0xA);   // APL: the firmware did not set RC6 up (RC6_LOCATION reads 0)
  DriverRegistry registry;
  DriverHost host(registry, board.services());
  IntelSklInstance* instance = start_on(board, registry, host);
  CHECK(instance != nullptr);
  if (!instance) return;
  IntelSklGt* gt = instance->gt();
  CHECK(gt && gt->running() && !gt->rc6_enabled() && gt->rps_enabled());
  if (!gt) return;
  CHECK(gt->rc6()->firmware_check() != Rc6FirmwareCheck::Passed);
  bool ring_table = false;
  for (uint64_t v : board.bar0().writes_to(0x138124)) ring_table |= (v & 0xFFu) == 0x08;
  CHECK(!ring_table);
  const hardware::intel_mem::I915DeviceFacts* facts = instance->i915();
  CHECK(facts && !facts->has_llc);
  if (facts && facts->cs_timestamp_hz != 19'200'000) printf("  LP timestamp %u\n", facts->cs_timestamp_hz);
  CHECK(facts && facts->cs_timestamp_hz == 19'200'000);
  host.stop_all();
  CHECK(board.arena().live_device_allocations() == 0);
}

// I7: the GuC wanted, but no file system to read its file from (DriverServices::firmware null). The GT runs on execlists, the GuC never
// touched; the GGTT kept below 0xFEE00000 and above the WOPCM for it; HUC_STATUS says -ENOPKG. (The load itself: IntelSklUcTest.)
void test_guc_without_files() {
  FakeIntelSklBoard board(0x1912, 0x7);
  DriverRegistry registry;
  register_intel_skl(registry);
  UniquePointer<hardware::driver::IDriverInstance> made = registry.by_name("intel-skl")->create(board.context());
  CHECK(made != nullptr);
  if (!made) return;
  IntelSklInstance* instance = static_cast<IntelSklInstance*>(made.get());
  instance->options().uc.load = true;
  CHECK(instance->start());
  IntelSklGt* gt = instance->gt();
  CHECK(gt && gt->running());
  if (!gt) return;
  CHECK(gt->uc_state() == hardware::intel_skl::SklUcState::Missing && gt->uc() != nullptr && gt->huc_status() == -65);
  CHECK(board.bar0().writes_to(0xC064).empty() && board.bar0().writes_to(0xC050).empty());   // no shim, no WOPCM written
  const hardware::intel_mem::I915DeviceFacts* facts = instance->i915();
  CHECK(facts && facts->huc_status == -65);
  CHECK(instance->suspend() && instance->resume() && gt->running() && gt->uc_state() == hardware::intel_skl::SklUcState::Missing);
  CHECK(gt->reset_gt() == MemStatus::Ok && gt->running());
  gt->service();   // nothing asked: nothing done
  CHECK(gt->uc_resets() == 0);
  instance->stop();
  CHECK(instance->gt() == nullptr && board.arena().live_device_allocations() == 0);
  CHECK(board.bar0().violations().empty());
  // Not wanted (the default): no GuC object at all, -EOPNOTSUPP.
  FakeIntelSklBoard plain(0x1912, 0x7);
  DriverRegistry other;
  DriverHost host(other, plain.services());
  IntelSklInstance* running = start_on(plain, other, host);
  CHECK(running && running->gt() && running->gt()->uc() == nullptr && running->i915() && running->i915()->huc_status == -95);
  host.stop_all();
}

}  // namespace

int main() {
  test_registration();
  test_cold_start();
  test_message_interrupt();
  test_failures();
  test_broxton();
  test_guc_without_files();
  test_gvt_guest(false);
  test_gvt_guest(true);
  test_allocation_failures(false);
  test_allocation_failures(true);
  if (g_failed != 0) {
    printf("IntelSklInstanceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelSklInstanceTest: all passed\n");
  return 0;
}
