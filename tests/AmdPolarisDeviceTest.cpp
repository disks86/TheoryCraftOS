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
// Host test of the whole device (docs/Hardware/AMD/VolcanicIslandsPolaris.md 4, 7.0, 7.1, 15.5 to 15.7, 16.1, 18) through
// IDriverInstance: BAR 0 / 2 / 5 mapped, the firmware read before anything is written, the video BIOS read from the ROM, the reset on init
// when the SMC already runs (the configuration reset of 15.6) followed by ASIC_Init, the Polaris 10 regulator writes on the boards that need
// them, bus mastering, MSI (or polling without a capability), the engines up, suspend / resume / stop, and the failures: a missing image
// (named in the status), no ROM, no doorbell BAR, an engine step that fails (everything given back).
#include <stdio.h>
#include <atomic>
#include <string.h>
#include <map>
#include <mutex>
#include "FakeAmdPolarisBoard.hpp"
#include "FakeAmdPolarisScene.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGfxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisPackets.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisBaco.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisDevice.hpp"

using namespace hardware;
using namespace hardware::amd_polaris;
using namespace fakepolaris;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kVramBase = 0xC0000000, kDoorbellBase = 0xD0000000, kRegisterBase = 0xE0000000;
constexpr uint16_t kMsiCapability = 0x50;

// One function's configuration space: identification, three BARs, an MSI capability (64-bit) unless `no_msi`.
class FakePci final : public IPciBus {
 public:
  const char* name() const override { return "fake polaris pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t index, PciDeviceInfo* out) const override {
    if (index != 0) return false;
    *out = info;
    return true;
  }
  uint32_t read32(PciAddress, uint16_t offset) const override {
    std::lock_guard<std::mutex> g(m_);
    if (offset == 0x08) return 0x03000000u | revision;
    if (offset == 0x2C) return subsystem;
    if (offset == kMsiCapability && !no_msi) return (config_[offset] & 0xFFFF0000u) | (1u << 23) | 0x05;
    const auto found = config_.find(offset);
    return found == config_.end() ? 0 : found->second;
  }
  void write32(PciAddress, uint16_t offset, uint32_t value) const override {
    std::lock_guard<std::mutex> g(m_);
    config_[offset] = value;
    writes_.push_back({offset, value});
  }
  uint64_t memory_bar(PciAddress, uint8_t index) const override {
    if (index == kFramebufferBar) return kVramBase;
    if (index == kDoorbellBar) return no_doorbells ? 0 : kDoorbellBase;
    if (index == kRegisterBar) return kRegisterBase;
    return 0;
  }
  uint16_t find_capability(PciAddress, uint8_t id) const override { return id == 0x05 && !no_msi ? kMsiCapability : 0; }

  uint32_t config(uint16_t offset) const {
    std::lock_guard<std::mutex> g(m_);
    const auto found = config_.find(offset);
    return found == config_.end() ? 0 : found->second;
  }
  bool written(uint16_t offset, uint32_t value) const {
    std::lock_guard<std::mutex> g(m_);
    for (const auto& w : writes_) if (w.first == offset && w.second == value) return true;
    return false;
  }

  PciDeviceInfo info{{3, 0, 0}, 0x1002, 0x67DF, 0x03, 0x00, 0x00};
  uint8_t revision = 0xE7;
  uint32_t subsystem = 0x0B361458;
  bool no_msi = false, no_doorbells = false;

 private:
  mutable std::mutex m_;
  mutable std::map<uint16_t, uint32_t> config_;
  mutable std::vector<std::pair<uint16_t, uint32_t>> writes_;
};

class Spaces final : public driver::IRegisterSpaceSource {
 public:
  Spaces(driver::IRegisterSpace& registers, driver::IRegisterSpace& doorbells, driver::IRegisterSpace& vram)
      : registers_(registers), doorbells_(doorbells), vram_(vram) {}
  driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    if (physical == kRegisterBase && bytes <= 0x40000) return &registers_;
    if (physical == kDoorbellBase && bytes <= kDoorbellWindowBytes) return &doorbells_;
    if (physical == kVramBase) {
      vram_bytes = bytes;
      return &vram_;
    }
    return nullptr;
  }
  uint64_t vram_bytes = 0;

 private:
  driver::IRegisterSpace& registers_;
  driver::IRegisterSpace& doorbells_;
  driver::IRegisterSpace& vram_;
};

