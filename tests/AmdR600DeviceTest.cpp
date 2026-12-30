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

// The R600/R700 driver instance with the GPU behind it (R600R700/AmdR600Device; docs/Hardware/AMD/R600R700.md 4, 7.1, 7.2, 9.1, 12, 13;
// DriverArchitecture.md 3.10, 3.11, 3.14, 4.5), bound through the registry on the made-up board (tests/FakeAmdR600Board.hpp, the UVD
// block of tests/FakeAmdR600Uvd.hpp) with configuration space (tests/FakeAmdR600Pci.hpp: BAR 0 sized, BAR 2 lent) and a mapper that
// maps BAR 0 onto the board's VRAM and the legacy option-ROM shadow onto a made-up ATOM BIOS (tests/FakeAmdR600Bios.hpp):
// - BAR 0 sized with decoding off and the command register put back; the visible VRAM mapped; the BIOS found in the shadow; the
//   sequence driver accelerated over the board's CP and DMA models; UVD running and the codec offered; the status text;
// - suspend and resume through the host: the codec withdrawn while suspended and offered again; stop releases everything;
// - without the BIOS (the shadow not mapped): the sequence driver still runs on the posted card (no UVD: no reference clock), no display;
// - an unposted card without a BIOS: the probe only; BAR 0 without a size; interrupts without MSI (the device polls); MSI through the
//   capability (message address and data, INTx masked, the routine on the message line, all undone at stop), and an APIC id MSI
//   cannot address;
// - pci_memory_bar_bytes on 32- and 64-bit BARs, I/O BARs and absent ones.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdR600Bios.hpp"
#include "FakeAmdR600Board.hpp"
#include "FakeAmdR600Pci.hpp"
#include "FakeAmdR600Uvd.hpp"
#include "FakeInterruptLines.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Device.hpp"
#include "Hardware/RegisterMapper.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBar0 = 0xC000'0000ull;
constexpr uint64_t kMmioBase = 0xFE00'0000ull;

// Maps BAR 0 onto the board's VRAM and the legacy shadow onto the ROM image; anything else is refused.
class FakeMapper final : public IRegisterMapper {
 public:
  FakeMapper(FakeAmdR600Vram& vram, std::vector<uint8_t>& rom) : vram_(vram), rom_(rom) {}
  bool map_registers(uint64_t physical, uint64_t length, MmioRegion* region) override {
    ++maps;
    if (physical == kBar0 && length <= FakeAmdR600Board::kVramBytes) {
      *region = MmioRegion(reinterpret_cast<uintptr_t>(vram_.data()), length);
      return true;
    }
    if (shadow && physical == kLegacyShadow && length <= rom_.size()) {
      *region = MmioRegion(reinterpret_cast<uintptr_t>(rom_.data()), length);
      return true;
    }
    return false;
  }
  bool combine_writes(uint64_t, uint64_t) override {
    ++combines;
    return true;
  }
  bool shadow = true;
  uint32_t maps = 0, combines = 0;

 private:
  FakeAmdR600Vram& vram_;
  std::vector<uint8_t>& rom_;
};

struct Machine {
  explicit Machine(const AmdR600Chip& chip, uint16_t device, bool posted = true)
      : b(chip, posted), model(b.bar, chip.radeon().at_least(Family::RV730)), pci(device), mapper(b.vram, rom) {
    model.resolve = [this](uint64_t a, uint64_t n) { return b.resolve(a, n); };
    // The UPLL acknowledges a control request (15.5: CG_UPLL_FUNC_CNTL 0x7E0 on R6xx, 0x718 on R7xx; UPLL_CTLACK | UPLL_CTLACK2).
    for (uint32_t cntl : {0x7E0u, 0x718u}) {
      b.bar.define(cntl).on_read([](uint64_t v) { return (v & (1u << 3)) ? v | (3u << 30) : v & ~uint64_t{3u << 30}; });
    }
    // The fence interrupts go to whichever sequence driver the instance runs now (a resume may build a new one).
    model.on_trap = [this] { service(); };
    b.cp.on_eop = [this] { service(); };
    b.dma.on_trap = [this] { service(); };
    if (chip.firmware_names().uvd) {
      std::vector<uint8_t> image(0x3000);
      for (size_t i = 0; i < image.size(); ++i) image[i] = static_cast<uint8_t>(i * 29 + 3);
      b.files.push_back({chip.firmware_names().uvd, image});
      b.refresh_source();
    }
    pci.set_bar(AmdR600Chip::kFramebufferBar, kBar0);
    pci.set_bar_size(AmdR600Chip::kFramebufferBar, 256ull << 20);
    pci.set_bar(AmdR600Chip::kRegisterBar, kMmioBase);
    pci.lend(kMmioBase, &b.bar);
    pci.set_command(0x0007);   // I/O, memory, bus master: the boot VGA device
    pci.add_capability(kPciCapabilityPciExpress, 0x58);
    rom = amdr600test::r600_board_image();
    rom.resize(kLegacyShadowBytes, 0);
  }
  void service() {
    if (runtime && runtime->asic()) (void)runtime->asic()->service();
  }
  driver::DriverServices services() {
    driver::DriverServices s;
    s.allocator = &b.arena;
    s.time = &b.time;
    s.pci = &pci;
    s.register_spaces = &pci;
    s.registers = &mapper;
    s.firmware = &b.source;
    return s;
  }
  driver::DriverBindContext context() {
    driver::DriverBindContext c;
    c.services = services();
    c.pci_device = pci.info();
    return c;
  }

