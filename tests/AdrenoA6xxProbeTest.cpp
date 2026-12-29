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

// The device-tree description of an Adreno A6xx GPU node (AdrenoA6xxProbe; docs/Hardware/Qualcomm/AdrenoA6xx.md 1.1, 4.1, 4.2, 7.5, 18 item 1)
// on a FakePlatformBus laid out like the SM8250, SM6115 (GMU wrapper), SM6375 "holi", SM7150 and SDM845 trees: the chip id from each compatible
// form and from qcom,chipid, the machine match, the GMU node kinds that fit each chip, MMU-500, the regions, the speed-bin cell, the UBWC row,
// every failure, and every truncation and bit flip of the two binary properties it parses (qcom,chipid and the qcom,gmu phandle).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakePlatformBus.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxHwInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxProbe.hpp"

using namespace hardware;
using namespace hardware::adreno_a6xx;
using drivertest::FakePlatformBus;
using driver::PlatformReferenceKind;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

std::vector<uint8_t> be32(uint32_t v) { return {uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)}; }
std::vector<uint8_t> strings(std::initializer_list<const char*> list) {
  std::vector<uint8_t> out;
  for (const char* s : list) {
    out.insert(out.end(), s, s + strlen(s));
    out.push_back(0);
  }
  return out;
}

struct Tree {
  FakePlatformBus bus;
  uint32_t gpu = 0, gmu = 0, smmu = 0;

  // A root with `soc`, an SMMU, a GMU node of `gmu_compatible`, and a GPU node `gpu_compatible` + "qcom,adreno".
  Tree(const char* soc, const char* gpu_compatible, const char* gmu_compatible, const char* smmu_compatible = "qcom,smmu-500") {
    FakePlatformBus::Device root = FakePlatformBus::make("", "vendor,board");
    root.compatible[1].assign(soc);
    root.compatible_count = 2;
    bus.add(root);
    FakePlatformBus::Device s = FakePlatformBus::make("iommu@3da0000", "qcom,adreno-smmu");
    s.compatible[1].assign(smmu_compatible);
    s.compatible_count = 2;
    s.phandle = 0x30;
    smmu = bus.add(s);
    FakePlatformBus::Device g = FakePlatformBus::make("gmu@3d6a000", gmu_compatible);
    g.phandle = 0x20;
    FakePlatformBus::add_range(g, "gmu", 0x03d6a000, 0x30000);
    gmu = bus.add(g);
    FakePlatformBus::Device d = FakePlatformBus::make("gpu@3d00000", gpu_compatible);
    d.compatible[1].assign("qcom,adreno");
    d.compatible_count = 2;
    FakePlatformBus::add_range(d, "kgsl_3d0_reg_memory", 0x03d00000, 0x40000);
    FakePlatformBus::add_range(d, "cx_mem", 0x03d9e000, 0x1000);
    FakePlatformBus::add_range(d, "cx_dbgc", 0x03d61000, 0x800);
    FakePlatformBus::add_interrupt(d, "", 300 + 32);
    FakePlatformBus::add_reference(d, PlatformReferenceKind::Iommu, "", 0x30, {0, 0x401});
    gpu = bus.add(d);
    bus.set_property(gpu, "qcom,gmu", be32(0x20));
    bus.set_property(gpu, "nvmem-cell-names", strings({"speed_bin"}));
  }
  ProbeError describe(GpuDescription* out) { return describe_gpu(bus, bus.at(gpu), out); }
};

void test_sm8250() {
  Tree t("qcom,sm8250", "qcom,adreno-650.2", "qcom,adreno-gmu-650.2", "arm,mmu-500");
  GpuDescription d;
  CHECK(t.describe(&d) == ProbeError::None);
  CHECK(d.chip_id == 0x06050002 && d.chip.entry && d.chip.entry->chip == Chip::A650 && d.gmu_kind == adreno_gmu::GmuNodeKind::Gmu);
  CHECK(d.power == adreno_gmu::PowerControl::Gmu && !d.holi && d.mmu500 && d.has_speed_bin_cell);
  CHECK(d.registers && d.registers->base == 0x03d00000 && d.cx_mem && d.cx_mem->base == 0x03d9e000 && d.cx_dbgc && d.interrupt->number == 332);
  CHECK(d.ubwc.version == kUbwc40 && d.ubwc.highest_bank_bit == 16);
  CHECK(d.gmu == &t.bus.at(t.gmu));
  // The SMEM bank bit replaces the table's.
  CHECK(describe_gpu(t.bus, t.bus.at(t.gpu), &d, 15) == ProbeError::None && d.ubwc.highest_bank_bit == 15);
  StringView machine[4];
  CHECK(machine_compatibles(t.bus, machine) == 2 && machine[0].equals("vendor,board") && machine[1].equals("qcom,sm8250"));
}