struct Rig {
  Rig() : spaces(bar, doorbells, vram) {
    gpu.poke(reg::kConfigMemsize, 8192);              // 8 GiB
    gpu.poke(reg::kPcieEfuse4, 0x10000000);           // rev_id 1
    gpu.poke(reg::kMcArbRamcfg, 1u << 8);
    gpu.poke(reg::kMcSharedChmap, 3u << 12);
    set_bios(polaris10_bios());
    context.services.allocator = &arena;
    context.services.time = &time;
    context.services.pci = &pci;
    context.services.register_spaces = &spaces;
    context.services.firmware = &files;
    context.services.interrupts = &lines;
    context.pci_device = pci.info;
  }
  // The device under test; the CP and SDMA models translate through its GART.
  UniquePointer<driver::IDriverInstance> make() {
    UniquePointer<driver::IDriverInstance> instance = create_amd_polaris(context);
    if (instance) {
      AmdPolarisDevice* device = static_cast<AmdPolarisDevice*>(instance.get());
      DeviceOptions options;
      options.msi_destination = 0;
      options.engine.num_kcq = 2;
      device->set_options(options);
      hw.gart_of = [device] {
        AmdPolarisEngines* engines = device->engines();
        return engines ? engines->gart() : nullptr;
      };
    }
    return instance;
  }
  BoardHardware hw;
  FakeAmdPolarisGpu& gpu = hw.gpu;
  FakeAmdPolarisCpBar& bar = hw.bar;
  Doorbells& doorbells = hw.doorbells;
  FakeAmdPolarisVram& vram = hw.vram;
  drivertest::FakeDriverTime& time = hw.time;
  drivertest::DmaArena& arena = hw.arena;
  Files& files = hw.files;
  void set_bios(const std::vector<uint8_t>& image) { hw.set_bios(image); }
  FakePci pci;
  Spaces spaces;
  drivertest::FakeInterruptLines lines;
  driver::DriverBindContext context;
};

AmdPolarisDevice* device_of(UniquePointer<driver::IDriverInstance>& instance) { return static_cast<AmdPolarisDevice*>(instance.get()); }

void test_start_and_power() {
  Rig rig;
  UniquePointer<driver::IDriverInstance> instance = rig.make();
  CHECK(static_cast<bool>(instance));
  if (!instance) return;
  const bool started = instance->start();
  if (!started) printf("start: %s\n", instance->status());
  CHECK(started);
  CHECK(strcmp(instance->status(), "running") == 0);
  AmdPolarisDevice* device = device_of(instance);
  const DeviceFacts& facts = device->facts();
  // 7.0 step 3: the SMC ran, so the configuration reset of 15.6 went first, then ASIC_Init (forced).
  CHECK(facts.reset_reason == ResetReason::SmcRunning);
  CHECK(rig.pci.written(kPciConfigReset, kPciConfigResetValue));
  CHECK(facts.posted_by_driver);
  CHECK_EQ(rig.gpu.peek(0x3A5), 0x1234);
  // The E7 board needs no regulator writes.
  CHECK_EQ(rig.gpu.peek(0x3A6), 0);
  // 4: memory decoding and bus mastering on; MSI programmed to the APIC and enabled.
  CHECK_EQ(rig.pci.config(kPciCommand) & 6u, 6u);
  CHECK(device->interrupt_attached());
  CHECK_EQ(rig.pci.config(kMsiCapability + 4), 0xFEE00000u);
  CHECK((rig.pci.config(kMsiCapability) >> 16) & 1u);
  // The VRAM window is capped at 256 MiB (BAR 0's size is not known: R2).
  CHECK_EQ(rig.spaces.vram_bytes, kVramWindowMaxBytes);
  // The engines run: the kernel block sits at the top of the window.
  AmdPolarisEngines* engines = device->engines();
  CHECK(engines != nullptr && engines->running());
  CHECK(rig.hw.gart_on() && rig.hw.ih_on());
  CHECK_EQ(rig.hw.cp.mapped().size(), 2);
  // A message with nothing in the IH ring: the routine says "not mine", and poll() finds nothing.
  CHECK_EQ(device->poll(), 0);
  // 15.7.
  CHECK(instance->suspend());
  CHECK(strcmp(instance->status(), "suspended") == 0);
  CHECK(!rig.hw.gart_on() && !rig.hw.ih_on());
  const bool resumed = instance->resume();
  if (!resumed) printf("resume: %s\n", instance->status());
  CHECK(resumed);
  CHECK(strcmp(instance->status(), "running") == 0);
  CHECK(rig.hw.gart_on() && rig.hw.ih_on());
  // A dead device on resume.
  CHECK(instance->suspend());
  rig.gpu.set_dead(true);
  CHECK(!instance->resume());
  CHECK(strcmp(instance->status(), "not answering") == 0);
  rig.gpu.set_dead(false);
  CHECK(instance->resume());
  // Stop: everything off, the command bits back as they were, every allocation given back.
  instance->stop();
  CHECK(strcmp(instance->status(), "stopped") == 0);
  CHECK(!rig.hw.gart_on() && !rig.hw.ih_on());
  CHECK_EQ(rig.pci.config(kPciCommand) & 6u, 0);
  CHECK(!device->interrupt_attached());
  CHECK_EQ(rig.arena.live_device_allocations(), 0);
  CHECK(instance->probe() == nullptr);
  // And again from the start.
  CHECK(instance->start());
  instance->stop();
}

