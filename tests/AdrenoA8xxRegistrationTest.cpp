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

// The A8xx unit through the driver registry (AdrenoA8xxRegistration): which nodes it takes (the A8xx chip ids of the catalog, the generic
// "qcom,adreno" only with an A8xx chip id beside it) and which it leaves to the other Adreno units; the instance's start from a device tree of
// section 4 (the GMU through `qcom,gmu`, the three windows, the three lines) with the SoC services from a provider; each refusal's status with
// nothing left on, mapped or attached; submission through the started device; suspend, resume and stop.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeAdrenoA8xxDeviceBoard.hpp"
#include "FakePlatformBus.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegistration.hpp"

using namespace hardware;
using namespace hardware::adreno_a8xx;
using drivertest::FakeAdrenoA8xxDeviceBoard;
using drivertest::FakePlatformBus;
using Kind = driver::PlatformReferenceKind;
namespace cs = hardware::adreno_cs;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGpuBase = 0x03d00000, kGpuBytes = 0x6d000, kGmuBytes = 0x32000, kCxMemBase = 0x03d9e000;
constexpr uint32_t kSmmuPhandle = 0x10, kGmuPhandle = 0x20;

// The board's register models at the node's physical addresses. (The GMU model is 0x30000 bytes, less than the node's 0x32000: the unit reads
// only registers inside it, and the map checks every access against the model's length.)
class Windows final : public driver::IRegisterSpaceSource {
 public:
  explicit Windows(FakeAdrenoA8xxDeviceBoard& board) : board_(board) {}
  driver::IRegisterSpace* open(uint64_t physical, uint64_t) override {
    if (physical == kGpuBase) return &board_.window;
    if (physical == kGpuBase + FakeAdrenoA8xxDeviceBoard::kGmuOffset) return &board_.gmu_window;
    if (physical == kCxMemBase) return &board_.cx_mem;
    return nullptr;
  }
  bool refuse = false;

 private:
  FakeAdrenoA8xxDeviceBoard& board_;
};

class Soc final : public IAdrenoA8xxSoc {
 public:
  explicit Soc(FakeAdrenoA8xxDeviceBoard& board) : board_(board) {}
  bool bind(const driver::PlatformDevice&, const Resources& resources, SocBinding* out) override {
    ++binds;
    seen = resources;
    if (refuse) return false;
    out->soc = board_.soc();
    out->smmu_bank = &board_.bank;
    out->ubwc.major = 5;
    out->ubwc.highest_bank_bit = 16;
    out->coherent_walk = true;
    return true;
  }
  void unbind(const driver::PlatformDevice&) override { ++unbinds; }
  int binds = 0, unbinds = 0;
  bool refuse = false;
  Resources seen;

 private:
  FakeAdrenoA8xxDeviceBoard& board_;
};

