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
// the heartbeat thread finding a hang, and the display (section 12, 14.4, 15.3) through a fake display part: the firmware range read
// before the GT's GGTT is set up and kept off the scratch page, the GT up with the master register display-owned, interrupts through
// the display's handler, suspend before the GT and resume after it, every display failure leaving the GT running standalone; and the
// video engines (section 13, 15.3) through a fake video part (made after the GT, suspended before it and resumed after it, shut down
// before it stops, dropped when it does not initialize) and through the real device (MPEG-2 sessions, memory given back at stop).
#include <stdio.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelGen8Gpu.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/FramebufferGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8GraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Instance.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Video.hpp"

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

// --- The display part

// A picture object the fake part offers upward.
class Screen final : public hardware::FramebufferGpu {
 public:
  const char* name() const override { return "fake screen"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t mode_count() const override { return 0; }
  bool mode_info(uint32_t, hardware::DisplayMode*) const override { return false; }
  uint32_t current_mode() const override { return 0; }
  bool set_mode(uint32_t) override { return false; }
};

// What the fake part was asked, in order, and what it answers.
struct PartScript {
  std::vector<std::string> log;
  Gen8FirmwareScanout firmware;
  bool fail_start = false, fail_suspend = false, fail_resume = false, null_part = false;
  bool gt_ready_at_start = false, gt_display_owned_at_start = false, gt_running_at_stop = false;
  uint32_t interrupts = 0, services = 0;
  Gen8DisplayContext context;
  Screen screen;
};
PartScript* g_script = nullptr;

// Behaves as IntelGen8Display does towards the GT: takes nothing itself (the instance started the GT display-owned), sets the master
// enable when it "installs", writes it 0 when it "uninstalls" and hands it back to the GT, and runs the 14.4 Broadwell order in its
// handler (master off, the GT's half, master on).
class FakePart final : public IIntelGen8DisplayPart {
 public:
  Gen8FirmwareScanout firmware_scanout() override {
    g_script->log.push_back("firmware");
    return g_script->firmware;
  }
  bool start(IntelGen8Gt& gt) override {
    g_script->log.push_back("start");
    g_script->gt_ready_at_start = gt.running();
    g_script->gt_display_owned_at_start = !gt.standalone_interrupts();
    gt_ = &gt;
    if (g_script->fail_start) {
      (void)gt.set_standalone_interrupts(true);
      return false;
    }
    install();
    running_ = true;
    return true;
  }
  void stop() override {
    if (!running_) return;
    g_script->log.push_back("stop");
    g_script->gt_running_at_stop = gt_->running();
    gt_->uncore().raw_write32(0x44200, 0);
    (void)gt_->set_standalone_interrupts(true);
    running_ = false;
  }
  bool running() const override { return running_; }
  bool suspend() override {
    g_script->log.push_back("suspend");
    gt_->uncore().raw_write32(0x44200, 0);
    return !g_script->fail_suspend;
  }
  bool resume() override {
    g_script->log.push_back("resume");
    if (g_script->fail_resume) return false;
    install();
    return true;
  }
  bool handle_interrupt() override {
    hardware::intel_mem::IntelMemUncore& u = gt_->uncore();
    const uint32_t master = u.raw_read32(0x44200) & ~0x80000000u;
    if (master == 0) return false;
    u.raw_write32(0x44200, 0);
    const bool ours = gt_->interrupts().gt_interrupt(master);
    u.raw_write32(0x44200, 0x80000000u);
    __atomic_add_fetch(&g_script->interrupts, 1u, __ATOMIC_ACQ_REL);
    return ours;
  }
  bool take_service_request() override { return true; }
  bool service() override {
    __atomic_add_fetch(&g_script->services, 1u, __ATOMIC_ACQ_REL);
    return false;
  }
  hardware::IGraphicsProcessingUnit* device() override { return running_ ? &g_script->screen : nullptr; }
  const char* error() const override { return "fake failure"; }

