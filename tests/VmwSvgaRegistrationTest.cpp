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
// The unit through the driver registry and host (DriverArchitecture.md 3.14) as GpuPool reaches it: 15AD:0406 and 15AD:0405 bound over a fake PCI
// function whose BAR0 is the device model, VRAM and the FIFO mapped as plain memory; what is offered upward (display(), probe(), the device);
// decoding and bus mastering on while running and the command register restored after stop and after every failing start (each with its status
// text); suspend_all / resume_all; the factory's refusals; the BAR decoding; and the MSI and MSI-X programming of VmwSvgaPciMessages.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeVmwSvgaPci.hpp"
#include "FakeVmwSvgaRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaPci.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegistration.hpp"

using namespace hardware::vmw_svga;
using namespace vmwsvgatest;
namespace driver = hardware::driver;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Board {
  Board(const DeviceConfig& c, bool msix = false) : device(c), pci(c.personality, msix), memory(device) {
    device.arena = &arena;
    device.cb_mob_supported = true;
    register_vmw_svga(registry);
    services.allocator = &arena;
    services.time = &time;
    services.pci = &pci;
    services.registers = &memory;
    services.register_spaces = &memory;
    services.interrupts = &lines;
  }
  driver::DriverBindContext context() const {
    driver::DriverBindContext c;
    c.services = services;
    c.pci_device = pci.info;
    return c;
  }
  // A started instance's status after start() was tried by hand (the host would drop a failing one before it could be read).
  std::string start_status(bool* started) {
    const driver::DriverDescription* d = registry.by_name("vmware-svga");
    if (!d) return "no description";
    UniquePointer<driver::IDriverInstance> instance = d->create(context());
    if (!instance) return "no instance";
    *started = instance->start();
    std::string s = instance->status();
    instance->stop();
    return s;
  }
  drivertest::DmaArena arena;
  FakeVmwSvgaDevice device;
  FakeSvgaPci pci;
  FakeSvgaMemory memory;
  drivertest::FakeDriverTime time;
  drivertest::FakeInterruptLines lines;
  driver::DriverRegistry registry;
  driver::DriverServices services;
};

void test_registry() {
  Board b(svga3_gb_config());
  const driver::DriverDescription* d = b.registry.by_name("vmware-svga");
  CHECK(d != nullptr && d->kind == driver::DriverKind::Gpu && d->pci.size() == 2);
  hardware::PciDeviceInfo info = b.pci.info;
  CHECK(b.registry.match_pci(info) && b.registry.match_pci(info).match_index == 1);
  info.device_id = 0x0405;
  CHECK(b.registry.match_pci(info) && b.registry.match_pci(info).match_index == 0);
  info.device_id = 0x0407;
  CHECK(!b.registry.match_pci(info));
  info.device_id = 0x0405;
  info.vendor_id = 0x1AF4;
  CHECK(!b.registry.match_pci(info));
  // The factory refuses what it cannot work without.
  driver::DriverBindContext c = b.context();
  c.services.pci = nullptr;
  CHECK(!d->create(c));
  c = b.context();
  c.services.allocator = nullptr;
  CHECK(!d->create(c));
  c = b.context();
  c.services.time = nullptr;
  CHECK(!d->create(c));
  c = b.context();
  c.services.registers = nullptr;
  c.services.register_spaces = nullptr;
  CHECK(!d->create(c));
}