struct Rig {
  explicit Rig(const char* compatible = "qcom,adreno-44050001", const char* gmu_compatible = "qcom,adreno-gmu-830.1",
               void (*edit)(driver::PlatformDevice& gpu, driver::PlatformDevice& gmu) = nullptr)
      : board(drivertest::a8xx_chip(Chip::A830)), windows(board), soc(board) {
    gpu = FakePlatformBus::make("gpu@3d00000", compatible);
    (void)gpu.compatible[1].assign("qcom,adreno");
    gpu.compatible_count = 2;
    FakePlatformBus::add_range(gpu, "kgsl_3d0_reg_memory", kGpuBase, kGpuBytes);
    FakePlatformBus::add_range(gpu, "cx_mem", kCxMemBase, 0x2000);
    FakePlatformBus::add_interrupt(gpu, "", FakeAdrenoA8xxDeviceBoard::kGpuIrq);
    FakePlatformBus::add_reference(gpu, Kind::Iommu, "", kSmmuPhandle, {0, 0});
    FakePlatformBus::add_reference(gpu, Kind::Interconnect, "gfx-mem", 0x50);
    gmu = FakePlatformBus::make("gmu@3d68000", gmu_compatible);
    gmu.phandle = kGmuPhandle;
    FakePlatformBus::add_range(gmu, "gmu", kGpuBase + FakeAdrenoA8xxDeviceBoard::kGmuOffset, kGmuBytes);
    FakePlatformBus::add_interrupt(gmu, "hfi", FakeAdrenoA8xxDeviceBoard::kHfiIrq);
    FakePlatformBus::add_interrupt(gmu, "gmu", FakeAdrenoA8xxDeviceBoard::kGmuIrq);
    for (StringView clock : gmu_clock_names(board.chip)) {
      char name[16] = {};
      for (size_t i = 0; i < clock.size() && i < 15; ++i) name[i] = clock.data()[i];
      FakePlatformBus::add_reference(gmu, Kind::Clock, name, 0x40);
    }
    FakePlatformBus::add_reference(gmu, Kind::PowerDomain, "cx", 0x41);
    FakePlatformBus::add_reference(gmu, Kind::PowerDomain, "gx", 0x42);
    FakePlatformBus::add_reference(gmu, Kind::Iommu, "", kSmmuPhandle, {5, 0});
    if (edit) edit(gpu, gmu);
    gpu_index = bus.add(gpu);
    (void)bus.add(gmu);
    bus.set_property(gpu_index, "qcom,gmu", {0, 0, 0, kGmuPhandle});
    services.allocator = &board.arena;
    services.register_spaces = &windows;
    services.time = &board.time;
    services.interrupts = &board.lines;
    services.resources = &board.resources;
    services.firmware = board.source.get();
    services.platform = &bus;
    register_adreno_a8xx(registry);
  }
  UniquePointer<driver::IDriverInstance> create() {
    const driver::PlatformDevice* d = bus.device(gpu_index);
    const driver::DriverRegistry::Match match = registry.match_platform(*d);
    if (!match) return UniquePointer<driver::IDriverInstance>();
    driver::DriverBindContext context;
    context.services = services;
    context.platform_device = d;
    return match.description->create(context);
  }
  bool nothing_left() const {
    return board.arena.live_device_allocations() == 0 && board.arena.live_heap_allocations() <= baseline_heap && board.resources.all_off() &&
           board.gmu_memory.regions.empty() && board.lines.total_attached() == 0;
  }

  FakeAdrenoA8xxDeviceBoard board;
  Windows windows;
  Soc soc;
  FakePlatformBus bus;
  driver::PlatformDevice gpu, gmu;
  uint32_t gpu_index = 0;
  driver::DriverServices services;
  driver::DriverRegistry registry;
  uint64_t baseline_heap = 1;   // the instance object itself
};

void test_matching() {
  for (const char* compatible : {"qcom,adreno-44050001", "qcom,adreno-44070001", "qcom,adreno-44050a01", "qcom,adreno-44010000",
                                 "qcom,adreno-44060000", "qcom,adreno-44041400", "qcom,adreno-44051401"}) {
    Rig rig(compatible);
    CHECK(rig.registry.by_name("adreno-a8xx") != nullptr);
    CHECK(rig.create());
  }
  // Another family's chip id, an A8xx id outside the catalog, no chip id at all: declined (left to the other units).
  CHECK(!Rig("qcom,adreno-43050a01").create());
  CHECK(!Rig("qcom,adreno-44990001").create());
  CHECK(!Rig("qcom,adreno").create());
}

