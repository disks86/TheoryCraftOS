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

// The Sandy Bridge driver instance and its registration (Gen6SandyBridge.md sections 1, 4, 7.1, 7.2 step 2, 9.6, 14, 15.6, 15.7;
// DriverArchitecture.md 3.14) against a fake PCI function (FakeIntelGen6Pci: sizeable BARs, an MSI capability), the GT, interrupt and
// command streamer models lent through the registry's register-space source, and fake interrupt lines: the PCI matches, the factory's
// refusals, start (identification from configuration space, decoding and bus mastering, BAR sizing, the split BAR 0, the firmware
// plane kept, MSI or polling), work submitted and completed through the instance, an interrupt delivered through the MSI line, the i915
// facts, the probe, suspend and resume, every start failure leaving the function as it was found, the CPU-frequency source and the
// configuration-space adapter.
#include <stdio.h>
#include <atomic>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelGen6Engines.hpp"
#include "FakeIntelGen6Gt.hpp"
#include "FakeIntelGen6Irq.hpp"
#include "FakeIntelGen6Pci.hpp"
#include "FakeIntelGen6Pcode.hpp"
#include "FakeIntelGen6Streamer.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Instance.hpp"

using namespace hardware::intel_gen6;
using namespace hardware::intel_mem;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelGen6Engines;
using drivertest::FakeIntelGen6Ggtt;
using drivertest::FakeIntelGen6Gt;
using drivertest::FakeIntelGen6Irq;
using drivertest::FakeIntelGen6Pci;
using drivertest::FakeIntelGen6Pcode;
using drivertest::FakeIntelGen6Streamer;
using drivertest::FakeInterruptLines;
using hardware::driver::DriverBindContext;
using hardware::driver::DriverRegistry;
using hardware::driver::IRegisterSpace;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t KiB = 1024, MiB = 1024 * KiB;
constexpr uint64_t kBar0 = 0xF0000000ull, kBar2 = 0xE0000000ull;
constexpr uint32_t kGdrst = 0x941C, kCap = 0x145998, kCxtSize = 0x21A0;
constexpr uint32_t kStoreDataImm = 0x10000002 | (1u << 22);

uint32_t fixed_mhz() { return 3400; }
uint32_t no_mhz() { return 0; }

// The register windows the instance asks for: BAR 0's register half and its GTT half.
class Spaces final : public hardware::driver::IRegisterSpaceSource {
 public:
  Spaces(IRegisterSpace& registers, IRegisterSpace& gtt) : registers_(registers), gtt_(gtt) {}
  IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    opened.push_back({physical, bytes});
    if (refuse) return nullptr;
    if (physical == kBar0 && bytes == 2 * MiB) return &registers_;
    if (physical == kBar0 + 2 * MiB && bytes == 2 * MiB) return &gtt_;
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
  explicit Board(uint16_t device = 0x0116, uint8_t revision = 9, uint64_t bar2_bytes = 256 * MiB)
      : pci(device, revision, kBar0, 4 * MiB, kBar2, bar2_bytes), engines(gt), irq(gt), mailbox(gt.regs), gtt(512 * 1024),
        streamer(gt, engines, irq, gtt), spaces(gt.regs, gtt) {
    gt.regs.define(kGdrst).on_write([this](uint64_t v) {
      if (v & 1u) streamer.reset();
    }).on_read([](uint64_t) -> uint64_t { return 0; });
    pci.set_dword(0x50, (2u << 8) | (2u << 3));   // GGMS 2 MiB, GMS 64 MiB
    pci.set_dword(0x5C, 0x80000000u);
    gt.regs.poke(0x1082c0, static_cast<uint32_t>((0x80000000ull + 64 * MiB - 256 * KiB) | (1u << 5) | 1u));
    gt.regs.poke(kCap, 22u | (11u << 8) | (6u << 16));
    gt.regs.poke(kCxtSize, (2u << 18) | (8u << 6) | 0x20u);
    context.services.allocator = &arena;
    context.services.register_spaces = &spaces;
    context.services.time = &time;
    context.services.pci = &pci;
    context.services.interrupts = &lines;
    (void)pci.pci_device(0, &context.pci_device);
    IntelGen6Instance::set_cpu_frequency_source(&fixed_mhz);
    buffers.reserve(8);   // references to the elements are kept
  }
  ~Board() { IntelGen6Instance::set_cpu_frequency_source(nullptr); }

