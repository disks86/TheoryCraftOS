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

// Host tests only: a device tree shaped like the NPU part of an RK3588 board (docs/Hardware/Rockchip/RknnNpu.md, sections 1.2 and 4.1): three
// "rockchip,rk3588-rknn-core" nodes under a "soc" bus, each with its pc/cna/core windows, one GIC interrupt (SPI 110 to 112), four clocks, two resets,
// a power domain, an IOMMU and two supplies, and the providers those point at. The register addresses, interrupt numbers and names are the document's;
// the clock, reset and power-domain numbers in the cells are placeholders of this test tree (kClk*, kRst*, kPd*), not the binding's values.
#pragma once
#include <stdio.h>
#include "FdtBuilder.hpp"

namespace drivertest {

struct Rk3588NpuTree {
  // phandles
  static constexpr uint32_t kGic = 1, kCru = 2, kScmiClocks = 3, kPower = 4, kMmu0 = 5, kMmu1 = 6, kMmu2 = 7, kVddNpu = 8;
  // placeholder cell values
  static constexpr uint32_t kClkAclk0 = 100, kClkHclk0 = 101, kClkPclkRoot = 110, kScmiClkNpu = 6;   // core n: aclk = kClkAclk0 + 2n, hclk = kClkHclk0 + 2n
  static constexpr uint32_t kRstA0 = 200, kRstH0 = 201;                                              // core n: + 2n
  static constexpr uint32_t kPdNpuTop = 9, kPdNpu1 = 10, kPdNpu2 = 11;                               // (the document's domain ids)
  static constexpr uint64_t kCoreBase[3] = {0xFDAB0000, 0xFDAC0000, 0xFDAD0000};
  static constexpr uint32_t kSpi[3] = {110, 111, 112};

  // `enabled_cores`: bit n set = core n has status "okay"; the others are "disabled" (as in the SoC file before a board enables them).
  static std::vector<uint8_t> build(uint32_t enabled_cores = 7) {
    FdtBuilder t;
    t.reserve(0x200000, 0x100000);
    t.begin_node("");
    t.prop_string("model", "Test RK3588 board").prop_strings("compatible", {"test,rk3588-board", "rockchip,rk3588"});
    t.prop_u32("#address-cells", 2).prop_u32("#size-cells", 2).prop_phandle("interrupt-parent", kGic);

    t.begin_node("regulator-vdd-npu");
    t.prop_string("compatible", "rockchip,rk8602").prop_string("regulator-name", "vdd_npu_s0").prop_u32("phandle", kVddNpu);
    t.end_node();

    t.begin_node("firmware");
    t.begin_node("scmi");
    t.prop_string("compatible", "arm,scmi-smc").prop_u32("#clock-cells", 1).prop_u32("phandle", kScmiClocks);
    t.end_node();
    t.end_node();

    t.begin_node("soc");
    t.prop_string("compatible", "simple-bus").prop_u32("#address-cells", 2).prop_u32("#size-cells", 2).prop_empty("ranges");

    t.begin_node("clock-controller@fd7c0000");
    t.prop_string("compatible", "rockchip,rk3588-cru").prop_cells("reg", {0, 0xFD7C0000, 0, 0x5C000});
    t.prop_u32("#clock-cells", 1).prop_u32("#reset-cells", 1).prop_u32("phandle", kCru);
    t.end_node();

    t.begin_node("power-management@fd8d8000");
    t.prop_strings("compatible", {"rockchip,rk3588-pmu", "syscon", "simple-mfd"}).prop_cells("reg", {0, 0xFD8D8000, 0, 0x400});
    t.begin_node("power-controller");
    t.prop_string("compatible", "rockchip,rk3588-power-controller").prop_u32("#power-domain-cells", 1).prop_u32("phandle", kPower);
    t.end_node();
    t.end_node();

    t.begin_node("interrupt-controller@fe600000");
    t.prop_string("compatible", "arm,gic-v3").prop_cells("reg", {0, 0xFE600000, 0, 0x10000, 0, 0xFE680000, 0, 0x100000});
    t.prop_empty("interrupt-controller").prop_u32("#interrupt-cells", 4).prop_u32("phandle", kGic);
    t.end_node();

    for (uint32_t core = 0; core < 3; ++core) {
      const uint32_t base = static_cast<uint32_t>(kCoreBase[core]);
      const char* status = (enabled_cores >> core) & 1 ? "okay" : "disabled";
      char name[32];
      snprintf(name, sizeof name, "npu@%x", base);
      t.begin_node(name);
      t.prop_string("compatible", "rockchip,rk3588-rknn-core");
      t.prop_cells("reg", {0, base, 0, 0x1000, 0, base + 0x1000, 0, 0x1000, 0, base + 0x3000, 0, 0x1000});
      t.prop_strings("reg-names", {"pc", "cna", "core"});
      t.prop_cells("interrupts", {0, kSpi[core], 4, 0});   // GIC_SPI n IRQ_TYPE_LEVEL_HIGH, no PPI partition
      t.prop_cells("clocks", {kCru, kClkAclk0 + 2 * core, kCru, kClkHclk0 + 2 * core, kScmiClocks, kScmiClkNpu, kCru, kClkPclkRoot});
      t.prop_strings("clock-names", {"aclk", "hclk", "npu", "pclk"});
      t.prop_cells("resets", {kCru, kRstA0 + 2 * core, kCru, kRstH0 + 2 * core});
      t.prop_strings("reset-names", {"srst_a", "srst_h"});
      t.prop_cells("power-domains", {kPower, kPdNpuTop + core});
      t.prop_cells("iommus", {kMmu0 + core});
      t.prop_phandle("npu-supply", kVddNpu).prop_phandle("sram-supply", kVddNpu);
      t.prop_string("status", status);
      t.end_node();

      snprintf(name, sizeof name, "iommu@%x", base + (core == 0 ? 0x9000 : 0xA000));
      t.begin_node(name);
      t.prop_strings("compatible", {"rockchip,rk3588-iommu", "rockchip,rk3568-iommu"});
      if (core == 0) t.prop_cells("reg", {0, base + 0x9000, 0, 0x100, 0, base + 0xA000, 0, 0x100});
      else t.prop_cells("reg", {0, base + 0xA000, 0, 0x100});
      t.prop_cells("interrupts", {0, kSpi[core], 4, 0});   // the same line as the core
      t.prop_cells("clocks", {kCru, kClkAclk0 + 2 * core, kCru, kClkHclk0 + 2 * core});
      t.prop_strings("clock-names", {"aclk", "iface"});
      t.prop_cells("power-domains", {kPower, kPdNpuTop + core});
      t.prop_u32("#iommu-cells", 0).prop_u32("phandle", kMmu0 + core);
      t.prop_string("status", status);
      t.end_node();
    }
    t.end_node();   // soc
    t.end_node();   // root
    return t.finish();
  }
};

}  // namespace drivertest
