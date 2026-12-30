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

// Host test of the whole Gen7 driver instance on a board model (tests/FakeIntelGen7Board.hpp), docs/Hardware/Intel/Gen7IvyBridgeHaswell.md
// sections 1, 4, 7, 10, 12, 14, 15, 17, 18 and DriverArchitecture.md 3.10 to 3.14:
//
//  - the registration matches every device ID of section 1 (class 0x03) and nothing else;
//  - start() on Ivy Bridge, Bay Trail and Haswell: the BARs sized and mapped, decoding and bus mastering on with INTx off, the GT up
//    (every engine's ring valid, its status page in the GGTT, the default context made), polling when no MSI capability exists;
//  - a request on each engine completes through the breadcrumb, and wait()/finished() see it; the periodic tick retires and parks;
//  - a hung batch is found by the heartbeat ticks and the engine (or the GT) is reset, the hung request failed, later work runs;
//  - suspend and resume keep working; stop() undoes everything (no DMA memory left, the command register as it was found);
//  - a start that fails at each allocation leaves nothing behind.
#include <stdio.h>
#include <chrono>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeIntelGen7Board.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Instance.hpp"

using namespace hardware;
using namespace hardware::intel_gen7;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelGen7Board;
using drivertest::FakeInterruptLines;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

uint32_t fixed_mhz() { return 3400; }

struct Chip {
  uint16_t device;
  bool haswell, bay_trail;
  const char* name;
};
constexpr Chip kIvb{0x0162, false, false, "Intel Ivy Bridge graphics"};
constexpr Chip kByt{0x0155, false, true, "Intel Bay Trail graphics"};
constexpr Chip kHsw{0x0412, true, false, "Intel Haswell graphics"};

struct Rig {
  DmaArena arena;
  FakeDriverTime time;
  FakeInterruptLines lines;
  FakeIntelGen7Board board;
  driver::DriverRegistry registry;
  Chip chip;

  explicit Rig(const Chip& c) : board(c.device, c.haswell, c.bay_trail), chip(c) {
    register_intel_gen7(registry);
    IntelGen7Instance::set_cpu_frequency_source(&fixed_mhz);
  }
  driver::DriverServices services() {
    driver::DriverServices s;
    s.allocator = &arena;
    s.register_spaces = &board;
    s.time = &time;
    s.interrupts = &lines;
    s.pci = &board.pci;
    return s;
  }
  PciDeviceInfo info() const { return PciDeviceInfo{{0, 2, 0}, 0x8086, chip.device, 0x03, 0x00, 0x00}; }
  UniquePointer<driver::IDriverInstance> make() {
    const PciDeviceInfo device = info();
    const driver::DriverRegistry::Match match = registry.match_pci(device, 0);
    if (!match) return UniquePointer<driver::IDriverInstance>();
    driver::DriverBindContext context;
    context.services = services();
    context.pci_device = device;
    context.match_index = match.match_index;
    return match.description->create(context);
  }
};

IntelGen7Instance* gen7(UniquePointer<driver::IDriverInstance>& instance) { return static_cast<IntelGen7Instance*>(instance.get()); }

void test_matches() {
  Rig rig(kIvb);
  for (const doc::PciId& id : doc::kPciIds) {
    const PciDeviceInfo device{{0, 2, 0}, 0x8086, id.device, 0x03, 0x00, 0x00};
    CHECK(rig.registry.match_pci(device, 0));
  }
  CHECK(!rig.registry.match_pci(PciDeviceInfo{{0, 2, 0}, 0x8086, 0x1234, 0x03, 0x00, 0x00}, 0));
  CHECK(!rig.registry.match_pci(PciDeviceInfo{{0, 2, 0}, 0x10de, 0x0162, 0x03, 0x00, 0x00}, 0));
  CHECK(!rig.registry.match_pci(PciDeviceInfo{{0, 2, 0}, 0x8086, 0x0162, 0x04, 0x00, 0x00}, 0));
  CHECK_EQ(intel_gen7_pci_matches().size(), doc::kPciIdCount);
}

