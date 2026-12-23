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

// The bus resources of AdrenoA8xx.md section 4 for the three device trees of its table (SM8750 with the A830, Kaanapali with the A840, Glymur with
// the X2): the regions, the GMU offset, RSCC at GPU + 0x50000, the interrupts, the GMU clocks per chip, the power domains, both SMMU streams; then
// every refusal, one change at a time.
#include <stdint.h>
#include <stdio.h>
#include <cstring>
#include <functional>
#include "FakeAdrenoA8xxRig.hpp"
#include "FakePlatformBus.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxResources.hpp"

using namespace hardware;
using namespace hardware::adreno_a8xx;
using drivertest::a8xx_chip;
using drivertest::FakePlatformBus;
using Kind = driver::PlatformReferenceKind;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kSmmuPhandle = 0x10, kGmuPhandle = 0x20, kOtherSmmuPhandle = 0x30;

struct Soc {
  Chip chip;
  const char* gpu_compatible;
  const char* gmu_compatible;
  uint64_t gpu_bytes, gmu_bytes;
};
// Section 4's table.
constexpr Soc kSm8750{Chip::A830, "qcom,adreno-44050001", "qcom,adreno-gmu-830.1", 0x6d000, 0x32000};
constexpr Soc kKaanapali{Chip::A840, "qcom,adreno-44050a01", "qcom,adreno-gmu-840.1", 0x6c000, 0x68000};
constexpr Soc kGlymur{Chip::X2, "qcom,adreno-44070001", "qcom,adreno-gmu-x290.1", 0x6c000, 0x32000};

struct Tree {
  FakePlatformBus bus;
  driver::PlatformDevice gpu, gmu, smmu, other_smmu;
  uint32_t gpu_index = 0;
  explicit Tree(const Soc& soc, std::function<void(Tree&)> edit = {}) {
    gpu = FakePlatformBus::make("gpu@3d00000", soc.gpu_compatible);
    FakePlatformBus::add_range(gpu, "kgsl_3d0_reg_memory", 0x03d00000, soc.gpu_bytes);
    FakePlatformBus::add_range(gpu, "cx_mem", 0x03d9e000, 0x2000);
    FakePlatformBus::add_range(gpu, "cx_dbgc", 0x03d9a000, 0x1000);
    FakePlatformBus::add_interrupt(gpu, "", 300 + 32);
    FakePlatformBus::add_reference(gpu, Kind::Iommu, "", kSmmuPhandle, {0, 0});
    FakePlatformBus::add_reference(gpu, Kind::Iommu, "", kSmmuPhandle, {1, 0});
    gmu = FakePlatformBus::make("gmu@3d6c000", soc.gmu_compatible);
    (void)gmu.compatible[1].assign("qcom,adreno-gmu");
    gmu.compatible_count = 2;
    gmu.phandle = kGmuPhandle;
    FakePlatformBus::add_range(gmu, "gmu", 0x03d6c000, soc.gmu_bytes);
    FakePlatformBus::add_interrupt(gmu, "hfi", 304 + 32);
    FakePlatformBus::add_interrupt(gmu, "gmu", 305 + 32);
    for (StringView clock : gmu_clock_names(a8xx_chip(soc.chip))) {
      char name[16] = {};
      std::memcpy(name, clock.data(), clock.size());
      FakePlatformBus::add_reference(gmu, Kind::Clock, name, 0x40);
    }
    FakePlatformBus::add_reference(gmu, Kind::PowerDomain, "cx", 0x41);
    FakePlatformBus::add_reference(gmu, Kind::PowerDomain, "gx", 0x42);
    FakePlatformBus::add_reference(gmu, Kind::Iommu, "", kSmmuPhandle, {5, 0});
    smmu = FakePlatformBus::make("iommu@3da0000", "qcom,sm8750-smmu-500");
    (void)smmu.compatible[1].assign("qcom,adreno-smmu");
    (void)smmu.compatible[2].assign("arm,mmu-500");
    smmu.compatible_count = 3;
    smmu.phandle = kSmmuPhandle;
    other_smmu = FakePlatformBus::make("iommu@15000000", "arm,mmu-500");
    other_smmu.phandle = kOtherSmmuPhandle;
    if (edit) edit(*this);
    gpu_index = bus.add(gpu);
    (void)bus.add(gmu);
    (void)bus.add(smmu);
    (void)bus.add(other_smmu);
    bus.set_property(gpu_index, "qcom,gmu", {0, 0, 0, kGmuPhandle});
  }
  const driver::PlatformDevice& gpu_node() { return *bus.device(gpu_index); }
  ResourceStatus collect(Resources* r, Chip chip) {
    return collect_resources(a8xx_chip(chip), gpu_node(), find_gmu_node(bus, gpu_node()), r);
  }
};