void test_wrapper_and_holi() {
  {
    Tree t("qcom,sm6115", "qcom,adreno-610.0", "qcom,adreno-gmu-wrapper");
    GpuDescription d;
    CHECK(t.describe(&d) == ProbeError::None);
    CHECK(d.chip.entry->chip == Chip::A610 && d.power == adreno_gmu::PowerControl::Wrapper && !d.holi && !d.mmu500);
    CHECK(d.ubwc.version == kUbwc10 && d.ubwc.highest_bank_bit == 14);
  }
  {
    Tree t("qcom,sm6375", "qcom,adreno-619.1", "qcom,adreno-gmu-wrapper");
    GpuDescription d;
    CHECK(t.describe(&d) == ProbeError::None);
    CHECK(d.chip_id == 0x06010901 && d.chip.entry->soc != nullptr && d.holi && d.power == adreno_gmu::PowerControl::Wrapper);
  }
  {
    Tree t("qcom,sm6375", "qcom,adreno-619.1", "qcom,adreno-gmu-619.0");   // the same chip with a real GMU
    GpuDescription d;
    CHECK(t.describe(&d) == ProbeError::None && !d.holi && d.power == adreno_gmu::PowerControl::LegacyGmu);
  }
  {
    Tree t("qcom,qcm2290", "qcom,adreno-07000200", "qcom,adreno-gmu-wrapper");   // hex form; UBWC "none"
    GpuDescription d;
    CHECK(t.describe(&d) == ProbeError::None && d.chip.entry->chip == Chip::A702 && d.ubwc.version == kUbwcNone);
  }
  {
    Tree t("qcom,sm6150", "qcom,adreno-612.0", "qcom,adreno-rgmu");
    GpuDescription d;
    CHECK(t.describe(&d) == ProbeError::None && d.chip.entry->chip == Chip::A612 && d.gmu_kind == adreno_gmu::GmuNodeKind::Rgmu);
    // Linux's RGMU binding: driven as a wrapper part (no RGMU firmware), as Linux does.
    CHECK(!d.kgsl_rgmu && d.power == adreno_gmu::PowerControl::Rgmu && driven_power(d) == adreno_gmu::PowerControl::Wrapper);
  }
  {
    // KGSL's binding: the RGMU runs (15.2 "RGMU").
    Tree t("qcom,sm6150", "qcom,adreno-612.0", "qcom,gpu-rgmu");
    GpuDescription d;
    CHECK(t.describe(&d) == ProbeError::None && d.chip.entry->chip == Chip::A612 && d.kgsl_rgmu);
    CHECK(driven_power(d) == adreno_gmu::PowerControl::Rgmu && host_power(d.chip, driven_power(d)) == adreno_gmu::PowerControl::Rgmu);
  }
  {
    // Other parts are not touched: a GMU part keeps its power control.
    Tree t("qcom,sm8250", "qcom,adreno-650.2", "qcom,adreno-gmu");
    GpuDescription d;
    CHECK(t.describe(&d) == ProbeError::None && !d.kgsl_rgmu && driven_power(d) == d.power);
  }
}

void test_machine_match() {
  {
    Tree t("qcom,sm7150", "qcom,adreno-618.0", "qcom,adreno-gmu-618.0");
    GpuDescription d;
    CHECK(t.describe(&d) == ProbeError::None && d.chip.entry->soc != nullptr && d.chip.entry->revn == 0);
  }
  {
    Tree t("qcom,sc7180", "qcom,adreno-618.0", "qcom,adreno-gmu-618.0");
    GpuDescription d;
    CHECK(t.describe(&d) == ProbeError::None && d.chip.entry->soc == nullptr && d.chip.entry->revn == 618);
  }
  {
    Tree t("qcom,sm4350", "qcom,adreno-619.0", "qcom,adreno-gmu-wrapper");   // a chip that matches, on a SoC without a UBWC row
    GpuDescription d;
    CHECK(t.describe(&d) == ProbeError::NoUbwcConfig);
  }
  {
    Tree t("qcom,sm8250", "qcom,adreno-619.1", "qcom,adreno-gmu-619.0");   // 0x06010901 exists only on SM6375
    GpuDescription d;
    CHECK(t.describe(&d) == ProbeError::UnknownChip);
  }
  {
    Tree t("qcom,sm8550", "qcom,adreno-43050a01", "qcom,adreno-gmu-740.1");   // an A7xx
    GpuDescription d;
    CHECK(t.describe(&d) == ProbeError::UnknownChip);
  }
}