// Section 12 through the device: the display engine starts after the engines when the board's VBIOS describes a display, stops on
// suspend and comes back on resume; a VBIOS without the display tables leaves the GPU running headless; Topaz has none.
void test_display() {
  {
    Rig rig;   // the standard board: FirmwareInfo without a crystal
    UniquePointer<driver::IDriverInstance> instance = rig.make();
    CHECK(instance && instance->start());
    if (!instance) return;
    AmdPolarisDevice* device = device_of(instance);
    CHECK(strcmp(instance->status(), "running") == 0);
    CHECK(device->display_engine() != nullptr);
    CHECK(device->display_status() == DisplayEngineStatus::NoFirmwareInfo);
    CHECK(!device->display_engine()->started());
    CHECK(instance->display() == nullptr);
    instance->stop();
    CHECK(device->display_engine() == nullptr);
  }
  Rig rig;
  rig.set_bios(polaris10_bios(true, true, true));
  UniquePointer<driver::IDriverInstance> instance = rig.make();
  CHECK(static_cast<bool>(instance));
  if (!instance) return;
  AmdPolarisDevice* device = device_of(instance);
  std::atomic<int> heard{0};
  device->set_display_listener([](void* context, const DisplayInterrupt&, bool) { ++*static_cast<std::atomic<int>*>(context); }, &heard);
  CHECK(instance->start());
  CHECK(device->display_status() == DisplayEngineStatus::Done);
  AmdPolarisDisplayEngine* display = device->display_engine();
  CHECK(display != nullptr && display->started());
  if (!display) return;
  const DisplayEngineReport report = display->report();
  CHECK_EQ(report.connectors, 1);
  CHECK_EQ(report.crystal_khz, 27000);
  CHECK_EQ(report.default_dispclk_khz, 700000);
  CHECK_EQ(report.hpd_pins, 1);
  CHECK_EQ((rig.gpu.peek(0x189A) >> 28) & 1, 1);   // HPD1_DC_HPD_CONTROL.DC_HPD_EN (DCE 11.2)
  bool connected = true;
  CHECK(display->connected(0, &connected) == DisplayEngineStatus::Done && !connected);
  // No monitor at the start: headless, the probe stands in (AmdPolarisScreenTest lights the screen).
  CHECK(instance->display() == nullptr);
  CHECK(instance->probe() != nullptr);
  // 15.7: off on suspend, the whole sequence again on resume.
  CHECK(instance->suspend());
  CHECK(!display->started());
  CHECK_EQ((rig.gpu.peek(0x189A) >> 28) & 1, 0);
  CHECK(instance->resume());
  CHECK(device->display_status() == DisplayEngineStatus::Done);
  CHECK(device->display_engine() == display && display->started());
  CHECK_EQ((rig.gpu.peek(0x189A) >> 28) & 1, 1);
  instance->stop();
  CHECK(device->display_engine() == nullptr);
  CHECK_EQ(rig.arena.live_device_allocations(), 0);
}