void test_start_stop() {
  Rig rig;
  set_adreno_a8xx_soc(&rig.soc);
  UniquePointer<driver::IDriverInstance> instance = rig.create();
  CHECK(instance);
  if (!instance) return;
  CHECK(strcmp(instance->status(), "not started") == 0);
  AdrenoA8xxDevice* device = adreno_a8xx_device(*instance);
  CHECK(device != nullptr && device->state() == DeviceState::Off);
  // Before start: the probe does not take the GPU, no shader backend.
  CHECK(instance->probe() != nullptr && !instance->probe()->start());
  CHECK(instance->shader_backend() == nullptr && instance->graphics_device() == nullptr);
  // The CP model reads GPU memory through the instance's device.
  rig.board.active = device;
  const bool started = instance->start();
  CHECK(started);
  if (!started) printf("  status: %s\n", instance->status());
  CHECK(device->state() == DeviceState::Running);
  CHECK(rig.soc.binds == 1);
  CHECK(rig.soc.seen.gmu_offset == FakeAdrenoA8xxDeviceBoard::kGmuOffset);
  CHECK(std::string(instance->status()).find("running, 3D device: A830 chip 0x44050001, interrupts") == 0);
  CHECK(instance->start());   // twice: nothing happens
  // The upper interfaces while it runs: the probe (no memory of its own, no sensor) and the Ir3 compiler for the A830.
  IGpuProbe* probe = instance->probe();
  CHECK(probe && strcmp(probe->name(), "A830") == 0 && strcmp(probe->status(), "identified") == 0);
  CHECK(probe && probe->start() && probe->resume() && probe->vram_bytes() == 0 && probe->temperature_millicelsius() == -1);
  CHECK(instance->shader_backend() != nullptr);
  if (instance->shader_backend()) {
    CHECK(strcmp(instance->shader_backend()->name(), "ir3 a8xx") == 0);
    CHECK(instance->shader_backend()->supports(gpu::ShaderBackendStage::Vertex));
  }
  // The 3D device (host builds): offered while the device runs, on its own address space.
  CHECK(instance->graphics_device() != nullptr);
  if (graphics::IGraphicsDevice* gd = instance->graphics_device()) {
    CHECK(strcmp(gd->info().name, "Qualcomm Adreno 8xx") == 0);
    graphics::IBuffer* buffer = gd->create_buffer(4096, graphics::kBufferVertex);
    CHECK(buffer != nullptr);
    gd->destroy_buffer(buffer);
  }
  if (started) {
    const cs::SubmitCmd cmd{0x10000000, 16, cs::CmdType::Buffer};
    SubmitRequest request;
    request.context_seqno = 1;
    request.has_pagetable = true;
    request.ttbr0 = 0x8000'0000;
    request.cmds = ArrayView<const cs::SubmitCmd>(&cmd, 1);
    const SubmitResult result = device->submit(request);
    CHECK(result.status == SubmitStatus::Ok);
    CHECK(device->wait(0, result.fence, 1'000'000) == driver::FenceStatus::Done);
    CHECK(rig.board.lines.attached(FakeAdrenoA8xxDeviceBoard::kGpuIrq) == 1);
    CHECK(rig.board.lines.attached(FakeAdrenoA8xxDeviceBoard::kHfiIrq) == 1);
    CHECK(rig.board.lines.attached(FakeAdrenoA8xxDeviceBoard::kGmuIrq) == 1);
  }
  CHECK(instance->suspend());
  CHECK(strcmp(instance->status(), "suspended") == 0);
  CHECK(rig.board.resources.all_off());
  CHECK(instance->resume());
  CHECK(std::string(instance->status()).find("running: resumed") == 0);
  instance->stop();
  CHECK(strcmp(instance->status(), "stopped") == 0);
  CHECK(instance->shader_backend() == nullptr && instance->graphics_device() == nullptr && !instance->probe()->start());
  CHECK(rig.soc.unbinds == 1);
  CHECK(rig.nothing_left());
  CHECK(device->state() == DeviceState::Off);
  CHECK(instance->suspend() && instance->resume());   // not started: nothing to do
  rig.board.active = nullptr;
  instance.reset();
  set_adreno_a8xx_soc(nullptr);
}

