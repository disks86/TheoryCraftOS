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

// The Xe-LP unit through the driver registry and DriverHost, as the kernel drives it (DriverArchitecture.md 3.14): every device ID of
// docs/Hardware/Intel/Gen12XeLP.md 1.1 matches and nothing else does; a bound instance turns memory decode and bus mastering on (INTx
// masked), maps both halves of BAR 0, identifies the part (1.1, 1.2) and runs the whole bring-up of 7.1 through IntelXeLpGt (DG1 PCODE,
// forcewake, fuses, GGTT, engines, default contexts, RC6, RPS), offers probe(), suspends and resumes (15.5); stop gives the command
// register back. Refusals: missing services, BAR 0 unassigned or either half not mappable, a device that reads all-ones, a DG1 whose PCODE
// never initialises (deferred after 10 s + 180 s), a default context that hangs. The GPU is the whole-GPU model of FakeIntelXeLpMachine.hpp;
// the configuration space is a small model here (command register, revision, GMCH, BDSM, BAR sizing).
#include <stdio.h>
#include <map>
#include "DmaArena.hpp"
#include "FakeIntelXeLpMachine.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPcode.hpp"

using namespace hardware;
using namespace hardware::intel_xelp;
using hardware::intel_mem::IntelMemPcode;
using hardware::intel_mem::Platform;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBar0 = 0xa0000000ull, kBar2 = 0x4000000000ull;
constexpr uint64_t kMiB = 1ull << 20, kGiB = 1ull << 30;

// One function's configuration space: plain dwords, BAR 2 a 64-bit memory BAR of `bar2_bytes` with the sizing behaviour of PCI.
class FakePci final : public IPciBus {
 public:
  mutable std::map<uint16_t, uint32_t> config;
  uint64_t bar2_bytes = 256 * kMiB;
  uint64_t bar0 = kBar0;
  bool dead = false;
  mutable bool bar2_sizing_low = false, bar2_sizing_high = false;
  mutable uint32_t decode_off_while_sizing = 0;

  const char* name() const override { return "fake-xelp"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t, PciDeviceInfo*) const override { return false; }
  uint32_t read32(PciAddress, uint16_t offset) const override {
    if (dead) return 0xFFFFFFFFu;
    const uint64_t mask = ~(bar2_bytes - 1);
    if (offset == kPciBar2 && bar2_sizing_low) return (static_cast<uint32_t>(mask) & 0xFFFFFFF0u) | 0x4u;
    if (offset == kPciBar2 + 4 && bar2_sizing_high) return static_cast<uint32_t>(mask >> 32);
    auto it = config.find(offset);
    return it == config.end() ? 0 : it->second;
  }
  void write32(PciAddress, uint16_t offset, uint32_t value) const override {
    if (dead) return;
    if (offset == kPciBar2 || offset == kPciBar2 + 4) {
      bool& sizing = offset == kPciBar2 ? bar2_sizing_low : bar2_sizing_high;
      sizing = value == 0xFFFFFFFFu;
      if (sizing && (config[kPciCommand] & kPciMemoryEnable) == 0) ++decode_off_while_sizing;
      if (sizing) return;
    }
    config[offset] = value;
  }
  uint64_t memory_bar(PciAddress, uint8_t index) const override { return index == 0 ? bar0 : index == 2 ? kBar2 : 0; }
  uint16_t find_capability(PciAddress, uint8_t) const override { return 0; }
};

// BAR 0: the register half at its start, the GGTT half 8 MiB in (4.1).
struct Spaces final : driver::IRegisterSpaceSource {
  driver::IRegisterSpace* bar0 = nullptr;
  driver::IRegisterSpace* gtt = nullptr;
  uint64_t asked_bytes = 0, gtt_bytes = 0;
  driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    if (physical == kBar0) {
      asked_bytes = bytes;
      return bar0;
    }
    if (physical == kBar0 + 8 * kMiB) {
      gtt_bytes = bytes;
      return gtt;
    }
    return nullptr;
  }
};