void test_chip_id_sources() {
  {
    // No numbered compatible: qcom,chipid.
    Tree t("qcom,sdm845", "qcom,adreno", "qcom,adreno-gmu-630.2");
    t.bus.at(t.gpu).compatible_count = 1;
    t.bus.set_property(t.gpu, "qcom,chipid", be32(0x06030002));
    GpuDescription d;
    CHECK(t.describe(&d) == ProbeError::None && d.chip_id == 0x06030002 && d.chip.entry->chip == Chip::A630);
    // Every truncation and extension of the property fails; every bit flip gives another chip id (found or not), never a crash.
    const std::vector<uint8_t> good = be32(0x06030002);
    for (uint32_t n = 0; n < 8; ++n) {
      std::vector<uint8_t> v(good.begin(), good.begin() + (n < 4 ? n : 4));
      while (v.size() < n) v.push_back(0);
      t.bus.set_property(t.gpu, "qcom,chipid", v);
      uint32_t id = 0;
      CHECK(node_chip_id(t.bus, t.bus.at(t.gpu), &id) == (n == 4));
    }
    for (uint32_t bit = 0; bit < 32; ++bit) {
      t.bus.set_property(t.gpu, "qcom,chipid", be32(0x06030002u ^ (1u << bit)));
      GpuDescription e;
      const ProbeError error = t.describe(&e);
      CHECK(error == ProbeError::UnknownChip || (error == ProbeError::None && e.chip_id == (0x06030002u ^ (1u << bit))));
    }
    t.bus.set_property(t.gpu, "qcom,chipid", be32(0));
    CHECK(t.describe(&d) == ProbeError::NoChipId);
  }
  {
    Tree t("qcom,sdm845", "qcom,adreno", "qcom,adreno-gmu-630.2");
    t.bus.at(t.gpu).compatible_count = 1;   // neither form
    GpuDescription d;
    CHECK(t.describe(&d) == ProbeError::NoChipId);
  }
}

void test_gmu_node() {
  {
    // The phandle property: every truncation and extension, the reserved values, every bit flip.
    Tree t("qcom,sm8250", "qcom,adreno-650.2", "qcom,adreno-gmu-650.2");
    GpuDescription d;
    for (uint32_t n = 0; n < 9; ++n) {
      std::vector<uint8_t> v = be32(0x20);
      v.resize(n, 0);
      t.bus.set_property(t.gpu, "qcom,gmu", v);
      CHECK((t.describe(&d) == ProbeError::None) == (n == 4));
    }
    for (const uint32_t bad : {0u, 0xffffffffu, 0x21u}) {
      t.bus.set_property(t.gpu, "qcom,gmu", be32(bad));
      CHECK(t.describe(&d) == ProbeError::NoGmuNode);
    }
    for (uint32_t bit = 0; bit < 32; ++bit) {
      t.bus.set_property(t.gpu, "qcom,gmu", be32(0x20u ^ (1u << bit)));
      const ProbeError error = t.describe(&d);
      CHECK(error == ProbeError::NoGmuNode || (0x20u ^ (1u << bit)) == 0x30u);   // (0x30 is the SMMU: not a GMU)
      if ((0x20u ^ (1u << bit)) == 0x30u) CHECK(error == ProbeError::BadGmuNode);
    }
    const std::vector<uint8_t> cell = be32(0x1234);
    uint32_t phandle = 0;
    CHECK(parse_phandle(ConstByteView(cell.data(), cell.size()), &phandle) && phandle == 0x1234);
  }
  {
    // A wrapper node on a GMU chip (not an A619), a GMU node on a wrapper chip, an RGMU node on a GMU chip: none fits.
    Tree a("qcom,sm8250", "qcom,adreno-650.2", "qcom,adreno-gmu-wrapper");
    Tree b("qcom,sm6115", "qcom,adreno-610.0", "qcom,adreno-gmu-610.0");
    Tree c("qcom,sm8250", "qcom,adreno-650.2", "qcom,adreno-rgmu");
    Tree e("qcom,sm8250", "qcom,adreno-650.2", "vendor,something");
    GpuDescription d;
    CHECK(a.describe(&d) == ProbeError::BadGmuNode && b.describe(&d) == ProbeError::BadGmuNode && c.describe(&d) == ProbeError::BadGmuNode &&
          e.describe(&d) == ProbeError::BadGmuNode);
  }
  {
    Tree t("qcom,sm8250", "qcom,adreno-650.2", "qcom,adreno-gmu-650.2");
    t.bus.at(t.gmu).enabled = false;
    GpuDescription d;
    CHECK(t.describe(&d) == ProbeError::NoGmuNode);
    t.bus.at(t.gmu).enabled = true;
    t.bus.at(t.gmu).range_count = 0;
    CHECK(t.describe(&d) == ProbeError::BadGmuNode);
  }
}