void test_three_device_trees() {
  for (const Soc* soc : {&kSm8750, &kKaanapali, &kGlymur}) {
    Tree tree(*soc);
    Resources r;
    CHECK(tree.collect(&r, soc->chip) == ResourceStatus::Ok);
    CHECK(r.gpu.base == 0x03d00000 && r.gpu.bytes == soc->gpu_bytes && r.cx_mem.base == 0x03d9e000 && r.cx_dbgc.bytes == 0x1000);
    CHECK(r.gmu.base == 0x03d6c000 && r.gmu.bytes == soc->gmu_bytes && r.gmu_offset == kGmuOffsetFromGpu);
    CHECK(r.rscc_base == 0x03d50000);
    CHECK(r.gpu_irq == 332 && r.hfi_irq == 336 && r.gmu_irq == 337);
    CHECK(r.gpu_stream_id == 0 && r.gmu_stream_id == 5 && r.gmu_stream_id_expected && r.gmu_node != nullptr);
    const driver::PlatformDevice* smmu = nullptr;
    CHECK(gpu_smmu_is_adreno(tree.bus, r, &smmu) && smmu != nullptr && smmu->phandle == kSmmuPhandle);
  }
  // The clock lists of section 4.
  CHECK(gmu_clock_names(a8xx_chip(Chip::A830)).size() == 6 && gmu_clock_names(a8xx_chip(Chip::A840)).size() == 5);
  CHECK(gmu_clock_names(a8xx_chip(Chip::X2)).size() == 7 && gmu_clock_names(a8xx_chip(Chip::X2))[6].equals("rscc"));
  for (StringView c : gmu_clock_names(a8xx_chip(Chip::A840))) CHECK(!c.equals("axi"));
}