struct Machine {
  Machine(uint16_t id, Platform platform, uint8_t revision) : device(id), gpu(platform), gt(gpu.gt), arena(gpu.arena) {
    spaces.bar0 = &gt.regs;
    spaces.gtt = &gpu.gtt;
    pci.config[0x00] = 0x8086u | (uint32_t{id} << 16);
    pci.config[kPciCommand] = 0x0000;
    pci.config[kPciRevision] = revision | (0x030000u << 8);
    pci.config[kPciBar2] = static_cast<uint32_t>(kBar2) | 0x4u | 0x8u;
    pci.config[kPciBar2 + 4] = static_cast<uint32_t>(kBar2 >> 32);
    // GMCH: GGMS 1 (2 MiB of entries, the model's GGTT window), GMS 2 (64 MiB stolen); BDSM. The fuses are the model's: six DSS,
    // VCS1/VCS3 fused.
    pci.config[kGmchControl] = (2u << 8) | (1u << 6);
    pci.config[kBdsmLow] = 0x7b800001u;
  }
  driver::DriverServices services() {
    driver::DriverServices s;
    s.allocator = &arena;
    s.time = &gt.rig.time;
    s.register_spaces = &spaces;
    s.pci = &pci;
    return s;
  }
  PciDeviceInfo info() const { return PciDeviceInfo{{0, 2, 0}, 0x8086, device, kPciClassDisplay, 0, 0}; }

  uint16_t device;
  drivertest::FakeIntelXeLpMachine gpu;
  drivertest::FakeIntelXeLpGt& gt;
  drivertest::DmaArena& arena;
  FakePci pci;
  Spaces spaces;
};

void test_matches() {
  driver::DriverRegistry registry;
  register_intel_xelp(registry);
  for (const tables::DeviceRow& row : tables::kDevices) {
    CHECK(registry.match_pci(PciDeviceInfo{{0, 2, 0}, 0x8086, row.device_id, kPciClassDisplay, 0, 0}));
    CHECK(!registry.match_pci(PciDeviceInfo{{0, 2, 0}, 0x8087, row.device_id, kPciClassDisplay, 0, 0}));   // another vendor
    CHECK(!registry.match_pci(PciDeviceInfo{{0, 2, 0}, 0x8086, row.device_id, 0x04, 0, 0}));               // not a display controller
  }
  CHECK(!registry.match_pci(PciDeviceInfo{{0, 2, 0}, 0x8086, 0x3e92, kPciClassDisplay, 0, 0}));   // a Coffee Lake part
  CHECK(xelp_pci_matches().size() == tables::kDeviceCount);
}