void test_svga3_through_host() {
  DeviceConfig c = svga3_gb_config();
  Board b(c);
  driver::DriverHost host(b.registry, b.services);
  driver::IDriverInstance* instance = host.bind_pci(b.pci.info);
  CHECK(instance != nullptr);
  if (!instance) return;
  CHECK(std::string(instance->name()) == "vmware-svga" && std::string(instance->status()) == "running");
  CHECK((b.pci.command() & (kPciCommandMemory | kPciCommandBusMaster)) == (kPciCommandMemory | kPciCommandBusMaster));
  CHECK((b.pci.command() & kPciCommandIo) == 0);
  VmwSvgaDevice* device = vmw_svga_device(*instance);
  CHECK(device != nullptr && device->info().personality == Personality::Svga3 && device->info().backend == DisplayBackend::ScreenTargets);
  // The test kernel names no APIC id for core 0, so no message is programmed: the unit polls.
  CHECK(!device->irq().delivered() && !b.pci.msi_enabled());
  hardware::IGraphicsProcessingUnit* display = instance->display();
  CHECK(display != nullptr && display == device->display() && display->width() == 1280);
  display->fill_rect(0, 0, 1, 1, 0x00445566);
  display->present();
  CHECK(!b.device.targets.empty() && b.device.targets.begin()->second.image[0] == 0x00445566);
  hardware::IGpuProbe* probe = instance->probe();
  CHECK(probe != nullptr && std::string(probe->name()) == "VMware SVGA3" && std::string(probe->status()) == "identified");
  CHECK(probe->start() && probe->resume() && probe->vram_bytes() == c.vram_bytes && probe->temperature_millicelsius() == -1);
  CHECK(probe->connected_outputs() == 1 && probe->reads_outputs() && !probe->refresh_outputs());
  b.device.reg_ref(reg::kRegNumDisplays) = 2;
  CHECK(probe->refresh_outputs() && probe->connected_outputs() == 2);
  // The 3D engine (L5): the model offers SVGA3 with 3D, so the instance has a graphics device; there is no video codec engine (Svga.md 13).
#if defined(VMW_SVGA_GRAPHICS_DEVICE)
  CHECK(instance->graphics_device() != nullptr && instance->graphics_device() == device->graphics_device());
#else
  CHECK(instance->graphics_device() == nullptr);
#endif
  CHECK(instance->video_codec() == nullptr);

  CHECK(host.suspend_all() == 1 && std::string(instance->status()) == "suspended");
  CHECK(b.device.reg_value(reg::kRegEnable) == 0 && b.device.targets.empty());
  CHECK(host.resume_all() == 1 && std::string(instance->status()) == "running" && host.instance(0) == instance);
  CHECK(b.device.reg_value(reg::kRegEnable) == reg::kRegEnableEnable && b.device.targets.size() == 1);
  CHECK(b.device.targets.begin()->second.image[0] == 0x00445566);
  host.stop_all();
  CHECK(b.pci.command() == 0 && b.device.reg_value(reg::kRegEnable) == 0 && b.device.reg_value(reg::kRegConfigDone) == 0);
  CHECK(b.device.object_errors.empty());
  CHECK(b.arena.live_device_allocations() == 0 && b.arena.live_heap_allocations() == 0);
}

void test_svga2_through_host() {
  DeviceConfig c;
  Board b(c);
  b.pci.config[1] |= 0x0001;   // the firmware left I/O decoding on: restored as it was
  driver::DriverHost host(b.registry, b.services);
  driver::IDriverInstance* instance = host.bind_pci(b.pci.info);
  CHECK(instance != nullptr);
  if (!instance) return;
  CHECK(std::string(instance->status()) == "running");
  CHECK(b.pci.command() == (kPciCommandIo | kPciCommandMemory | kPciCommandBusMaster));
  VmwSvgaDevice* device = vmw_svga_device(*instance);
  CHECK(device != nullptr && device->fifo() != nullptr && device->info().backend == DisplayBackend::ScreenObjects);
  CHECK(b.memory.cached_maps >= 1 && b.memory.combines == 1);   // the FIFO write-back, VRAM write-combined
  hardware::IGraphicsProcessingUnit* display = instance->display();
  CHECK(display != nullptr && display->width() == 1280 && b.device.screens.size() == 1);
  display->fill_rect(2, 3, 1, 1, 0x00ABCDEF);
  display->present();
  CHECK(b.device.screens[0].image[3 * 1280 + 2] == 0x00ABCDEF);
  CHECK(std::string(instance->probe()->name()) == "VMware SVGA II");
  host.stop_all();
  CHECK(b.pci.command() == kPciCommandIo && b.device.reg_value(reg::kRegEnable) == 0 && b.device.screens.empty());
  CHECK(!b.device.command_error && b.device.object_errors.empty());
}

void test_start_failures() {
  {
    Board b(svga3_gb_config());
    b.device.dead = true;
    bool started = true;
    CHECK(b.start_status(&started) == "device does not answer or speaks no known SVGA version" && !started);
    CHECK(b.pci.command() == 0);
    driver::DriverHost host(b.registry, b.services);
    CHECK(host.bind_pci(b.pci.info) == nullptr && host.count() == 0 && b.pci.command() == 0);
  }
  {
    Board b(svga3_gb_config());
    b.pci.bars[2] = 0;
    bool started = true;
    CHECK(b.start_status(&started) == "VRAM BAR not assigned" && !started && b.pci.writes.empty());
  }
  {
    Board b(svga3_gb_config());
    b.memory.refuse_registers = true;   // neither lent nor mappable
    bool started = true;
    CHECK(b.start_status(&started) == "register BAR not mapped" && !started && b.pci.writes.empty());
  }
  {
    Board b(DeviceConfig{});
    b.memory.refuse_registers = true;   // not lent: the CPU's ports are tried (none are touched in a host test: the range is refused below)
    b.pci.config[0x10 / 4] = 0x10000u | 1u;   // a port base beyond 16 bits
    bool started = true;
    CHECK(b.start_status(&started) == "register ports not reachable" && !started);
  }
  {
    Board b(DeviceConfig{});
    b.pci.config[0x10 / 4] = 0xFE000000u;   // BAR0 is memory on an SVGA II function
    bool started = true;
    CHECK(b.start_status(&started) == "register BAR not assigned" && !started);
  }
  {
    Board b(DeviceConfig{});
    b.memory.refuse_fifo = true;
    bool started = true;
    CHECK(b.start_status(&started) == "FIFO memory not mapped" && !started);
    CHECK(b.pci.command() == 0 && b.device.reg_value(reg::kRegEnable) == 0);
  }
  {
    Board b(DeviceConfig{});
    b.memory.refuse_vram = true;
    bool started = true;
    CHECK(b.start_status(&started) == "VRAM not mapped" && !started && b.pci.command() == 0);
  }
  {  // not a PCI function
    Board b(DeviceConfig{});
    const driver::DriverDescription* d = b.registry.by_name("vmware-svga");
    driver::DriverBindContext c = b.context();
    hardware::driver::PlatformDevice platform;
    c.platform_device = &platform;
    CHECK(!d->create(c));
  }
}