void test_shader_backend_table() {
  drivertest::DmaArena arena(1u << 20);
  // The ids the Ir3 table lists (with the slice nibble on GEN2), and those it does not.
  CHECK(make_a8xx_shader_backend(arena, 0x44050001));   // A830
  CHECK(make_a8xx_shader_backend(arena, 0x44010000));   // A810
  CHECK(make_a8xx_shader_backend(arena, 0x44050a31));   // A840, 3 slices
  CHECK(make_a8xx_shader_backend(arena, 0x44070041));   // X2-90, 4 slices
  CHECK(!make_a8xx_shader_backend(arena, 0x44041400));  // A845: not in the Ir3 table (status file)
  CHECK(!make_a8xx_shader_backend(arena, 0x07030001));  // an A730: not an A8xx
  arena.fail_after(0);
  CHECK(!make_a8xx_shader_backend(arena, 0x44050001));
  arena.fail_after(~0u);
}

void test_refusals() {
  struct Case {
    std::string status;
    void (*edit)(driver::PlatformDevice& gpu, driver::PlatformDevice& gmu);
    void (*prepare)(Rig& rig);
  };
  const Case cases[] = {
      {"no SoC services (GMU memory, GPU context bank, cmd-db, OPP tables): the SoC support unit has not installed them", nullptr,
       [](Rig&) { set_adreno_a8xx_soc(nullptr); }},
      {"the SoC has no services for this GPU", nullptr, [](Rig& r) { r.soc.refuse = true; }},
      {"no platform bus to find the GMU node (qcom,gmu)", nullptr, [](Rig& r) { r.services.platform = nullptr; }},
      {"no clock and power control for the GMU's clocks and power domains", nullptr, [](Rig& r) { r.services.resources = nullptr; }},
      {"no firmware source for the SQE and GMU images", nullptr, [](Rig& r) { r.services.firmware = nullptr; }},
      {"a register window (GPU, GMU or CX_MEM) could not be mapped", nullptr, [](Rig& r) { r.services.register_spaces = nullptr; }},
      {resource_status_name(ResourceStatus::NotA8xxGmu),
       [](driver::PlatformDevice&, driver::PlatformDevice& gmu) { (void)gmu.compatible[0].assign("qcom,adreno-gmu-750.1"); }, nullptr},
      {resource_status_name(ResourceStatus::GpuRegionTooSmall),
       [](driver::PlatformDevice& gpu, driver::PlatformDevice&) { gpu.ranges[0].bytes = 0x10000; }, nullptr},
      {std::string("start failed: ") + device_step_name(DeviceStep::Firmware), nullptr, [](Rig& r) {
         static hardware::driver::MemoryFirmwareSource none{ArrayView<const hardware::driver::MemoryFirmwareSource::Image>{}};
         r.services.firmware = &none;
       }},
      {std::string("start failed: ") + device_step_name(DeviceStep::Gmu), nullptr, [](Rig& r) { r.board.gmu_memory.fail_at = 0; }},
      {std::string("start failed: ") + device_step_name(DeviceStep::Resume), nullptr, [](Rig& r) { r.board.firmware.boots = false; }},
  };
  for (const Case& c : cases) {
    Rig rig("qcom,adreno-44050001", "qcom,adreno-gmu-830.1", c.edit);
    set_adreno_a8xx_soc(&rig.soc);
    if (c.prepare) c.prepare(rig);
    UniquePointer<driver::IDriverInstance> instance = rig.create();
    CHECK(instance);
    if (!instance) continue;
    rig.board.active = adreno_a8xx_device(*instance);
    CHECK(!instance->start());
    if (std::string(instance->status()).find(c.status) != 0) {
      printf("FAILED: status \"%s\", expected \"%s\"\n", instance->status(), c.status.c_str());
      ++g_failed;
    }
    CHECK(rig.soc.binds == rig.soc.unbinds || rig.soc.refuse);
    CHECK(adreno_a8xx_device(*instance)->state() == DeviceState::Off);
    CHECK(rig.nothing_left());
    instance.reset();
    set_adreno_a8xx_soc(nullptr);
  }
}

}  // namespace

int main() {
  test_matching();
  test_start_stop();
  test_shader_backend_table();
  test_refusals();
  if (g_failed) {
    printf("AdrenoA8xxRegistrationTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA8xxRegistrationTest: all passed\n");
  return 0;
}