void test_bind_tiger_lake() {
  driver::DriverRegistry registry;
  register_intel_xelp(registry);
  Machine m(0x9a49, Platform::TigerLake, 0x1);
  {
    driver::DriverHost host(registry, m.services());
    driver::IDriverInstance* instance = host.bind_pci(m.info());
    CHECK(instance != nullptr);
    if (!instance) return;
    CHECK(StringView(instance->status()) == StringView("running"));
    CHECK(StringView(instance->name()) == StringView("Intel Tiger Lake (Xe-LP)"));
    auto* xelp = static_cast<IntelXeLpInstance*>(instance);
    CHECK(xelp->identity().subplatform == Subplatform::TigerLake && xelp->identity().tgl_uy);
    CHECK(xelp->topology().dss_mask == 0x3f && xelp->topology().video == 0x5);
    CHECK(xelp->memory().aperture_bytes == 256 * kMiB && xelp->memory().stolen.stolen_bytes == 64 * kMiB);
    CHECK(m.spaces.asked_bytes == 2 * kMiB && m.spaces.gtt_bytes == 8 * kMiB);   // both halves of BAR 0
    CHECK(m.pci.config[kPciCommand] == (kPciMemoryEnable | kPciBusMaster | kPciInterruptDisable));
    // The GT runs: every engine started, a default image per class recorded on the model.
    CHECK(xelp->gt() && xelp->gt()->running() && xelp->hardware()->engine_count() == 5);
    CHECK(m.gpu.runs().size() == 4);
    for (const auto& run : m.gpu.runs()) CHECK(run.restore_inhibit && run.in_device_memory);
    CHECK(m.pci.config[kPciBar2] == (static_cast<uint32_t>(kBar2) | 0xcu));   // the sizing probe put BAR 2 back
    CHECK(m.pci.decode_off_while_sizing == 2);
    IGpuProbe* probe = instance->probe();
    CHECK(probe != nullptr);
    if (probe) {
      CHECK(probe->start() && probe->vram_bytes() == 64 * kMiB && probe->temperature_millicelsius() == -1);
      CHECK(StringView(probe->name()) == StringView("Intel Tiger Lake (Xe-LP)"));
    }
    CHECK(instance->display() == nullptr);
    // The 3D device (I6) on the running GT; none while the GT is suspended.
    graphics::IGraphicsDevice* gd = instance->graphics_device();
    CHECK(gd != nullptr && StringView(xelp->status_3d()) == StringView("ready"));
    if (gd) CHECK(gd->info().kind == graphics::DeviceKind::Gpu && gd->info().accelerated);
    CHECK(host.suspend_all() == 1);
    CHECK(StringView(instance->status()) == StringView("suspended") && xelp->gt()->suspended());
    CHECK(instance->graphics_device() == nullptr);
    m.pci.config[kPciCommand] = 0;   // lost over the sleep
    CHECK(host.resume_all() == 1);
    CHECK(StringView(instance->status()) == StringView("running") && xelp->gt()->running());
    CHECK(m.pci.config[kPciCommand] == (kPciMemoryEnable | kPciBusMaster | kPciInterruptDisable));
    host.stop_all();
  }
  CHECK(m.pci.config[kPciCommand] == 0);   // the command register given back
  CHECK(m.arena.live_device_allocations() == 0);
  CHECK(m.gt.regs.violations().empty() && m.gpu.gtt.violations().empty());
}

void test_refusals() {
  driver::DriverRegistry registry;
  register_intel_xelp(registry);
  // Missing services: no instance.
  {
    Machine m(0x9a49, Platform::TigerLake, 0x1);
    driver::DriverServices s = m.services();
    s.pci = nullptr;
    driver::DriverHost host(registry, s);
    CHECK(host.bind_pci(m.info()) == nullptr);
  }
  // BAR 0 unassigned, or not mappable: refused, the command register untouched or given back.
  {
    Machine m(0x9a49, Platform::TigerLake, 0x1);
    m.pci.bar0 = 0;
    driver::DriverHost host(registry, m.services());
    CHECK(host.bind_pci(m.info()) == nullptr);
    CHECK(m.pci.config[kPciCommand] == 0);
  }
  {
    Machine m(0x9a49, Platform::TigerLake, 0x1);
    m.spaces.bar0 = nullptr;
    driver::DriverHost host(registry, m.services());
    CHECK(host.bind_pci(m.info()) == nullptr);
    CHECK(m.pci.config[kPciCommand] == 0);
  }
  {
    Machine m(0x9a49, Platform::TigerLake, 0x1);
    m.spaces.gtt = nullptr;
    IntelXeLpInstance instance(driver::DriverBindContext{m.services(), nullptr, m.info(), 0});
    CHECK(!instance.start());
    CHECK(StringView(instance.status()) == StringView("the GGTT half of BAR 0 cannot be mapped"));
    CHECK(m.pci.config[kPciCommand] == 0);
  }
  // A default context that never completes: the bring-up fails at 7.1 step 14 with everything undone.
  {
    Machine m(0x9a49, Platform::TigerLake, 0x1);
    m.gpu.hang = true;
    IntelXeLpInstance instance(driver::DriverBindContext{m.services(), nullptr, m.info(), 0});
    CHECK(!instance.start());
    CHECK(StringView(instance.status()) == StringView("default context hung"));
    CHECK(m.pci.config[kPciCommand] == 0 && instance.probe() == nullptr && instance.gt() == nullptr);
    CHECK(m.arena.live_device_allocations() == 0);
  }
  // The GPU reads all-ones (fell off the bus after configuration).
  {
    Machine m(0x9a49, Platform::TigerLake, 0x1);
    m.gt.regs.set_dead(true);
    driver::DriverHost host(registry, m.services());
    CHECK(host.bind_pci(m.info()) == nullptr);
    CHECK(m.pci.config[kPciCommand] == 0);
  }
  // Configuration space all-ones.
  {
    Machine m(0x9a49, Platform::TigerLake, 0x1);
    m.pci.dead = true;
    IntelXeLpInstance instance(driver::DriverBindContext{m.services(), nullptr, m.info(), 0});
    CHECK(!instance.start());
    CHECK(StringView(instance.status()) == StringView("not an Xe-LP device") ||
          StringView(instance.status()) == StringView("the device does not answer (configuration space)"));
  }
}

