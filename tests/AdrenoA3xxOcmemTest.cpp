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

// Host test of GMEM from OCMEM (AdrenoA3xxOcmem) against docs/Hardware/Qualcomm/AdrenoA3xx.md 9.5 and 7 steps 2 and 4, on the OCMEM model: the
// HW_VERSION / HW_PROFILE decoding, the region and macro layout (MSM8974 three regions of four 128 KB macros, MSM8226 one, a half-size last region),
// the allocation sequence (core clock at its minimum rate, core and iface on, REGION_MODE_CTL, every PSGSC_CTL, the GFX_MPU window) and what the
// GPU then reaches, freeing, the failures (unknown controller, sizes that are 0, not a multiple of 64 KB or larger than OCMEM, a bad HW_PROFILE, a
// clock failure, a second allocation), every single-bit flip of HW_PROFILE, and the unit through the registry: an A330 node with its `sram`
// reference gets RB_GMEM_BASE_ADDR 0 and GMEM, an A330 without OCMEM runs with "no GMEM" in its status.
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeAdrenoA3xxOcmem.hpp"
#include "FakeAdrenoA3xxRig.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxOcmem.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegistration.hpp"

using namespace hardware;
using namespace hardware::adreno_a3xx;
using drivertest::FakeAdrenoA3xxOcmem;
using drivertest::FakePlatformBus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t KB = 1024;

void test_decoding() {
  const OcmemVersion v = decode_ocmem_version(0x1002000a);
  CHECK(v.major == 1 && v.minor == 2 && v.step == 0xa);
  const OcmemProfile p = decode_ocmem_profile(drivertest::profile_value(8, 12, true, true));
  CHECK(p.ports == 8 && p.macros == 12 && p.last_region_half && p.interleaved);
  const OcmemProfile q = decode_ocmem_profile(0xfffc0000u | drivertest::profile_value(2, 1));   // bits above 17 ignored
  CHECK(q.ports == 2 && q.macros == 1 && !q.last_region_half && !q.interleaved);
}

void test_layout() {
  OcmemLayout layout;
  CHECK(ocmem_layout(decode_ocmem_profile(drivertest::profile_value(8, 12)), 3, &layout));
  CHECK(layout.region_count == 3 && layout.bytes() == 1536 * KB);
  CHECK(layout.regions[1].offset == 512 * KB && layout.regions[2].offset == 1024 * KB && layout.regions[2].macro_count == 4);
  CHECK(layout.regions[0].psgsc_ctl() == 0x4444 && layout.region_mode_ctl() == 0);
  // 1 MB for the A330: regions 0 and 1 CORE_ON, region 2 stays off.
  CHECK(ocmem_claim(layout, 1024 * KB));
  CHECK(layout.regions[0].psgsc_ctl() == 0x2222 && layout.regions[1].psgsc_ctl() == 0x2222 && layout.regions[2].psgsc_ctl() == 0x4444);
  // 576 KB: region 0 and the first macro of region 1 (a partly covered macro is turned on).
  OcmemLayout partial;
  CHECK(ocmem_layout(decode_ocmem_profile(drivertest::profile_value(8, 12)), 3, &partial));
  CHECK(ocmem_claim(partial, 576 * KB));
  CHECK(partial.regions[1].psgsc_ctl() == 0x4442);
  ocmem_release(layout);
  CHECK(layout.regions[0].psgsc_ctl() == 0x4444 && layout.regions[1].psgsc_ctl() == 0x4444);
  // A half-size last region: 64 KB macros.
  OcmemLayout half;
  CHECK(ocmem_layout(decode_ocmem_profile(drivertest::profile_value(8, 12, true)), 3, &half));
  CHECK(half.regions[2].macro_bytes == 64 * KB && half.bytes() == 1280 * KB);
  CHECK(ocmem_claim(half, 1152 * KB) && half.regions[2].psgsc_ctl() == 0x4422);
  // MSM8226: one region, one macro.
  OcmemLayout small;
  CHECK(ocmem_layout(decode_ocmem_profile(drivertest::profile_value(2, 1)), 1, &small));
  CHECK(small.bytes() == 128 * KB && ocmem_claim(small, 128 * KB) && small.regions[0].psgsc_ctl() == 0x2);
  // Refused: sizes, ports, region counts.
  CHECK(!ocmem_claim(small, 0) && !ocmem_claim(small, 96 * KB) && !ocmem_claim(small, 192 * KB));
  CHECK(!ocmem_layout(decode_ocmem_profile(drivertest::profile_value(0, 1)), 1, &small));
  CHECK(!ocmem_layout(decode_ocmem_profile(drivertest::profile_value(1, 1)), 1, &small));
  CHECK(!ocmem_layout(decode_ocmem_profile(drivertest::profile_value(10, 1)), 1, &small));
  CHECK(!ocmem_layout(decode_ocmem_profile(drivertest::profile_value(8, 12)), 0, &small));
  CHECK(!ocmem_layout(decode_ocmem_profile(drivertest::profile_value(8, 12)), 4, &small));
}