void test_regulator_board() {
  Rig rig;
  rig.pci.revision = 0xC7;
  rig.pci.subsystem = 0x0B371002;
  rig.hw.smc_running(true);
  UniquePointer<driver::IDriverInstance> instance = rig.make();
  CHECK(instance && instance->start());
  if (!instance) return;
  CHECK(polaris10_regulator_quirk(device_of(instance)->facts().identity));
  // 16.1: the last write is register 0x1F = 0xD0 to slave 0x10 on line id 0x96.
  const uint32_t ps0 = rig.gpu.peek(0x3A6), ps1 = rig.gpu.peek(0x3A7);
  CHECK_EQ((ps0 >> 8) & 0xFF, 0x1F);
  CHECK_EQ((ps0 >> 16) & 0xFFFF, 0xD0);
  CHECK_EQ(ps1 & 0xFFFF0000u, (0x96u << 24) | (0x10u << 16));
  instance->stop();
}

void test_no_msi_and_no_lines() {
  {
    Rig rig;
    rig.pci.no_msi = true;
    UniquePointer<driver::IDriverInstance> instance = rig.make();
    CHECK(instance && instance->start());
    if (!instance) return;
    CHECK(!device_of(instance)->interrupt_attached());   // polled
    CHECK_EQ(device_of(instance)->poll(), 0);
    instance->stop();
  }
  {
    Rig rig;
    rig.context.services.interrupts = nullptr;
    UniquePointer<driver::IDriverInstance> instance = rig.make();
    CHECK(instance && instance->start());
    if (instance) CHECK(!device_of(instance)->interrupt_attached());
  }
  {
    Rig rig;
    rig.lines.message_lines_left = 0;
    UniquePointer<driver::IDriverInstance> instance = rig.make();
    CHECK(instance && instance->start());
    if (instance) CHECK(!device_of(instance)->interrupt_attached());
  }
}