  FakeAmdR600Board b;
  FakeAmdR600Uvd model;
  FakeAmdR600Pci pci;
  std::vector<uint8_t> rom;
  FakeMapper mapper;
  AmdR600Runtime* runtime = nullptr;
};

void test_running(const AmdR600Chip& chip, uint16_t device) {
  Machine m(chip, device);
  const uint64_t heap = m.b.arena.live_heap_allocations();
  {
    driver::DriverRegistry registry;
    register_amd_r600(registry);
    driver::DriverHost host(registry, m.services());
    driver::IDriverInstance* instance = host.bind_pci(m.pci.info());
    CHECK(instance != nullptr);
    if (!instance) return;
    AmdR600Device& gpu = *static_cast<AmdR600Device*>(instance);
    m.runtime = &gpu.runtime();
    // 1. BAR 0 sized with decoding off, the command register put back, the visible VRAM (64 MiB of a 256 MiB BAR) mapped.
    CHECK(m.pci.decode_was_off() && m.pci.command() == 0x0007);
    CHECK(gpu.memory().visible_bytes == FakeAmdR600Board::kVramBytes && m.mapper.combines >= 1);
    // 2. The BIOS from the shadow; 3. the sequence driver over it, accelerated, UVD running.
    CHECK(gpu.display_stack().opened() && gpu.display_stack().bios_source() != amd_radeon::BiosSource::None);
    CHECK(gpu.runtime().running() && gpu.runtime().asic()->accelerated() && gpu.runtime().asic()->uvd_running());
    CHECK(gpu.runtime().bios().crystal_10khz == 2700 && gpu.runtime().bios().boot_sclk_10khz == 50000);
    // The board has no monitor: no screen; the status says the GPU runs.
    CHECK(gpu.display_status() == AmdR600DisplayStatus::NoMonitor && instance->display() == nullptr);
    CHECK(strcmp(instance->status(), "running; no display") == 0);
    CHECK(instance->video_codec() != nullptr && instance->video_codec() == gpu.runtime().video_codec());
    CHECK(instance->probe() != nullptr && instance->probe()->vram_bytes() == FakeAmdR600Board::kVramBytes);
    CHECK(!gpu.interrupt_attached());   // no interrupt service: the device polls
    gpu.poll();
    // F8b: the 3D device over the GFX ring, built at the first call. A pass that clears a target goes through the real backend: GTT
    // blocks bound in the GART, the IB scheduled on the GFX ring, run by the CP model (which resolves every address it is given) and
    // its fence waited for.
    graphics::IGraphicsDevice* gd = instance->graphics_device();
    CHECK(gd != nullptr && instance->graphics_device() == gd);
    graphics::IImage* target = nullptr;
    graphics::ICommandBuffer* commands = nullptr;
    if (gd) {
      CHECK(gd->info().accelerated && gd->info().kind == graphics::DeviceKind::Gpu);
      graphics::ImageDesc desc;
      desc.extent = graphics::Extent2D{16, 16};
      target = gd->create_image(desc);
      commands = gd->create_command_buffer();
      CHECK(target != nullptr && commands != nullptr);
      if (target && commands) {
        commands->begin();
        graphics::RenderPassBegin pass;
        pass.color = target;
        commands->begin_render_pass(pass);
        commands->end_render_pass();
        CHECK(commands->end());
        const uint32_t ibs = m.b.cp.ibs(), bad = m.b.cp.bad_addresses();
        CHECK(gd->submit(commands));
        CHECK(m.b.cp.ibs() == ibs + 1 && m.b.cp.bad_addresses() == bad);
      }
      CHECK(!gd->present(target));   // no screen (no monitor)
    }
    // Suspend and resume through the host: the codec and the 3D device go away while suspended and come back.
    CHECK(host.suspend_all() == 1);
    CHECK(strcmp(instance->status(), "suspended") == 0 && instance->video_codec() == nullptr);
    CHECK(gpu.runtime().asic()->suspended() && instance->graphics_device() == nullptr);
    if (gd && commands) CHECK(!gd->submit(commands));   // a client that kept the pointer: not running
    CHECK(host.resume_all() == 1 && host.instance(0) == instance);
    CHECK(gpu.runtime().running() && !gpu.runtime().asic()->suspended() && instance->video_codec() != nullptr);
    CHECK(instance->graphics_device() == gd);
    if (gd && commands) {
      const uint32_t ibs = m.b.cp.ibs();
      CHECK(gd->submit(commands) && m.b.cp.ibs() == ibs + 1);
    }
    CHECK(strcmp(instance->status(), "running; no display") == 0);
    m.runtime = nullptr;
    host.stop_all();
  }
  CHECK(m.b.arena.live_heap_allocations() == heap);
}