void test_dg1() {
  driver::DriverRegistry registry;
  register_intel_xelp(registry);
  {
    Machine m(0x4905, Platform::Dg1, 0x0);
    m.pci.bar2_bytes = 4 * kGiB;
    m.pci.config[kGmchControl] = 1u << 6;
    const uint64_t gsm = 4 * kGiB - 8 * kMiB, dsm = 4 * kGiB - 72 * kMiB;
    m.gt.regs.poke(kGsmBase, static_cast<uint32_t>(gsm));
    m.gt.regs.poke(kGsmBase + 4, static_cast<uint32_t>(gsm >> 32));
    m.gt.regs.poke(kDsmBase, static_cast<uint32_t>(dsm));
    m.gt.regs.poke(kDsmBase + 4, static_cast<uint32_t>(dsm >> 32));
    // Section 8: DG1 runs with GuC submission, and the host gives no firmware source here, so the bring-up is deferred at 7.1 step 11
    // with nothing left enabled (DG1 on execlists, its local memory and the missing ring table are IntelXeLpGtHardwareTest's).
    IntelXeLpInstance instance(driver::DriverBindContext{m.services(), nullptr, m.info(), 0});
    CHECK(!instance.start());
    CHECK(StringView(instance.status()) == StringView("no GuC firmware: probe deferred") && !instance.pcode_retried());
    CHECK(m.spaces.asked_bytes == 4 * kMiB && m.gpu.runs().empty());
    CHECK(m.pci.config[kPciCommand] == 0 && instance.probe() == nullptr && instance.gt() == nullptr);
    CHECK(m.arena.live_device_allocations() == 0);
    driver::DriverHost host(registry, m.services());
    CHECK(host.bind_pci(m.info()) == nullptr);
  }
  // PCODE never initialises: both passes run out (10 s, then 180 s) and the probe is deferred with nothing left enabled.
  {
    Machine m(0x4905, Platform::Dg1, 0x0);
    m.gpu.pcode_ready = false;
    IntelXeLpInstance instance(driver::DriverBindContext{m.services(), nullptr, m.info(), 0});
    const uint64_t t0 = m.gt.rig.time.now_us();
    CHECK(!instance.start());
    CHECK(StringView(instance.status()) == StringView("PCODE not initialised: probe deferred"));
    CHECK(m.gt.rig.time.now_us() - t0 >= 190'000'000ull);
    CHECK(m.pci.config[kPciCommand] == 0 && instance.probe() == nullptr);
  }
}

}  // namespace

int main() {
  test_matches();
  test_bind_tiger_lake();
  test_refusals();
  test_dg1();
  if (g_failed) {
    printf("IntelXeLpRegistrationTest: %d failures\n", g_failed);
    return 1;
  }
  printf("IntelXeLpRegistrationTest: all passed\n");
  return 0;
}
