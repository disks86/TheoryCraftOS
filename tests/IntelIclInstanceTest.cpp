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

// The Gen11 unit as the kernel sees it (docs/Hardware/DriverArchitecture.md 3.14, 4.1; docs/Hardware/Intel/Gen11IceLake.md 1, 4, 7.1,
// 14.1): the registration and its PCI matches, the configuration-space helpers (BAR sizing that restores the BAR, the command register
// with the status half left alone, MSI addresses), the start through DriverHost on the whole-adapter model with polling and with a
// message interrupt, probe(), suspend and resume, kernel requests after the start, and starts that fail leaving the function as it was.
#include <stdio.h>
#include "FakeIntelIclBoard.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclInstance.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

using namespace hardware;
using namespace hardware::intel_icl;
using drivertest::FakeIntelIclBoard;
using drivertest::FakeIntelIclPci;

namespace {

struct Host {
  driver::DriverRegistry registry;
  driver::DriverHost host;
  explicit Host(const driver::DriverServices& services) : host(registry, services) { register_intel_icl(registry); }
};

IntelIclInstance* as_icl(driver::IDriverInstance* instance) { return static_cast<IntelIclInstance*>(instance); }

}  // namespace

static void test_registration() {
  driver::DriverRegistry registry;
  register_intel_icl(registry);
  CHECK(registry.count() == 1 && registry.by_name("intel-icl") != nullptr);
  CHECK(registry.by_name("intel-icl")->kind == driver::DriverKind::Gpu);
  for (const driver::PciMatch& m : pci_matches()) {
    PciDeviceInfo info{{0, 2, 0}, 0x8086, m.device, 0x03, 0x00, 0x00};
    CHECK(static_cast<bool>(registry.match_pci(info)));
  }
  CHECK(!registry.match_pci(PciDeviceInfo{{0, 2, 0}, 0x8086, 0x9A49, 0x03, 0, 0}));   // Tiger Lake: another unit
  CHECK(!registry.match_pci(PciDeviceInfo{{0, 2, 0}, 0x10DE, 0x8A52, 0x03, 0, 0}));
}

static void test_pci_helpers() {
  FakeIntelIclPci pci(0x8A52, 7, 0xA0000000ull, 256ull << 20, 0x02C0, 0x7B800001ull);
  IntelIclPciConfig config(pci, FakeIntelIclPci::kFunction);
  uint64_t bytes = 0, base = 0;
  CHECK(pci_memory_bar_base(config, 0, &base) && base == 0xA0000000ull);
  pci.set(0x04, pci.get(0x04) | 2u);   // the firmware left memory decoding on
  CHECK(pci_memory_bar_size(config, 0, &bytes) && bytes == 16ull << 20);
  CHECK(pci_memory_bar_size(config, 2, &bytes) && bytes == 256ull << 20);
  // The BAR and the decoding came back as they were.
  CHECK(pci.memory_bar(FakeIntelIclPci::kFunction, 0) == 0xA0000000ull && (pci.command() & 2u) == 2u);
  // The command register: memory and bus master on, the status half (read-only here) never written as anything but 0.
  uint16_t previous = 0;
  pci.set(0x04, 0x00100000u);
  CHECK(pci_enable_device(config, &previous) && previous == 0 && (pci.command() & 6u) == 6u);
  for (const auto& [offset, value] : pci.writes)
    if (offset == 0x04) CHECK((value >> 16) == 0);
  pci_restore_command(config, previous);
  CHECK(pci.command() == 0 && (pci.get(0x04) >> 16) == 0x0010);
  // Decoding that never switches on.
  pci.command_mask = 0;
  CHECK(!pci_enable_device(config, &previous));
  pci.command_mask = 0xFFFF;
  // A function that answers all-ones has no BARs.
  pci.dead = true;
  CHECK(!pci_memory_bar_size(config, 0, &bytes));
  pci.dead = false;
  // An unimplemented BAR (no address bit sticks).
  pci.set(0x20, 0);
  CHECK(!pci_memory_bar_size(config, 4, &bytes));
  // x86 MSI addresses: 0xFEE00000 with the 8-bit destination.
  uint64_t address = 0;
  CHECK(msi_address(0, &address) && address == 0xFEE00000ull);
  CHECK(msi_address(0x2A, &address) && address == 0xFEE2A000ull);
  CHECK(!msi_address(256, &address));
  // The MSI capability: programmed and cleared.
  {
    IntelIclMsi msi(pci, FakeIntelIclPci::kFunction, 3);
    CHECK(msi.program_message(0x41) && msi.enabled());
    CHECK((pci.msi_control() & 1u) == 1u && pci.get(FakeIntelIclPci::kMsi + 4) == 0xFEE03000u && pci.get(FakeIntelIclPci::kMsi + 12) == 0x41);
    CHECK(!msi.program_message(0x100));
  }
  CHECK((pci.msi_control() & 1u) == 0);   // the destructor turned it off
  IntelIclMsi far(pci, FakeIntelIclPci::kFunction, 300);
  CHECK(!far.program_message(0x41) && (pci.msi_control() & 1u) == 0);
}