void test_failures() {
  {
    // A missing image: named, and nothing written to the GPU but the probe's SMC index and the MC I/O debug index.
    Rig rig;
    rig.files.files.erase(first_name(Chip::Polaris10, Image::Pfp));
    rig.gpu.clear_log();
    UniquePointer<driver::IDriverInstance> instance = rig.make();
    CHECK(instance && !instance->start());
    if (instance) CHECK(strcmp(instance->status(), "firmware missing: amdgpu/polaris10_pfp_2.bin") == 0);
    for (const FakeAmdPolarisGpu::Write& w : rig.gpu.writes()) CHECK(w.index == reg::kSmcIndIndex11 || w.index == reg::kMcSeqIoDebugIndex);
    CHECK_EQ(rig.pci.config(kPciCommand), 0);
  }
  {
    Rig rig;
    rig.gpu.set_rom({0xFFFFFFFFu});
    UniquePointer<driver::IDriverInstance> instance = rig.make();
    CHECK(instance && !instance->start());
    if (instance) CHECK(strcmp(instance->status(), "no video BIOS") == 0);
  }
  {
    Rig rig;
    rig.set_bios(polaris10_bios(false));
    UniquePointer<driver::IDriverInstance> instance = rig.make();
    CHECK(instance && !instance->start());
    if (instance) CHECK(strcmp(instance->status(), "no GFX info in the video BIOS") == 0);
  }
  {
    Rig rig;
    rig.pci.no_doorbells = true;
    UniquePointer<driver::IDriverInstance> instance = rig.make();
    CHECK(instance && !instance->start());
    if (instance) CHECK(strcmp(instance->status(), "no doorbell BAR") == 0);
  }
  {
    // An engine step fails: the stage is the status, and everything is given back.
    Rig rig;
    rig.hw.load_never_completes = true;
    UniquePointer<driver::IDriverInstance> instance = rig.make();
    CHECK(instance && !instance->start());
    if (instance) CHECK(strcmp(instance->status(), "firmware load") == 0);
    CHECK(!rig.hw.gart_on() && !rig.hw.ih_on());
    CHECK_EQ(rig.arena.live_device_allocations(), 0);
    CHECK_EQ(rig.pci.config(kPciCommand) & 6u, 0);
    if (instance) CHECK(!device_of(instance)->interrupt_attached());
  }
  {
    // ASIC_Init fails (an invalid opcode).
    Rig rig;
    std::vector<uint8_t> bios = polaris10_bios();
    rig.set_bios(bios);
    amdatomtest::ImageBuilder b;
    std::vector<uint8_t> firmware = atom_words({0x00010203, 60000, 175000, 0, 0, 0});
    firmware.resize(68, 0);
    b.data(atomdata::kFirmwareInfo, firmware, 2, 2);
    b.data(atomdata::kGFX_Info, {8, 0, 4, 8, 9, 1, 4, 16}, 2, 1);
    b.command(atomcmd::kASIC_Init, {0xFF}, 0, 64);
    rig.set_bios(b.build());
    UniquePointer<driver::IDriverInstance> instance = rig.make();
    CHECK(instance && !instance->start());
    if (instance) CHECK(strcmp(instance->status(), "ASIC_Init failed") == 0);
  }
  // Out of memory at each allocation: start fails cleanly, then succeeds.
  for (uint32_t n = 0; n < 60; n += 3) {
    Rig rig;
    UniquePointer<driver::IDriverInstance> instance = rig.make();
    if (!instance) continue;
    rig.arena.fail_after(n);
    if (instance->start()) {
      instance->stop();
      break;
    }
    CHECK(!rig.hw.gart_on() && !rig.hw.ih_on());
    CHECK_EQ(rig.arena.live_device_allocations(), 0);
    rig.arena.clear_failures();
    CHECK(instance->start());
    instance->stop();
  }
}