void test_without_bios() {
  Machine m(AmdR600Chip::for_tests(Family::RV670, 0x9501), 0x9501);
  m.mapper.shadow = false;
  AmdR600Device gpu(m.context());
  CHECK(gpu.start());
  m.runtime = &gpu.runtime();
  CHECK(!gpu.display_stack().opened() && gpu.display_status() == AmdR600DisplayStatus::NoBios);
  // No FirmwareInfo, no reference clock: the UVD clocks cannot be worked out, so UVD stays off (no codec) while the rest runs.
  CHECK(gpu.runtime().running() && gpu.runtime().asic()->accelerated() && gpu.video_codec() == nullptr);
  CHECK(gpu.runtime().asic()->uvd_status() == AmdR600UvdStatus::ClockFailed);
  CHECK(gpu.runtime().bios().crystal_10khz == 0 && strcmp(gpu.status(), "running; no display") == 0);
  // Resume without a BIOS: the posted card (CONFIG_MEMSIZE still set) comes back without a post.
  CHECK(gpu.suspend() && gpu.resume() && gpu.runtime().running() && gpu.runtime().asic()->accelerated());
  CHECK(gpu.graphics_device() != nullptr);
  m.runtime = nullptr;
  gpu.stop();
  CHECK(gpu.video_codec() == nullptr && gpu.probe() == nullptr && gpu.graphics_device() == nullptr);
}