void test_regions_and_cells() {
  {
    Tree t("qcom,sm8250", "qcom,adreno-650.2", "qcom,adreno-gmu-650.2");
    t.bus.at(t.gpu).ranges[0].bytes = 0x3ffff;   // smaller than the register space
    GpuDescription d;
    CHECK(t.describe(&d) == ProbeError::NoRegisters);
    t.bus.at(t.gpu).ranges[0].bytes = 0x40000;
    t.bus.at(t.gpu).ranges[0].name.assign("other");
    CHECK(t.describe(&d) == ProbeError::NoRegisters);
    t.bus.at(t.gpu).ranges[0].name.clear();   // unnamed: the first region
    CHECK(t.describe(&d) == ProbeError::None && d.registers->base == 0x03d00000);
    t.bus.at(t.gpu).interrupt_count = 0;
    CHECK(t.describe(&d) == ProbeError::NoInterrupt);
  }
  {
    Tree t("qcom,sm8250", "qcom,adreno-650.2", "qcom,adreno-gmu-650.2");
    t.bus.at(t.gpu).range_count = 1;   // no cx_mem / cx_dbgc: optional
    t.bus.at(t.gpu).reference_count = 0;   // no iommus
    t.bus.set_property(t.gpu, "nvmem-cell-names", strings({"gpu_speed", "other"}));
    GpuDescription d;
    CHECK(t.describe(&d) == ProbeError::None && !d.cx_mem && !d.cx_dbgc && !d.mmu500 && !d.has_speed_bin_cell);
  }
  // The string list: found at any position, never past the last NUL, every truncation.
  const std::vector<uint8_t> list = strings({"a", "speed_bin", "b"});
  CHECK(string_list_has(ConstByteView(list.data(), list.size()), "speed_bin"));
  CHECK(!string_list_has(ConstByteView(list.data(), list.size()), "speed"));
  for (uint64_t n = 0; n <= list.size(); ++n) CHECK(string_list_has(ConstByteView(list.data(), n), "speed_bin") == (n >= 12));
  const std::vector<uint8_t> unterminated = {'s', 'p', 'e', 'e', 'd', '_', 'b', 'i', 'n'};
  CHECK(!string_list_has(ConstByteView(unterminated.data(), unterminated.size()), "speed_bin"));
  CHECK(strcmp(probe_error_name(ProbeError::NoUbwcConfig), "no UBWC configuration for this SoC") == 0);
}

void test_no_root() {
  // An ACPI-like bus with no root device: no machine, so only the entries without a SoC match, and no UBWC row.
  Tree t("qcom,sm8250", "qcom,adreno-650.2", "qcom,adreno-gmu-650.2");
  t.bus.at(0).name.assign("not-root");
  StringView machine[4];
  CHECK(machine_compatibles(t.bus, machine) == 0);
  GpuDescription d;
  CHECK(t.describe(&d) == ProbeError::NoUbwcConfig);
}

}  // namespace

int main() {
  test_sm8250();
  test_wrapper_and_holi();
  test_machine_match();
  test_chip_id_sources();
  test_gmu_node();
  test_regions_and_cells();
  test_no_root();
  if (g_failed) {
    printf("AdrenoA6xxProbeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA6xxProbeTest: all passed\n");
  return 0;
}