struct OcmemBench {
  drivertest::EventLog log;
  FakeAdrenoA3xxOcmem model;
  drivertest::FakeResourceControl resources{log};
  driver::PlatformDevice node;
  explicit OcmemBench(bool msm8974) : model(msm8974, &log), node(drivertest::ocmem_node(msm8974)) {}
};

void test_allocate() {
  namespace o = ocmem;
  {
    OcmemBench bench(true);
    AdrenoA3xxOcmem ocmem(bench.model.regs, &bench.resources, bench.node, 0x180000);
    CHECK(ocmem.allocate_gpu(1024 * KB) == AdrenoA3xxOcmem::Error::None);
    CHECK(ocmem.allocated() && ocmem.gpu_bytes() == 1024 * KB && ocmem.gpu_offset() == 0);
    CHECK(ocmem.version().major == 1 && ocmem.profile().ports == 8);
    CHECK(bench.log.in_order({"clock_set_rate sram@fdd00000 core 1", "clock_enable sram@fdd00000 core", "clock_enable sram@fdd00000 iface"}));
    CHECK(bench.model.regs.wrote_exactly({{o::kRegionModeCtl, 0}, {o::kPsgscCtl0, 0x2222}, {o::kPsgscCtl0 + 4, 0x2222}, {o::kPsgscCtl0 + 8, 0x4444},
                                          {o::kGfxMpuStart, 0}, {o::kGfxMpuEnd, 1024 * KB}}));
    CHECK(bench.model.gpu_reaches(1024 * KB) && !bench.model.gpu_reaches(1536 * KB));
    CHECK(ocmem.allocate_gpu(1024 * KB) == AdrenoA3xxOcmem::Error::Busy);
    ocmem.free_gpu();
    CHECK(!ocmem.allocated() && bench.model.all_off() && bench.resources.all_off());
    ocmem.free_gpu();   // nothing
    CHECK(bench.resources.unbalanced == 0);
    // Allocated again, then freed by the destructor.
    CHECK(ocmem.allocate_gpu(512 * KB) == AdrenoA3xxOcmem::Error::None && bench.model.gpu_reaches(512 * KB));
  }
  // MSM8226 with the A305B's 128 KB; clocks left to the firmware without resources; Unsupported counted.
  {
    OcmemBench bench(false);
    AdrenoA3xxOcmem ocmem(bench.model.regs, nullptr, bench.node, 0x20000);
    CHECK(ocmem.allocate_gpu(128 * KB) == AdrenoA3xxOcmem::Error::None && bench.model.gpu_reaches(128 * KB));
    CHECK(bench.model.regs.violations().empty());
  }
  {
    OcmemBench bench(false);
    bench.resources.fail("clock_set_rate", "core", driver::ResourceStatus::Unsupported);
    AdrenoA3xxOcmem ocmem(bench.model.regs, &bench.resources, bench.node, 0x20000);
    CHECK(ocmem.allocate_gpu(128 * KB) == AdrenoA3xxOcmem::Error::None && ocmem.assumed() == 1);
  }
  // Failures leave nothing claimed and the clocks off.
  {
    OcmemBench bench(false);
    AdrenoA3xxOcmem ocmem(bench.model.regs, &bench.resources, bench.node, 0x20000);
    CHECK(ocmem.allocate_gpu(0) == AdrenoA3xxOcmem::Error::BadSize);
    CHECK(ocmem.allocate_gpu(96 * KB) == AdrenoA3xxOcmem::Error::BadSize);
    CHECK(ocmem.allocate_gpu(1024 * KB) == AdrenoA3xxOcmem::Error::TooLarge);   // an A330's GMEM on MSM8226
    bench.resources.fail("clock_enable", "iface", driver::ResourceStatus::Failed);
    CHECK(ocmem.allocate_gpu(128 * KB) == AdrenoA3xxOcmem::Error::Clock && ocmem.clock_status() == driver::ResourceStatus::Failed);
    CHECK(bench.resources.all_off() && !ocmem.allocated());
    bench.model.set_profile(drivertest::profile_value(0, 0));
    CHECK(ocmem.allocate_gpu(128 * KB) == AdrenoA3xxOcmem::Error::BadProfile && bench.resources.all_off());
    CHECK(bench.model.regs.writes_to(o::kGfxMpuEnd).empty());
  }
  {
    // A `mem` window larger than the macros HW_PROFILE reports: TooLarge from the layout.
    OcmemBench bench(false);
    AdrenoA3xxOcmem ocmem(bench.model.regs, &bench.resources, bench.node, 0x40000);
    CHECK(ocmem.allocate_gpu(256 * KB) == AdrenoA3xxOcmem::Error::TooLarge && bench.resources.all_off());
  }
  {
    // Not an OCMEM controller.
    OcmemBench bench(true);
    driver::PlatformDevice other = FakePlatformBus::make("sram@0", "mmio-sram");
    AdrenoA3xxOcmem ocmem(bench.model.regs, &bench.resources, other, 0x180000);
    CHECK(ocmem.allocate_gpu(128 * KB) == AdrenoA3xxOcmem::Error::NotOpen);
    CHECK(std::string(ocmem_error_name(AdrenoA3xxOcmem::Error::NotOpen)) == "unknown OCMEM controller");
  }
  // Every single-bit flip of HW_PROFILE: either a refusal or a claim that the model confirms, never a write past PSGSC_CTL[2].
  for (uint32_t bit = 0; bit < 32; ++bit) {
    OcmemBench bench(true);
    bench.model.set_profile(drivertest::profile_value(8, 12) ^ (1u << bit));
    AdrenoA3xxOcmem ocmem(bench.model.regs, &bench.resources, bench.node, 0x180000);
    const AdrenoA3xxOcmem::Error error = ocmem.allocate_gpu(1024 * KB);
    if (error == AdrenoA3xxOcmem::Error::None) {
      CHECK(bench.model.gpu_reaches(1024 * KB));
    } else {
      CHECK((error == AdrenoA3xxOcmem::Error::BadProfile || error == AdrenoA3xxOcmem::Error::TooLarge) && bench.resources.all_off());
    }
    CHECK(bench.model.regs.violations().empty());
  }
}