void test_failures() {
  {  // An unposted card and no BIOS: the probe only.
    Machine m(AmdR600Chip::for_tests(Family::RV770, 0x9440), 0x9440, false);
    m.b.bar.poke(r6::kConfigMemsize, 0);
    m.mapper.shadow = false;
    AmdR600Device gpu(m.context());
    CHECK(!gpu.start());   // CONFIG_MEMSIZE 0: the probe itself refuses the card (not answering)
  }
  {  // BAR 0 with no size: no display, no GPU, the probe works.
    Machine m(AmdR600Chip::for_tests(Family::RV770, 0x9440), 0x9440);
    driver::DriverBindContext c = m.context();
    FakeAmdR600Pci bare(0x9440);
    bare.set_bar(AmdR600Chip::kFramebufferBar, kBar0);
    bare.set_bar(AmdR600Chip::kRegisterBar, kMmioBase);
    bare.lend(kMmioBase, &m.b.bar);
    c.services.pci = &bare;
    c.services.register_spaces = &bare;
    c.pci_device = bare.info();
    AmdR600Device gpu(c);
    CHECK(gpu.start() && strcmp(gpu.status(), "identified; no display: BAR 0 has no size") == 0);
    CHECK(gpu.probe() != nullptr && gpu.video_codec() == nullptr && !gpu.runtime().running() && gpu.graphics_device() == nullptr);
    gpu.stop();
  }
  {  // An MSI capability (64-bit message address): the message goes to the given APIC id with the line's vector, INTx is masked, the
     // routine is attached to the message line; an interrupt with an empty IH ring is not the device's. Stop takes it all back.
    Machine m(AmdR600Chip::for_tests(Family::RV770, 0x9440), 0x9440);
    constexpr uint16_t kMsi = 0x80;
    m.pci.add_capability(0x05, kMsi);
    m.pci.poke(kMsi, (m.pci.read32(m.pci.info().address, kMsi) & 0xFFFFu) | 0x0080u << 16);   // 64-bit capable
    FakeInterruptLines lines;
    driver::DriverBindContext c = m.context();
    c.services.interrupts = &lines;
    AmdR600Device gpu(c);
    gpu.set_message_destination(3);
    CHECK(gpu.start());
    m.runtime = &gpu.runtime();
    CHECK(gpu.runtime().running() && gpu.interrupt_attached());
    const PciAddress at = m.pci.info().address;
    CHECK(((m.pci.read32(at, kMsi) >> 16) & 1) == 1 && ((m.pci.read32(at, kMsi) >> 20) & 7) == 0);   // on, one vector
    CHECK(m.pci.read32(at, kMsi + 4) == (0xFEE00000u | 3u << 12) && m.pci.read32(at, kMsi + 8) == 0);
    CHECK(m.pci.read32(at, kMsi + 12) == 0x40);                    // the first message line's vector
    CHECK((m.pci.read32(at, 0x04) & (1u << 10)) != 0);             // INTx disabled
    CHECK(lines.attached(1000) == 1 && lines.total_attached() == 1);
    CHECK(!lines.raise(1000) && lines.raised(1000) == 1 && lines.unhandled(1000) == 1);
    m.runtime = nullptr;
    gpu.stop();
    CHECK(lines.total_attached() == 0 && ((m.pci.read32(at, kMsi) >> 16) & 1) == 0);
  }
  {  // An APIC id an xAPIC message cannot carry (above 255): no MSI, the device polls.
    Machine m(AmdR600Chip::for_tests(Family::RV770, 0x9440), 0x9440);
    m.pci.add_capability(0x05, 0x80);
    FakeInterruptLines lines;
    driver::DriverBindContext c = m.context();
    c.services.interrupts = &lines;
    AmdR600Device gpu(c);
    gpu.set_message_destination(256);
    CHECK(gpu.start());
    m.runtime = &gpu.runtime();
    CHECK(gpu.runtime().running() && !gpu.interrupt_attached() && lines.total_attached() == 0);
    m.runtime = nullptr;
    gpu.stop();
  }
  {  // An interrupt service whose function has no MSI capability: the device polls, nothing attached.
    Machine m(AmdR600Chip::for_tests(Family::RV670, 0x9501), 0x9501);
    FakeInterruptLines lines;
    driver::DriverBindContext c = m.context();
    c.services.interrupts = &lines;
    AmdR600Device gpu(c);
    CHECK(gpu.start());
    m.runtime = &gpu.runtime();
    CHECK(gpu.runtime().running() && !gpu.interrupt_attached());
    m.runtime = nullptr;
    gpu.stop();
  }
}

void test_bar_sizing() {
  FakeAmdR600Pci pci(0x9440);
  pci.set_bar(0, 0xD000'0000ull);
  pci.set_bar_size(0, 256ull << 20, true);
  pci.set_bar(2, 0xFE00'0000ull);
  pci.set_bar_size(2, 64u << 10, false);
  pci.set_command(0x0006);
  CHECK(pci_memory_bar_bytes(pci, pci.info().address, 0) == (256ull << 20));
  CHECK(pci_memory_bar_bytes(pci, pci.info().address, 2) == (64u << 10));
  CHECK(pci.command() == 0x0006 && pci.decode_was_off());
  // The BARs read their base again afterwards.
  CHECK((pci.read32(pci.info().address, 0x10) & ~0xFu) == 0xD000'0000u && pci.read32(pci.info().address, 0x14) == 0);
  CHECK((pci.read32(pci.info().address, 0x18) & ~0xFu) == 0xFE00'0000u);
  CHECK(pci_memory_bar_bytes(pci, pci.info().address, 4) == 0);   // not there
  CHECK(pci_memory_bar_bytes(pci, pci.info().address, 6) == 0);
  CHECK(visible_vram(256ull << 20, 512ull << 20) == (256ull << 20) && visible_vram(256ull << 20, 64ull << 20) == (64ull << 20));
}

}  // namespace

int main() {
  test_running(AmdR600Chip::for_tests(Family::RV670, 0x9501), 0x9501);
  test_running(AmdR600Chip::for_tests(Family::RV770, 0x9440), 0x9440);
  test_without_bios();
  test_failures();
  test_bar_sizing();
  if (g_failed) {
    printf("AmdR600DeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600DeviceTest: all passed\n");
  return 0;
}