 private:
  void install() { gt_->uncore().raw_write32(0x44200, 0x80000000u); }
  IntelGen8Gt* gt_ = nullptr;
  bool running_ = false;
};

UniquePointer<IIntelGen8DisplayPart> make_fake_part(const Gen8DisplayContext& context) {
  g_script->context = context;
  g_script->log.push_back("make");
  if (g_script->null_part) return UniquePointer<IIntelGen8DisplayPart>();
  return UniquePointer<IIntelGen8DisplayPart>::make_as<FakePart>(*context.allocator);
}

void test_display() {
  {
    Board b;
    PartScript script;
    g_script = &script;
    script.firmware.found = true;
    script.firmware.ggtt = 0x00100000;
    script.firmware.bytes = 0x00200000;
    script.firmware.planes = 1;
    // The firmware's GGTT entries for that range (the model's GGTT is otherwise empty).
    for (uint64_t page = 0; page < 0x200; ++page) b.gpu.gtt.write(8 * (0x100 + page), 8, ((0x40000000ull + page * 4096) | 1));
    const uint64_t heap = b.arena.live_heap_allocations(), dma = b.arena.live_device_allocations();
    UniquePointer<IntelGen8Instance> i = b.make();
    i->set_display_factory(&make_fake_part);
    CHECK(i->display() == nullptr);
    CHECK(i->start());
    CHECK(::StringView(i->status()) == ::StringView("running"));
    CHECK((script.log == std::vector<std::string>{"make", "firmware", "start"}));
    CHECK(script.gt_ready_at_start && script.gt_display_owned_at_start);
    CHECK(script.context.device_id == 0x1616 && script.context.registers != nullptr && script.context.pci == &b.gpu.pci);
    CHECK(script.context.allocator == &b.arena && script.context.time == &b.gpu.rig.time);
    CHECK(i->display() == &script.screen && i->display_part() != nullptr && ::StringView(i->display_error()) == ::StringView(""));
    CHECK(i->firmware_scanout().found && i->firmware_scanout().ggtt == 0x00100000);
    IntelGen8Gt* gt = i->gt();
    CHECK(gt && !gt->standalone_interrupts());
    // 7 step 3: the firmware's range kept as it was, the rest of the GGTT on the scratch page.
    CHECK(gt->ggtt().entry(0x100) == ((0x40000000ull) | 1) && gt->ggtt().entry(0x2ff) == ((0x40000000ull + 0x1ff * 4096) | 1));
    CHECK(gt->ggtt().entry(0x300) == gt->ggtt().scratch_entry() && gt->ggtt().entry(0xff) == gt->ggtt().scratch_entry());
    // Work completes; an interrupt goes through the display's handler, which hands the GT banks to the GT's half.
    UniquePointer<IntelGen8Context> c = gt->create_context(Gen8Engine::Bcs);
    Gen8Fence f;
    CHECK(c && gt->submit(*c, {gt->batch_ggtt(0), false}, &f) == MemStatus::Ok);
    CHECK(gt->wait(Gen8Engine::Bcs, f, 100'000) == MemStatus::Ok);
    b.gpu.regs.poke(0x44200, 0x80000000u | 0x1u);
    b.gpu.regs.poke_bits(0x44308, 1u << 16);   // bank 0: a BCS user interrupt
    const uint32_t before = script.interrupts;
    CHECK(b.lines.raise(1000));
    CHECK(script.interrupts == before + 1);
    CHECK((b.gpu.regs.peek(0x44200) & 0x80000000u) != 0);
    // Suspend: the display before the GT; resume: the display after the GT, the master register display-owned throughout.
    script.log.clear();
    CHECK(i->suspend());
    CHECK((script.log == std::vector<std::string>{"suspend"}) && !gt->standalone_interrupts());
    CHECK(i->resume() && ::StringView(i->status()) == ::StringView("running"));
    CHECK((script.log == std::vector<std::string>{"suspend", "resume"}) && !gt->standalone_interrupts());
    CHECK((b.gpu.regs.peek(0x44200) & 0x80000000u) != 0);
    Gen8Fence g;
    CHECK(gt->submit(*c, {gt->batch_ggtt(0), false}, &g) == MemStatus::Ok && gt->wait(Gen8Engine::Bcs, g, 100'000) == MemStatus::Ok);
    gt->destroy_context(c);
    // Stop: the display before the GT.
    script.log.clear();
    i->stop();
    CHECK((script.log == std::vector<std::string>{"stop"}) && script.gt_running_at_stop);
    CHECK(i->display() == nullptr);
    i = UniquePointer<IntelGen8Instance>();
    CHECK(b.arena.live_heap_allocations() == heap && b.arena.live_device_allocations() == dma);
  }
  {  // The display does not start: the GT runs standalone, the status says so.
    Board b;
    PartScript script;
    g_script = &script;
    script.fail_start = true;
    UniquePointer<IntelGen8Instance> i = b.make();
    i->set_display_factory(&make_fake_part);
    CHECK(i->start());
    CHECK(::StringView(i->status()) == ::StringView("running (no display)"));
    CHECK(i->display() == nullptr && i->display_part() == nullptr && ::StringView(i->display_error()) == ::StringView("fake failure"));
    CHECK(i->gt()->standalone_interrupts() && (b.gpu.regs.peek(0x44200) & 0x80000000u) != 0);
    CHECK(!i->firmware_scanout().found);
    // The GT's own handler takes the interrupt.
    b.gpu.regs.poke_bits(0x44308, 1u << 16);
    CHECK(b.lines.raise(1000));
    CHECK(script.interrupts == 0);
  }
  {  // No part (memory ran out): the GT standalone from the start.
    Board b;
    PartScript script;
    g_script = &script;
    script.null_part = true;
    b.lines.refuse_attach = true;
    UniquePointer<IntelGen8Instance> i = b.make();
    i->set_display_factory(&make_fake_part);
    CHECK(i->start());
    CHECK(::StringView(i->status()) == ::StringView("running (polling, no display)"));
    CHECK(::StringView(i->display_error()) == ::StringView("out of memory") && i->gt()->standalone_interrupts());
    CHECK((script.log == std::vector<std::string>{"make"}));
  }
  {  // A display that fails its suspend is given up; the GT suspends and resumes alone.
    Board b;
    PartScript script;
    g_script = &script;
    script.fail_suspend = true;
    UniquePointer<IntelGen8Instance> i = b.make();
    i->set_display_factory(&make_fake_part);
    CHECK(i->start());
    CHECK(i->suspend());
    CHECK(i->display() == nullptr && ::StringView(i->display_error()) == ::StringView("suspend failed"));
    CHECK(i->gt()->standalone_interrupts());
    CHECK(i->resume() && ::StringView(i->status()) == ::StringView("running (no display)"));
    CHECK((b.gpu.regs.peek(0x44200) & 0x80000000u) != 0);
  }
  {  // One that fails its resume likewise.
    Board b;
    PartScript script;
    g_script = &script;
    script.fail_resume = true;
    UniquePointer<IntelGen8Instance> i = b.make();
    i->set_display_factory(&make_fake_part);
    CHECK(i->start() && i->display() != nullptr);
    CHECK(i->suspend());
    CHECK(i->resume() && ::StringView(i->status()) == ::StringView("running (no display)"));
    CHECK(i->display() == nullptr && ::StringView(i->display_error()) == ::StringView("resume failed") && i->gt()->standalone_interrupts());
    CHECK((b.gpu.regs.peek(0x44200) & 0x80000000u) != 0);
    UniquePointer<IntelGen8Context> c = i->gt()->create_context(Gen8Engine::Rcs);
    Gen8Fence f;
    CHECK(c && i->gt()->submit(*c, {i->gt()->batch_ggtt(0), false}, &f) == MemStatus::Ok);
    CHECK(i->gt()->wait(Gen8Engine::Rcs, f, 100'000) == MemStatus::Ok);
    i->gt()->destroy_context(c);
  }
  {  // A preserve range the owner set wins over the firmware's.
    Board b;
    PartScript script;
    g_script = &script;
    script.firmware.found = true;
    script.firmware.ggtt = 0x00100000;
    script.firmware.bytes = 0x1000;
    for (uint64_t page = 0; page < 2; ++page) b.gpu.gtt.write(8 * (0x100 + page), 8, ((0x40000000ull + page * 4096) | 1));
    UniquePointer<IntelGen8Instance> i = b.make();
    i->set_display_factory(&make_fake_part);
    i->gt_options().preserve_start = 0x00101000;
    i->gt_options().preserve_bytes = 0x1000;
    CHECK(i->start());
    CHECK(i->gt()->ggtt().entry(0x101) == ((0x40000000ull + 4096) | 1));
    CHECK(i->gt()->ggtt().entry(0x100) != ((0x40000000ull) | 1));
    CHECK(i->gt_options().standalone_interrupts);   // the owner's options are not changed by the display
  }
  g_script = nullptr;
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

// What the fake video part was asked, in order.
struct VideoScript {
  std::vector<std::string> log;
  bool fail_initialize = false;
  bool gt_running_at_make = false, gt_running_at_shutdown = false, gt_running_at_suspend = false, gt_suspended_at_resume = false;
};
VideoScript* g_video = nullptr;

class FakeVideoPart final : public IIntelGen8VideoPart {
 public:
  explicit FakeVideoPart(IntelGen8Gt& gt) : gt_(gt) {}
  const char* name() const override { return "fake video"; }
  bool initialize() override {
    g_video->log.push_back("initialize");
    open_ = !g_video->fail_initialize;
    return open_;
  }
  void shutdown() override {
    if (!open_) return;
    g_video->log.push_back("shutdown");
    g_video->gt_running_at_shutdown = gt_.running();
    open_ = false;
  }
  void suspend() override {
    g_video->log.push_back("suspend");
    // The GT can still take a picture: its own suspend comes after this.
    Gen8Fence f;
    UniquePointer<IntelGen8Context> c = gt_.create_context(Gen8Engine::Vcs0);
    g_video->gt_running_at_suspend = c && gt_.submit(*c, {gt_.batch_ggtt(0), false}, &f) == MemStatus::Ok &&
                                     gt_.wait(Gen8Engine::Vcs0, f, 100'000) == MemStatus::Ok;
    gt_.destroy_context(c);
  }
  void resume() override {
    g_video->log.push_back("resume");
    Gen8Fence f;
    UniquePointer<IntelGen8Context> c = gt_.create_context(Gen8Engine::Vcs0);
    g_video->gt_suspended_at_resume = !(c && gt_.submit(*c, {gt_.batch_ggtt(0), false}, &f) == MemStatus::Ok);
    if (c) {
      if (!g_video->gt_suspended_at_resume) (void)gt_.wait(Gen8Engine::Vcs0, f, 100'000);
      gt_.destroy_context(c);
    }
  }
  bool open() const override { return open_; }
  const hardware::VideoCodecInfo& info() const override { return info_; }
  UniquePointer<hardware::IVideoDecoder> create_decoder(const hardware::DecoderConfig&) override { return {}; }
  UniquePointer<hardware::IVideoEncoder> create_encoder(const hardware::EncoderConfig&) override { return {}; }

 private:
  IntelGen8Gt& gt_;
  hardware::VideoCodecInfo info_;
  bool open_ = false;
};

UniquePointer<IIntelGen8VideoPart> make_fake_video(allocators::IAllocator& allocator, IntelGen8Gt& gt) {
  g_video->log.push_back("make");
  g_video->gt_running_at_make = gt.running();
  return UniquePointer<IIntelGen8VideoPart>::make_as<FakeVideoPart>(allocator, gt);
}

void test_video() {
  {  // The order of 13 and 15.3 around the GT.
    Board b;
    VideoScript script;
    g_video = &script;
    UniquePointer<IntelGen8Instance> i = b.make();
    i->set_video_factory(&make_fake_video);
    CHECK(i->video_codec() == nullptr);
    CHECK(i->start());
    CHECK((script.log == std::vector<std::string>{"make", "initialize"}) && script.gt_running_at_make);
    CHECK(i->video_codec() == i->video_part() && i->video_codec() != nullptr);
    script.log.clear();
    CHECK(i->suspend());
    CHECK((script.log == std::vector<std::string>{"suspend"}) && script.gt_running_at_suspend);
    CHECK(i->resume());
    CHECK((script.log == std::vector<std::string>{"suspend", "resume"}) && !script.gt_suspended_at_resume);
    script.log.clear();
    i->stop();
    CHECK((script.log == std::vector<std::string>{"shutdown"}) && script.gt_running_at_shutdown);
    CHECK(i->video_codec() == nullptr && i->video_part() == nullptr);
  }
  {  // A part that does not initialize is dropped: the GT runs without video.
    Board b;
    VideoScript script;
    script.fail_initialize = true;
    g_video = &script;
    UniquePointer<IntelGen8Instance> i = b.make();
    i->set_video_factory(&make_fake_video);
    CHECK(i->start() && ::StringView(i->status()) == ::StringView("running"));
    CHECK(i->video_codec() == nullptr && i->video_part() == nullptr);
    i->stop();
  }
  {  // A resume that finds the device gone shuts the video down at once.
    Board b;
    VideoScript script;
    g_video = &script;
    UniquePointer<IntelGen8Instance> i = b.make();
    i->set_video_factory(&make_fake_video);
    CHECK(i->start() && i->suspend());
    script.log.clear();
    b.gpu.regs.set_dead(true);
    CHECK(!i->resume());
    CHECK((script.log == std::vector<std::string>{"shutdown"}));
    CHECK(i->video_codec() == nullptr);
    b.gpu.regs.set_dead(false);
    i->stop();
  }
  g_video = nullptr;
  {  // The real device: MPEG-2 decode offered, a session made; stop gives everything back even with the session alive.
    Board b;
    const uint64_t heap = b.arena.live_heap_allocations(), dma = b.arena.live_device_allocations();
    UniquePointer<IntelGen8Instance> i = b.make();
    i->set_video_factory(&gen8_make_video);
    CHECK(i->start());
    hardware::IVideoCodecDevice* video = i->video_codec();
    CHECK(video && video->can_decode(hardware::VideoCodec::Mpeg2) && video->can_decode(hardware::VideoCodec::H264) && video->can_decode(hardware::VideoCodec::Vc1) &&
          video->can_decode(hardware::VideoCodec::Mjpeg) && video->can_decode(hardware::VideoCodec::Vp8) &&
          !video->can_decode(hardware::VideoCodec::Vp9));
    hardware::DecoderConfig config;
    config.codec = hardware::VideoCodec::Mpeg2;
    config.output = hardware::PixelFormat::I420;
    UniquePointer<hardware::IVideoDecoder> session = video ? video->create_decoder(config) : UniquePointer<hardware::IVideoDecoder>();
    CHECK(static_cast<bool>(session));
    CHECK(i->suspend() && i->resume());
    i->stop();
    CHECK(i->video_codec() == nullptr);
    session = UniquePointer<hardware::IVideoDecoder>();
    i = UniquePointer<IntelGen8Instance>();
    CHECK(b.arena.live_heap_allocations() == heap && b.arena.live_device_allocations() == dma);
  }
}

// The 3D device (section 11): offered while the GT runs, through suspend and resume; gone after stop, with all its memory.
void test_graphics() {
  {
    Board b;
    UniquePointer<IntelGen8Instance> i = b.make();
    CHECK(i->start() && i->graphics_device() == nullptr);   // no factory: no 3D device
    i->stop();
  }
  Board b;
  const uint64_t heap = b.arena.live_heap_allocations(), dma = b.arena.live_device_allocations();
  UniquePointer<IntelGen8Instance> i = b.make();
  i->set_graphics_factory(&gen8_make_graphics);
  CHECK(i->graphics_device() == nullptr);
  CHECK(i->start());
  graphics::IGraphicsDevice* device = i->graphics_device();
  CHECK(device != nullptr && device == i->graphics_part());
  if (!device) return;
  const graphics::DeviceInfo info = device->info();
  CHECK(info.accelerated && ::StringView(info.name) == ::StringView("Intel Broadwell graphics (Gen8)"));
  graphics::IBuffer* buffer = device->create_buffer(256, graphics::kBufferVertex);
  CHECK(buffer != nullptr);
  graphics::ICommandBuffer* commands = device->create_command_buffer();
  CHECK(commands != nullptr);
  if (!commands) return;
  commands->begin();
  CHECK(device->submit(commands));   // nothing recorded: nothing to run
  CHECK(i->suspend());
  CHECK(!device->submit(commands));   // refused while suspended
  CHECK(i->resume() && device->submit(commands) && i->graphics_device() == device);
  i->stop();
  CHECK(i->graphics_device() == nullptr && i->graphics_part() == nullptr);
  i = UniquePointer<IntelGen8Instance>();
  CHECK(b.arena.live_heap_allocations() == heap && b.arena.live_device_allocations() == dma);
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
  test_display();
  test_video();
  test_graphics();
  if (g_failed) {
    printf("IntelGen8InstanceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8InstanceTest: all passed\n");
  return 0;
}