// --- Through the registry: an A330 (MSM8974) with its OCMEM.

struct Lender final : driver::IRegisterSpaceSource {
  struct Window {
    driver::IRegisterSpace* space;
    uint64_t base, bytes;
  };
  std::vector<Window> windows;
  driver::IRegisterSpace* open(uint64_t physical, uint64_t length) override {
    for (const Window& w : windows)
      if (physical == w.base && length <= w.bytes) return w.space;
    return nullptr;
  }
};

driver::PlatformDevice a330_node() {
  using driver::PlatformReferenceKind;
  driver::PlatformDevice d = FakePlatformBus::make("adreno@fdb00000", "qcom,adreno-330.1");
  (void)d.compatible[1].assign("qcom,adreno");
  d.compatible_count = 2;
  FakePlatformBus::add_range(d, "kgsl_3d0_reg_memory", 0xfdb00000, 0x10000);
  FakePlatformBus::add_interrupt(d, "kgsl_3d0_irq", drivertest::kA3xxIrq);
  for (const char* clock : {"core", "iface", "mem_iface"}) FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, clock, 1, {1});
  FakePlatformBus::add_reference(d, PlatformReferenceKind::PowerDomain, "", 3);
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Iommu, "", 5);
  return d;
}

std::vector<uint8_t> be32(uint32_t v) { return {uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)}; }
std::vector<uint8_t> opp_450() { return {0x00, 0x06, 0xdd, 0xd0, 0x00, 0x10, 0x05, 0x90}; }   // <450000 kHz, 1050000 uV>

