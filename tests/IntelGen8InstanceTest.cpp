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

// The Gen8 driver instance and its registration (docs/Hardware/Intel/Gen8Broadwell.md sections 1, 4.1, 4.2, 7, 14, 15.3, 15.4;
// DriverArchitecture.md 3.14) on the GPU model of FakeIntelGen8Gpu.hpp, lent through the registry's register-space source, with fake
// interrupt lines: one PCI match per device ID of section 1 and nothing else, the factory's refusals, start (identification from the
// configuration space, decoding and bus mastering, the split BAR 0, the aperture, MSI or polling), work through the instance's GT, an
// interrupt delivered through the MSI line, the probe, suspend and resume, every start failure leaving the function as it was found,
// and the heartbeat thread finding a hang.
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelGen8Gpu.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Instance.hpp"

using namespace hardware::intel_gen8;
using namespace hardware::intel_mem;
using drivertest::DmaArena;
using drivertest::FakeIntelGen8Gpu;
using drivertest::FakeIntelGen8Pci;
using drivertest::FakeInterruptLines;
using hardware::driver::DriverBindContext;
using hardware::driver::DriverRegistry;
using hardware::driver::IRegisterSpace;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t MiB = 1024 * 1024;
constexpr uint64_t kBar0 = FakeIntelGen8Pci::kBar0Base;

// BAR 0's register half and its GGTT half.
class Spaces final : public hardware::driver::IRegisterSpaceSource {
 public:
  Spaces(IRegisterSpace& registers, IRegisterSpace& gtt) : registers_(registers), gtt_(gtt) {}
  IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    opened.push_back({physical, bytes});
    if (refuse) return nullptr;
    if (physical == kBar0 && bytes == 8 * MiB) return &registers_;
    if (physical == kBar0 + 8 * MiB && bytes == 8 * MiB) return &gtt_;
    return nullptr;
  }
  struct Open { uint64_t physical, bytes; };
  std::vector<Open> opened;
  bool refuse = false;

 private:
  IRegisterSpace& registers_;
  IRegisterSpace& gtt_;
};

struct Board {
  explicit Board(uint16_t device = 0x1616) : gpu(device), spaces(gpu.regs, gpu.gtt) {
    context.services.allocator = &arena;
    context.services.register_spaces = &spaces;
    context.services.time = &gpu.rig.time;
    context.services.pci = &gpu.pci;
    context.services.interrupts = &lines;
    (void)gpu.pci.pci_device(0, &context.pci_device);
  }
  UniquePointer<IntelGen8Instance> make() {
    UniquePointer<IntelGen8Instance> i = UniquePointer<IntelGen8Instance>::make(arena, context);
    if (i) {
      i->set_message_destination(1);
      i->set_heartbeat_period(0);
    }
    return i;
  }
  uint16_t command() const { return static_cast<uint16_t>(gpu.pci.get32(0x04)); }
  bool msi_enabled() const { return ((gpu.pci.get32(FakeIntelGen8Pci::kMsiCapability) >> 16) & 1u) != 0; }

  DmaArena arena{96 * MiB};
  FakeIntelGen8Gpu gpu;
  Spaces spaces;
  FakeInterruptLines lines;
  DriverBindContext context;
};

void test_registration() {
  DriverRegistry registry;
  register_intel_gen8(registry);
  CHECK(registry.count() == 1);
  const hardware::driver::DriverDescription* d = registry.by_name("intel-gen8");
  CHECK(d && d->create && d->pci.size() == gen8_device_count() && d->kind == hardware::driver::DriverKind::Gpu);
  if (!d) return;
  for (uint32_t i = 0; i < gen8_device_count(); ++i) {
    hardware::PciDeviceInfo info{{0, 2, 0}, 0x8086, gen8_device_at(i).device_id, 0x03, 0x00, 0x00};
    const DriverRegistry::Match m = registry.match_pci(info);
    CHECK(m && m.description == d && m.match_index == i);
    info.class_code = 0x04;
    CHECK(!registry.match_pci(info));
    info.class_code = 0x03;
    info.vendor_id = 0x1002;
    CHECK(!registry.match_pci(info));
  }
  for (uint16_t other : {uint16_t{0x0416}, uint16_t{0x1916}, uint16_t{0x0f31}, uint16_t{0x1601}, uint16_t{0x22b4}}) {
    hardware::PciDeviceInfo info{{0, 2, 0}, 0x8086, other, 0x03, 0x00, 0x00};   // Haswell, Skylake, Bay Trail, neighbours
    CHECK(!registry.match_pci(info));
  }
}