void test_refusals() {
  struct Case {
    std::function<void(Tree&)> edit;
    ResourceStatus expected;
  };
  auto drop_range = [](driver::PlatformDevice& d, const char* name) {
    for (uint32_t i = 0; i < d.range_count; ++i)
      if (d.ranges[i].name.equals(name)) (void)d.ranges[i].name.assign("renamed");
  };
  auto drop_reference = [](driver::PlatformDevice& d, Kind kind, const char* name) {
    for (uint32_t i = 0; i < d.reference_count; ++i)
      if (d.references[i].kind == kind && (name[0] == 0 || d.references[i].name.equals(name))) d.references[i].kind = Kind::Phy;
  };
  const Case cases[] = {
      {[&](Tree& t) { drop_range(t.gpu, "kgsl_3d0_reg_memory"); }, ResourceStatus::NoGpuRegion},
      {[](Tree& t) { t.gpu.ranges[0].bytes = kGpuRegionMinBytes - 4; }, ResourceStatus::GpuRegionTooSmall},
      {[&](Tree& t) { drop_range(t.gpu, "cx_mem"); }, ResourceStatus::NoCxMem},
      {[](Tree& t) { t.gpu.ranges[1].bytes = 0x1000; }, ResourceStatus::CxMemTooSmall},
      {[](Tree& t) { t.gpu.interrupt_count = 0; }, ResourceStatus::NoGpuInterrupt},
      {[&](Tree& t) { drop_reference(t.gpu, Kind::Iommu, ""); }, ResourceStatus::NoGpuIommu},
      {[](Tree& t) { t.gmu.phandle = 0x99; }, ResourceStatus::NoGmuNode},
      {[](Tree& t) {
         (void)t.gmu.compatible[0].assign("qcom,adreno-gmu-750.1");
         t.gmu.compatible_count = 1;
       },
       ResourceStatus::NotA8xxGmu},
      {[](Tree& t) { t.gmu.enabled = false; }, ResourceStatus::GmuDisabled},
      {[&](Tree& t) {
         drop_range(t.gmu, "gmu");
         FakePlatformBus::add_range(t.gmu, "other", 0x03d6c000, 0x32000);
       },
       ResourceStatus::NoGmuRegion},
      {[](Tree& t) { t.gmu.ranges[0].bytes = kGmuRegionMinBytes - 0x1000; }, ResourceStatus::GmuRegionTooSmall},
      {[](Tree& t) { t.gmu.ranges[0].base = 0x03c00000; }, ResourceStatus::BadGmuOffset},
      {[](Tree& t) { t.gmu.ranges[0].base = 0x03d00000; }, ResourceStatus::BadGmuOffset},
      {[](Tree& t) { t.gmu.ranges[0].base = 0x03d00000 + kGmuOffsetMax + 0x1000; }, ResourceStatus::BadGmuOffset},
      {[](Tree& t) { t.gmu.ranges[0].base = 0x03d6c002; }, ResourceStatus::BadGmuOffset},
      {[](Tree& t) { (void)t.gmu.interrupts[0].name.assign("x"); }, ResourceStatus::NoHfiInterrupt},
      {[](Tree& t) { (void)t.gmu.interrupts[1].name.assign("x"); }, ResourceStatus::NoGmuInterrupt},
      {[&](Tree& t) { drop_reference(t.gmu, Kind::Clock, "hub"); }, ResourceStatus::MissingClock},
      {[&](Tree& t) { drop_reference(t.gmu, Kind::PowerDomain, "gx"); }, ResourceStatus::MissingDomain},
      {[&](Tree& t) { drop_reference(t.gmu, Kind::Iommu, ""); }, ResourceStatus::NoGmuIommu},
  };
  for (const Case& c : cases) {
    Tree tree(kSm8750, c.edit);
    Resources r;
    const ResourceStatus status = tree.collect(&r, Chip::A830);
    CHECK(status == c.expected);
    if (status != c.expected) printf("  got %s, expected %s\n", resource_status_name(status), resource_status_name(c.expected));
    CHECK(std::strcmp(resource_status_name(status), "?") != 0);
  }
  {   // The name of the missing clock is reported.
    Tree tree(kSm8750, [&](Tree& t) { drop_reference(t.gmu, Kind::Clock, "memnoc"); });
    Resources r;
    CHECK(tree.collect(&r, Chip::A830) == ResourceStatus::MissingClock && r.missing != nullptr && std::strcmp(r.missing, "memnoc") == 0);
  }
  {   // A GMU node with one unnamed range is accepted; the A840 does not need axi, Glymur needs rscc.
    Tree tree(kKaanapali, [](Tree& t) { (void)t.gmu.ranges[0].name.assign(""); });
    Resources r;
    CHECK(tree.collect(&r, Chip::A840) == ResourceStatus::Ok);
    Tree glymur(kGlymur, [&](Tree& t) { drop_reference(t.gmu, Kind::Clock, "rscc"); });
    CHECK(glymur.collect(&r, Chip::X2) == ResourceStatus::MissingClock && std::strcmp(r.missing, "rscc") == 0);
  }
  {   // No qcom,gmu property, a short one, a zero phandle.
    Tree tree(kSm8750);
    CHECK(find_gmu_node(tree.bus, tree.gpu_node()) != nullptr);
    tree.bus.set_property(tree.gpu_index, "qcom,gmu", {0, 0, kGmuPhandle});
    CHECK(find_gmu_node(tree.bus, tree.gpu_node()) == nullptr);
    tree.bus.set_property(tree.gpu_index, "qcom,gmu", {0, 0, 0, 0});
    CHECK(find_gmu_node(tree.bus, tree.gpu_node()) == nullptr);
  }
  {   // The GPU behind another SMMU: not the Adreno SMMU. A GMU SID other than 5 is reported, not refused.
    Tree tree(kSm8750, [](Tree& t) {
      t.gpu.references[0].provider = kOtherSmmuPhandle;
      t.gmu.references[t.gmu.reference_count - 1].cells[0] = 6;
    });
    Resources r;
    CHECK(tree.collect(&r, Chip::A830) == ResourceStatus::Ok && !r.gmu_stream_id_expected);
    CHECK(!gpu_smmu_is_adreno(tree.bus, r));
    Resources none;
    CHECK(!gpu_smmu_is_adreno(tree.bus, none));
  }
}

}  // namespace

int main() {
  test_three_device_trees();
  test_refusals();
  if (g_failed != 0) {
    printf("AdrenoA8xxResourcesTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA8xxResourcesTest: all passed\n");
  return 0;
}