#if defined(AMD_POLARIS_GRAPHICS_DEVICE)
// J1 through the device: graphics_device() over the running engines; a pass that clears a target by CP DMA and draws twice, built
// into one IB that AmdPolarisDeviceQueue runs as a graphics-ring job (10.3) on the CP model: the IB at VMID 0 without PRE_ENB and
// without metadata (a physical function), the fill carried out in the GART memory the CPU reads back, both draws with the colour
// target and primitive registers in effect, the fence awaited. A job whose fence never comes fails the submit, and the next works.
void test_graphics() {
  Rig rig;
  UniquePointer<driver::IDriverInstance> instance = rig.make();
  CHECK(instance && instance->start());
  if (!instance) return;
  graphics::IGraphicsDevice* gd = instance->graphics_device();
  CHECK(gd != nullptr);
  if (gd == nullptr) {
    instance->stop();
    return;
  }
  AmdPolarisGraphicsDevice* polaris = static_cast<AmdPolarisGraphicsDevice*>(gd);
  {
    Scene scene(*gd);
    CHECK(scene.ready());
    rig.hw.cp.clear_draws();
    const uint32_t ibs_before = rig.hw.cp.ibs(), fills_before = rig.hw.cp.dma_fills();
    const bool submitted = scene.submit();
    if (!submitted) printf("  submit: %s at line %u\n", gd_failure_name(polaris->failure()), polaris->last_submit_failure());
    CHECK(submitted);
    CHECK_EQ(rig.hw.cp.unknown_packets(), 0);
    CHECK_EQ(rig.hw.cp.bad_addresses(), 0);
    CHECK_EQ(rig.hw.cp.dma_refused(), 0);
    CHECK_EQ(rig.hw.cp.ibs() - ibs_before, 1);
    CHECK(rig.hw.cp.dma_fills() > fills_before);
    CHECK(scene.cleared());
    // The job: one draw-engine IB at the device's arena address, VMID 0, the IB's length, no PRE_ENB; no metadata.
    const std::vector<FakeAmdPolarisCp::IbRecord> ibs = rig.hw.cp.ib_log();
    CHECK(ibs.size() == 1);
    if (ibs.size() == 1) {
      CHECK(!ibs[0].constant);
      CHECK_EQ(ibs[0].address, polaris->last_job().ib_address);
      CHECK_EQ(ibs[0].control & 0xFFFFF, polaris->last_job().ib_dwords);
      CHECK_EQ((ibs[0].control >> 24) & 0xF, 0);
      CHECK_EQ((ibs[0].control >> 21) & 1, 0);
    }
    CHECK(rig.hw.cp.metadata_writes().empty());
    // Both draws reached the CP with the target bound.
    const std::vector<FakeAmdPolarisCp::Draw> draws = rig.hw.cp.draws();
    CHECK(draws.size() == 2);
    if (draws.size() == 2) {
      CHECK_EQ(draws[0].op, pm4::kOpDrawIndexAuto);
      CHECK_EQ(draws[0].count, 3);
      CHECK_EQ(draws[0].instances, 1);
      CHECK_EQ(draws[1].op, pm4::kOpDrawIndex2);
      CHECK_EQ(draws[1].count, 3);
      CHECK_EQ(draws[1].instances, 1);   // no kFeatureInstancing: the interface's rule is one instance
      CHECK_EQ(draws[1].index_base, polaris->gpu_address(scene.indices));
      CHECK_EQ(draws[1].index_type, 0);   // 16-bit
      for (const FakeAmdPolarisCp::Draw& d : draws) {
        CHECK_EQ(d.regs.at(gfx3d::CB_COLOR0_BASE.kIndex), polaris->gpu_address(scene.target) >> 8);
        CHECK_EQ(d.regs.at(gfx3d::VGT_PRIMITIVE_TYPE.kIndex), 4);   // DI_PT_TRILIST
      }
    }
    // A copy of the target by CP DMA through the GART (11.5), read back by the CPU.
    graphics::ImageDesc desc;
    desc.extent = {kSceneWidth, kSceneHeight};
    desc.format = graphics::Format::B8G8R8A8Unorm;
    desc.usage = graphics::kImageColorAttachment;
    graphics::IImage* copy = gd->create_image(desc);
    CHECK(copy != nullptr && copy->copies_from(*scene.target));
    const uint32_t copies_before = rig.hw.cp.dma_copies();
    CHECK(scene.copy_into(copy));
    CHECK(rig.hw.cp.dma_copies() > copies_before);
    CHECK_EQ(rig.hw.cp.dma_refused(), 0);
    CHECK(scene.cleared(copy));
    gd->destroy_image(copy);
    // A fence that never comes: the submit fails after the queue's wait; the next job signals again.
    rig.hw.cp.drop_fences = true;
    CHECK(!scene.submit());
    CHECK(polaris->failure() == GdFailure::JobFailed);
    rig.hw.cp.drop_fences = false;
    CHECK(scene.submit());
    CHECK(scene.cleared());
    // Suspended (15.7), the engines refuse the job; the resources live in GART memory, whose table survives, and draw again after
    // the resume.
    CHECK(instance->suspend());
    CHECK(instance->graphics_device() == gd);
    CHECK(!scene.submit());
    CHECK(polaris->failure() == GdFailure::JobFailed);
    CHECK(instance->resume());
    CHECK(instance->graphics_device() == gd);
    const bool again = scene.submit();
    if (!again) printf("  after resume: %s at line %u\n", gd_failure_name(polaris->failure()), polaris->last_submit_failure());
    CHECK(again);
    CHECK(scene.cleared());
  }
  // Stop takes the device away with every allocation.
  instance->stop();
  CHECK(instance->graphics_device() == nullptr);
  CHECK_EQ(rig.arena.live_device_allocations(), 0);
}
#endif

}  // namespace

int main() {
#if defined(AMD_POLARIS_GRAPHICS_DEVICE)
  test_graphics();
#endif
  test_start_and_power();
  test_regulator_board();
  test_display();
  test_no_msi_and_no_lines();
  test_failures();
  if (g_failed) {
    printf("AmdPolarisDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdPolarisDeviceTest: all passed\n");
  return 0;
}