void test_factory() {
  DriverRegistry registry;
  register_intel_gen8(registry);
  const hardware::driver::DriverDescription* d = registry.by_name("intel-gen8");
  if (!d) return;
  Board b;
  {
    UniquePointer<hardware::driver::IDriverInstance> ok = d->create(b.context);
    CHECK(static_cast<bool>(ok));
  }
  DriverBindContext c = b.context;
  c.services.time = nullptr;
  CHECK(!d->create(c));
  c = b.context;
  c.services.pci = nullptr;
  CHECK(!d->create(c));
  c = b.context;
  c.services.register_spaces = nullptr;
  CHECK(!d->create(c));
  c = b.context;
  c.services.allocator = nullptr;
  CHECK(!d->create(c));
  c = b.context;
  c.pci_device.device_id = 0x0416;
  CHECK(!d->create(c));
  c = b.context;
  c.pci_device.class_code = 0x04;
  CHECK(!d->create(c));
}

void test_start_stop(uint16_t device) {
  Board b(device);
  const uint16_t command_before = b.command();
  const uint64_t heap = b.arena.live_heap_allocations(), dma = b.arena.live_device_allocations();
  UniquePointer<IntelGen8Instance> i = b.make();
  CHECK(i && i->probe() == nullptr && !i->gt());
  CHECK(i->start());
  CHECK(::StringView(i->status()) == ::StringView("running"));
  CHECK(i->device() && i->device()->device_id == device);
  CHECK(::StringView(i->name()) == ::StringView(i->device()->name));
  const uint16_t command = b.command();
  CHECK((command & (kPciCommandMemory | kPciCommandBusMaster)) == (kPciCommandMemory | kPciCommandBusMaster));
  CHECK((command & (1u << 10)) != 0);   // INTx off
  CHECK(i->aperture_bytes() == 256 * MiB);
  CHECK(b.spaces.opened.size() == 2);
  CHECK(b.gpu.pci.sizing_decoded == 0);   // the BARs were sized with decoding off
  CHECK(i->interrupt_attached() && b.msi_enabled());
  CHECK(!i->heartbeat_running());
  CHECK(i->vga_decoding());   // the model's GMCH control leaves VGA decoding on
  IntelGen8Gt* gt = i->gt();
  CHECK(gt && gt->running());
  if (!gt) return;

  // Work through the instance's GT, completed through the MSI line (the deferred work services it).
  UniquePointer<IntelGen8Context> c = gt->create_context(Gen8Engine::Bcs);
  CHECK(c);
  if (c) {
    Gen8Fence f;
    CHECK(gt->submit(*c, {gt->batch_ggtt(0), false}, &f) == MemStatus::Ok);
    CHECK(gt->wait(Gen8Engine::Bcs, f, 100'000) == MemStatus::Ok);
    gt->destroy_context(c);
  }
  // An interrupt through the MSI line: the fast routine takes it as the device's own, then nothing is pending.
  b.gpu.regs.poke_bits(0x44308, 1u << 16);   // bank 0: a BCS user interrupt (bits 31:16)
  CHECK(b.lines.raise(1000));
  const bool again = b.lines.raise(1000);
  CHECK(!again);
  if (again) printf("  device %04x master %llx iir %llx %llx %llx %llx\n", device, (unsigned long long)b.gpu.regs.peek(0x44200), (unsigned long long)b.gpu.regs.peek(0x44308),
                    (unsigned long long)b.gpu.regs.peek(0x44318), (unsigned long long)b.gpu.regs.peek(0x44328), (unsigned long long)b.gpu.regs.peek(0x44338));

  hardware::IGpuProbe* probe = i->probe();
  CHECK(probe && probe->start() && probe->resume());
  CHECK(probe->vram_bytes() == gt->stolen().stolen_bytes && probe->vram_bytes() > 0);
  CHECK(probe->temperature_millicelsius() == -1);
  CHECK(::StringView(probe->status()) == ::StringView("identified"));

  i->stop();
  CHECK(::StringView(i->status()) == ::StringView("stopped"));
  CHECK(!i->gt() && i->probe() == nullptr);
  CHECK(b.command() == command_before);
  CHECK(!b.msi_enabled());
  CHECK(b.lines.total_attached() == 0);
  i = UniquePointer<IntelGen8Instance>();
  CHECK(b.arena.live_heap_allocations() == heap && b.arena.live_device_allocations() == dma);
}

void test_polling() {
  Board b;
  b.lines.refuse_attach = true;
  UniquePointer<IntelGen8Instance> i = b.make();
  CHECK(i->start());
  CHECK(::StringView(i->status()) == ::StringView("running (polling)"));
  CHECK(!i->interrupt_attached() && !b.msi_enabled());
  UniquePointer<IntelGen8Context> c = i->gt()->create_context(Gen8Engine::Vcs0);
  Gen8Fence f;
  CHECK(c && i->gt()->submit(*c, {i->gt()->batch_ggtt(0), false}, &f) == MemStatus::Ok);
  CHECK(i->gt()->wait(Gen8Engine::Vcs0, f, 100'000) == MemStatus::Ok);
  i->gt()->destroy_context(c);

  Board n;
  n.gpu.pci.has_msi = false;
  UniquePointer<IntelGen8Instance> j = n.make();
  CHECK(j->start() && !j->interrupt_attached());
  CHECK(n.lines.total_attached() == 0);

  Board m;
  m.lines.message_lines_left = 0;
  UniquePointer<IntelGen8Instance> k = m.make();
  CHECK(k->start() && !k->interrupt_attached());
}

void test_suspend_resume() {
  Board b;
  UniquePointer<IntelGen8Instance> i = b.make();
  CHECK(i->start());
  CHECK(i->suspend());
  CHECK(::StringView(i->status()) == ::StringView("suspended"));
  CHECK(!i->interrupt_attached() && !b.msi_enabled());
  // A power cut clears the command register.
  b.gpu.pci.set32(0x04, 0);
  CHECK(i->resume());
  CHECK(::StringView(i->status()) == ::StringView("running"));
  CHECK((b.command() & (kPciCommandMemory | kPciCommandBusMaster)) == (kPciCommandMemory | kPciCommandBusMaster));
  CHECK(i->interrupt_attached() && b.msi_enabled());
  UniquePointer<IntelGen8Context> c = i->gt()->create_context(Gen8Engine::Rcs);
  Gen8Fence f;
  CHECK(c && i->gt()->submit(*c, {i->gt()->batch_ggtt(0), false}, &f) == MemStatus::Ok);
  CHECK(i->gt()->wait(Gen8Engine::Rcs, f, 100'000) == MemStatus::Ok);
  i->gt()->destroy_context(c);
  // A resume that finds the device gone.
  CHECK(i->suspend());
  b.gpu.regs.set_dead(true);
  CHECK(!i->resume());
  CHECK(::StringView(i->status()) == ::StringView("resume failed"));
  b.gpu.regs.set_dead(false);
  i->stop();
}

void expect_start_failure(Board& b, const char* status) {
  const uint16_t command = b.command();
  const uint64_t heap = b.arena.live_heap_allocations(), dma = b.arena.live_device_allocations();
  {
    UniquePointer<IntelGen8Instance> i = b.make();
    CHECK(!i->start());
    CHECK(::StringView(i->status()) == ::StringView(status));
    if (::StringView(i->status()) != ::StringView(status)) printf("  status: %s (wanted %s)\n", i->status(), status);
    CHECK(!i->gt() && i->probe() == nullptr);
  }
  CHECK(b.command() == command);
  CHECK(!b.msi_enabled() && b.lines.total_attached() == 0);
  CHECK(b.arena.live_heap_allocations() == heap && b.arena.live_device_allocations() == dma);
}

void test_start_failures() {
  {
    Board b;
    b.context.services.time = nullptr;
    UniquePointer<IntelGen8Instance> i = b.make();
    CHECK(!i->start() && ::StringView(i->status()) == ::StringView("start failed: missing services"));
  }
  {
    Board b;
    b.context.pci_device.address.device = 3;
    expect_start_failure(b, "start failed: not at 00:02.0");
  }
  {
    Board b;
    b.gpu.pci.dead = true;
    expect_start_failure(b, "start failed: the function does not answer");
  }
  {
    Board b;
    b.gpu.pci.set32(0x00, (0x0416u << 16) | 0x8086u);   // the bind context said Gen8; the function says Haswell
    expect_start_failure(b, "start failed: not a Gen8 graphics function");
  }
  {
    Board b;
    b.spaces.refuse = true;
    expect_start_failure(b, "start failed: BARs missing or not mappable");
  }
  {
    Board b;
    b.gpu.pci.set_bar(0x18, {0xc, 0}, 0);   // no aperture
    expect_start_failure(b, "start failed: BARs missing or not mappable");
  }
  {
    Board b;
    b.gpu.pci.stuck_command = true;
    expect_start_failure(b, "start failed: the command register does not take");
  }
  {
    Board b;
    b.gpu.engine(Gen8Engine::Rcs)->hang = true;
    expect_start_failure(b, "start failed: default context");
  }
  {
    Board b;
    b.gpu.regs.set_dead(true);
    const uint16_t command = b.command();
    UniquePointer<IntelGen8Instance> i = b.make();
    CHECK(!i->start());
    CHECK(::StringView(i->status()).starts_with("start failed: "));
    CHECK(b.command() == command);
  }
}

// The heartbeat thread finds a request that never completes and resets the engine (15.4).
void test_heartbeat() {
  Board b;
  UniquePointer<IntelGen8Instance> i = b.make();
  i->set_heartbeat_period(IntelGen8Instance::kHeartbeatSliceUs);
  CHECK(i->start());
  CHECK(i->heartbeat_running());
  UniquePointer<IntelGen8Context> c = i->gt()->create_context(Gen8Engine::Vecs);
  CHECK(c);
  if (!c) return;
  b.gpu.engine(Gen8Engine::Vecs)->hang = true;
  Gen8Fence f;
  CHECK(i->gt()->submit(*c, {i->gt()->batch_ggtt(0), false}, &f) == MemStatus::Ok);
  // The fake time advances with every delay, so the heartbeat's slices move the clock past the hang timeout.
  const uint32_t resets = b.gpu.engine_resets;
  for (int spin = 0; spin < 200000 && b.gpu.engine_resets == resets; ++spin) b.gpu.rig.time.advance(1000);
  CHECK(b.gpu.engine_resets > resets);
  CHECK(i->gt()->wait(Gen8Engine::Vecs, f, 1'000'000) == MemStatus::Invalid);
  CHECK(i->heartbeats() > 0);
  b.gpu.engine(Gen8Engine::Vecs)->hang = false;
  i->gt()->destroy_context(c);
  i->stop();
  CHECK(!i->heartbeat_running());
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_registration();
  test_factory();
  test_start_stop(0x1616);
  test_start_stop(0x22b0);
  test_polling();
  test_suspend_resume();
  test_start_failures();
  test_heartbeat();
  if (g_failed) {
    printf("IntelGen8InstanceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8InstanceTest: all passed\n");
  return 0;
}