  UniquePointer<IntelGen6Instance> make() {
    UniquePointer<IntelGen6Instance> i = UniquePointer<IntelGen6Instance>::make(arena, context);
    if (i) {
      i->set_message_destination(1);
      i->gt_options().ring_bytes = 16 * KiB;
      i->requests_config().heartbeat_us = 0;
    }
    return i;
  }

  FakeIntelGen6Pci pci;
  FakeIntelGen6Gt gt;
  FakeIntelGen6Engines engines;
  FakeIntelGen6Irq irq;
  FakeIntelGen6Pcode mailbox;
  FakeIntelGen6Ggtt gtt;
  FakeDriverTime time;
  FakeIntelGen6Streamer streamer;
  Spaces spaces;
  FakeInterruptLines lines;
  DmaArena arena{96 * MiB};
  DriverBindContext context;
  std::vector<hardware::driver::DmaBuffer> buffers;
};

// Section 1: seven device IDs, class 0x03, vendor 0x8086; nothing else.
void test_registration() {
  DriverRegistry registry;
  register_intel_gen6(registry);
  CHECK(registry.count() == 1);
  const hardware::driver::DriverDescription* d = registry.by_name("intel-gen6");
  CHECK(d && d->create && d->pci.size() == kDeviceCount && d->kind == hardware::driver::DriverKind::Gpu);
  const uint16_t ids[] = {0x0102, 0x010A, 0x0112, 0x0122, 0x0106, 0x0116, 0x0126};
  for (uint32_t i = 0; i < kDeviceCount; ++i) {
    hardware::PciDeviceInfo info{{0, 2, 0}, 0x8086, ids[i], 0x03, 0x00, 0x00};
    const DriverRegistry::Match m = registry.match_pci(info);
    CHECK(m && m.description == d && m.match_index == i);
    info.class_code = 0x04;
    CHECK(!registry.match_pci(info));
    info.class_code = 0x03;
    info.vendor_id = 0x1002;
    CHECK(!registry.match_pci(info));
  }
  hardware::PciDeviceInfo other{{0, 2, 0}, 0x8086, 0x0162, 0x03, 0x00, 0x00};   // Ivy Bridge
  CHECK(!registry.match_pci(other));
}

// The factory refuses what it cannot drive.
void test_factory() {
  DriverRegistry registry;
  register_intel_gen6(registry);
  const hardware::driver::DriverDescription* d = registry.by_name("intel-gen6");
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
  c.pci_device.device_id = 0x0162;
  CHECK(!d->create(c));
  c = b.context;
  c.pci_device.class_code = 0x04;
  CHECK(!d->create(c));
}