// One start, requests, suspend/resume, stop. `lines`: interrupt lines to lend (null: polling); then the instance is built directly so
// that the message goes to core 0 (the host's core_hardware_id() has no answer, and the DriverHost path polls).
static void check_start(uint16_t id, drivertest::FakeInterruptLines* lines) {
  FakeIntelIclBoard b(id, 0, 3);
  const uint64_t heap = b.arena.live_heap_allocations(), device = b.arena.live_device_allocations();
  const uint16_t command = b.pci.command();
  {
    driver::DriverServices services = b.services();
    services.interrupts = lines;
    Host host(services);
    driver::DriverBindContext context;
    context.services = services;
    context.pci_device = b.pci.info();
    IntelIclInstance direct(context);
    IntelIclInstance* icl = nullptr;
    if (lines) {
      direct.set_message_destination(0);
      if (direct.start()) icl = &direct;
    } else {
      icl = as_icl(host.host.bind_pci(b.pci.info()));
    }
    CHECK(icl != nullptr);
    if (!icl) return;
    CHECK(icl->status() != nullptr && icl->status()[0] == 'r');
    CHECK(icl->gt() && icl->gt()->running() && icl->device().valid());
    CHECK(icl->message_interrupts() == (lines != nullptr));
    CHECK((b.pci.command() & 6u) == 6u);
    if (lines) {
      CHECK((b.pci.msi_control() & 1u) == 1u && lines->total_attached() == 1);
      CHECK(icl->gt()->interrupts_delivered());
    } else {
      CHECK((b.pci.msi_control() & 1u) == 0 && !icl->gt()->interrupts_delivered());
    }
    IGpuProbe* probe = icl->probe();
    CHECK(probe != nullptr);
    if (probe) {
      CHECK(probe->vram_bytes() == 64ull << 20 && probe->temperature_millicelsius() == -1 && probe->start());
      CHECK(probe->name() != nullptr && probe->name()[0] != '\0');
    }
    // R3: the EU compiler of this device (Gen11; Ice Lake or Elkhart Lake EUs), compiling a fragment and a vertex program.
    gpu::IShaderBackend* shader = icl->shader_backend();
    CHECK(shader != nullptr);
    if (shader) {
      const intel_eu::DeviceTraits traits = eu_device_traits(icl->device());
      CHECK(traits.generation == intel_eu::Generation::Gen11 && !traits.float64);
      CHECK(traits.platform == (icl->device().platform() == IclPlatform::IceLake ? intel_eu::Platform::IceLake : intel_eu::Platform::ElkhartLake));
      CHECK(shader->name() != nullptr && shader->supports(gpu::ShaderBackendStage::Fragment) && shader->supports(gpu::ShaderBackendStage::Vertex));
      CHECK(!shader->supports(gpu::ShaderBackendStage::Geometry));
      gpu::ShaderSource fs;
      fs.stage = gpu::ShaderBackendStage::Fragment;
      fs.text = StringView("FRAG\nDCL OUT[0], COLOR\nIMM[0] FLT32 {1.0, 0.5, 0.25, 0.75}\nMOV OUT[0], IMM[0]\nEND\n");
      gpu::ShaderBinary fs_out(b.arena);
      CHECK(shader->compile(fs, gpu::ShaderOptions(), fs_out) == gpu::ShaderError::None && fs_out.code.size() > 0);
      CHECK(fs_out.metadata.target[intel_eu::shader_target::kGeneration] == static_cast<uint32_t>(intel_eu::Generation::Gen11));
      gpu::ShaderSource vs;
      vs.stage = gpu::ShaderBackendStage::Vertex;
      vs.text = StringView("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n");
      gpu::ShaderBinary vs_out(b.arena);
      CHECK(shader->compile(vs, gpu::ShaderOptions(), vs_out) == gpu::ShaderError::None && vs_out.code.size() > 0);
      // A program that does not parse is reported, not compiled.
      gpu::ShaderSource bad;
      bad.stage = gpu::ShaderBackendStage::Fragment;
      bad.text = StringView("FRAG\nNOT_AN_OPCODE OUT[0]\nEND\n");
      gpu::ShaderBinary bad_out(b.arena);
      CHECK(shader->compile(bad, gpu::ShaderOptions(), bad_out) == gpu::ShaderError::Parse);
    }
    // Kernel requests on the started GT.
    IclRequest r;
    uint64_t fence = 0;
    CHECK(icl->gt()->submit_kernel(IclEngine::Bcs0, r, &fence) == intel_mem::MemStatus::Ok);
    CHECK(icl->gt()->wait(IclEngine::Bcs0, fence, 200'000) == driver::FenceStatus::Done);
    // Sleep and wake: the GGTT is lost meanwhile.
    CHECK(icl->suspend());
    CHECK(icl->probe() == nullptr);
    b.gtt.wipe();
    for (uint32_t i = 0; i < kIclEngineCount; ++i)
      if (b.topology.has(static_cast<IclEngine>(i))) b.engines.reset_pointer(engine_info(static_cast<IclEngine>(i)).base);
    CHECK(icl->resume());
    CHECK(icl->gt()->submit_kernel(IclEngine::Rcs0, r, &fence) == intel_mem::MemStatus::Ok);
    CHECK(icl->gt()->wait(IclEngine::Rcs0, fence, 200'000) == driver::FenceStatus::Done);
    if (lines) {
      // A message the GT did not send is not claimed (no source pending in the master register).
      CHECK(!lines->raise(1000));
    }
    host.host.stop_all();
    direct.stop();
    CHECK(direct.shader_backend() == nullptr);
  }
  CHECK(b.pci.command() == command && (b.pci.msi_control() & 1u) == 0);
  if (lines) CHECK(lines->total_attached() == 0);
  CHECK(b.arena.live_heap_allocations() == heap && b.arena.live_device_allocations() == device);
}

static void test_failed_starts() {
  // No register windows: nothing started, the function as it was.
  {
    FakeIntelIclBoard b(0x8A52, 0, 3);
    b.refuse_windows = true;
    const uint16_t command = b.pci.command();
    Host host(b.services());
    CHECK(host.host.bind_pci(b.pci.info()) == nullptr);
    CHECK(b.pci.command() == command);
  }
  // The GT does not answer: the interrupt line and MSI given back.
  {
    FakeIntelIclBoard b(0x8A52, 0, 3);
    b.gt.regs().set_dead(true);
    drivertest::FakeInterruptLines lines;
    driver::DriverServices services = b.services();
    services.interrupts = &lines;
    const uint64_t heap = b.arena.live_heap_allocations(), device = b.arena.live_device_allocations();
    {
      Host host(services);
      CHECK(host.host.bind_pci(b.pci.info()) == nullptr);
    }
    CHECK(lines.total_attached() == 0 && (b.pci.msi_control() & 1u) == 0 && b.pci.command() == 0);
    CHECK(b.arena.live_heap_allocations() == heap && b.arena.live_device_allocations() == device);
  }
  // The same with a message line attached (direct instance, message to core 0): the start fails after the attach, and the line is
  // detached with the context it was attached with.
  {
    FakeIntelIclBoard b(0x8A52, 0, 3);
    b.gt.regs().set_dead(true);
    drivertest::FakeInterruptLines lines;
    const uint64_t heap = b.arena.live_heap_allocations(), device = b.arena.live_device_allocations();
    {
      driver::DriverBindContext c;
      c.services = b.services();
      c.services.interrupts = &lines;
      c.pci_device = b.pci.info();
      IntelIclInstance instance(c);
      instance.set_message_destination(0);
      CHECK(!instance.start() && instance.gt() == nullptr);
      CHECK(lines.total_attached() == 0 && (b.pci.msi_control() & 1u) == 0 && b.pci.command() == 0);
    }
    CHECK(b.arena.live_heap_allocations() == heap && b.arena.live_device_allocations() == device);
  }
  // A BAR 0 that is not 16 MiB.
  {
    FakeIntelIclBoard b(0x8A52, 0, 3);
    IntelIclInstance instance([&] {
      driver::DriverBindContext c;
      c.services = b.services();
      c.pci_device = b.pci.info();
      return c;
    }());
    b.pci.set(0x10, 0);   // unassigned
    CHECK(!instance.start() && instance.gt() == nullptr);
  }
  // Missing services.
  {
    FakeIntelIclBoard b(0x8A52, 0, 3);
    driver::DriverBindContext c;
    c.services = b.services();
    c.services.pci = nullptr;
    c.pci_device = b.pci.info();
    IntelIclInstance instance(c);
    CHECK(!instance.start());
  }
  // Through DriverHost with interrupt lines: the host has no core to address, so the unit polls.
  {
    FakeIntelIclBoard b(0x8A52, 0, 3);
    drivertest::FakeInterruptLines lines;
    driver::DriverServices services = b.services();
    services.interrupts = &lines;
    Host host(services);
    IntelIclInstance* icl = as_icl(host.host.bind_pci(b.pci.info()));
    CHECK(icl && !icl->message_interrupts() && lines.total_attached() == 0 && (b.pci.msi_control() & 1u) == 0);
    host.host.stop_all();
  }
  // No MSI capability, or the line refused: the unit polls.
  {
    FakeIntelIclBoard b(0x8A52, 0, 3);
    b.pci.no_msi = true;
    drivertest::FakeInterruptLines lines;
    driver::DriverBindContext c;
    c.services = b.services();
    c.services.interrupts = &lines;
    c.pci_device = b.pci.info();
    IntelIclInstance instance(c);
    instance.set_message_destination(0);
    CHECK(instance.start() && !instance.message_interrupts() && lines.total_attached() == 0);
    instance.stop();
    lines.refuse_attach = true;
    b.pci.no_msi = false;
    CHECK(instance.start() && !instance.message_interrupts() && (b.pci.msi_control() & 1u) == 0);
    instance.stop();
  }
}

int main() {
  test_registration();
  test_pci_helpers();
  check_start(0x8A52, nullptr);
  drivertest::FakeInterruptLines lines;
  check_start(0x8A52, &lines);
  check_start(0x4E71, nullptr);   // Jasper Lake
  test_failed_starts();
  if (g_failed) {
    printf("IntelIclInstanceTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("IntelIclInstanceTest: all checks passed\n");
  return 0;
}