struct A330Bench {
  drivertest::A3xxRig rig;
  FakeAdrenoA3xxOcmem ocmem{true, &rig.log};
  FakePlatformBus bus;
  Lender lender;
  uint32_t gpu_index = 0;

  explicit A330Bench(bool with_ocmem, bool with_sram = true) {
    rig.source.add_family("a330_pm4.fw", "a330_pfp.fw");
    gpu_index = bus.add(a330_node());
    bus.set_property(gpu_index, "operating-points", opp_450());
    if (with_sram) bus.set_property(gpu_index, "sram", be32(drivertest::kOcmemGmemPhandle));   // the controller's GMEM child (not a bus device)
    if (with_ocmem) (void)bus.add(drivertest::ocmem_node(true));
    lender.windows.push_back({&rig.gpu.regs, 0xfdb00000, 0x10000});
    lender.windows.push_back({&ocmem.regs, drivertest::kOcmemCtrlBase, 0x2000});
  }
  driver::DriverBindContext context() {
    driver::DriverBindContext c;
    c.services.allocator = &rig.arena;
    c.services.register_spaces = &lender;
    c.services.time = &rig.time;
    c.services.interrupts = &rig.lines;
    c.services.resources = &rig.resources;
    c.services.firmware = &rig.source;
    c.services.platform = &bus;
    c.platform_device = &bus.at(gpu_index);
    return c;
  }
};

void test_registry_a330() {
  {
    A330Bench bench(true);
    UniquePointer<driver::IDriverInstance> instance = create_adreno_a3xx(bench.context());
    CHECK(instance.get() != nullptr);
    if (!instance) return;
    CHECK(instance->start());
    CHECK(std::string(instance->status()) == "running: A330 chip 0x03030001, pm4 0x00001001, interrupts");
    CHECK(bench.ocmem.gpu_reaches(1024 * KB));
    CHECK(bench.rig.gpu.regs.writes_to(reg::byte(reg::kRbGmemBaseAddr)) == std::vector<uint64_t>({0}));
    CHECK(bench.rig.gpu.regs.writes_to(reg::byte(reg::kCpQueueThresholds)) == std::vector<uint64_t>({0x003e2008}));
    instance->stop();
    CHECK(bench.ocmem.all_off() && bench.rig.resources.all_off());
  }
  {
    // No OCMEM controller on the bus: the GPU runs without GMEM.
    A330Bench bench(false);
    UniquePointer<driver::IDriverInstance> instance = create_adreno_a3xx(bench.context());
    CHECK(instance && instance->start());
    if (!instance) return;
    CHECK(std::string(instance->status()) == "running: A330 chip 0x03030001, pm4 0x00001001, interrupts, no GMEM: no OCMEM node (sram)");
    CHECK(bench.rig.gpu.regs.writes_to(reg::byte(reg::kRbGmemBaseAddr)).empty());
    instance->stop();
  }
  {
    // OCMEM's clock fails: the same, with the reason.
    A330Bench bench(true);
    bench.rig.resources.fail("clock_enable", "iface", driver::ResourceStatus::Failed);
    UniquePointer<driver::IDriverInstance> instance = create_adreno_a3xx(bench.context());
    CHECK(instance && instance->start());
    if (!instance) return;
    CHECK(std::string(instance->status()).find("no GMEM: OCMEM clock failed") != std::string::npos);
    instance->stop();
    CHECK(bench.rig.resources.all_off());
  }
  {
    // The GPU's start fails after OCMEM was allocated: OCMEM is freed again.
    A330Bench bench(true);
    bench.rig.resources.fail("power_on", "", driver::ResourceStatus::Failed);
    UniquePointer<driver::IDriverInstance> instance = create_adreno_a3xx(bench.context());
    CHECK(instance && !instance->start());
    CHECK(bench.ocmem.all_off() && bench.rig.resources.all_off());
  }
}

}  // namespace

int main() {
  test_decoding();
  test_layout();
  test_allocate();
  test_registry_a330();
  if (g_failed) {
    printf("AdrenoA3xxOcmemTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA3xxOcmemTest: all passed\n");
  return 0;
}