// 7.1: identification, the command register, BAR sizing, the split BAR 0, MSI; work through the instance; the probe; stop puts the
// function back.
void test_start_stop() {
  Board b;
  const uint16_t command_before = b.pci.command();
  UniquePointer<IntelGen6Instance> i = b.make();
  CHECK(i->probe() == nullptr && !i->gt());
  CHECK(i->start());
  // This board has no PCH behind the GT (no ISA bridge): the GT runs without a display (section 12; IntelGen6DisplayTest has one).
  CHECK(::StringView(i->status()) == ::StringView("running (no display)"));
  CHECK(i->display_error() == Gen6DisplayError::NoPch && i->display() == nullptr && i->display_part() == nullptr);
  CHECK((b.gt.regs.peek(0x4400C) & (1u << 31)) != 0);   // the GT's master enable is on
  CHECK(::StringView(i->name()) == ::StringView(i->identity().name));
  CHECK(i->identity().device_id == 0x0116 && i->identity().revision == 9);
  const uint16_t command = b.pci.command();
  CHECK((command & (kPciCommandMemory | kPciCommandBusMaster | kPciCommandIntxDisable)) ==
        (kPciCommandMemory | kPciCommandBusMaster | kPciCommandIntxDisable));
  CHECK(i->aperture_bytes() == 256 * MiB);
  // The BARs read back unchanged after sizing.
  CHECK((b.pci.dword(0x10) & ~0xFu) == static_cast<uint32_t>(kBar0) && (b.pci.dword(0x18) & ~0xFu) == static_cast<uint32_t>(kBar2));
  bool sized = false;
  for (const auto& w : b.pci.writes()) sized |= w.offset == 0x18 && w.value == 0xFFFFFFFFu;
  CHECK(sized);
  CHECK(b.spaces.opened.size() == 2);
  CHECK(i->interrupt_attached() && b.pci.msi_enabled());
  CHECK(b.pci.dword(FakeIntelGen6Pci::kMsi + 4) == 0xFEE01000u);   // APIC 1
  CHECK(i->gt() && i->requests() && i->requests()->started());
  CHECK(!i->firmware_framebuffer().found);
  CHECK(!i->heartbeat_running());

  // A store through the render engine.
  b.buffers.emplace_back();
  hardware::driver::DmaBuffer& target = b.buffers.back();
  CHECK(target.allocate(b.arena, 4096, 4096, hardware::driver::DmaZone::Below4G));
  uint64_t target_at = 0;
  CHECK(i->gt()->bind_contiguous(target.bus(), target.size(), CacheLevel::Cached, GgttPlacement{}, &target_at) == MemStatus::Ok);
  b.buffers.emplace_back();
  hardware::driver::DmaBuffer& batch = b.buffers.back();
  CHECK(batch.allocate(b.arena, 4096, 4096, hardware::driver::DmaZone::Below4G));
  ArrayView<uint32_t> w = batch.view().cast<uint32_t>();
  w[0] = kStoreDataImm;
  w[1] = 0;
  w[2] = static_cast<uint32_t>(target_at);
  w[3] = 0x5A5A1234u;
  w[4] = 0x05000000u;
  w[5] = 0;
  uint64_t batch_at = 0;
  CHECK(i->gt()->bind_contiguous(batch.bus(), batch.size(), CacheLevel::Cached, GgttPlacement{}, &batch_at) == MemStatus::Ok);
  hardware::intel_gen6::Submission s;
  s.engine = Engine::Render;
  s.batch = batch_at;
  uint64_t fence = 0;
  CHECK(i->requests()->submit(s, &fence) == MemStatus::Ok);
  CHECK(i->requests()->wait(Engine::Render, fence, 100'000) == MemStatus::Ok);
  CHECK(target.view().cast<uint32_t>()[0] == 0x5A5A1234u);

  // An interrupt through the MSI line: the fast routine takes it as the device's own.
  // (GTIIR set directly: with no waiter the user interrupt is masked in GTIMR.)
  b.gt.regs.poke(FakeIntelGen6Irq::kGt + FakeIntelGen6Irq::kIir, gt_irq::kRenderUser);
  CHECK(b.lines.raise(1000));
  CHECK(b.irq.iir(FakeIntelGen6Irq::kGt) == 0);   // acknowledged in the fast routine
  CHECK(!b.lines.raise(1000));                    // nothing pending: not the device's
  for (int spin = 0; spin < 1000 && i->requests()->wait(Engine::Render, fence, 0) != MemStatus::Ok; ++spin) {}

  // The i915 facts and the probe.
  I915DeviceFacts facts;
  CHECK(i->i915(&facts, 8ull << 30, 4ull << 30) == MemStatus::Ok);
  int32_t value = 0;
  CHECK(i915_getparam_value(facts, true, IntelMemCaller{}, static_cast<int32_t>(uapi_i915::kI915ParamChipsetId), &value) == 0 && value == 0x0116);
  hardware::IGpuProbe* probe = i->probe();
  CHECK(probe && probe->start() && probe->resume());
  CHECK(probe->vram_bytes() == i->gt()->stolen().stolen_bytes && probe->vram_bytes() > 0);
  CHECK(probe->temperature_millicelsius() == -1);
  CHECK(::StringView(probe->status()) == ::StringView("identified"));

  i->stop();
  CHECK(b.pci.command() == command_before && !b.pci.msi_enabled());
  CHECK(!i->gt() && !i->requests() && i->probe() == nullptr);
  CHECK(i->i915(&facts) == MemStatus::NotReady);
  CHECK(b.streamer.violations().empty());
}

// Without message lines (or with lines that will not attach) the unit polls, and work still completes.
void test_polling() {
  Board b;
  b.lines.refuse_attach = true;
  UniquePointer<IntelGen6Instance> i = b.make();
  CHECK(i->start());
  CHECK(!i->interrupt_attached() && !b.pci.msi_enabled());
  CHECK(::StringView(i->status()) == ::StringView("running (polling, no display)"));
  hardware::intel_gen6::Submission s;
  s.engine = Engine::Blitter;
  uint64_t fence = 0;
  CHECK(i->requests()->submit(s, &fence) == MemStatus::Ok);
  CHECK(i->requests()->wait(Engine::Blitter, fence, 100'000) == MemStatus::Ok);
  i->stop();

  Board c;
  c.context.services.interrupts = nullptr;
  UniquePointer<IntelGen6Instance> j = c.make();
  j->set_display_wanted(false);   // the GT alone: no display tried, nothing to report
  CHECK(j->start() && !j->interrupt_attached());
  CHECK(::StringView(j->status()) == ::StringView("running (polling)") && j->display_error() == Gen6DisplayError::None);
  j->stop();

  Board d;
  d.pci.drop_msi();   // no MSI capability
  UniquePointer<IntelGen6Instance> k = d.make();
  CHECK(k->start() && !k->interrupt_attached());
}

// 7.2 step 2 and 9.6: a lit firmware plane keeps its GGTT range.
void test_firmware_plane() {
  Board b;
  b.gt.regs.poke(0x70180, (1u << 31) | (6u << 26) | (1u << 10));   // DSPACNTR: on, XRGB8888, X-tiled
  b.gt.regs.poke(0x70188, 7680);                                   // stride
  b.gt.regs.poke(0x7019C, 0x00100000);                             // surface
  b.gt.regs.poke(0x6001C, (1919u << 16) | 1079u);                  // PIPEASRC: 1920 x 1080
  UniquePointer<IntelGen6Instance> i = b.make();
  CHECK(i->start());
  const FirmwareScanout& fw = i->firmware_framebuffer();
  CHECK(fw.found && fw.tiled && fw.ggtt == 0x00100000 && fw.bytes == ((1080u + 7u) & ~7u) * 7680ull);
  i->stop();

  // The decoder alone: pipe B, linear, an offset into the surface; a plane off; a range past the address space.
  drivertest::RegisterModel regs("bar0", 0x200000);
  CHECK(!firmware_scanout(regs, 2ull << 30).found);
  regs.poke(0x71180, 1u << 31);
  regs.poke(0x71188, 4096);
  regs.poke(0x7119C, 0x00200000);
  regs.poke(0x71184, 100);
  regs.poke(0x6101C, (1023u << 16) | 767u);
  FirmwareScanout s = firmware_scanout(regs, 2ull << 30);
  CHECK(s.found && !s.tiled && s.ggtt == 0x00200000 && s.bytes == ((100u + 768u * 4096u + 4095u) & ~4095u));
  CHECK(!firmware_scanout(regs, 0x00200000).found);
  regs.poke(0x71188, 0);
  CHECK(!firmware_scanout(regs, 2ull << 30).found);
  regs.poke(0x71188, 4096);
  regs.poke(0x71180, 0xFFFFFFFFu);   // a dead device
  CHECK(!firmware_scanout(regs, 2ull << 30).found);
}

// 15.7 through the instance: suspend, a power cut that resets the configuration space, resume.
void test_suspend_resume() {
  Board b;
  UniquePointer<IntelGen6Instance> i = b.make();
  CHECK(i->start());
  CHECK(i->suspend());
  CHECK(!i->interrupt_attached() && !b.pci.msi_enabled());
  b.pci.set_dword(0x04, 0x00100000u);   // the power was off: decoding and bus mastering cleared (the capability bit is hardwired)
  b.streamer.reset();
  CHECK(i->resume());
  CHECK((b.pci.command() & (kPciCommandMemory | kPciCommandBusMaster)) == (kPciCommandMemory | kPciCommandBusMaster));
  CHECK(i->interrupt_attached() && b.pci.msi_enabled());
  hardware::intel_gen6::Submission s;
  s.engine = Engine::Video;
  uint64_t fence = 0;
  CHECK(i->requests()->submit(s, &fence) == MemStatus::Ok);
  CHECK(i->requests()->wait(Engine::Video, fence, 100'000) == MemStatus::Ok);
  i->stop();
  CHECK(!i->suspend() && !i->resume());
}

// Every start failure names its cause and leaves the function as it was found.
void test_start_failures() {
  {
    Board b;
    b.context.pci_device.address = {0, 3, 0};
    UniquePointer<IntelGen6Instance> i = b.make();
    CHECK(!i->start() && ::StringView(i->status()) == ::StringView("start failed: not at 00:02.0"));
  }
  {
    Board b;
    b.pci.set_dead(true);
    UniquePointer<IntelGen6Instance> i = b.make();
    CHECK(!i->start() && ::StringView(i->status()) == ::StringView("start failed: the function does not answer"));
  }
  {
    Board b(0x0116, 9);
    b.context.pci_device.device_id = 0x0116;
    b.pci.set_dword(0x00, 0x01628086u);   // read-only in the fake: use a fresh board with another ID
    Board c(0x0162, 9);
    c.context.pci_device.device_id = 0x0116;   // a stale bind context: configuration space wins
    UniquePointer<IntelGen6Instance> i = c.make();
    CHECK(!i->start() && ::StringView(i->status()) == ::StringView("start failed: not a Sandy Bridge graphics function"));
  }
  {
    Board b;
    const uint16_t before = b.pci.command();
    b.spaces.refuse = true;
    UniquePointer<IntelGen6Instance> i = b.make();
    CHECK(!i->start() && ::StringView(i->status()) == ::StringView("start failed: BARs missing or not mappable"));
    CHECK(b.pci.command() == before);
  }
  {
    Board b;
    b.pci.set_dword(0x18, 0);
    b.pci.set_dword(0x1C, 0);   // BAR 2 unassigned
    UniquePointer<IntelGen6Instance> i = b.make();
    CHECK(!i->start() && ::StringView(i->status()) == ::StringView("start failed: BARs missing or not mappable"));
  }
  {
    Board b;
    const uint16_t before = b.pci.command();
    IntelGen6Instance::set_cpu_frequency_source(&no_mhz);
    UniquePointer<IntelGen6Instance> i = b.make();
    CHECK(!i->start() && ::StringView(i->status()) == ::StringView("start failed: CPU frequency unknown (ring frequency table)"));
    CHECK(b.pci.command() == before && !b.pci.msi_enabled());
  }
  {
    Board b;
    const uint16_t before = b.pci.command();
    b.gt.regs.define(kGdrst).on_read([](uint64_t) -> uint64_t { return 1; });   // the reset never completes
    UniquePointer<IntelGen6Instance> i = b.make();
    CHECK(!i->start());
    // A GT that stays in reset fails a bring-up step (which one is the GT's: IntelGen6GtTest); the instance names it and undoes everything.
    CHECK(::StringView(i->status()).starts_with(::StringView("start failed: ")));
    CHECK(b.pci.command() == before && !b.pci.msi_enabled() && !i->gt());
  }
  {
    Board b;
    b.context.services.time = nullptr;
    UniquePointer<IntelGen6Instance> i = b.make();
    CHECK(!i->start() && ::StringView(i->status()) == ::StringView("start failed: missing services"));
  }
}

// The heartbeat thread runs between waits and ends with stop().
void test_heartbeat_thread() {
  Board b;
  UniquePointer<IntelGen6Instance> i = b.make();
  i->requests_config().heartbeat_us = 20'000;
  CHECK(i->start());
  CHECK(i->heartbeat_running());
  i->stop();
  CHECK(!i->heartbeat_running());
}

// The configuration-space adapter and BAR sizing.
void test_pci_config() {
  FakeIntelGen6Pci pci(0x0126, 9, 0x123400000ull, 4 * MiB, kBar2, 512 * MiB);
  IntelGen6PciConfig config(pci, {0, 2, 0});
  CHECK(config.length() == 256 && IntelGen6PciConfig().length() == 0);
  CHECK(config.read16(0) == 0x8086 && config.read16(2) == 0x0126 && config.read8(8) == 9 && config.read8(0x0B) == 0x03);
  CHECK(config.read(0x10, 8) == (0x123400000ull | 0x4u));
  CHECK(config.read(0x101, 1) == ~uint64_t{0} && config.read(0x03, 2) == ~uint64_t{0} && config.read(0xFC, 8) == ~uint64_t{0});
  pci.set_dword(0x04, 0x00100000u | (1u << 29));   // a status bit set (write one to clear)
  config.write16(0x04, 0x0006);
  CHECK(pci.dword(0x04) == (0x00100000u | (1u << 29) | 0x0006u));   // the status bits survive the narrow write
  config.write8(0x41, 0xAB);
  CHECK(pci.dword(0x40) == 0x0000AB00u);
  PciBar bar;
  CHECK(pci_bar_size(config, kPciBar0, &bar) && bar.memory && bar.is64 && !bar.prefetchable && bar.base == 0x123400000ull && bar.bytes == 4 * MiB);
  CHECK(pci_bar_size(config, kPciBar2, &bar) && bar.prefetchable && bar.base == kBar2 && bar.bytes == 512 * MiB);
  CHECK((pci.dword(0x10) & ~0xFu) == 0x23400000u && pci.dword(0x14) == 1u && pci.command() == 0x0006);
  CHECK(!pci_bar_size(config, 0x0C, &bar) && !pci_bar_size(config, 0x12, &bar) && !pci_bar_size(config, 0x24, &bar));
  CHECK(!pci_bar_size(config, 0x20, &bar));   // unimplemented
  pci.set_dword(0x20, 0xE001u);               // an I/O BAR
  CHECK(!pci_bar_size(config, 0x20, &bar));
  uint64_t address = 0;
  CHECK(msi_address(0x12, &address) && address == 0xFEE12000u && !msi_address(0x100, &address));
}

void test_cpu_frequency() {
  // Whatever the host CPU says, the reading is either unknown or a plausible frequency.
  const uint32_t mhz = cpuid_max_mhz();
  CHECK(mhz == 0 || (mhz >= 100 && mhz <= 10000));
}

}  // namespace

int main() {
  test_registration();
  test_factory();
  test_start_stop();
  test_polling();
  test_firmware_plane();
  test_suspend_resume();
  test_start_failures();
  test_heartbeat_thread();
  test_pci_config();
  test_cpu_frequency();
  if (g_failed) {
    printf("IntelGen6InstanceTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelGen6InstanceTest: all passed\n");
  return 0;
}