void test_brand_string() {
  const char a[] = "Intel(R) Core(TM) i7-3770 CPU @ 3.40GHz";
  CHECK_EQ(brand_string_mhz(ArrayView<const char>(a, sizeof(a) - 1)), 3400);
  const char b[] = "Intel(R) Celeron(R) CPU  J1900  @ 1.99GHz";
  CHECK_EQ(brand_string_mhz(ArrayView<const char>(b, sizeof(b) - 1)), 1990);
  const char c[] = "Some CPU 2400MHz";
  CHECK_EQ(brand_string_mhz(ArrayView<const char>(c, sizeof(c) - 1)), 2400);
  const char d[] = "No frequency here";
  CHECK_EQ(brand_string_mhz(ArrayView<const char>(d, sizeof(d) - 1)), 0);
  const char e[] = "Bad 1.2.3GHz";
  CHECK_EQ(brand_string_mhz(ArrayView<const char>(e, sizeof(e) - 1)), 0);
  const char f[] = "GHz";
  CHECK_EQ(brand_string_mhz(ArrayView<const char>(f, sizeof(f) - 1)), 0);
}

void test_start(const Chip& chip) {
  printf("start %s\n", chip.name);
  Rig rig(chip);
  const uint64_t heap = rig.arena.live_heap_allocations(), dma = rig.arena.live_device_allocations();
  const uint32_t command_before = rig.board.pci.get32(0x04) & 0xffffu;
  {
    UniquePointer<driver::IDriverInstance> instance = rig.make();
    CHECK(instance);
    if (!instance) return;
    gen7(instance)->set_ticker(false);
    CHECK(instance->probe() == nullptr);
    const bool started = instance->start();
    CHECK(started);
    if (!started) {
      printf("  %s: %s\n", chip.name, instance->status());
      return;
    }
    CHECK(StringView(instance->name()) == chip.name);
    // The board has no PCH behind the GPU (Ivy Bridge, Haswell), and 0x0155 is one of Mesa's two extra Bay Trail IDs, which
    // DisplayLegacy's identify() does not list: the GT runs without a display.
    CHECK(StringView(instance->status()) == "running (polling, no display)");
    const Gen7DisplayError display_error = gen7(instance)->display_error();
    CHECK(display_error == (gen7(instance)->variant().byt() ? Gen7DisplayError::NotIdentified : Gen7DisplayError::NoPch));
    CHECK(instance->probe() != nullptr);
    CHECK(instance->display() == nullptr);
    // The 3D device is made on every chip (it needs no display; its present() then fails with NoDisplay).
    CHECK(instance->graphics_device() != nullptr);
    if (!instance->graphics_device()) printf("  graphics: %s\n", gen7_gd_failure_name(gen7(instance)->graphics_error()));
    const uint32_t command = rig.board.pci.get32(0x04) & 0xffffu;
    CHECK((command & 0x406u) == 0x406u);   // memory, master, INTx disabled
    IntelGen7Device* device = gen7(instance)->device();
    CHECK(device && device->running());
    if (!device) return;
    CHECK(gen7(instance)->aperture_bytes() == 256ull << 20);
    // Every engine's ring is valid and its status page is in the GGTT.
    const uint32_t engines = chip.haswell ? 4 : 3;
    for (uint32_t i = 0; i < engines; ++i) {
      const Engine e = static_cast<Engine>(i);
      const uint32_t base = engine_base(e);
      CHECK((rig.board.gt.regs.peek(base + 0x3c) & 1u) == 1u);
      CHECK(rig.board.gt.regs.peek(base + 0x38) == device->ring_ggtt(e));
      CHECK(rig.board.gt.regs.peek(status_page_register(e)) == device->status_page_ggtt(e));
      CHECK(rig.board.ggtt_dword(device->status_page_ggtt(e)) != nullptr);
    }
    // A request on each engine completes (polling: the tick reads the interrupt registers).
    for (uint32_t i = 0; i < engines; ++i) {
      const Engine e = static_cast<Engine>(i);
      Gen7Submit request;
      request.engine = e;
      uint64_t fence = 0;
      const MemStatus submitted = device->submit(request, &fence);
      CHECK(submitted == MemStatus::Ok);
      if (submitted != MemStatus::Ok) printf("  submit %u: %s\n", i, intel_mem::mem_status_name(submitted));
      CHECK(fence != 0);
      gen7(instance)->tick_once();
      CHECK(device->finished(e, fence));
      CHECK(device->wait(e, fence, 1000) == driver::FenceStatus::Done);
      CHECK(rig.board.commands_run(engine_base(e)) > 0);
      CHECK_EQ(rig.board.status_dword(engine_base(e), 0x100), static_cast<uint32_t>(fence));
    }
    CHECK(gen7(instance)->ticks() == engines);
    // The GPU parks after 10 ms without work.
    rig.time.advance(20'000);
    gen7(instance)->tick_once();
    CHECK(device->parked());
    // Suspend and resume.
    const bool suspended = instance->suspend();
    CHECK(suspended);
    if (!suspended) printf("  %s: %s\n", chip.name, instance->status());
    CHECK(StringView(instance->status()) == "suspended");
    const bool resumed = instance->resume();
    CHECK(resumed);
    if (!resumed) printf("  resume: %s\n", instance->status());
    {
      Gen7Submit request;
      uint64_t fence = 0;
      CHECK(device->submit(request, &fence) == MemStatus::Ok);
      gen7(instance)->tick_once();
      CHECK(device->finished(Engine::Render, fence));
    }
    instance->stop();
    CHECK(gen7(instance)->device() == nullptr);
    CHECK(instance->probe() == nullptr);
    CHECK_EQ(rig.board.pci.get32(0x04) & 0xffffu, command_before);
  }
  CHECK_EQ(rig.arena.live_device_allocations(), dma);
  CHECK_EQ(rig.arena.live_heap_allocations(), heap);
}

void test_allocation_failures(const Chip& chip) {
  // Every allocation of start() failing in turn: start() fails and leaves nothing behind, until enough succeed.
  uint32_t passed_at = 0;
  for (uint32_t n = 0; n < 400 && passed_at == 0; ++n) {
    Rig rig(chip);
    const uint64_t heap = rig.arena.live_heap_allocations(), dma = rig.arena.live_device_allocations();
    const uint32_t command_before = rig.board.pci.get32(0x04) & 0xffffu;
    UniquePointer<driver::IDriverInstance> instance = rig.make();
    if (!instance) continue;
    gen7(instance)->set_ticker(false);
    rig.arena.fail_after(n);
    const bool started = instance->start();
    rig.arena.clear_failures();
    if (started) {
      passed_at = n;
      instance->stop();
    } else {
      CHECK(gen7(instance)->device() == nullptr);
      CHECK_EQ(rig.board.pci.get32(0x04) & 0xffffu, command_before);
    }
    instance = UniquePointer<driver::IDriverInstance>();
    CHECK_EQ(rig.arena.live_device_allocations(), dma);
    CHECK_EQ(rig.arena.live_heap_allocations(), heap);
  }
  CHECK(passed_at > 0);
}

// Section 14: one MSI vector, the message to the core's APIC; a raised line runs the interrupt routine, which clears GTIIR and hands the
// events to the deferred work.
void test_msi() {
  Rig rig(kIvb);
  rig.board.pci.msi_capability = 0x90;
  rig.board.pci.set32(0x90, 0x00000005u);   // MSI, 32-bit, no per-vector masking
  UniquePointer<driver::IDriverInstance> instance = rig.make();
  CHECK(instance);
  if (!instance) return;
  gen7(instance)->set_ticker(false);
  gen7(instance)->set_message_destination(3);
  CHECK(instance->start());
  CHECK(gen7(instance)->interrupt_attached());
  CHECK(StringView(instance->status()) == "running (no display)");
  CHECK_EQ(rig.board.pci.get32(0x90) >> 16 & 1u, 1);          // MSI enabled
  CHECK_EQ(rig.board.pci.get32(0x94), 0xFEE00000u | (3u << 12));
  CHECK((rig.board.pci.get32(0x04) & 0x400u) != 0);            // INTx off
  IntelGen7Device* device = gen7(instance)->device();
  if (!device) return;
  Gen7Submit request;
  request.engine = Engine::Blitter;
  uint64_t fence = 0;
  CHECK(device->submit(request, &fence) == MemStatus::Ok);
  CHECK(device->wait(Engine::Blitter, fence, 100'000) == driver::FenceStatus::Done);
  // A user interrupt pending: the line raised, GTIIR cleared by the routine.
  rig.board.gt.regs.poke_bits(0x44018, 1u << 22);
  CHECK(rig.lines.raise(1000));
  for (int i = 0; i < 200 && (rig.board.gt.regs.peek(0x44018) & (1u << 22)) != 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  CHECK((rig.board.gt.regs.peek(0x44018) & (1u << 22)) == 0);
  // Suspend takes the vector off, resume puts it back.
  CHECK(instance->suspend());
  CHECK(!gen7(instance)->interrupt_attached());
  CHECK(instance->resume());
  CHECK(gen7(instance)->interrupt_attached());
  instance->stop();
  CHECK_EQ(rig.board.pci.get32(0x90) >> 16 & 1u, 0);          // MSI off again
}

// Section 15: a batch that never ends is found by the heartbeat ticks, the engine is reset, the request's fence fails, later work runs.
void test_hang() {
  Rig rig(kHsw);
  UniquePointer<driver::IDriverInstance> instance = rig.make();
  CHECK(instance);
  if (!instance) return;
  gen7(instance)->set_ticker(false);
  CHECK(instance->start());
  IntelGen7Device* device = gen7(instance)->device();
  if (!device) return;
  Gen7GgttObject batch;
  CHECK(device->allocate_object(4096, Gen7Usage::Shared, &batch) == MemStatus::Ok);
  rig.board.hang_batch = batch.ggtt;
  const Gen7Batch batches[] = {{batch.ggtt, intel_mem::BatchMode::Privileged}};
  Gen7Submit request;
  request.engine = Engine::Blitter;
  request.batches = ArrayView<const Gen7Batch>(batches, 1);
  uint64_t fence = 0;
  CHECK(device->submit(request, &fence) == MemStatus::Ok);
  CHECK(rig.board.hung(engine_base(Engine::Blitter)));
  CHECK(!device->finished(Engine::Blitter, fence));
  for (int i = 0; i < 8 && rig.board.hung(engine_base(Engine::Blitter)); ++i) {
    rig.time.advance(kDefaultHeartbeatMs * 1000 + 1000);
    gen7(instance)->tick_once();
  }
  CHECK(!rig.board.hung(engine_base(Engine::Blitter)));
  CHECK(rig.board.engine_resets + rig.board.full_resets > 0);
  CHECK(device->wait(Engine::Blitter, fence, 1000) == driver::FenceStatus::Failed);
  rig.board.hang_batch = 0;
  Gen7Submit next;
  next.engine = Engine::Blitter;
  uint64_t after = 0;
  CHECK(device->submit(next, &after) == MemStatus::Ok);
  CHECK(device->wait(Engine::Blitter, after, 1000) == driver::FenceStatus::Done);
  device->release_object(batch);
  instance->stop();
}

// The periodic thread runs tick_once() every 5 ms of the time source, and stop() joins it.
void test_ticker() {
  Rig rig(kIvb);
  UniquePointer<driver::IDriverInstance> instance = rig.make();
  CHECK(instance);
  if (!instance) return;
  CHECK(instance->start());
  CHECK(gen7(instance)->ticking());
  for (int i = 0; i < 2000 && gen7(instance)->ticks() < 3; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  CHECK(gen7(instance)->ticks() >= 3);
  instance->stop();
  CHECK(!gen7(instance)->ticking());
}

// Status file H1: the interrupt tree handed to the display and back (IntelGen7Device::attach_display / detach_display /
// release_display_tree over IntelGen7Interrupts::give_tree_to_display / take_tree_back), with a stand-in for DisplayLegacy's handler
// that runs the GT step the way DisplayLegacy's does.
class FakeDisplayHandler final : public IIntelGen7DisplayHandler {
 public:
  explicit FakeDisplayHandler(IntelGen7Interrupts& irq) : irq_(irq) {}
  bool display_interrupt() override {
    ++calls;
    return irq_.gt_interrupt(0);
  }
  int calls = 0;

 private:
  IntelGen7Interrupts& irq_;
};

void test_display_tree() {
  constexpr uint32_t kDeiir = 0x44008, kDeimr = 0x44004, kDeier = 0x4400c, kGtiir = 0x44018;
  constexpr uint32_t kMaster = 1u << 31, kBlitterUser = 1u << 22;
  Rig rig(kIvb);
  UniquePointer<driver::IDriverInstance> instance = rig.make();
  CHECK(instance);
  if (!instance) return;
  gen7(instance)->set_ticker(false);
  gen7(instance)->set_display(false);
  CHECK(instance->start());
  CHECK(StringView(instance->status()) == "running (polling)");   // no display wanted: nothing missing
  IntelGen7Device* device = gen7(instance)->device();
  if (!device || !device->interrupts()) return;
  IntelGen7Interrupts& irq = *device->interrupts();
  CHECK(irq.own_tree() && !device->display_attached());
  CHECK((rig.board.gt.regs.peek(kDeier) & kMaster) != 0);
  FakeDisplayHandler handler(irq);
  CHECK(device->attach_display(handler) == MemStatus::Ok);
  CHECK(!irq.own_tree() && device->display_attached());
  CHECK(device->attach_display(handler) == MemStatus::Busy);
  CHECK(device->release_display_tree() == MemStatus::Busy);   // still attached
  CHECK(!irq.handle());                                        // the GT's own handler no longer runs

  // A blitter user interrupt and a display event: the routine claims the vector without touching a register; the thread half runs the
  // display's handler, whose GT step acknowledges GTIIR; DEIIR is left to DisplayLegacy.
  rig.board.gt.regs.poke_bits(kGtiir, kBlitterUser);
  rig.board.gt.regs.poke_bits(kDeiir, 1u << 0);
  CHECK(device->interrupt());
  CHECK((rig.board.gt.regs.peek(kGtiir) & kBlitterUser) != 0);
  device->service();
  CHECK(handler.calls == 1);
  CHECK((rig.board.gt.regs.peek(kGtiir) & kBlitterUser) == 0);
  CHECK((rig.board.gt.regs.peek(kDeiir) & 1u) != 0);

  // Detached: the thread half runs the GT step alone until the tree comes back.
  device->detach_display();
  CHECK(!device->display_attached() && !irq.own_tree());
  rig.board.gt.regs.poke_bits(kGtiir, kBlitterUser);
  device->service();
  CHECK(handler.calls == 1);
  CHECK((rig.board.gt.regs.peek(kGtiir) & kBlitterUser) == 0);

  // DisplayLegacy uninstalled its interrupts (DEIER = 0, its mask open): the GT takes the tree back, clears the display set and turns
  // the master on again.
  rig.board.gt.regs.poke(kDeier, 0);
  rig.board.gt.regs.poke(kDeimr, 0);
  CHECK(device->release_display_tree() == MemStatus::Ok);
  CHECK(irq.own_tree());
  CHECK_EQ(rig.board.gt.regs.peek(kDeier), kMaster);
  CHECK_EQ(rig.board.gt.regs.peek(kDeimr), 0xFFFFFFFFu);
  CHECK_EQ(rig.board.gt.regs.peek(kDeiir), 0);
  // The GT's own handler again (the routine acknowledges GTIIR itself).
  rig.board.gt.regs.poke_bits(kGtiir, kBlitterUser);
  CHECK(device->interrupt());
  CHECK((rig.board.gt.regs.peek(kGtiir) & kBlitterUser) == 0);
  device->service();
  // A release with the tree already the GT's (a failed display bring-up wrote DEIER = 0 behind it) restores the master too.
  rig.board.gt.regs.poke(kDeier, 0);
  CHECK(device->release_display_tree() == MemStatus::Ok);
  CHECK_EQ(rig.board.gt.regs.peek(kDeier), kMaster);
  instance->stop();
}

void test_dead_function() {
  Rig rig(kIvb);
  rig.board.pci.dead = true;
  UniquePointer<driver::IDriverInstance> instance = rig.make();
  CHECK(instance);
  if (!instance) return;
  CHECK(!instance->start());
  CHECK(StringView(instance->status()) == "start failed: the function does not answer");
}

}  // namespace

int main() {
  test_matches();
  test_display_tree();
  test_brand_string();
  test_start(kIvb);
  test_start(kByt);
  test_start(kHsw);
  test_allocation_failures(kIvb);
  test_msi();
  test_hang();
  test_ticker();
  test_dead_function();
  if (g_failed) {
    printf("IntelGen7DeviceTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("IntelGen7DeviceTest: all passed\n");
  return 0;
}