void test_bars() {
  FakeSvgaPci pci(Personality::Svga2);
  VmwSvgaPciBars bars;
  CHECK(bars.decode(pci, pci.info) == PciBarStatus::Ok && bars.personality == Personality::Svga2 && bars.registers == kSvga2PortBase);
  CHECK(bars.vram == kVramBase && bars.fifo == kFifoBase);
  hardware::PciDeviceInfo other = pci.info;
  other.vendor_id = 0x8086;
  CHECK(bars.decode(pci, other) == PciBarStatus::NotPci);
  other = pci.info;
  other.device_id = 0x0710;
  CHECK(bars.decode(pci, other) == PciBarStatus::NotPci);
  FakeSvgaPci svga3(Personality::Svga3);
  CHECK(bars.decode(svga3, svga3.info) == PciBarStatus::Ok && bars.personality == Personality::Svga3 && bars.registers == kSvga3RegisterBase);
  CHECK(bars.fifo == 0 && bars.vram == kVramBase);
  svga3.bars[0] = 0;
  CHECK(bars.decode(svga3, svga3.info) == PciBarStatus::NoRegisters);
  // The command register: the status half is never written back, and restore() puts back what was found.
  FakeSvgaPci p(Personality::Svga3);
  p.config[1] = 0xFFFF0002u;
  VmwSvgaPciCommand command(p, p.info.address);
  command.enable(Personality::Svga3);
  CHECK(p.writes.size() == 1 && p.writes[0].second == (kPciCommandMemory | kPciCommandBusMaster));
  command.enable(Personality::Svga3);   // already on: not written again
  CHECK(p.writes.size() == 1);
  command.restore();
  CHECK(p.writes.size() == 2 && p.writes[1].second == 0x0002 && !command.saved());
}

void test_messages() {
#if defined(__x86_64__)
  {  // MSI: 64-bit capable, so the data word is at +12
    FakeSvgaPci pci(Personality::Svga3);
    FakeVmwSvgaDevice device(svga3_gb_config());
    FakeSvgaMemory memory(device);
    VmwSvgaPciMessages messages(pci, memory, pci.info.address, 0);
    CHECK(messages.program_message(0x41) && messages.kind() == 1 && pci.msi_enabled());
    CHECK(pci.config[(kMsiCap + 4) / 4] == 0xFEE00000u && pci.config[(kMsiCap + 12) / 4] == 0x41);
    CHECK(!messages.program_message(0x42));   // one message at a time
    messages.clear_message();
    CHECK(messages.kind() == 0 && !pci.msi_enabled());
    CHECK(!messages.program_message(0x100));   // not a vector
    VmwSvgaPciMessages far(pci, memory, pci.info.address, 0x100);
    CHECK(!far.program_message(0x41));          // an APIC id physical mode cannot name
  }
  {  // MSI-X preferred when present: entry 0 delivers the vector to core 0's APIC
    FakeSvgaPci pci(Personality::Svga3, true);
    FakeVmwSvgaDevice device(svga3_gb_config());
    FakeSvgaMemory memory(device);
    VmwSvgaPciMessages messages(pci, memory, pci.info.address, 3);
    CHECK(messages.program_message(0x51) && messages.kind() == 2 && pci.msix_enabled() && !pci.msi_enabled());
    CHECK(memory.msix_word(0) == (0xFEE00000u | (3u << 12)) && memory.msix_word(2) == 0x51 && memory.msix_word(3) == 0);
    CHECK(memory.msix_word(7) == 1);   // entry 1 masked
    messages.clear_message();
    CHECK(!pci.msix_enabled() && messages.kind() == 0);
  }
#endif
}

}  // namespace

int main() {
  test_registry();
  test_svga3_through_host();
  test_svga2_through_host();
  test_start_failures();
  test_bars();
  test_messages();
  if (g_failed) {
    printf("VmwSvgaRegistrationTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VmwSvgaRegistrationTest: all passed\n");
  return 0;
}
